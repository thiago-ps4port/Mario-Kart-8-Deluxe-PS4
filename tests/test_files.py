"""Reading files ahead (runtime/fs_ahead.c) and the lists of what sessions read (nx2jaguar/order.py):

    python3 -m unittest tests/test_files.py          from the toolkit's folder (Linux)

files_test.c is built with the sanitizers, on files and a slow disk that it makes up.
"""
import contextlib
import io
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace

TESTS = Path(__file__).resolve().parent
RUNTIME = TESTS.parent / "runtime"
sys.path.insert(0, str(TESTS.parent))

from nx2jaguar import order, romfs  # noqa: E402
from nx2jaguar.project import ProjectError  # noqa: E402

RESULTS = 16


class ReadAhead(unittest.TestCase):
    def check(self, sanitizer):
        with tempfile.TemporaryDirectory() as folder:
            program = Path(folder) / "files_test"
            subprocess.run([os.environ.get("CC", "clang-21"), "-g", "-O1", "-std=gnu11", "-march=x86-64-v2",
                            "-fno-strict-aliasing", "-Wall", f"-fsanitize={sanitizer}", "-I", RUNTIME, "-I", TESTS,
                            TESTS / "files_test.c", RUNTIME / "fs_keep.c", RUNTIME / "platform_linux.c", "-lpthread", "-lm", "-o", program],
                           check=True)
            (place := Path(folder) / "files").mkdir()
            ran = subprocess.run([program, place], capture_output=True, text=True, timeout=300,
                                 env=os.environ | {"TSAN_OPTIONS": "report_thread_leaks=0"})   # (nobody waits for its thread)
            said = ran.stdout + ran.stderr
            self.assertEqual(ran.returncode, 0, said)
            self.assertEqual(sum(line.startswith("ok ") for line in ran.stdout.splitlines()), RESULTS, said)

    def test_addresses(self):
        self.check("address,undefined")

    def test_threads(self):
        self.check("thread")


class Order(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.dir = Path(self.temp.name)
        self.tree = self.dir / "romfs"
        self.tree.mkdir()
        self.content = {"a.bin": os.urandom(5 << 19), "b.bin": b"", "c.bin": os.urandom(100), "d.bin": os.urandom(1 << 20)}
        for name, data in self.content.items():
            (self.tree / name).write_bytes(data)
        self.index = self.dir / "build/romfs/romfs_index.bin"
        romfs.write_index(self.tree, self.index)
        self.romfs = order.belongs_to(self.index)

    def project(self):
        paths = {"romfs": self.tree, "romfs_index": self.index, "romfs_order": self.index.parent / order.NAME,
                 "shaders": self.dir / "build/shaders", "host": self.dir / "build/host"}
        return SimpleNamespace(path=paths.get, output=paths.get)

    def list(self, name, *sessions, romfs=None):
        entries = [v for s in sessions for v in (order.START, *s)]
        pieces, image = romfs or self.romfs
        (file := self.dir / name).parent.mkdir(parents=True, exist_ok=True)
        file.write_bytes(order.HEAD.pack(b"NXRO", 1, pieces, len(entries), image, order.checksum(entries)) +
                         struct.pack(f"<{len(entries)}I", *entries))
        return file

    def run_order(self, *lists, fresh=False):
        with contextlib.redirect_stdout(io.StringIO()):
            order.run(self.project(), SimpleNamespace(lists=list(lists), fresh=fresh))
        return order.read(self.index.parent / order.NAME, self.romfs)

    def test_merge(self):
        self.assertEqual(self.romfs[0], 5)                          # (in the order of the image: d.bin, c.bin, 3 of a.bin)
        pc = self.list("build/host/user/" + order.NAME, (0, 1, 2), (4,))
        self.assertEqual(self.run_order(), [(0, 1, 2), (4,)])
        console = self.list("build/shaders/misses/" + order.NAME, (0, 1), (3, 4))
        whole = [(3, 4), (0, 1, 2), (4,)]                           # (0, 1) begins (0, 1, 2)
        self.assertEqual(self.run_order(), whole)
        self.assertEqual(self.run_order(), whole)
        self.assertEqual(self.run_order(pc, console, fresh=True), [(0, 1, 2), (4,), (3, 4)])

    def test_refused(self):
        with self.assertRaisesRegex(ProjectError, "no session has noted"):
            self.run_order()
        good = self.list("x.bin", (0, 1, 2))
        for change, why in ((lambda d: d[:-4], "damaged"), (lambda d: d[:-1] + b"\1", "damaged"), (lambda d: b"X" + d, "not a list")):
            (bad := self.dir / "bad.bin").write_bytes(change(good.read_bytes()))
            with self.assertRaisesRegex(ProjectError, why):
                self.run_order(bad)
        with self.assertRaisesRegex(ProjectError, "another RomFS"):
            self.run_order(self.list("y.bin", (0,), romfs=(5, 77)))


if __name__ == "__main__":
    unittest.main()
