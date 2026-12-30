"""The intro (runtime/intro.c) on the PS4's screen and sound as intro_test.c makes them, with films made here:

    NX2J_FFMPEG=<folder> python3 -m unittest tests/test_intro.py          from the toolkit's folder (Linux)

A film's picture is black, or white while its sound beeps, so that what came to the screen and what was heard tell how far
apart they were. A film of tools/make_film.py, with what it costs to decode on this PC:

    NX2J_FFMPEG=<folder> python3 tests/test_intro.py FILM [key=value ...]          keys: intro_test.c
"""
import math
import os
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLKIT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(TOOLKIT), str(TOOLKIT / "tools"), str(TOOLKIT / "tests")]

import make_film  # noqa: E402
from nx2jaguar import build, host  # noqa: E402
from test_movie import IDR, PPS, SPS, Bits  # noqa: E402

RATE, REFRESH = 48000, 1001 / 60


def build_test(program):
    flags, libraries = host.movie_library()
    runtime = TOOLKIT / "runtime"
    subprocess.run([build.tool("clang"), *host.NATIVE, "-D__PS4__=1", "-DFF_PS4=1", "-I", runtime, *flags,
                    TOOLKIT / "tests/intro_test.c", runtime / "intro.c", runtime / "gfx/platform/intro_screen_ps4.c",
                    runtime / "host_audio_ps4.c", runtime / "platform_linux.c", "-o", program, *libraries, "-lm",
                    "-lpthread"], check=True)


