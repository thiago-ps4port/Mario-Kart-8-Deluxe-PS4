#!/usr/bin/env bash
# The PS4 platform layer (runtime/platform_ps4.c) running a real program on Linux: the runtime built as the eboot is
# (FF_FULL_LIBRARY: game_full.so through elf_loader.c at the PS4's address), with platform_ps4.c in place of
# platform_linux.c and libkernel replaced by ps4_shim_linux.c (direct memory from a memfd, 16 KiB granularity enforced,
# FreeBSD signal frames). Exercises lazy direct memory (bookings, 4 KiB quarters of 16 KiB pages, the fault path,
# decommit and re-reserve), guest memory handed to a placed map and back (FF_PS4_REBIND_SELFTEST), scePthread objects,
# the log and env files, the check that package and data belong together (data_id.c), and with ps4.data = "package" the
# start from a package with all of the game and no user folder yet. Not covered: the ps4-kit
# runtime (heap, lazy thread stacks, crash.log) and the console's own kernel.
#   bash ps4/check_platform_linux.sh <build>/gen/nx_env.sh [seconds]   -> <build>/host/ps4check/nx_live_ps4check
#   Exit code 1 when a run did not end as it should: 0 or, at the graphics, 3; 1 for one that must be refused.
#   logs: <build>/host/ps4check/user/{rebind,backing,selftest,temporary,boot,park,parkpc,data,whole}.log
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/check_common_linux.sh"
SECONDS_RUN="${2:-60}"
OUT="$NX_BUILD/host/ps4check"
DATA="$OUT/user"
mkdir -p "$DATA/save" "$OUT/app0"
FLAGS+=(-DFF_PS4_HOST_CHECK=1 "-DPS4_USER_DIR=\"$DATA\"" "-DPS4_APP0_DIR=\"$OUT/app0\"")
[ "$NX_DATA" != package ] || FLAGS+=("-DPS4_OLD_GAME_DIR=\"$OUT/old\"")
srcs=("$RT/platform_ps4.c")
for s in "$RT"/*.c "$RT"/diag/*.c; do [[ "$s" == *_ps4.c || "$s" == */platform_linux.c ]] || srcs+=("$s"); done
build_check "$OUT/nx_live_ps4check" "$OUT/obj" "${srcs[@]}" "$PS4/full_library.c" "$PS4/data_id.c" "$PS4/elf_loader.c" \
    "$PS4/ps4_shim_linux.c"
RUN+=(--save "$DATA/save")
cd "$OUT"
run() {   # run <name> <exit codes it may end with, a case pattern> <env...> -- <args...>
    local name="$1" codes="$2" code=0 envs=()
    shift 2
    while [ "$1" != -- ]; do envs+=("$1"); shift; done
    shift
    rm -f "$DATA/live.log"
    # (Linux puts the heap of a program at a fixed address up to 1 GiB behind it: now and then where the library belongs)
    setarch -R env "${envs[@]}" ./nx_live_ps4check "${RUN[@]}" "$@" > "$DATA/$name.out" 2>&1 || code=$?
    rm -f "$DATA/$name.log"
    cp "$DATA/live.log" "$DATA/$name.log" 2>/dev/null || true
    expect "$name" "$DATA/$name.out" $code "$codes"
}
say() {   # say <pattern> <name> <lines>: a run that says nothing of it did not do what it is for
    { cat "$DATA/$2.log" "$DATA/$2.out" 2>/dev/null || true; } | grep -E "$1" | tail -"$3" ||
        { echo "FAILED: $2: no result (see $DATA/$2.out)"; FAILED=$((FAILED + 1)); }
}
# nx2j.id for the files used here, as nx2jaguar/package.py writes it
write_id() {
    local name file
    echo "game $NX_ID $NX_PROGRAM_ID"
    for name in game_full.so $(printf 'images/%s ' $NX_MODULES); do
        file="$NX_IMAGES/${name#images/}"
        [ "$name" != game_full.so ] || file="$FF_GAME_LIB"
        echo "file $(sha256sum "$file" | cut -d' ' -f1) $(stat -Lc %s "$file") $name"
    done
}
rm -f app0/nx2j.id
echo "== placed-map hand-over (plat_guest_rebind / plat_guest_unbind)"
run rebind 0 FF_PS4_REBIND_SELFTEST=1 --
say "rebind selftest|FATAL" rebind 1
echo "== lazy backing under concurrent first touches (FF_PS4_BACKING_SELFTEST)"
run backing 0 FF_PS4_BACKING_SELFTEST=1 --
say "backing selftest" backing 1
if [ -f "$CONFORMANCE" ]; then
    echo "== IPC selftest"
    run selftest 0 FF_IPC_SELFTEST="$CONFORMANCE" --
    say "PASS|FAIL|FATAL" selftest 1
