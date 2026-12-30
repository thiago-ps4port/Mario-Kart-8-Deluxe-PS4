"""Checks the NaN guard (runtime/diag/spirv_guard.h, setting diag_nan_guard) on every shader of a pack: rewrites the
fragment and compute shaders with it and validates them before and after with spirv-val (PATH, or $VULKAN_SDK/Bin)."""
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

from . import ShaderError, spirv
from .pack import Pack

DIAG = Path(__file__).resolve().parent.parent / "runtime" / "diag"
HARNESS = r"""
#include <stdio.h>
#include "spirv_guard.h"
int main(int argc, char **argv) {   /* in out ...: per pair "<guarded writes>" or "-" */
    for (int i = 1; i + 1 < argc; i += 2) {
        FILE *f = fopen(argv[i], "rb");
        if (!f) return 2;
        fseek(f, 0, 2);
        long n = ftell(f);
        fseek(f, 0, 0);
        uint32_t *w = malloc(n);
        if (!w || fread(w, 1, n, f) != (size_t)n) return 2;
        fclose(f);
        uint64_t on = 0;
        uint32_t g = 0;
        uint32_t *o = spirv_nan_guard(w, (uint64_t)n / 4, &on, &g);
        if (o) {
            FILE *q = fopen(argv[i + 1], "wb");
            if (!q || fwrite(o, 4, on, q) != on || fclose(q)) return 2;
            printf("%u\n", g);
        } else printf("-\n");
        free(o), free(w);
    }
    return 0;
}
"""


def spirv_val():
    sdk = os.environ.get("VULKAN_SDK", "")
    found = shutil.which("spirv-val") or shutil.which("spirv-val", path=os.pathsep.join((f"{sdk}/Bin", f"{sdk}/bin")))
    if not found:
        raise ShaderError("no spirv-val (PATH or $VULKAN_SDK)")
    return found


def valid(val, path):
    return subprocess.run([val, "--target-env", "vulkan1.2", str(path)], capture_output=True).returncode == 0


def check(pack_file, cc=os.environ.get("CC", "clang-21")):
    """Returns how many shaders the guard makes invalid."""
    val, total, names = spirv_val(), 0, []
    with tempfile.TemporaryDirectory(prefix="nan_guard_") as work:
        work = Path(work)
        for key, spv, _ in Pack(pack_file).entries():
            total += 1
            if spirv.model(spv) in (spirv.FRAGMENT, spirv.COMPUTE):
                names.append(key.hex()[:16])
                (work / (names[-1] + ".in.spv")).write_bytes(spv)
        exe = work / ("guard.exe" if os.name == "nt" else "guard")
        (work / "guard.c").write_text(HARNESS)
        subprocess.run([cc, "-O1", "-I", str(DIAG), "-o", str(exe), str(work / "guard.c")], check=True)
        files = lambda n: (work / (n + ".in.spv"), work / (n + ".out.spv"))
        writes = []
        for i in range(0, len(names), 100):
            args = [str(p) for n in names[i:i + 100] for p in files(n)]
            writes += subprocess.run([str(exe), *args], capture_output=True, text=True, check=True).stdout.split()
        rewritten = [n for n, w in zip(names, writes) if w != "-"]
        before = {n: valid(val, files(n)[0]) for n in rewritten}
        broken = [n for n in rewritten if before[n] and not valid(val, files(n)[1])]
    for n in broken:
        print(f"invalid after the guard: {n}")
    guarded, wrong = sum(int(w) for w in writes if w != "-"), list(before.values()).count(False)
    print(f"{pack_file}: {total} shaders, {len(names)} fragment and compute ones, {len(rewritten)} rewritten "
          f"({guarded} writes guarded); {wrong} invalid before, {len(broken)} broken by the guard")
    return len(broken)
