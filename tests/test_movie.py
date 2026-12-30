"""runtime/movie.c on H.264 streams made here, without any program's movies (Linux, or WSL):

    NX2J_FFMPEG=<folder> python3 -m unittest tests/test_movie.py          from the toolkit's folder

NX2J_FFMPEG is the static libavcodec that nx2j host takes; without it the tests are skipped. Every macroblock of the
streams is I_PCM, the samples as they are, so each picture that comes out is known to the byte. movie_test.c plays them.
"""
import hashlib
import os
import random
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLKIT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLKIT))

from nx2jaguar import build, host  # noqa: E402

STEP = 1000                                       # units of time a picture, of 30000 a second
SLICE, IDR, SPS, PPS, AUD = 1, 5, 7, 8, 9         # NAL unit types


class Bits:
    def __init__(self):
        self.bits = ""

    def u(self, n, v):
        self.bits += f"{v:0{n}b}" if n else ""
        return self

    def ue(self, *values):
        for v in values:
            code = f"{v + 1:b}"
            self.bits += "0" * (len(code) - 1) + code
        return self

    def se(self, *values):
        return self.ue(*(2 * v - 1 if v > 0 else -2 * v for v in values))

    def align(self):
        self.bits += "0" * (-len(self.bits) % 8)
        return self

    def data(self, b):
        self.bits += "".join(f"{x:08b}" for x in b)
        return self

    def nal(self, kind, ref):
        """The NAL unit: stop bit, alignment, and a 3 wherever two zeros would run into a small byte."""
        bits = self.bits + "1"
        bits += "0" * (-len(bits) % 8)
        out, zeros = bytearray([ref << 5 | kind]), 0
        for b in int(bits, 2).to_bytes(len(bits) // 8, "big"):
            if zeros >= 2 and b <= 3:
                out.append(3)
                zeros = 0
            out.append(b)
            zeros = 0 if b else zeros + 1
        return bytes(out)


class Stream:
    """An H.264 stream of mw x mh macroblocks. crop: left, right, top, bottom, in units of two samples."""

    def __init__(self, mw=3, mh=2, crop=(0, 0, 0, 0), profile=77, full_range=None, reorder=None, chroma=1, seed=1):
        self.mw, self.mh, self.crop, self.chroma = mw, mh, crop, chroma
        self.w, self.h = 16 * mw - 2 * (crop[0] + crop[1]), 16 * mh - 2 * (crop[2] + crop[3])
        self.random = random.Random(seed)
        self.frame_num = 0
        s = Bits().u(8, profile).u(8, 0).u(8, 30).ue(0)
        if profile >= 100:
            s.ue(chroma, 0, 0).u(2, 0)
        # frame numbers of 4 bits, picture order counts of 6, four reference frames, frames only
        s.ue(0, 0, 2, 4).u(1, 0).ue(mw - 1, mh - 1).u(2, 0b11)
        s.u(1, any(crop))
        if any(crop):
            s.ue(*crop)
        vui = full_range is not None or reorder is not None
        s.u(1, vui)
        if vui:
            s.u(2, 0).u(1, full_range is not None)
            if full_range is not None:
                s.u(3, 5).u(1, full_range).u(1, 0)
            s.u(5, 0).u(1, reorder is not None)
            if reorder is not None:
                s.u(1, 1).ue(0, 0, 10, 10, reorder, 4)
        self.sps = s.nal(SPS, 3)
        self.pps = Bits().ue(0, 0).u(2, 0).ue(0, 0, 0).u(3, 0).se(0, 0, 0).u(3, 0b100).nal(PPS, 3)

    def picture(self, kind, order):
        """(access unit as NAL units, NV12 as it has to come out) of an "I" (IDR), "P" or "b" (no reference) picture
        that is shown as the order-th one after its IDR."""
        idr, ref = kind == "I", 0 if kind == "b" else 1
        if idr:
            self.frame_num = 0
        s = Bits().ue(0, {"P": 5, "b": 6, "I": 7}[kind], 0).u(4, self.frame_num % 16)
        if idr:
            s.ue(0)
        s.u(6, 2 * order % 64)
        if kind == "b":
            s.u(1, 1)
        if not idr:
            s.u(1, 0).u(1, 0)                     # the default number and order of references
        if kind == "b":
            s.u(1, 0)
        if ref:
            s.u(2 if idr else 1, 0)
        s.se(0).ue(1)                             # no deblocking
        if ref:
            self.frame_num += 1
        cw, ch = 8 * self.mw, (8 if self.chroma == 1 else 16) * self.mh
        base = self.random.randrange(256)         # each sample value, zeros among them, and no two pictures the same
        plane = [bytes((base + (x * (3 + p) ^ y * 5) + self.random.randrange(4)) % 256
                       for y in range(ph) for x in range(pw))
                 for p, (pw, ph) in enumerate(((16 * self.mw, 16 * self.mh), (cw, ch), (cw, ch)))]
        for my in range(self.mh):
            for mx in range(self.mw):
                if not idr:
                    s.ue(0)                       # no skipped macroblock before this one
                s.ue({"I": 25, "P": 30, "b": 48}[kind]).align()
                for p, (pw, mbh) in zip(plane, ((16, 16), (8, ch // self.mh), (8, ch // self.mh))):
                    for y in range(my * mbh, (my + 1) * mbh):
                        s.data(p[(y * self.mw + mx) * pw:][:pw])
        left, _, top, _ = self.crop
        y = b"".join(plane[0][(2 * top + r) * 16 * self.mw + 2 * left:][:self.w] for r in range(self.h))
        u, v = (b"".join(p[(top + r) * cw + left:][:self.w // 2] for r in range(self.h // 2)) for p in plane[1:])
        uv = bytearray(len(u) * 2)
        uv[::2], uv[1::2] = u, v
        return [s.nal(IDR if idr else SLICE, ref)], y + bytes(uv)

    def group(self, kinds):
        """Pictures in decoding order, "I0 P3 b1 b2": [(access unit, order, NV12)]."""
        made = []
        for k in kinds.split():
            nals, nv12 = self.picture(k[0], int(k[1:]))
            made.append((nals, int(k[1:]), nv12))
        return made


def box(kind, *parts):
    body = b"".join(parts)
    return struct.pack(">I4s", len(body) + 8, kind.encode()) + body


def full(kind, *parts):
    return box(kind, bytes(4), *parts)


def u32(*values):
    return struct.pack(f">{len(values)}I", *values)


def mp4(stream, samples):
    """An MP4 file of samples: (NAL units, the time it is shown in units of STEP)."""
    data = [b"".join(u32(len(n)) + n for n in nals) for nals, _ in samples]
    avcc = box("avcC", bytes([1, *stream.sps[1:4], 0xff, 0xe1]), struct.pack(">H", len(stream.sps)), stream.sps, b"\1",
               struct.pack(">H", len(stream.pps)), stream.pps)
    entry = box("avc1", bytes(6), struct.pack(">H", 1), bytes(16), struct.pack(">2H", stream.w, stream.h),
                u32(0x480000, 0x480000, 0), struct.pack(">H", 1), bytes(32), struct.pack(">Hh", 24, -1), avcc)
    head = box("ftyp", b"isom", u32(0), b"isom")
    n = len(samples)
    delay = max(i - t for i, (_, t) in enumerate(samples))     # no sample is shown before it is decoded
    table = box("stbl", full("stsd", u32(1), entry), full("stts", u32(1, n, STEP)),
                full("ctts", u32(n), *(u32(1, (t + delay - i) * STEP) for i, (_, t) in enumerate(samples))),
                full("stsc", u32(1, 1, n, 1)), full("stsz", u32(0, n), *(u32(len(d)) for d in data)),
                full("stco", u32(1, len(head) + 8)))
    track = box("trak", box("mdia", full("mdhd", u32(0, 0, 30000, n * STEP, 0)),
                            full("hdlr", u32(0), b"vide", bytes(13)), box("minf", table)))
    return head + box("mdat", *data) + box("moov", track), [(t + delay) * STEP * 1000000 // 30000 for _, t in samples]


@unittest.skipUnless(sys.platform == "linux", "the runtime's test programs run on Linux")
@unittest.skipUnless(os.environ.get("NX2J_FFMPEG"), "NX2J_FFMPEG is not set")
class Movies(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory(prefix="nx2j-movie-")
        cls.addClassCleanup(folder.cleanup)
        cls.work = Path(folder.name)
        flags, libraries = host.movie_library()
        cls.program = cls.work / "movie_test"
        subprocess.run([build.tool("clang"), *host.NATIVE, "-I", TOOLKIT / "runtime", *flags,
                        TOOLKIT / "tests" / "movie_test.c", TOOLKIT / "runtime" / "movie.c",
                        TOOLKIT / "runtime" / "platform_linux.c", "-o", cls.program, *libraries, "-lm", "-lpthread"],
                       check=True)

    def play(self, file, *options, threads=2):
        path = self.work / "movie.mp4"
        path.write_bytes(file)
        return subprocess.run([self.program, *options, path], text=True, capture_output=True, timeout=60,
                              env={**os.environ, "NX2J_MOVIE_THREADS": str(threads)})

    def shown(self, r):
        self.assertEqual(r.returncode, 0, r.stderr)
        return [(int(t), size, md5) for t, size, md5 in
                re.findall(r"^picture \d+ time (-?\d+) (\d+x\d+) (\w+)$", r.stdout, re.M)]

    def expect(self, stream, groups):
        """(file, the pictures as they are to be shown) of groups of pictures, one after the other."""
        samples, at = [], 0
        for g in groups:
            samples += [(nals, at + order, nv12) for nals, order, nv12 in g]
            at += len(g)
        file, times = mp4(stream, [s[:2] for s in samples])
        return file, [(t, f"{stream.w}x{stream.h}", hashlib.md5(s[2]).hexdigest())
                      for t, s in sorted(zip(times, samples), key=lambda x: x[0])]

    def test_order_time_and_crop(self):
        # A crop on all four sides, two groups; with one thread, with two and with four.
        s = Stream(4, 3, (1, 3, 2, 1), reorder=2)
        file, want = self.expect(s, [s.group("I0 P3 b1 b2 P6 b4 b5"), s.group("I0 P2 b1 P3")])
        for threads in (1, 2, 4):
            with self.subTest(threads=threads):
                r = self.play(file, threads=threads)
                self.assertEqual(self.shown(r), want)
                self.assertIn("0 wrong times, 1 format changes", r.stdout)

    def test_order_the_stream_says_nothing_about(self):
        # No VUI, and the order changes after a while: a delay that was guessed by then would lose pictures.
        for profile in (66, 77, 100):
            with self.subTest(profile=profile):
                s = Stream(profile=profile)
                kinds = "I0 P1 P2 P3 P4 P5 P6 P7 P8" + (" P12 P10 b9 b11 P16 P14 b13 b15" if profile > 66 else "")
                file, want = self.expect(s, [s.group(kinds)])
                self.assertEqual(self.shown(self.play(file)), want)

    def test_values_are_the_stream_s(self):
        for full_range in (0, 1):
            s = Stream(profile=100, full_range=full_range)
            file, want = self.expect(s, [s.group("I0 P1")])
            self.assertEqual(self.shown(self.play(file)), want)

    def test_parameter_sets(self):
        s = Stream(reorder=1)
        g = s.group("I0 P2 b1 P3")
        file, want = self.expect(s, [g])
        for option in ("--csd", "--config-input"):    # with start codes in the format; an input of their own
            self.assertEqual(self.shown(self.play(file, option)), want, option)
        # In the stream alone: in an input without a picture and without a flag, before the first one. Its time stamp is
        # nobody's; the format has parameter sets of another size.
        other = Stream(5, 5)
        lead = [([bytes([AUD, 0xf0]), s.sps, s.pps], 0)]
        file, _ = mp4(other, lead + [(nals, order + 1) for nals, order, _ in g])
        self.assertEqual([p[1:] for p in self.shown(self.play(file))], [p[1:] for p in want])

    def test_constructor_without_a_priority(self):
        s = Stream(reorder=1)
        file, want = self.expect(s, [s.group("I0 P2 b1 P3")])
        r = self.play(file, "--short-ctor")
        self.assertEqual(self.shown(r), want)
        self.assertIn("priority 16", r.stderr)        # what the library takes, not what x4 holds

    def test_loop_and_flush(self):
        s = Stream(reorder=1)
        # Longer than what the buffers hold, so that a flush finds pictures in every place; it ends within a group.
        file, want = self.expect(s, [s.group("I0 P2 b1 P4 b3") for _ in range(8)] + [s.group("I0 P2 b1")])
        self.assertEqual(self.shown(self.play(file, "--loops", "3")), want * 3)
        for n in (1, 4, 28):
            self.assertEqual(self.shown(self.play(file, "--flush", str(n))), want[:n] + want, n)

    def test_another_size(self):
        # The program configures one size; the stream has another, and changes it.
        a, b = Stream(3, 2, reorder=1), Stream(6, 4, (0, 2, 0, 1), reorder=1, seed=2)
        ga, gb = a.group("I0 P2 b1"), b.group("I0 P2 b1")
        gb[0][0][:0] = [b.sps, b.pps]
        file, _ = mp4(a, [(nals, order + at) for g, at in ((ga, 0), (gb, 3)) for nals, order, _ in g])
        r = self.play(file, "--configure", "320x240")
        want = [(f"{s.w}x{s.h}", hashlib.md5(p[2]).hexdigest()) for s, g in ((a, ga), (b, gb))
                for p in sorted(g, key=lambda p: p[1])]
        self.assertEqual([p[1:] for p in self.shown(r)], want)
        self.assertIn("0 wrong times", r.stdout)
        self.assertIn("48x32 now, not 320x240", r.stderr)
        self.assertIn("92x62 now, not 48x32", r.stderr)
        # A size within the stream's own macroblocks is no crop either.
        file, want = self.expect(a, [a.group("I0 P2 b1")])
        r = self.play(file, "--configure", "46x30")
        self.assertEqual(self.shown(r), want)
        self.assertIn("48x32 now, not 46x30", r.stderr)

    def test_errors_are_told(self):
        s = Stream(profile=122, chroma=2)             # 4:2:2: no NV12
        file, _ = self.expect(s, [s.group("I0")])
        r = self.play(file)
        self.assertEqual(r.returncode, 1)
        self.assertIn("yuv422p cannot be given out as NV12", r.stderr)
        self.assertIn("the decoder reports an error", r.stderr)
        s = Stream()
        g = s.group("I0 P1 P2 P3")
        file, _ = mp4(s, [(n, o) for n, o, _ in g[:3]] + [([bytes([0x65]) + bytes([255] * 40)], 3)])
        for threads in (1, 2, 4):                     # with several, only the end of the stream brings it to light
            r = self.play(file, threads=threads)
            self.assertEqual(r.returncode, 1)
            self.assertIn("H.264 decode error on a", r.stderr)
            self.assertIn("3 frames from", r.stderr)  # the good ones came all the same
        g = s.group("I0 P1 P2 P3")                    # half a picture: it comes all the same, and is counted
        g[3][0][0] = g[3][0][0][:len(g[3][0][0]) // 2]
        file, want = self.expect(s, [g])
        r = self.play(file, threads=1)
        got = self.shown(r)
        self.assertEqual((len(got), got[:3]), (4, want[:3]))
        self.assertIn(f"the picture of {want[3][0]} us is damaged", r.stderr)
        self.assertIn("0 errors, 1 damaged pictures", r.stderr)
        file, _ = self.expect(s, [s.group("I0")])     # a PPS longer than its record
        r = self.play(file.replace(struct.pack(">H", len(s.pps)) + s.pps, b"\7\7" + s.pps))
        self.assertEqual(r.returncode, 1)
        self.assertIn("avcC record is damaged", r.stderr)
        self.assertIn("Configure gives", r.stderr)


if __name__ == "__main__":
    unittest.main()
