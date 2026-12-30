#!/usr/bin/env bash
# Draws a frame capture (runtime/diag/vk_diag.inc: capture_NNN/ from the PS4 or from Linux) again on Linux:
#   bash tools/replay.sh <capture folder> [--game DIR] [VAR=value ...]
# It runs the project's Linux runtime (nx2j host --gfx; or $FF_REPLAY_BIN) in replay mode: no game, no guest code. The
# frame's NVN command records go through the same Vulkan back end, with the guest memory, registrations, state and
# images the capture holds. Outputs into <capture>/replay/ (or $FF_DIAG_REPLAY_OUT):
#   replay.png   the replayed final image;  replay.txt  PSNR and pixel differences against the captured final image
#   ops.txt      every record the replay ran;  passes/  every render pass at full size (FF_GFX_PASS_DUMP)
#   replay.log   the runtime's log
# The draw inspector works here too: FF_DIAG_HIDE_PASS=<n>, FF_DIAG_HIDE_FS=<n>, FF_DIAG_HIDE_SHADER=<key prefix>,
# FF_DIAG_SKIP_MARKERS=on (pink debug geometry where draws were skipped), FF_DIAG_ASTC=cpu|off.
# Shaders come from the project's pack, as on the PS4; FF_SHADER_PACK=<file> names another, FF_SHADER_PACK= uses the
# translator instead.
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CAP="${1:?usage: replay.sh <capture folder> [--game DIR] [VAR=value ...]}"
shift
GAME=.
if [[ "${1:-}" == --game ]]; then GAME="${2:?--game needs a folder}"; shift 2; fi
CAP="$(cd "$CAP" && pwd)" || exit 1
[[ -f "$CAP/capture.ffcap" ]] || { echo "no capture.ffcap in $CAP" >&2; exit 1; }
ENV="$(cd "$ROOT" && python3 - "$(realpath "$GAME")" <<'PY'
import shlex, sys
from nx2jaguar.project import Project, ProjectError
try:
    p = Project.load(sys.argv[1])
except ProjectError as e:
    sys.exit(f"replay.sh: {e}")
print(f"RUNTIME={shlex.quote(str(p.path('host') / 'nx_live_gfx'))} PACK={shlex.quote(str(p.path('shader_pack')))}")
PY
)" || exit 1
eval "$ENV"
BIN="${FF_REPLAY_BIN:-$RUNTIME}"
BIN="$(realpath -m "$BIN")"
[[ -x "$BIN" ]] || { echo "no $BIN (nx2j host --gfx)" >&2; exit 1; }
OUT="$(realpath -m "${FF_DIAG_REPLAY_OUT:-$CAP/replay}")"
rm -rf "$OUT/passes" && rm -f "$OUT"/replay.{png,txt,log} "$OUT/ops.txt"   # (the runtime does not truncate them)
mkdir -p "$OUT/passes"
cd "$OUT" || exit 1
export FF_NVN=vulkan FF_DIAG_REPLAY="$CAP" FF_DIAG_REPLAY_OUT="$OUT" FF_LOG="$OUT/replay.log" \
    FF_SHADER_PACK="${FF_SHADER_PACK-$PACK}" FF_XLATE_SUBGROUP="${FF_XLATE_SUBGROUP:-64}" \
    FF_GFX_PLACED=0 FF_GFX_PASS_DUMP="${FF_GFX_PASS_DUMP:-1}" FF_GFX_DUMP_DIR="$OUT/passes"
for kv in "$@"; do export "${kv?}"; done
timeout 900 "$BIN" > "$OUT/replay.out" 2>&1
rc=$?
case $rc in
    0) say="replay matches" ;;
    1) say="replay differs: see replay.txt" ;;
    *) say="replay failed: see replay.log" ;;
esac
echo "exit $rc ($say)"
[[ -f "$OUT/replay.txt" ]] && cat "$OUT/replay.txt"
grep -a "diag:" "$OUT/replay.log" 2>/dev/null | tail -15
exit $rc