def picture(first, luma, w=64, h=64):
    """An access unit whose macroblocks hold their samples as they are (I_PCM), 10 bits each: grey, red at the left."""
    s = Bits().ue(0, 7, 0).u(4, 0).ue(first % 2).u(2, 0).se(0).ue(1)     # IDR; no deblocking
    for _ in range(h // 16):
        for x in range(w // 16):
            y, cb, cr = (luma, 512, 512) if x else (217, 395, 1020)
            samples = "".join(f"{v:010b}" for v in [y] * 256 + [cb] * 64 + [cr] * 64)
            s.ue(25).align().data(int(samples, 2).to_bytes(480, "big"))
    sps = Bits().u(8, 110).u(8, 0).u(8, 40).ue(0, 1, 2, 2).u(2, 0).ue(0, 2, 1).u(1, 0)
    sps.ue(w // 16 - 1, h // 16 - 1).u(2, 3)
    pps = Bits().ue(0, 0).u(2, 0).ue(0, 0, 0).u(3, 0).se(0, 0, 0).u(3, 0b100)
    start = b"\0\0\0\1"
    return start + sps.u(2, 0).nal(SPS, 3) + start + pps.nal(PPS, 3) + start + s.nal(IDR, 3)


def film(seconds=2.0, fps=60, every=0.5, sound=True):
    """White and a beep for 50 ms at every so many seconds, from the first such time on."""
    white, dark = [], []
    for i in range(2):                            # (two IDR pictures in a row have different numbers)
        white.append(picture(i, 1020))
        dark.append(picture(i, 0))
    flash = lambda t: t >= every - 1e-6 and (t + 1e-6) % every < 0.05
    units = [(white if flash(i / fps) else dark)[i % 2] for i in range(int(seconds * fps))]
    pcm = b"".join(struct.pack("<2h", *[int(12000 * math.cos(i * 0.13)) if flash(i / RATE) else 0] * 2)
                   for i in range(int(seconds * RATE) if sound else 0))
    return make_film.film(64, 64, fps, units, pcm)


@unittest.skipUnless(sys.platform == "linux", "the runtime's test programs run on Linux")
@unittest.skipUnless(os.environ.get("NX2J_FFMPEG"), "NX2J_FFMPEG is not set")
class Intro(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory(prefix="nx2j-intro-")
        cls.addClassCleanup(folder.cleanup)
        cls.work = Path(folder.name)
        cls.program = cls.work / "intro_test"
        build_test(cls.program)
        cls.film = film()

    def play(self, data, *options):
        path = self.work / "test.film"
        path.unlink(missing_ok=True)
        if data is not None:
            path.write_bytes(data)
        r = subprocess.run([self.program, path, *options], text=True, capture_output=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.said = r.stdout
        self.assertNotIn("\nbad", r.stdout, r.stdout)
        # Whatever happened: all memory given back, no port left open, the slots free, and the program has the screen.
        self.assertRegex(r.stdout, r"\nend memory 0 splash [01] ports 0 slots 0\n", r.stdout)
        self.shown = [(float(t), int(b), colour, edge) for t, b, colour, edge in
                      re.findall(r"^shown (\S+) (\d+) (\w+) (\w+)$", r.stdout, re.M)]
        self.mine = [s for s in self.shown if s[1] >= 12]
        self.theirs = [s for s in self.shown if s[1] < 12]
        self.assertGreater(len(self.theirs), 10, r.stdout)
        return r.stdout

    def at(self, what):
        found = re.search(rf"^{what} (\S+)", self.said, re.M)
        self.assertTrue(found, f"no '{what}' in\n{self.said}")
        return float(found[1])

    def in_step(self, flashes, off=17):
        """Each beep was heard when its white picture came, within about one refresh."""
        white = [s[0] for before, s in zip(self.mine, self.mine[1:]) if s[2] == "ffffff" != before[2]]
        heard = [float(t) for t in re.findall(r"^heard (\S+)$", self.said, re.M)]
        self.assertEqual((len(white), len(heard)), (flashes, flashes), self.said)
        for picture_at, sound_at in zip(white, heard):
            self.assertLess(abs(picture_at - sound_at), off, self.said)

    def in_time(self, check):
        """One of a few tries has to be in time: this PC may do other things at any moment."""
        for left in range(4, -1, -1):
            try:
                return check()
            except AssertionError:
                if not left:
                    raise

    def all_of_it(self, pictures, data, *options):
        """The film plays to its end: a black picture, and each of its own."""
        def check():
            self.play(data, *options)
            self.assertEqual(len(self.mine), 1 + pictures, self.said)
        self.in_time(check)

    def test_plays(self):
        def check():
            self.play(self.film)
            self.in_step(3)
            self.assertEqual(len(self.mine), 121, self.said)                 # a black one, and each of the film's
            gaps = [b[0] - a[0] for a, b in zip(self.mine[2:], self.mine[3:])]
            self.assertLess(max(gaps), 1.5 * REFRESH, self.said)
            self.assertLess(self.at("started"), 20)                          # main goes on at once
            # The program had its picture and its sound at 300 ms: they came right after the film, nothing in between.
            self.assertLess(0, self.at("program picture") - self.mine[-1][0], self.said)
            self.assertLess(self.at("program picture") - self.mine[-1][0], 60, self.said)
            self.assertLess(abs(self.at("program sound") - self.at("program picture")), 20, self.said)
            self.assertLess(self.at("given back"), self.theirs[0][0] + 60, self.said)
            self.assertGreater(self.at("given back"), self.theirs[0][0], self.said)
        self.in_time(check)

    def test_colours(self):
        # White is all of the screen's white, black its black; the film lies in the middle of a black screen.
        self.play(self.film)
        self.assertEqual({s[2] for s in self.mine}, {"000000", "ffffff"})
        self.assertEqual({s[3] for s in self.mine}, {"000000"})

    def test_other_rates(self):
        for fps in 24, 30:
            def check():
                self.play(film(fps=fps))
                self.in_step(3, off=1000 / fps)
                self.assertGreaterEqual(len(self.mine), 2 * fps)
            with self.subTest(fps):
                self.in_time(check)

    def test_without_sound(self):
        self.all_of_it(60, film(1, sound=False))

    def test_no_audio_device(self):
        self.all_of_it(120, self.film, "fail=audio")

    def test_a_button_ends_it(self):
        for button, name in ("A", "A"), ("B", "B"), ("PLUS", "Plus"):
            def check():
                self.play(self.film, f"press={button}@800+100")
                self.assertIn(f"ended with {name}", self.said)
                self.assertGreater(self.at("program picture"), 1000, self.said)     # it fades, and
                self.assertLess(self.at("program picture"), 1300, self.said)        # does not take long
                self.assertEqual(self.mine[-1][2], "000000")
            with self.subTest(button):
                self.in_time(check)

    def test_any_controller_ends_it(self):
        for more in (), ("hid=400",):
            def check():
                self.play(self.film, "press=A@800+100", "by=2", *more)
                self.assertIn("ended with A", self.said)
                self.assertLess(self.at("program picture"), 1300, self.said)
            with self.subTest(more):
                self.in_time(check)

    def test_other_buttons_do_not(self):
        self.all_of_it(120, self.film, "press=X@800+100")

    def test_a_button_held_since_before_does_not(self):
        self.all_of_it(120, self.film, "press=A@0+900")

    def test_the_press_is_not_the_programs(self):
        # Its controller thread runs since 400 ms. It sees nothing during the film, nor the button that ended it before
        # that is let go; the sticks are its own right after.
        self.play(self.film, "hid=400", "press=A@800+900")
        seen = re.findall(r"^pad (\S+) (\w+) (\d+)$", self.said, re.M)
        self.assertEqual([s[1:] for s in seen], [("0", "0"), ("0", "1234")], self.said)
        self.assertLess(float(seen[1][0]), 1700, self.said)
        self.play(self.film, "press=A@2600+100", "hid=400")                  # and all that comes later
        self.assertIn("1 1234", self.said)

    def test_a_status_of_zeros_is_not_the_program(self):
        def check():
            self.play(self.film, "zeros")
            self.assertNotIn("has the screen already", self.said)
            self.in_step(3)
            self.assertEqual(len(self.mine), 121, self.said)
        self.in_time(check)

    def test_failures(self):
        broken = bytearray(self.film)
        at = len(broken) // 2
        broken[at:at + 40000] = b"\0\0\1\x65" + b"\xff" * 39996
        for name, data, options, line in (
                ("no file", None, [], "there is no "),
                ("another file", b"x" * 5000, [], "is no film"),
                ("cut off", self.film[:-5000], [], "is damaged"),
                ("too large", self.film[:8] + struct.pack("<I", 3840) + self.film[12:], [], "cannot be played"),
                ("no VideoOut", self.film, ["fail=video"], "no screen"),
                ("no buffers", self.film, ["fail=register"], "no screen"),
                ("no memory", self.film, ["fail=memory"], "MiB of memory")):
            with self.subTest(name):
                self.play(data, *options)
                self.assertRegex(self.said, rf"(?m)^log .*{line}.*: the program goes on without it$")
                self.assertEqual(self.mine, [])
                self.assertLess(self.at("program picture") - self.at("program ready"), 20, self.said)
        with self.subTest("a stream that breaks"):
            self.play(bytes(broken))
            self.assertRegex(self.said, r"only \d+ of 120 pictures can be decoded")
        with self.subTest("a screen that stands"):
            self.play(self.film, "fail=stuck")


if __name__ == "__main__":
    if len(sys.argv) > 1 and Path(sys.argv[1]).is_file():
        with tempfile.TemporaryDirectory() as made:
            build_test(Path(made) / "intro_test")
            sys.exit(subprocess.run([Path(made) / "intro_test", *sys.argv[1:]]).returncode)
    unittest.main()
