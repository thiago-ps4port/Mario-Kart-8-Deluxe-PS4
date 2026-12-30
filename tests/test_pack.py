"""The RomFS as a few large files (nx2jaguar/pack.py) and how the runtime reads it (runtime/fs.c):

    python3 -m unittest tests/test_pack.py          from the toolkit's folder (Linux)

The program is ps4/test_romfs_cache_linux.c, built with the sanitizers, on a RomFS that is made up here.
"""
import contextlib
import errno
import hashlib
import io
import os
import random
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

TOOLKIT = Path(__file__).resolve().parent.parent
RUNTIME = TOOLKIT / "runtime"
sys.path.insert(0, str(TOOLKIT))

from nx2jaguar import large, order, pack, romfs  # noqa: E402
from nx2jaguar.project import ProjectError  # noqa: E402

PART = 1 << 20           # (a GiB in packages)
SIZES = (0, 1, 63, 64, 5000, 40000, 65535, 65536, 65537, 300000, PART - 1, PART, PART + 1, 2500000)


class Busy:
    """A file on a drive that has no memory for every third call and else does a part of it."""
    def __init__(self, file):
        self.file, self.calls = file, 0

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.file.close()

    def part(self, do, n):
        self.calls += 1
        if self.calls % 3 == 1:
            raise OSError(errno.ENOMEM, "Cannot allocate memory")
        return do(max(n * 2 // 3, 1))

    def read(self, n):
        return self.part(self.file.read, n)

    def write(self, data):
        return self.part(lambda n: self.file.write(data[:n]), len(data))


class Large(unittest.TestCase):
    def setUp(self):
        self.dir = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.file, self.data = self.dir / "a", random.Random(3).randbytes(3_000_001)
        self.file.write_bytes(self.data)

    def test_no_memory_now(self):
        with mock.patch.object(large, "open", lambda *a, **k: Busy(open(*a, **k)), create=True), \
                mock.patch.object(large, "PAUSE", 0):
            self.assertEqual(large.copy(self.file, self.dir / "b"), hashlib.sha256(self.data).hexdigest())
        self.assertEqual((self.dir / "b").read_bytes(), self.data)
        for error, times in (errno.ENOMEM, 5), (errno.EIO, 1):
            do = mock.Mock(side_effect=OSError(error, "no"))
            with mock.patch.object(large, "TRIES", 5), mock.patch.object(large, "PAUSE", 0), self.assertRaises(OSError):
                large.patient(do)
            self.assertEqual(do.call_count, times)

    def test_move(self):
        """On the same drive and to another one"""
        sha, other = hashlib.sha256(self.data).hexdigest(), OSError(errno.EXDEV, "another drive")
        self.assertEqual(large.move(self.file, self.dir / "b"), sha)
        with mock.patch.object(large.os, "replace", side_effect=other):
            self.assertEqual(large.move(self.dir / "b", self.dir / "c"), sha)
        self.assertEqual([p.name for p in self.dir.iterdir()], ["c"])
        self.assertEqual((self.dir / "c").read_bytes(), self.data)

    def test_stage(self):
        (self.dir / "link").symlink_to(self.file)
        listed = self.dir / "list"
        listed.write_text(f"x/a\t{self.file}\nb\t{self.dir / 'link'}\n")
        for folder, links in ("one", True), ("two", False):
            with contextlib.nullcontext() if links else mock.patch.object(large.os, "link", side_effect=OSError(errno.EXDEV, "")):
                large.stage(listed, self.dir / folder)
            for name in "x/a", "b":
                file = self.dir / folder / name
                self.assertEqual((file.read_bytes(), file.samefile(self.file), file.is_symlink()), (self.data, links, False))


class Pack(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        cls.program = Path(cls.temp.name) / "romfs_test"
        subprocess.run([os.environ.get("CC", "clang-21"), "-g", "-O1", "-std=gnu11", "-march=x86-64-v2",
                        "-fno-strict-aliasing", "-Wall", "-Wno-unused-function", "-fsanitize=address,undefined", "-I", RUNTIME,
                        TOOLKIT / "ps4/test_romfs_cache_linux.c", RUNTIME / "fs_ahead.c", RUNTIME / "fs_keep.c",
                        RUNTIME / "ff_cfg.c", RUNTIME / "platform_linux.c", "-lpthread", "-lm", "-o", cls.program], check=True)

    def setUp(self):
        self.dir = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.tree, self.folder = self.dir / "romfs", self.dir / "build/romfs/pack"
        self.index = self.dir / "build/romfs/romfs_index.bin"
        rnd = random.Random(7)
        for i in range(3 * len(SIZES)):
            file = self.tree / f"{'abc'[i % 3]}/{'x/' * (i % 2)}{i:02}.bin"
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_bytes(rnd.randbytes(SIZES[i % len(SIZES)]))
        romfs.write_index(self.tree, self.index)
        paths = {"romfs": self.tree, "romfs_index": self.index, "romfs_order": self.index.parent / order.NAME,
                 "romfs_pack": self.folder}
        self.project = SimpleNamespace(path=paths.get, output=paths.get)
        self.enterContext(mock.patch.object(pack, "PART", PART))

    def said(self, call, *args):
        with contextlib.redirect_stdout(io.StringIO()) as out:
            call(*args)
        return out.getvalue()

    def make(self):
        return self.said(pack.run, self.project, SimpleNamespace(check=False))

    def image(self, expect=0, **env):
        """What the runtime says, and the SHA-256 of all it serves."""
        out = self.dir / "image"
        out.unlink(missing_ok=True)
        ran = subprocess.run([self.program, self.index.parent, self.tree, "image", out],
                             env={"PATH": os.environ["PATH"], "FF_ROMFS_CACHE_MIB": "0", **env}, capture_output=True, text=True)
        self.assertEqual(ran.returncode, expect, ran.stdout + ran.stderr)
        return ran.stdout, hashlib.sha256(out.read_bytes()).hexdigest() if out.is_file() else None

    def test_places(self):
        listed = pack.listed_files(self.index)
        owner = [i for i, (path, size) in enumerate(listed) if path for _ in range(0, size, order.PIECE)]
        sequence, known = pack.in_order(listed, [(0, 1), (5, 3, 4, 0)])
        read = list(dict.fromkeys(owner[k] for k in (5, 3, 4, 0, 1)))      # the newest session first
        self.assertEqual((sequence[:known], sorted(sequence)), (read, [i for i, (path, _) in enumerate(listed) if path]))
        rest = [listed[i][0] for i in sequence[known:]]
        self.assertEqual(rest, sorted(rest, key=lambda p: p.split("/")))
        where, total = pack.places(listed, sequence)
        end = 0
        for i in sequence:
            at, size = where[i], listed[i][1]
            self.assertLessEqual(end, at)
            self.assertLess(at - end, pack.BLOCK)
            self.assertTrue(at % pack.BLOCK == 0 if size >= pack.BLOCK else at % pack.BLOCK + size <= pack.BLOCK)
            end = at + size
        self.assertLess(total - end, 64)

    def test_served(self):
        """The same image as from the tree, and as romfs.py lays it out: without and with the read-ahead"""
        self.assertIn("in 19 parts", self.make())
        self.said(pack.run, self.project, SimpleNamespace(check=True))
        pieces, end, _ = romfs.layout(self.tree)
        image = bytearray(end)
        for off, size, what in pieces:
            image[off:off + size] = what.read_bytes() if isinstance(what, Path) else what
        whole = hashlib.sha256(image).hexdigest()
        self.assertEqual(self.image()[1], whole)
        there = {"FF_ROMFS_PACK": str(self.folder)}
        for more in {}, {"FF_ROMFS_CACHE_MIB": "64"}, {"FF_ROMFS_AHEAD_MIB": "64"}:
            said, got = self.image(**there, **more)
            self.assertEqual(got, whole)
            self.assertIn("in 19 files of 1 MiB at most", said)
        for name in "romfs_index.bin", order.NAME:      # as in the package: all in one folder, and no tree
            if (file := self.index.parent / name).is_file():
                (self.folder / name).write_bytes(file.read_bytes())
        self.tree.rename(self.dir / "gone")
        self.index = self.folder / "romfs_index.bin"
        self.assertEqual(self.image(FF_ROMFS_AHEAD_MIB="64")[1], whole)

    def test_threads(self):
        self.make()
        for more in {"FF_ROMFS_AHEAD_MIB": "64"}, {"FF_ROMFS_CACHE_MIB": "64"}:
            ran = subprocess.run([self.program, self.index.parent, self.tree, "stress", "3"], capture_output=True, text=True,
                                 env={"PATH": os.environ["PATH"], "FF_ROMFS_PACK": str(self.folder), **more})
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
            self.assertRegex(ran.stdout, r"[1-9]\d* parts compared with the files, 0 wrong")

    def test_refused(self):
        self.make()
        there = {"FF_ROMFS_PACK": str(self.folder)}
        names, last = self.folder / pack.INDEX, pack.parts(self.folder)[-1]
        d, end = names.read_bytes(), last.read_bytes()
        for change in d[:-8], d[:32] + bytes(8) + d[40:], b"X" + d[1:], d[:48] + b"\xff" * 8 + d[56:]:
            names.write_bytes(change)
            self.assertIn("damaged", self.image(expect=2, **there)[0])
        names.write_bytes(d)
        last.write_bytes(end[:-1])
        self.assertIn("is cut off", self.image(expect=2, **there)[0])
        last.unlink()
        self.assertIn("is missing", self.image(expect=2, **there)[0])
        last.write_bytes(end)
        (self.tree / "new.bin").write_bytes(b"new")
        romfs.write_index(self.tree, self.index)
        self.assertIn("of another RomFS", self.image(expect=2, **there)[0])

    def test_made_once(self):
        ensure = lambda: self.said(pack.ensure, self.project)
        with self.assertRaisesRegex(ProjectError, "there is no pack"):
            pack.run(self.project, SimpleNamespace(check=True))
        self.assertIn("there is none", ensure())
        self.assertEqual(ensure(), "")
        for file in pack.parts(self.folder)[-1], self.folder / pack.INDEX:
            file.write_bytes(file.read_bytes()[:-1])
            self.assertIn("not complete", ensure())
            self.assertEqual(ensure(), "")
        file = next(self.tree.rglob("04.bin"))
        file.write_bytes(bytes(file.stat().st_size))
        os.utime(file, (1, 1))
        with self.assertRaisesRegex(ProjectError, "1 files are not the same"):
            pack.run(self.project, SimpleNamespace(check=True))
        self.assertIn("changed after it was made", ensure())
        self.assertEqual(ensure(), "")
        file.write_bytes(b"")
        with self.assertRaisesRegex(ProjectError, "RomFS changed after its index was made"):
            ensure()

    def test_order_is_followed(self):
        """And a pack from before the list became another one is used with a line that says so"""
        listed = lambda *sessions: self.said(order.write, self.index.parent / order.NAME, sessions, order.belongs_to(self.index))
        ensure = lambda: self.said(pack.ensure, self.project)
        self.assertIn("they lie by folder", self.make())
        self.assertEqual(ensure(), "")
        listed((9, 2, 7))
        made = (self.folder / pack.INDEX).read_bytes()
        self.assertIn("2 of the 3 files that sessions read do not lie", ensure())
        self.assertEqual((self.folder / pack.INDEX).read_bytes(), made)
        self.assertIn("3 of them in the order", self.make())
        self.assertEqual(ensure(), "")
        listed((9, 2), (9, 2, 7))                       # another list, the same order
        self.assertEqual(ensure(), "")
        listed((9, 2, 7), (2, 7, 9))
        self.assertIn("1 of the 3 files", ensure())


if __name__ == "__main__":
    unittest.main()
