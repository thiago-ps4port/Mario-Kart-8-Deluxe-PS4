#!/usr/bin/env bash
# The console's shader cache, made on the PC: every pipeline of the recipes compiled by the PS4 build of the driver
# (build.sh) and written into one read-only file the package carries and the driver looks in first.
#
#   make_driver_cache.sh <driver build> <runtime> <shader pack> <recipes> <out> [more recipes ...]
#     driver build: the Mesa build folder the package links (NX2J_MESA_BUILD), e.g. ~/nx2j-mesa/build
#     runtime:      a Linux build of the runtime with graphics (nx2j host --gfx)
#     out:          writes <out>.foz, <out>_idx.foz and <out>.txt (what it was made from: nx2j package compares), and
#                   <out>-own.db and .idx, the driver's store of its own shaders (copies, clears: runtime/gfx/vk_meta.h)
#     more recipes: pipelines the console does not make at its start, for <out>-more.foz and its index, which it reads
#                   when one is asked for (those of the ahead table)
#   GUESS="--vs 10 --states 3": guess_pipelines.py's as well (a few MB and minutes for these numbers)
#
# Run it again whenever the driver, the shader pack, the recipes or how vk_backend.c makes pipelines changes. An old
# file is never wrong, only missing entries (an entry's name covers all that was asked for), except after a change of
# the driver's compiler: its build id is kept, so build.sh refuses a file made by other driver code.
set -euo pipefail
[ $# -ge 5 ] || { sed -n 2,20p "$0"; exit 2; }
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DRIVER="$(realpath "$1")"; RUNTIME="$(realpath "$2")"; PACK="$(realpath "$3")"
RECIPES="$(realpath "$4")"; OUT="$(realpath -m "$5")"; shift 5
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
bash "$HERE/build.sh" "$DRIVER" "$W/ps4radv.so" > "$W/link.txt" 2>&1 || { cat "$W/link.txt"; exit 1; }
SUM="$(bash "$HERE/build.sh" "$DRIVER" sum)"
PACK_SUM="$(sha256sum < "$PACK")"; RECIPES_SUM="$(sha256sum < "$RECIPES")"
run() {   # <log> VAR=value...
    local log="$1"; shift
    env FF_NVN=vulkan FF_GFX_PLACED=0 FF_PIPELINE_COMPILE=1 FF_VK_LIB="$W/ps4radv.so" FF_XLATE_SUBGROUP=64 \
        FF_SHADER_PACK="$PACK" FF_PIPELINE_WARM="$RECIPES" FF_PIPELINE_HISTORY=0 FF_PIPELINE_MISSED=0 \
        FF_PIPELINE_THREADS="${JOBS:-4}" FF_LOG="$log" "$@" \
        "$RUNTIME" --save "$W/save" > "$log.out" 2>&1 || { tail -n 20 "$log" "$log.out"; return 1; }
    grep -o "compile: .*" "$log" | grep -v "^compile: [gc][ro][am]p" || true
}
mkdir -p "$W/a" "$W/b" "$W/save" "$(dirname "$OUT")"
rm -f "$OUT.txt" "$OUT-more.foz" "$OUT-more_idx.foz" "$OUT-own.db" "$OUT-own.idx"
run "$W/make.log" MESA_SHADER_CACHE_DIR="$W/a"
# (a recipe whose shader the pack lacks is passed over by the runtime without a word)
HAVE="$(sed -nE 's/.*prewarmed ([0-9]+) graphics and ([0-9]+) compute .*; ([0-9]+) more compute.*/\1 \2 \3/p' \
    "$W/make.log" | awk '{n += $1 + $2 + $3} END {print n + 0}')"
WANT=$(($(stat -c %s "$RECIPES") / 1136))
[ "$HAVE" = "$WANT" ] || { echo "$HAVE of $WANT recipes made: the pack lacks shaders of the others" >&2; exit 1; }
python3 -B "$HERE/driver_cache.py" pack "$W/a" "$OUT"
OWN=radv_builtin_shaders/part0/mesa_cache
cp "$W/a/$OWN.db" "$OUT-own.db"
cp "$W/a/$OWN.idx" "$OUT-own.idx"
# Again, reading the file made: everything must come from it, and nothing be left to write
run "$W/check.log" MESA_SHADER_CACHE_DIR="$W/b" MESA_DISK_CACHE_COMBINE_RW_WITH_RO_FOZ=1 \
    MESA_DISK_CACHE_READ_ONLY_FOZ_DBS="$OUT" FF_DRIVER_SHADERS="$OUT-own"
nothing_left() {
    local n; n="$(find "$W/b/"mesa_shader_cache* -type f ! -name index ! -name marker | wc -l)"
    [ "$n" = 0 ] || { echo "$n entries were compiled again with the file in use" >&2; exit 1; }
}
nothing_left
cmp -s "$W/b/$OWN.db" "$OUT-own.db" || { echo "shaders of the driver's own were compiled again with the store in use" >&2; exit 1; }
cat "$@" < /dev/null > "$W/more.nxj"
if [ -n "${GUESS:-}" ]; then
    # shellcheck disable=SC2086
    python3 -B "$HERE/guess_pipelines.py" "$PACK" "$RECIPES" "$W/guess.nxj" $GUESS
    cat "$W/guess.nxj" >> "$W/more.nxj"
fi
if [ -s "$W/more.nxj" ]; then
    # (some at a time: one process with ten thousand pipelines takes 9 GB)
    split -b $((1136 * 1000)) "$W/more.nxj" "$W/part."
    for part in "$W"/part.*; do
        run "$W/more-${part##*.}.log" MESA_SHADER_CACHE_DIR="$W/a" FF_PIPELINE_WARM="$part"
    done
    python3 -B "$HERE/driver_cache.py" pack "$W/a" "$OUT-more" "$OUT.foz"
    for part in "$W"/part.*; do
        run "$W/check-${part##*.}.log" MESA_SHADER_CACHE_DIR="$W/b" FF_PIPELINE_WARM="$part" \
            MESA_DISK_CACHE_COMBINE_RW_WITH_RO_FOZ=1 MESA_DISK_CACHE_READ_ONLY_FOZ_DBS="$OUT,$OUT-more"
    done
    nothing_left
fi
MORE=(); [ ! -f "$OUT-more.foz" ] || MORE=("$OUT-more.foz" "$OUT-more_idx.foz")
FILES="$(cat "$OUT.foz" "${OUT}_idx.foz" "${MORE[@]}" "$OUT-own.db" "$OUT-own.idx" | sha256sum)"
printf '%s\n' "driver $SUM" "shaders ${PACK_SUM%% *}" "recipes ${RECIPES_SUM%% *}" "files ${FILES%% *}" > "$OUT.txt"
ls -la "$OUT"*
