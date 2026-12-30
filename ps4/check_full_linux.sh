#!/usr/bin/env bash
# The PS4 eboot's way of running the program, checked on Linux: the runtime built with FF_FULL_LIBRARY (as build.sh
# builds it, but with platform_linux.c) loads the Linux game_full.so through elf_loader.c at the fixed address the PS4
# uses (full_library.c) instead of linking the lifted objects.
#   bash ps4/check_full_linux.sh <build>/gen/nx_env.sh [seconds]   -> <build>/host/full/nx_live_full, then two runs:
#   1. FF_IPC_SELFTEST, when the project has a conformance file; 2. the program to nvnBootstrapLoader (FF_NVN unset:
#   stops there) or for the given seconds. Exit code 1 when one of them ended with an error.
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/check_common_linux.sh"
OUT="$NX_BUILD/host/full"
mkdir -p "$OUT/save"
srcs=()
for s in "$RT"/*.c "$RT"/diag/*.c; do [[ "$s" == *_ps4.c ]] || srcs+=("$s"); done
build_check "$OUT/nx_live_full" "$OUT/obj" "${srcs[@]}" "$PS4/full_library.c" "$PS4/data_id.c" "$PS4/elf_loader.c" \
    "$PS4/direct_shim_linux.c"
RUN+=(--save "$OUT/save")
cd "$OUT"
if [ -f "$CONFORMANCE" ]; then
    echo "== IPC selftest"
    code=0
    FF_IPC_SELFTEST="$CONFORMANCE" ./nx_live_full "${RUN[@]}" > selftest.log 2>&1 || code=$?
    grep -E "PASS|FAIL|FATAL" selftest.log | tail -3 || true
    expect "IPC selftest" "$OUT/selftest.log" $code 0
fi
echo "== boot (at most ${2:-90} s)"
code=0
./nx_live_full "${RUN[@]}" --seconds "${2:-90}" > boot.log 2>&1 || code=$?
grep -E "full:|data:|dispatch:|ENTER|nvnBootstrapLoader|FATAL|stats:" boot.log | tail -14 || true
expect "boot" "$OUT/boot.log" $code "[03]"
verdict "full library check"
