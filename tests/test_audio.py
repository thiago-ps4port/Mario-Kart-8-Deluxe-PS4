"""The audio renderer (runtime/services_audio.c, audio_*.c) on voices made here, through its wire format:

    python3 -m unittest tests/test_audio.py          from the toolkit's folder (Linux)

audio_test.c is built with the sanitizers and without the rest of the runtime. What a frame costs on this PC:

    python3 tests/test_audio.py bench
"""
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
RUNTIME = TESTS.parent / "runtime"


def build(program, *flags, more=()):
    sources = [TESTS / (program.name + ".c"), RUNTIME / "services_audio.c", *sorted(RUNTIME.glob("audio_*.c")), *more]
    subprocess.run([os.environ.get("CC", "clang-21"), "-g", "-std=gnu11", "-march=x86-64-v2", "-fno-strict-aliasing",
                    "-Wall", *flags, "-I", RUNTIME, "-I", TESTS, *sources, "-lm", "-lpthread", "-o", program],
                   check=True)


class Audio(unittest.TestCase):
    def check(self, name, results, *flags, more=()):
        with tempfile.TemporaryDirectory() as folder:
            program = Path(folder) / name
            build(program, "-O1", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", *flags, more=more)
            ran = subprocess.run([program], capture_output=True, text=True, timeout=100)
            said = ran.stdout + ran.stderr
            self.assertEqual(ran.returncode, 0, said)
            self.assertEqual([line.split()[0] for line in ran.stdout.splitlines()], ["ok"] * results, said)

    def test_renderer(self):
        self.check("audio_test", 32, "-DNX_SOUND_LATE_PAUSE=0x1000,0x2000", '-DNX_SOUND_LATE_PAUSE_MODULE="main"')

    def test_ps4_sink(self):
        self.check("audio_ps4_test", 3, "-D__PS4__=1", more=[RUNTIME / "host_audio_ps4.c"])


if __name__ == "__main__":
    if sys.argv[1:] == ["bench"]:
        with tempfile.TemporaryDirectory() as folder:
            build(Path(folder) / "audio_test", "-O2")
            sys.exit(subprocess.run([Path(folder) / "audio_test", "bench"]).returncode)
    unittest.main()
