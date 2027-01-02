#!/usr/bin/env bash
# Builds the live runtime of a project for the PS4 and packages it (WSL). nx2jaguar/package.py runs this after it has
# checked the project and chosen the files:
#   build.sh <nx_env.sh> <gfx|nogfx> <version XX.YY> <file list> [stage]
# nogfx: the runtime without the graphics layer, which stops where the program sets NVN up (or goes on without it with
#   NX2J_NVN=null / park in env.txt). gfx: with runtime/gfx, RADV through ps4-kit.
# File list: one "<path in the package><TAB><file>" a line, everything of the package but the eboot, param.sfo and the
# kit's modules. stage: stops before the package itself is made.
# Toolchain: ps4-kit (~/ps4-kit: clang 21, OpenOrbis libkernel, the kit's runtime: heap, lazy thread stacks, crash log)
# and the RADV built in $PS4_MESA_BUILD.
# Each project folder and variant has a build tree of its own, $PSB/build/nx2j/<id>-<variant>-<hash of the project's and
# this toolkit's folders>: the kit's flags break on a space in a path, so the sources are copied there.
# With ps4.data = "package" the stage lies beside the RomFS's pack, whose gigabytes are linked into it and not copied, and
# is taken away again after the package is made.
# Output: <build>/ps4/v<version>/ (package, ELF for symbolizing, OELF, SHA-256). Nothing is sent anywhere.
set -euo pipefail
[[ $# -ge 4 && ( $2 == gfx || $2 == nogfx ) ]] || { sed -n 2,6p "$0" >&2; exit 2; }
ENV_FILE="$1" VARIANT="$2" VERSION="$3" FILES="$4" LAST="${5:-package}"
HERE="$(cd "$(dirname "$0")" && pwd)"
# shellcheck disable=SC1090
source "$ENV_FILE"
[ -e "$HOME/ps4-kit" ] || { echo "missing ~/ps4-kit (ps4-kit/scripts/seed-build-tree.sh)" >&2; exit 1; }
export JOBS="${JOBS:-$NX_JOBS}"
source "$HOME/ps4-kit/toolchain/env.sh"
export PATH="$PSB/host-tools/bin:$PATH"
need cmake ninja readelf python3 sha256sum rsync flock

B="$PSB/build/nx2j/$NX_ID-$VARIANT-$(printf '%s\n' "$NX_ROOT" "$NX_TOOLKIT" | sha256sum | cut -c1-8)"
SRC="$B/src"
OUT="$NX_BUILD/ps4/v$VERSION"
MESA_SRC="$PSB/src/mesa"
if [ "$VARIANT" = gfx ]; then
    echo "driver: $PS4_MESA_BUILD"
    [ -f "$PS4_MESA_BUILD/src/amd/vulkan/libvulkan_radeon.a" ] || {
        echo "no built RADV at $PS4_MESA_BUILD (ps4-kit/gpu/build-mesa.sh)" >&2; exit 1; }
    [ ! -d "$PS4_MESA_BUILD/../src/include/vulkan" ] || MESA_SRC="$(realpath "$PS4_MESA_BUILD/../src")"
fi
mkdir -p "$SRC/runtime" "$SRC/ps4" "$SRC/gen" "$SRC/lifted" "$B/logs"
exec 9> "$B/lock"
flock -n 9 || { echo "another build of $NX_ID-$VARIANT is running" >&2; exit 1; }

# ---- sources
# Compared by content, and a changed file gets the time of the copy (no -t): ninja goes by times, and a file put back
# from a backup or taken from another version can be older than the object made before it.
COPY=(rsync -rl --checksum --delete)
"${COPY[@]}" --include='*/' --include='*.c' --include='*.h' --include='*.inc' --include='*.ttf' --exclude='*' \
    "$NX_TOOLKIT/runtime/" "$SRC/runtime/"
"${COPY[@]}" "$HERE/" "$SRC/ps4/"
put() { cmp -s "$1" "$2" || cp "$1" "$2"; }   # (an unchanged header compiles nothing again)
put "$NX_LIFTED/layout.h" "$SRC/lifted/layout.h"
# The version comes on the command line, and the PC's paths have no place in an eboot.
grep -vE '^#define NX_(VERSION|HOST_[A-Z_]+) ' "$NX_BUILD/gen/nx_profile.h" > "$B/nx_profile.h"
put "$B/nx_profile.h" "$SRC/gen/nx_profile.h"
rm -f "${SRC:?}"/game/*.*             # (an older toolkit put the graphics fixes here)
for part in boot gfx; do             # the project's fixes, each with the headers beside it
    fixes=NX_${part^^}_FIXES; fixes=${!fixes}
    if [ -n "$fixes" ]; then
        mkdir -p "$SRC/game/$part"
        "${COPY[@]}" --include="/$(basename "$fixes")" --include='/*.h' --exclude='*' \
            "$(dirname "$fixes")/" "$SRC/game/$part/"
    else
        rm -rf "${SRC:?}/game/$part"
    fi
done

# ---- compile and link
GFX=OFF; [ "$VARIANT" = gfx ] && GFX=ON
# (both Mesa folders named: an earlier configure of $B keeps the driver it was made with in its cache)
# A profile of the runtime (clang's -fprofile-instr-generate on the PC, llvm-profdata merge), when the project has one:
# what a race runs all the time is laid out for it. A function that differs on the PS4 is built as without one.
PROFILE=
[ ! -f "$NX_BUILD/profile/runtime.profdata" ] || { PROFILE="$B/runtime.profdata"; put "$NX_BUILD/profile/runtime.profdata" "$PROFILE"; echo "runtime profile: yes"; }
ps4_cmake -S "$SRC/ps4" -B "$B/cmake" -G Ninja -DNX_PROFILE="$PROFILE" -DNX_GFX=$GFX -DNX_VERSION="$VERSION" \
    -DPS4_MESA_BUILD="$PS4_MESA_BUILD" -DPS4_MESA_SRC="$MESA_SRC" > "$B/logs/configure.log" 2>&1 \
    || { tail -30 "$B/logs/configure.log"; exit 1; }
ninja -C "$B/cmake" -j"$JOBS" > "$B/logs/build.log" 2>&1 \
    || { grep -E "error|undefined|missing module" "$B/logs/build.log" | head -40; exit 1; }
grep -E "warning:" "$B/logs/build.log" | grep -v "/ps4-kit/" | sort -u | head -20 || true

ELF="$B/cmake/nx_live"
EBOOT="$B/cmake/nx_live_eboot/eboot.bin"
! grep -qaF "$B/" "$EBOOT" || { echo "eboot.bin contains this PC's path $B" >&2; exit 1; }
# The loader charges every PT_LOAD (code, data, .bss) to the title's flexible memory budget (~443 MiB, with the
# kit's heap in the system pool and file mmaps on top): keep the eboot under 384 MiB.
load_bytes=$(readelf -lW "$ELF" | python3 -c 'import sys; print(sum(int(f[5],16) for f in map(str.split,sys.stdin) if f[:1]==["LOAD"]))')
echo "eboot PT_LOAD memory: $((load_bytes/1048576)) MiB ($load_bytes bytes, limit 384 MiB)"
(( load_bytes < 384*1048576 )) || { echo "eboot too large for the flexible memory budget" >&2; exit 1; }

# ---- package: the eboot and the listed files
STAGE="$B/stage"
[ "$NX_DATA" != package ] || STAGE="$(dirname "$NX_ROMFS_PACK")/stage"
rm -rf "$STAGE"
mkdir -p "$STAGE"
large() { PYTHONPATH="$NX_TOOLKIT" python3 -m nx2jaguar.large "$@"; }
printf 'eboot.bin\t%s\n' "$EBOOT" | cat - "$FILES" > "$B/stage.txt"
large stage "$B/stage.txt" "$STAGE"
echo "stage: $STAGE"
[ "$LAST" != stage ] || exit 0
mkdir -p "$OUT"
NAME="$NX_PACKAGE-$VARIANT-v$VERSION.pkg"
# param.sfo ATTRIBUTE (ps4-kit make-pkg.sh): 0x2 (Cross confirms). The PS4 Pro's Neo mode (0x800000) is not asked for:
# it hands the app the Pro's 36-CU GPU, which the kit's RADV does not describe. A Pro runs
# the package as a PS4, at ~2130 MHz with Boost Mode on (Settings > System). ps4.neo = true asks for Neo mode anyway
# (an experiment: the boot log's "[ps4] machine:" line says what the console granted).
SFO_ATTR=0x2; [ "$NX_NEO" = 1 ] && SFO_ATTR=0x800002
PKG="$(NO_RIGHT_SPRX=1 SFO_ATTRIBUTE="$SFO_ATTR" bash "$PS4_KIT/scripts/make-pkg.sh" "$STAGE" "$NX_TITLE_ID" \
    "$NX_TITLE" "$VERSION" "$NX_LABEL" "$B/pkg" | tail -1)"
[ "$NX_DATA" != package ] || rm -rf "$STAGE"
SHA="$(large move "$PKG" "$OUT/$NAME")"
echo "$SHA  $NAME" > "$OUT/$NAME.sha256"
cp "$ELF" "$OUT/nx_live-$VARIANT.elf"
cp "$B/cmake/nx_live_eboot/nx_live.oelf" "$OUT/nx_live-$VARIANT.oelf"
ls -la "$OUT"
cat "$OUT/$NAME.sha256"
