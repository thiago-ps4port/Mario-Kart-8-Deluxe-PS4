#!/usr/bin/env bash
# FFZ1 (runtime/ffz.c, tools/ffz_pack.py) checked on Linux: packs each FILE into OUT, then test_ffz_linux.c
# (ASan/UBSan) compares the reader's output with the raw file - whole and random ranges, with and without decoder
# threads - and decodes junk blocks.
#   bash ps4/check_ffz_linux.sh OUT FILE...
set -euo pipefail
[ $# -ge 2 ] || { echo "usage: $(basename "$0") OUT FILE..." >&2; exit 2; }
PS4="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
RT="$PS4/../runtime"
OUT="$1"
shift
mkdir -p "$OUT"
"${CC:-clang-21}" -O2 -g -std=gnu11 -fsanitize=address,undefined -fno-sanitize-recover=undefined -I "$RT" \
    "$PS4/test_ffz_linux.c" "$RT/ffz.c" "$RT/platform_linux.c" -o "$OUT/test_ffz" -lpthread -lm
fail=0
for f in "$@"; do
    z="$OUT/$(basename "$f").ffz"
    [ "$z" -nt "$f" ] || python3 "$PS4/../tools/ffz_pack.py" "$f" "$z"
    echo "== $(basename "$f")"
    "$OUT/test_ffz" "$z" "$f" 100 || fail=1
done
[ $fail = 0 ] && echo "FFZ check: PASS" || { echo "FFZ check: FAIL"; exit 1; }