fi
echo "== temporary storage of the last session, folders in folders, is gone after the start; another save is not"
SAVE="$DATA/save"
mkdir -p "$SAVE"/{save4,save4_i1}/old_{a,b,c}/old_d "$SAVE/save9/a"
touch "$SAVE"/{save4,save4_i1}/{old_{1,2,3},old_{a,b,c}/{old_{4,5},old_d/old_6}} "$SAVE/save9/a/kept"
run temporary "[03]" X=1 -- --seconds 10
left="$(find "$SAVE" -name 'old_*' | wc -l)"
if [ "$left" = 0 ] && [ -f "$SAVE/save9/a/kept" ]; then echo "temporary storage: PASS"
else echo "temporary storage: FAIL ($left of 36 entries left)"; FAILED=$((FAILED + 1)); say "cannot empty|FATAL" temporary 2; fi
rm -rf "$SAVE/save9"
echo "== boot (stops at nvnBootstrapLoader)"
run boot "[03]" X=1 -- --seconds "$SECONDS_RUN"
say "\[ps4\]|full:|data:|ENTER|nvnBootstrapLoader|FATAL|stats:" boot 14
echo "== FF_NVN=park for $SECONDS_RUN s"
run park 0 FF_NVN=park -- --seconds "$SECONDS_RUN"
say "FATAL|stats:|\[ps4\] exit" park 4
echo "== fault addresses decoded from the instruction (runtime/x86_fault_addr.h, for shadPS4 on Windows: si_addr = rip)"
"$CC" -O2 -march=btver2 -I "$RT" "$PS4/test_x86_fault_addr_linux.c" -o obj/test_x86_fault_addr
obj/test_x86_fault_addr | tail -2
echo "== FF_NVN=park for $SECONDS_RUN s, faults reported as shadPS4 does (FF_SHIM_PC_AS_ADDR=1)"
run parkpc 0 FF_NVN=park FF_SHIM_PC_AS_ADDR=1 -- --seconds "$SECONDS_RUN"
say "FATAL|stats:|\[ps4\] exit|instruction's address" parkpc 5
echo "== package and data: the right files; a library and an image of another size; the same with FF_DATA_CHECK=0"
write_id > app0/nx2j.id
run data "[03]" X=1 -- --seconds 5
say "data:|FATAL" data 5
for name in game_full.so images/main; do
    write_id | sed -E "s# [0-9]+ $name\$# 1 $name#" > app0/nx2j.id
    run data1 1 X=1 -- --seconds 5
    say "data:" data1 1
    run data2 "[03]" FF_DATA_CHECK=0 -- --seconds 5
    say "data: WARNING|ENTER nnMain|ENTER the program" data2 2
done
if [ "$NX_DATA" = package ]; then
    echo "== all of the game in the package: no user folder yet, a game folder of an older version, a wrong library"
    mkdir -p app0/images app0/romfs old/images
    for name in game_full.so $(printf 'images/%s ' $NX_MODULES); do
        file="$NX_IMAGES/${name#images/}"
        [ "$name" != game_full.so ] || file="$FF_GAME_LIB"
        python3 "$NX_TOOLKIT/tools/ffz_pack.py" "$file" "app0/$name.ffz" > /dev/null
        echo wrong > "old/$name.ffz"
    done
    if [ -n "$NX_ROMFS" ]; then
        [ -f "$NX_ROMFS_PACK/romfs_pack.bin" ] || (cd "$NX_TOOLKIT" && python3 -m nx2jaguar pack --game "$NX_ROOT")
        ln -sf "$NX_ROMFS_INDEX" "$NX_ROMFS_PACK"/romfs* app0/romfs/
    fi
    RUN=(--images "$OUT/app0/images" --exefs "$NX_EXEFS" --romfs "$OUT/app0/romfs" --romfs-root "$OUT/app0/romfs"
         --save "$DATA/save")
    write_id > app0/nx2j.id
    mv "$DATA" "$DATA.kept"
    code=0
    FF_GAME_LIB="$OUT/app0/game_full.so.ffz" ./nx_live_ps4check "${RUN[@]}" --seconds "$SECONDS_RUN" > whole.out 2>&1 || code=$?
    [ -d "$DATA/save" ] && [ -f "$DATA/live.log" ] || { echo "FAILED: whole: no user folder was made"; FAILED=$((FAILED + 1)); }
    mv "$DATA/live.log" "$DATA.kept/whole.log"
    rm -rf "$DATA"
    mv "$DATA.kept" "$DATA"
    mv whole.out "$DATA/"
    expect whole "$DATA/whole.out" $code "[03]"
    say "data: all of the game" whole 1
    say "fs: |full: .*loaded|ENTER nnMain|FATAL" whole 6
    sed -E "s# [0-9a-f]{64} ([0-9]+ game_full.so)\$# $(printf '0%.0s' {1..64}) \1#" -i app0/nx2j.id
    run whole1 1 FF_GAME_LIB="$OUT/app0/game_full.so.ffz" -- --seconds 5
    say "data:.*is not the file" whole1 1
fi
verdict "PS4 platform check"
