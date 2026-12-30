# Common part of check_full_linux.sh and check_platform_linux.sh (sourced): the runtime as the eboot has it, without
# graphics, built for Linux. nx2j writes <build>/gen/nx_env.sh; the Linux library is `nx2j library host`.
[[ $# -ge 1 && -f "$1" ]] || { echo "usage: $(basename "$0") <build>/gen/nx_env.sh [seconds]" >&2; exit 2; }
source "$1"
PS4="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
RT="$PS4/../runtime"
CC="${CC:-clang-21}"
FLAGS=(-O2 -g -std=gnu11 -march=x86-64-v2 -fno-strict-aliasing -Wall -Wno-unused-function -Wno-unused-parameter
       -fno-pie -DFF_FULL_LIBRARY=1 -I "$NX_BUILD/gen" -I "$RT" -I "$PS4" -I "$NX_LIFTED")
export FF_GAME_LIB="$NX_LIBRARY_HOST"
[ -f "$FF_GAME_LIB" ] || { echo "no $FF_GAME_LIB (nx2j library host)" >&2; exit 1; }
RUN=(--images "$NX_IMAGES" --exefs "$NX_EXEFS")
[ -z "$NX_ROMFS" ] || RUN+=(--romfs "$(dirname "$NX_ROMFS_INDEX")" --romfs-root "$NX_ROMFS")
CONFORMANCE="$NX_BUILD/host/ipc_ref/conformance.bin"   # runtime/make_ipc_vectors.py; not every project has it

FAILED=0
expect() {   # expect <what> <log> <exit code> <allowed codes, a case pattern>: counts a run that ended otherwise, or
    local said   # whose program printed that a check of its own failed
    # shellcheck disable=SC2254
    case "$3" in $4) ;; *)
        echo "FAILED: $1: exit code $3, not $4 (see $2)"
        FAILED=$((FAILED + 1))
        return 0 ;;
    esac
    said="$(grep -aE '^\[guest\] (RESULT )?FAIL( |$)' "${2%.*}.log" 2>/dev/null || true)"
    [ -n "$said" ] || return 0
    echo "FAILED: $1: checks of the program itself (see ${2%.*}.log)"
    head -n 5 <<< "$said"
    FAILED=$((FAILED + 1))
}
verdict() {   # the script's last line and exit code
    [ $FAILED = 0 ] && echo "$1: PASS" || { echo "$1: FAIL ($FAILED)"; exit 1; }
}

build_check() {   # build_check <executable> <object folder> <source>...  Linked without PIE: the runtime's code sits at
    local exe="$1" obj="$2" objs=() s   # 0x400000 as the eboot's does, the library within the dispatch table's 4 GiB
    shift 2
    mkdir -p "$obj"
    printf '%s\0' "$@" | xargs -0 -P "${JOBS:-$NX_JOBS}" -I {} \
        sh -c 'obj="$1/$(basename "$2" .c).o" src="$2"; shift 2; exec "$@" -c "$src" -o "$obj"' \
        _ "$obj" {} "$CC" "${FLAGS[@]}"
    for s in "$@"; do objs+=("$obj/$(basename "$s" .c).o"); done
    "$CC" -fuse-ld=lld -no-pie -o "$exe" "${objs[@]}" -lm -lpthread -Wl,--no-undefined
}
