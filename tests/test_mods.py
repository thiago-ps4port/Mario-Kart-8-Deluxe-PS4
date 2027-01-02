"""The player's own files in place of the game's (runtime/fs_mods.inc):

    python3 -m unittest tests/test_mods.py          from the toolkit's folder (Linux)
"""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
RUNTIME = TESTS.parent / "runtime"


class Mods(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.dir = Path(temp.name)
        (self.dir / "save").mkdir()
        self.program = self.dir / "mods_test"
        subprocess.run([os.environ.get("CC", "clang-21"), "-g", "-O1", "-std=gnu11", "-march=x86-64-v2", "-Wall",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-I", RUNTIME,
                        TESTS / "mods_test.c", RUNTIME / "platform_linux.c", "-lpthread", "-lm", "-o", self.program], check=True)

    def run_it(self, files, setting="on"):
        for name, data in files.items():
            (path := self.dir / "mods" / name).parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        ran = subprocess.run([self.program, self.dir, setting], capture_output=True, text=True, timeout=60,
                             env=os.environ | {"ASAN_OPTIONS": "detect_leaks=0"})
        self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
        return ran.stdout

    def test_places(self):
        said = self.run_it({"UI/b.sarc": b"short", "My mod/romfs/Course/A/a.szs": b"longer" * 9, "Z/romfs/Course/A/a.szs": b"z",
                            "readme.txt": b"hello", "Z/.hidden": b"x", "Z/c.bin": b""})
        self.assertIn("/rom/UI/b.sarc = short, 5 bytes, entry 2, behind", said)
        self.assertIn("/rom/Course/A/a.szs = longerl, 54 bytes, entry 1, behind", said)
        self.assertIn("Z/romfs/Course/A/a.szs: another mod has this file already", said)
        self.assertIn("readme.txt: the game has no such file", said)
        self.assertIn("2 files of", said)
        self.assertIn("found 4\n", said)            # (not the hidden and the empty one)

    def test_none(self):
        self.assertIn("found 0\n", self.run_it({}))
        self.assertTrue((self.dir / "mods").is_dir())     # it is made, to be seen

    def test_off(self):
        said = self.run_it({"UI/b.sarc": b"short"}, "off")
        self.assertIn("found 0\n", said)
        self.assertNotIn("/rom/", said)


if __name__ == "__main__":
    unittest.main()
