"""What a frame capture writes (runtime/diag/diag_png.c, diag_writer.c), read back:

    python3 -m unittest tests/test_capture.py          from the toolkit's folder (Linux)
"""
import subprocess
import tempfile
import unittest
from pathlib import Path

from nx2jaguar import build
from tools.capture import Capture, png_read

TESTS = Path(__file__).resolve().parent
RUNTIME = TESTS.parent / "runtime"


def filled(n, seed):   # (capture_test.c fill)
    def part(at):
        end = min(at + 16384, n)
        if at >> 14 & 1:
            return bytes((seed + i) * 2654435761 >> 24 & 255 for i in range(at, end))
        return bytes(i >> 9 & 255 for i in range(at, end))
    return b"".join(part(at) for at in range(0, n, 16384))


class Files(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.folder = Path(cls.temp.name)
        program = cls.folder / "capture_test"
        subprocess.run([build.tool("clang"), "-std=gnu11", "-O1", "-g", "-march=x86-64-v2", "-Wall", "-Werror",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-I", RUNTIME, TESTS / "capture_test.c",
                        RUNTIME / "diag/diag_png.c", RUNTIME / "diag/diag_writer.c", RUNTIME / "platform_linux.c",
                        "-lpthread", "-lm", "-o", program], check=True)
        cls.ran = subprocess.run([program, cls.folder], capture_output=True, text=True, timeout=100)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def test_program(self):   # (and a disk that is full or not there)
        self.assertEqual((self.ran.returncode, self.ran.stdout), (0, "ok\n"), self.ran.stdout + self.ran.stderr)
        self.assertEqual((self.folder / "made/here/text.txt").read_text(), "a text\n")

    def test_pictures(self):
        names = [p.stem for p in self.folder.glob("*.rgbx")]
        self.assertEqual(len(names), 8)
        for name in names:
            with self.subTest(name):
                w, h, rgb = png_read(self.folder / (name + ".png"))
                from_ = (self.folder / (name + ".rgbx")).read_bytes()
                self.assertEqual(len(from_), 4 * w * h)
                self.assertTrue(all(rgb[c::3] == from_[c::4] for c in range(3)))
        self.assertLess((self.folder / "flat.png").stat().st_size, 20000)

    def test_chunks(self):
        wanted = [line.split() for line in (self.folder / "chunks.txt").read_text().splitlines()]
        self.assertEqual(len(wanted), 8)
        capture = Capture(str(self.folder / "a folder/chunks.ffcap"))
        self.addCleanup(capture.f.close)
        got = list(capture.chunks(load=[w[0] for w in wanted]))
        self.assertEqual([[tag, str(raw), str(flags)] for tag, flags, raw, _, _ in got], [[t, n, z] for t, n, _, z in wanted])
        for (tag, _, _, stored, data), (_, n, seed, _) in zip(got, wanted):
            with self.subTest(tag):
                self.assertEqual(data, filled(int(n), int(seed)))
                if tag in ("LARG", "PART"):
                    self.assertLess(stored, int(n))


class Scan(unittest.TestCase):
    def test_scan(self):
        with tempfile.TemporaryDirectory() as folder:
            program = Path(folder) / "scan"
            subprocess.run([build.tool("clang"), "-std=gnu11", "-O1", "-g", "-Wall", "-Werror", "-I", RUNTIME, "-I",
                            RUNTIME / "gfx/third_party", TESTS / "capture_scan_test.c", "-l:libvulkan.so.1", "-lm",
                            "-o", program], check=True)
            ran = subprocess.run([program], capture_output=True, text=True, timeout=100)
        if ran.stdout == "no Vulkan\n":
            self.skipTest("no Vulkan driver on this PC")
        self.assertEqual((ran.returncode, ran.stdout.split("\n")[:-1]),
                         (0, ["ok " + n for n in ("four", "two", "volume", "depth", "same size", "tall")]), ran.stdout + ran.stderr)


if __name__ == "__main__":
    unittest.main()
