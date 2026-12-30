#!/usr/bin/env bash
# Correctness and speed of ff_fma.c against the host's FMA instruction (test_fma.c), and whether [lift] fpcr changes a
# result (test_fpcr.c). Needs a host with FMA3. The code under test is compiled like the host library: -march=btver2
# -mno-sse4a, so no FMA.
#   bash library/check_fma.sh [millions per generator per mode, default 1]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
sdk=${OPENORBIS:-/opt/pacbrew/ps4/openorbis}
grep -qw fma /proc/cpuinfo || { echo "check_fma.sh: this host has no FMA instruction to compare with" >&2; exit 2; }
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
clang-21 -O2 -mfma -c "$here/test_fma_ref.c" -o "$out/test_fma_ref.o"
# OpenOrbis's libc fma, the one an eboot links, under another name (optional: only for the speed table).
extra=()
if [[ -f "$sdk/lib/libc.a" ]]; then
    (cd "$out" && ar x "$sdk/lib/libc.a" fma.lo && llvm-objcopy-21 --redefine-sym fma=oo_fma fma.lo oo_fma.o)
    extra+=("$out/oo_fma.o")
fi
build=(clang-21 -target x86_64-pc-linux-gnu -march=btver2 -mno-sse4a -O2 -Wall -fno-strict-aliasing
       -Wno-unused-function -Wno-unused-label -I "$here/../runtime")
"${build[@]}" "$here/test_fpcr.c" -lm -o "$out/any"
"${build[@]}" -DRT_FPCR_DEFAULT "$here/test_fpcr.c" -lm -o "$out/default"
"$out/any" > "$out/any.txt"
"$out/default" > "$out/default.txt"
diff "$out/any.txt" "$out/default.txt" || { echo "RT_FPCR_DEFAULT changes results" >&2; exit 1; }
echo "RT_FPCR_DEFAULT: the same results for $(wc -l < "$out/any.txt") groups of operations"
"${build[@]}" "$here/test_fma.c" "$out/test_fma_ref.o" "${extra[@]}" -lm -o "$out/test_fma"
"$out/test_fma" "${1:-1}"
echo "with glibc's generic fma (GLIBC_TUNABLES=glibc.cpu.hwcaps=-FMA,-AVX2):"
GLIBC_TUNABLES=glibc.cpu.hwcaps=-FMA,-AVX2 "$out/test_fma" 0 | grep 'libm'
