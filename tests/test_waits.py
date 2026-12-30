"""Loops that only another thread can end (lifter/waits.py): lifted, compiled and run (Linux, or WSL):

    python3 -m unittest tests/test_waits.py       from the toolkit's folder

Each function of WAITS runs on a thread of its own and has to be there still after a while, and gone soon after the other
thread wrote what it waits for.
"""
import json
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
import warnings
from pathlib import Path

TOOLKIT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(TOOLKIT), str(TOOLKIT / "tests")]

import programs  # noqa: E402
from nx2jaguar import build, exefs, lift, project  # noqa: E402

# x0 points at 64 words. The other thread writes 3 into word 0, then clears bit 31 of word 1.
WAITS = {
    "plain": "1: ldr w8, [x0]\n cmp w8, #3\n b.ne 1b",
    "bit": "add x9, x0, #4\n 1: ldr w8, [x9]\n tbnz w8, #31, 1b",
    "turned": "ldr w8, [x0]\n 1: cmp w8, #3\n b.eq 2f\n ldr w8, [x0]\n b 1b\n 2:",       # the value comes from the pass before
    "counted": "mov x9, #0\n 1: add x9, x9, #1\n ldr w8, [x0]\n cmp w8, #3\n b.ne 1b\n mov x0, x9",
    "paused": "1: mov w9, #50\n 2: yield\n subs w9, w9, #1\n b.ne 2b\n ldr w8, [x0]\n cmp w8, #3\n b.ne 1b",
    "stores": "mov w9, #0\n 1: add w9, w9, #1\n str w9, [x0, #64]\n ldr w8, [x0]\n cmp w8, #3\n b.ne 1b",
    "largest": "mov w9, #0\n 1: ldr w8, [x0]\n cmp w8, w9\n csel w9, w8, w9, hi\n cmp w9, #3\n b.lo 1b",   # it only looks like a counter
    "either": "1: ldr w8, [x0, #4]\n tbz w8, #31, 2f\n ldr w8, [x0]\n cmp w8, #3\n b.ne 1b\n 2:",
    "runs_in": "b 2f\n 1: yield\n 2: ldr w8, [x0]\n cmp w8, #3\n b.ne 1b",               # the way back runs into the start
    "asks": "stp x29, x30, [sp, #-32]!\n str x19, [sp, #16]\n mov x19, x0\n 1: mov x0, x19\n bl is_done\n cbz w0, 1b\n"
            " ldr x19, [sp, #16]\n ldp x29, x30, [sp], #32",
}
# Loops that end by themselves and read nothing twice: nothing is to be done about them.
OTHERS = {
    "sum": "mov x9, #0\n mov w8, #0\n 1: ldr w10, [x0, x9, lsl #2]\n add w8, w8, w10\n add x9, x9, #1\n cmp x9, #64\n b.ne 1b\n mov w0, w8",
    "last": "1: ldr x8, [x0]\n cbz x8, 2f\n mov x0, x8\n b 1b\n 2:",
}
HEAD = ".text\n.globl NAME\n.type NAME, %function\n.p2align 2\nNAME:\n"
CODE = "".join('__asm__("' + (HEAD.replace("NAME", n) + body + "\n ret\n").replace("\n", "\\n") + '");\n' for n, body in
               {"is_done": "ldr w8, [x0]\n cmp w8, #3\n cset w0, eq", **WAITS, **OTHERS}.items())

