"""The pad's shortcuts (runtime/pad_shortcut.c) on scripted presses: what fires, and what the program sees of them.
Who plays (runtime/players.c, host_input_ps4.c): users who sign in and out, controllers that go and come back:

    python3 -m unittest tests/test_pad.py          from the toolkit's folder
"""
import subprocess
import tempfile
import unittest
from pathlib import Path

from nx2jaguar import build

TESTS = Path(__file__).resolve().parent
RUNTIME = TESTS.parent / "runtime"


class Pad(unittest.TestCase):
    def check(self, parts, results, *flags):
        with tempfile.TemporaryDirectory() as folder:
            program = Path(folder) / "pad"
            subprocess.run([build.tool("clang"), "-std=gnu11", "-g", "-fsanitize=address,undefined", "-Wall", "-Werror",
                            *flags, "-I", RUNTIME, *parts, "-o", program], check=True)
            said = subprocess.run([program], capture_output=True, text=True, check=True).stdout
        self.assertEqual(said.split("\n")[:-1], [f"ok {n}" for n in results], said)

    def test_shortcuts(self):
        self.check([TESTS / "pad_shortcut_test.c", RUNTIME / "pad_shortcut.c"],
                   ["shortcut", "held", "alone", "others", "menu", "settings"])

    def test_motion(self):
        self.check([TESTS / "motion_test.c", RUNTIME / "motion.c", "-lm"],
                   ["still", "turns", "tilt", "drift", "shake"])

    def test_players(self):
        self.check([TESTS / "players_test.c", RUNTIME / "players.c", RUNTIME / "host_input_ps4.c"],
                   ["users", "one player", "two players", "sign out", "no first one", "motion"], "-D__PS4__=1")


if __name__ == "__main__":
    unittest.main()