RUN = """
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include "cpu.h"
void rt_dispatch(Cpu *c) { (void)c; abort(); }
void rt_svc(Cpu *c, uint32_t i, uint64_t p) { (void)c, (void)i, (void)p; abort(); }
void rt_brk(Cpu *c, uint32_t i, uint64_t p) { (void)c, (void)i, (void)p; abort(); }
void rt_udf(Cpu *c, uint64_t p) { (void)c, (void)p; abort(); }
void rt_fpcr_rmode(uint64_t f, uint64_t l) { (void)f, (void)l; }
uint64_t rt_ticks(void) { return 0; }
static Cpu cpu __attribute__((aligned(64)));
static unsigned words[64];
static char stack[65536] __attribute__((aligned(16)));
static volatile int gone;
static void *guest(void *fn) { ((GuestFn)fn)(&cpu); gone = 1; return 0; }
int main(int n, char **a) {       // library, address
    void *lib = dlopen(a[1], RTLD_NOW);
    if (n != 3 || !lib) return puts(lib ? "usage" : dlerror()), 2;
    const uint64_t *at = dlsym(lib, "main_fn_addrs"), count = *(const uint64_t *)dlsym(lib, "main_fn_count");
    const GuestFn *fns = dlsym(lib, "main_fn_ptrs");
    uint64_t i = 0, want = strtoull(a[2], 0, 0);
    while (i < count && at[i] != want) i++;
    if (i == count) return puts("no such function"), 2;
    words[1] = 1u << 31;
    cpu.x[0] = (uint64_t)words, cpu.sp = (uint64_t)(stack + sizeof stack);
    pthread_t t;
    pthread_create(&t, 0, guest, (void *)fns[i]);
    usleep(50000);
    if (gone) return puts("did not wait"), 1;
    __atomic_store_n(&words[0], 3, __ATOMIC_SEQ_CST);
    __atomic_store_n(&words[1], 0, __ATOMIC_SEQ_CST);
    for (int ms = 0; ms < 5000 && !gone; ms++) usleep(1000);
    puts(gone ? "ended" : "never ended");
    fflush(stdout);
    _exit(!gone);
}
"""


class Waits(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        warnings.simplefilter("ignore", ResourceWarning)
        cls.dir = Path(tempfile.mkdtemp(prefix="nx2j-waits-"))
        cls.addClassCleanup(shutil.rmtree, cls.dir)
        cls.exefs = programs.program(cls.dir / "exefs", ["main"], more={"main": CODE})
        symbols = exefs.exports(exefs.place([(h.name, exefs.load(h)) for h in exefs.scan(cls.exefs)[0]]))
        cls.at = {n: symbols[n] for n in (*WAITS, *OTHERS)}
        (cls.dir / "run.c").write_text(RUN)
        subprocess.run([build.tool("clang"), "-O1", "-w", "-I", TOOLKIT / "runtime", "-rdynamic", cls.dir / "run.c", "-o",
                        cls.dir / "run", "-pthread", "-ldl"], check=True)

    def test_every_mode(self):
        modes = ["by_convention = false", "by_convention = true"]
        if "native_calls" in project.DEFAULTS["lift"]:
            modes.append("by_convention = true\nnative_calls = true")
        for i, mode in enumerate(modes):
            game = self.dir / f"game{i}"
            tool = lambda *words: subprocess.run([sys.executable, "-m", "nx2jaguar", *map(str, words)], cwd=TOOLKIT, check=True,
                                                 capture_output=True)
            programs.project(game, self.exefs)
            with open(game / "game.toml", "a") as f:
                f.write(f"\n[lift]\njobs = 4\n{mode}\n")
            for command in (("lift",), ("images",), ("library", "host")):
                tool(*command, "--game", game)
            text = (game / "build/lifted/main/main_0000.c").read_text()
            marks = {}
            for n, a in self.at.items():
                body = next(b for b in re.split(r"\n(?=\S.*\{\n)", text) if re.match(rf"(N_BODY\(.*, {a:x}\)|void f_{a:x}\()", b))
                marks[n] = sorted(set(re.findall(r"RT_(REREAD|WAIT)\(\)", body)))
            alike = ("plain", "bit", "paused", "either", "runs_in")      # nothing in them but the wait
            self.assertEqual(marks, {n: [] if n in OTHERS else ["WAIT"] if n in alike else ["REREAD"] for n in marks}, mode)
            stats = json.loads((game / "build/lifted/main/manifest.json").read_text())["stats"]
            self.assertGreaterEqual(stats["waits"], len(alike))
            for n in WAITS:
                with self.subTest(mode=mode, loop=n):
                    r = subprocess.run([self.dir / "run", game / "build/library/host/game_full.so", hex(self.at[n])],
                                       capture_output=True, text=True, timeout=60)
                    self.assertEqual(r.stdout.strip(), "ended", r.stderr)


if __name__ == "__main__":
    unittest.main()
