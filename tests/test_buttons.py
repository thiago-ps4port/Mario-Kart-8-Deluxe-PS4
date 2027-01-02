"""nx2j buttons and runtime/buttons.c on fonts, textures, texts and archives put together here (Linux, or WSL):

    python3 -m unittest tests/test_buttons.py          from the toolkit's folder
"""
import contextlib
import io
import os
import random
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

import numpy as np

TOOLKIT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLKIT))

try:
    from nx2jaguar.buttons import draw, icons
except ImportError as e:
    raise unittest.SkipTest(f"drawing needs {e.name}") from None
from engines.nintendoware import files, pictures  # noqa: E402
from nx2jaguar import build, buttons, pack, romfs  # noqa: E402
from nx2jaguar.buttons import Change, Mistake, pixels  # noqa: E402
from nx2jaguar.project import Project, ProjectError  # noqa: E402


# ---------------------------------------------------------------- files as the console's tools write them
def section(kind, body):
    body += bytes(-(8 + len(body)) % 4)
    return kind + struct.pack("<I", 8 + len(body)) + body


def bntx(name, fmt, kind, w, h, layers=1, high=2, levels=1):
    """A BNTX with one texture, all zero"""
    size, bw, bh = pixels.block(fmt)
    starts, end = [], 0
    for mip in range(levels):
        across, down, places = pixels.level(fmt, w, h, 1 << high, mip)
        starts.append(end)
        end += -(-(int(places.max()) + size) // 512) * 512
    data, text = 0x400, struct.pack("<H", len(name)) + name.encode() + b"\0"
    head = bytearray(data)
    struct.pack_into("<4s", head, 0, b"BNTX")
    struct.pack_into("<4sIQ", head, 0x20, b"NX  ", 1, 0x80)
    struct.pack_into("<Q", head, 0x80, 0x100)
    struct.pack_into("<4s12xBBHHHH2x2I4iI", head, 0x100, b"BRTI", 0, 2, 0, 0, levels, 1, kind << 8 | 1, 0, w, h, 1, layers,
                     high)
    struct.pack_into("<IIi", head, 0x150, end * layers, 512, 0)
    struct.pack_into("<QQQ", head, 0x160, 0x200, 0, 0x300)
    head[0x200:0x200 + len(text)] = text
    struct.pack_into(f"<{levels}Q", head, 0x300, *(data + s for s in starts))
    return bytes(head) + bytes(end * layers)


CELL, CODES = (40, 42), {0xE0E0: 0, 0xE0E1: 1, 0xE0EF: 2, 0xE0AB: 3, 0x41: 4}


def bffnt():
    """A font of five filled discs, 3 across and 2 down"""
    sheet = np.zeros((128, 128), np.uint8)
    y, x = np.mgrid[:42, :40]
    for glyph in range(5):
        px, py = glyph % 3 * 41, glyph // 3 * 43
        sheet[py:py + 42, px:px + 40][(x - 16) ** 2 + (y - 20) ** 2 < 256] = 255
    texture = bytearray(bntx("sheet", "BC4", 0x1d, 128, 128))
    t, = pictures.textures(texture, 0)
    pictures.put(texture, t, 0, np.repeat(sheet[::-1, :, None], 4, 2))
    pairs = b"".join(struct.pack("<IHH", code, glyph, 0) for code, glyph in sorted(CODES.items()))
    parts = [section(b"CWDH", struct.pack("<HHI", 0, 4, 0) + bytes((1, 33, 36)) * 5),
             section(b"CMAP", struct.pack("<IIHHI", 0, 0xffffffff, 2, 0, 0) + struct.pack("<HH", len(CODES), 0) + pairs)]
    at = 0x14 + 0x20 + sum(map(len, parts))
    image = -(-at // 0x1000) * 0x1000
    tglp = section(b"TGLP", struct.pack("<4BI6HI", *CELL, 1, 39, 128 * 64, 36, 0, 3, 2, 128, 128, image))
    body = b"".join([tglp + bytes(0x20 - len(tglp)), *parts])
    head = struct.pack("<4sHHIIHH", b"FFNT", 0xfeff, 0x14, 0x4010000, image + len(texture), 3, 0)
    return (head + body).ljust(image, b"\0") + bytes(texture)


def bflan(pane, curves):
    """An animation of one pane: {what: ((frame, value), ..)}"""
    heads, keys = b"", b""
    first = 8 + 4 * len(curves)
    for what, points in curves.items():
        here = first + 12 * len(curves)
        heads += struct.pack("<BBBBHHI", 0, what, 2, 0, len(points), 0, here + len(keys) - first - len(heads) % 4096)
        keys += b"".join(struct.pack("<3f", *p, 0) for p in points)
    tag = b"FLPA" + struct.pack(f"<B3x{len(curves)}I", len(curves), *(first + 12 * i for i in range(len(curves)))) + heads + keys
    entry = pane.encode().ljust(28, b"\0") + struct.pack("<BBHI", 1, 0, 0, 36) + tag
    body = struct.pack("<HBBHHII", 10, 0, 0, 0, 1, 20, 24) + entry
    return struct.pack("<4sHHIIHH", b"FLAN", 0xfeff, 0x14, 0x8000000, 0x14 + 8 + len(body), 1, 0) + section(b"pai1", body)


def msbt(texts):
    label = b"".join(struct.pack("B", len(k)) + k.encode() + struct.pack("<I", i) for i, k in enumerate(texts))
    lbl = struct.pack("<III", 1, len(texts), 12) + label
    data = [pictures.message(t) for t in texts.values()]
    starts = [4 + 4 * len(data) + sum(map(len, data[:i])) for i in range(len(data))]
    txt = struct.pack(f"<I{len(data)}I", len(data), *starts) + b"".join(data)
    out = b"MsgStdBn" + struct.pack("<HHBBHHI", 0xfeff, 0, 1, 3, 2, 0, 0) + bytes(10)
    for kind, body in ((b"LBL1", lbl), (b"TXT2", txt)):
        out += kind + struct.pack("<I8x", len(body)) + body + b"\xab" * (-len(body) % 16)
    return out


def sarc(content):
    names, nodes, data = b"", b"", b""
    for name, b in content.items():
        data += bytes(-len(data) % 16)
        nodes += struct.pack("<4I", 0, 1 << 24 | len(names) // 4, len(data), len(data) + len(b))
        names += name.encode() + bytes(4 - len(name) % 4)
        data += b
    head = struct.pack("<4sHHI", b"SFAT", 12, len(content), 0x65) + nodes + b"SFNT" + struct.pack("<HH", 8, 0) + names
    start = -(-(0x14 + len(head)) // 0x100) * 0x100
    return (struct.pack("<4sHHIII", b"SARC", 0x14, 0xfeff, start + len(data), start, 0x100) + head).ljust(start, b"\0") + data


def szs(b):
    """Yaz0 with copies as long and near as a plain search finds them"""
    out, i = bytearray(b"Yaz0" + struct.pack(">I8x", len(b))), 0
    while i < len(b):
        at = len(out)
        out.append(0)
        for bit in range(7, -1, -1):
            if i >= len(b):
                break
            n = 0
            back = b.rfind(b[i:i + 3], max(0, i - 4096), i + 2) if len(b) - i > 3 else -1
            while back >= 0 and n < 273 and i + n < len(b) and b[back + n] == b[i + n]:
                n += 1
            if n < 3:
                out[at] |= 1 << bit
                out.append(b[i])
                i += 1
                continue
            d = i - back - 1
            out += bytes(((n - 2) << 4 | d >> 8, d & 255)) if n < 18 else bytes((d >> 8, d & 255, n - 18))
            i += n
    return bytes(out)


# ---------------------------------------------------------------- the tests
class Pixels(unittest.TestCase):
    def test_order(self):
        """Every byte of a level has one place, and those of the first GOBs are where the hardware has them"""
        for fmt, w, h, high in (("RGBA8", 100, 77, 4), ("BC4", 512, 1024, 16), ("ASTC5x4", 600, 100, 2)):
            size, _, _ = pixels.block(fmt)
            across, down, places = pixels.level(fmt, w, h, high, 0)
            every = (places[..., None] + np.arange(size)).ravel()
            self.assertEqual(len(np.unique(every)), across * down * size)
        self.assertEqual([int(pixels.places(64, 32, 4, 2)[y, x]) for x, y in ((4, 0), (0, 1), (0, 2), (8, 0), (16, 0),
                                                                            (0, 8), (0, 16))],
                         [32, 16, 64, 256, 1024, 512, 4096])

    def test_formats(self):
        """What is written reads back as it was, as near as the format allows"""
        rnd = np.random.default_rng(1)
        ramp = np.zeros((16, 40, 4), np.uint8)
        ramp[:, :, 0], ramp[:, :, 1] = np.linspace(0, 255, 40), np.linspace(255, 100, 16)[:, None]
        ramp[:, :, 3] = rnd.integers(0, 2, (16, 40)) * 255
        for fmt, channels, most in (("R8", 1, 0), ("RG8", 2, 0), ("RGBA8", 4, 0), ("BGRA8", 4, 0), ("BC4", 1, 4), ("BC5", 2, 4)):
            size, bw, bh = pixels.block(fmt)
            back = pixels.decode(pixels.encode(ramp, fmt), (16 // bh, 40 // bw), fmt)
            off = np.abs(back[:, :, :channels].astype(int) - ramp[:, :, :channels])
            self.assertLessEqual(off.max(), most, fmt)

    def test_flat_blocks(self):
        """One colour comes out as itself; BC7's opaque black is 1, 1, 1"""
        from PIL import Image
        for value in (0, 255, 77):
            image = np.full((4, 4, 4), value, np.uint8)
            image[:, :, 3] = 255
            for fmt, n in (("BC1", 1), ("BC3", 3), ("BC7", 7)):
                got = np.asarray(Image.frombytes("RGBA", (4, 4), pixels.encode(image, fmt).tobytes(), "bcn", n)).astype(int)
                self.assertLessEqual(np.abs(got - image).max(), 4 if value == 77 else fmt == "BC7", (fmt, value))
        with self.assertRaises(ValueError):
            pixels.encode(np.zeros((4, 4, 4), np.uint8), "BC6")

    def test_see_through(self):
        """A picture with nothing behind it, laid over a colour, is the one with that colour behind it"""
        for what in ("pad", ("options", "touchpad")):
            image = draw.picture(80, 60, what, (), (0, 0, 0), ("L3",), 0.9)
            from PIL import Image
            over = Image.new("RGB", image.size, (200, 60, 30))
            over.paste(image, (0, 0), image)
            other = draw.picture(80, 60, what, ((200, 60, 30),), (0, 0, 0), ("L3",), 0.9)
            off = np.abs(np.asarray(over).astype(int) - np.asarray(other)).max(2)
            self.assertLess((off > 40).mean(), 0.01)
            self.assertEqual(off[np.isin(np.asarray(image)[:, :, 3], (0, 255))].max(), 0)

    def test_astc(self):
        """Blocks of runtime/gfx/tex_astc.c's making read back what was drawn"""
        with tempfile.TemporaryDirectory() as folder:
            lib = Path(folder) / "astc.so"
            subprocess.run([build.tool("clang"), "-O2", "-shared", "-fPIC", "-I", TOOLKIT / "runtime/gfx/third_party", "-I",
                            TOOLKIT / "runtime", TOOLKIT / "runtime/gfx/tex_astc.c", "-lm", "-o", lib], check=True)
            import ctypes
            f = ctypes.CDLL(str(lib)).astc_decode_ldr
            image = np.dstack([np.asarray(draw.picture(40, 40, "pad", ((255, 255, 255),), (0, 0, 0), (), 0.9)),
                               np.full((40, 40), 255, np.uint8)])
            for alpha in (False, True):
                if alpha:
                    image[8:, 20:, 3] = 0
                for fmt, bw in (("ASTC4x4", 4), ("ASTC5x4", 5)):
                    out = ctypes.create_string_buffer(40 * 40 * 4)
                    f(pixels.encode(image, fmt).tobytes(), 40, 40, bw, 4, False, out)
                    got = np.frombuffer(out.raw, np.uint8).reshape(40, 40, 4).astype(int)
                    seen = image[:, :, 3:] > 0
                    self.assertLess((((got - image) * seen) ** 2).mean() ** 0.5, 6, (fmt, alpha))
                    self.assertLess(np.abs(got[:, :, 3] - image[:, :, 3]).max(), 3)


class Yaz0(unittest.TestCase):
    def test_change(self):
        """A changed file unpacks to what was asked, and little of it is new"""
        rnd = random.Random(3)
        with tempfile.TemporaryDirectory() as folder:
            lib = files.library(folder)
            old = b"".join(rnd.choice((b"the quick brown fox ", bytes(50), rnd.randbytes(30))) for _ in range(3000))
            packed = szs(old)
            self.assertEqual(files.yaz0(packed, lib), old)
            for case in range(60):
                now = bytearray(old)
                for _ in range(rnd.choice((0, 1, 5))):
                    at, n = rnd.randrange(len(old) - 900), rnd.choice((1, 40, 900))
                    now[at:at + n] = rnd.choice((bytes(n), rnd.randbytes(n)))
                if case % 7 == 6:
                    now[-3:] = b"end"
                change = Change("", 0, packed, files.yaz0_change(packed, now, lib), [])
                self.assertEqual(files.yaz0(change.new(), lib), now)
                if now == old:
                    self.assertEqual(change.new(), packed)
                tidy = change._replace(pieces=buttons.tidy(change.pieces, packed))
                self.assertEqual(tidy.new(), change.new().ljust(len(packed), b"\0"))
                self.assertTrue(all(isinstance(p, bytes) or p[1] >= buttons.KEEP for p in tidy.pieces))
                self.assertLess(sum(len(p) for p in change.pieces if isinstance(p, bytes)), 12000)


    def test_differences(self):
        """The same for a file that is not packed"""
        rnd = random.Random(4)
        for places in ((), (0,), (99999,), (0, 1, 50000), (5, 20000, 20001, 40000, 99990)):
            old = rnd.randbytes(100000)
            new = bytearray(old)
            for at in places:
                new[at] ^= 1
            pieces = buttons.differences(old, bytes(new))
            self.assertEqual(Change("", 0, old, pieces, []).new(), new)
            self.assertLess(sum(len(p) for p in pieces if isinstance(p, bytes)), 10)
            self.assertEqual(Change("", 0, old, buttons.tidy(pieces, old), []).new(), new)


class Pictures(unittest.TestCase):
    def test_font(self):
        old = bffnt()
        b = bytearray(old)
        shown = []
        pictures.apply(b, "font", {"files": "", "name": "a.bffnt"}, {"confirm": "cross", "back": "circle"}, shown)
        self.assertEqual([name for name, _ in shown], ["E0E0 cross", "E0E1 circle", "E0EF options"])
        self.assertEqual(len(b), len(old))
        before, after = pictures.Font(old, 0), pictures.Font(b, 0)
        for code, glyph in before.codes.items():
            a, z = (f.part(glyph)[3][:, :, 0].astype(int) for f in (before, after))
            if code in (0xE0AB, 0x41):                      # not a button to change: to the bit as it was
                self.assertTrue((a == z).all())
                self.assertEqual(old[before.widths[glyph]:][:3], b[after.widths[glyph]:][:3])
            else:
                self.assertGreater((abs(a - z) > 100).sum(), 50)
        self.assertEqual(b[after.widths[0]:][:3], bytes((1, 33, 36)))
        self.assertEqual(b[after.widths[2]:][:3], bytes((1, 39, 42)))      # wider, with the same space behind it
        with self.assertRaises(Mistake):
            pictures.apply(b, "font", {"files": "", "name": "a.bffnt", "codes": {"E0E0": "ctrl"}}, {}, [])

    def test_texture(self):
        """All mip levels and layers are drawn, whatever lies between them stays"""
        for fmt, kind in (("RGBA8", 0x0b), ("BC7", 0x20), ("ASTC4x4", 0x2d)):
            b = bytearray(bntx("pic", fmt, kind, 96, 64, 2, 2, 3))
            entry = {"files": "", "name": "pic", "draw": ["options", "touchpad"], "back": ["#ff0000", "#00ff00"]}
            pictures.apply(b, "picture", entry, {}, [])
            t, = pictures.textures(b, 0)
            self.assertEqual((t.layers, len(t.levels)), (2, 3))
            half = t.size // 2
            self.assertEqual(b[t.levels[0]:t.levels[0] + half], b[t.levels[0] + half:])
            for mip, start in enumerate(t.levels):
                _, _, places = pixels.level(fmt, 96, 64, t.high, mip)
                used = (places[..., None] + np.arange(pixels.block(fmt)[0])).ravel() + start
                self.assertTrue(np.frombuffer(b, np.uint8)[used].reshape(-1, pixels.block(fmt)[0]).any(1).all())

    def test_texts(self):
        b = bytearray(msbt({"a": "Pro Controller", "b": "a <0.2:3200>Professional Pro<0.2:6400>.", "c": "long enough"}))
        size = len(b)
        words = {"files": "", "name": "t.msbt", "labels": ["a", "b"], "words": {"Pro": "PS4"}}
        pictures.apply(b, "words", words, {}, [])
        pictures.apply(b, "text", {"files": "", "name": "t.msbt", "texts": {"c": "x<0.2:3200>"}}, {}, [])
        # in all of them: one grows where another shrinks, tags and whole words stay
        c = bytearray(msbt({"a": "Equipa<0.2:3200> Equipas", "b": "o utilizador", "c": "\u00e9pico pico"}))
        room, all_ = len(c), {"files": "", "name": "*.msbt", "labels": "*"}
        pictures.apply(c, "words", all_ | {"words": {"Equipa": "Equipe toda", "o utilizador": "voc\u00ea", "pico": "topo"}}, {}, [])
        t = {k: bytes(c[a:z]) for k, (a, z) in pictures.messages(c, 0).items()}
        self.assertEqual(len(c), room)
        self.assertEqual(t["a"], pictures.message("Equipe toda<0.2:3200> Equipas"))
        self.assertEqual(t["b"], pictures.message("voc\u00ea"))
        self.assertTrue(t["c"].startswith(pictures.message("\u00e9pico topo")))
        with self.assertRaisesRegex(Mistake, "needs"):
            pictures.apply(c, "words", all_ | {"words": {"topo": "x" * 200}}, {}, [])
        self.assertEqual(len(b), size)
        found = {k: bytes(b[a:z]) for k, (a, z) in pictures.messages(b, 0).items()}
        self.assertEqual(found["a"], pictures.message("PS4 Controller"))
        self.assertEqual(found["b"], pictures.message("a <0.2:3200>Professional PS4<0.2:6400>."))
        self.assertEqual(found["c"].rstrip(b"\0"), pictures.message("x<0.2:3200>").rstrip(b"\0"))
        with self.assertRaisesRegex(Mistake, "needs"):
            pictures.apply(b, "text", {"files": "", "name": "t.msbt", "texts": {"c": "longer than enough"}}, {}, [])

    def two(self, name="Btn", w=40, h=40, levels=1):
        """A texture of light and opacity with a filled disc on it, dark like a button's plate"""
        b = bytearray(bntx(name, "BC5", 0x1e, w, h, levels=levels))
        t, = pictures.textures(b, 0)
        y, x = np.mgrid[:h, :w]
        im = np.zeros((h, w, 4), np.uint8)
        im[:, :, 0] = 40
        im[(x - w / 2) ** 2 + (y - h / 2) ** 2 < (min(w, h) / 2 - 3) ** 2, 1] = 255
        pictures.put(b, t, 0, im)
        return b

    def test_icon(self):
        for hollow in (False, True):
            b = self.two()
            shown, table = [], {"files": "", "icons": {"Btn": "confirm", "Other": "L1"}, "hollow": hollow}
            pictures.apply(b, "icon", table, {"confirm": "cross"}, shown)
            self.assertEqual([name for name, _ in shown], ["Btn cross"])
            t, = pictures.textures(b, 0)
            new = pictures.two(b, t)
            self.assertGreater(new[20, 20, 0], 200)         # the middle of the cross, light and covered
            self.assertGreater(new[20, 20, 1], 200)
            self.assertEqual(new[20, 9, 1] > 128, not hollow)       # its plate
            self.assertLess(new[20, 9, 0], 60)
        with self.assertRaises(pictures.Missing):
            pictures.apply(b, "icon", {"files": "", "icons": {"Other": "L1"}}, {}, [])
        with self.assertRaisesRegex(Mistake, "no button"):
            pictures.apply(b, "icon", {"files": "", "icons": {"Btn": "ctrl"}}, {}, [])
        with self.assertRaisesRegex(Mistake, "BC5"):
            pictures.apply(bytearray(bntx("Btn", "BC7", 0x20, 40, 40)), "icon", {"icons": {"Btn": "L1"}}, {}, [])

    def test_signs(self):
        b = self.two("Pad", 96, 96)
        old = pictures.two(b, pictures.textures(b, 0)[0])
        entry = {"files": "", "name": "Pad", "signs": {"cross": [48, 48]}, "radius": 12}
        pictures.apply(b, "signs", entry, {}, [])
        new = pictures.two(b, pictures.textures(b, 0)[0])
        self.assertGreater(new[48, 48, 0], 200)
        self.assertLess(new[48, 40, 0], 60)
        self.assertTrue((new[:, :, 1] == old[:, :, 1]).all())
        self.assertTrue((new[:32] == old[:32]).all())       # nothing away from it changes

    def test_keys(self):
        b = bytearray(bflan("P_Dot", {0: ((8, 95.0), (9, 95.0)), 1: ((8, 34.0),)}))
        entry = {"files": "", "name": "", "when": "cross", "keys": [["P_Dot", 0, 8, 95.0, 74.0]]}
        pictures.apply(b, "keys", entry, {"confirm": "circle"}, [])
        self.assertEqual(b, bflan("P_Dot", {0: ((8, 95.0), (9, 95.0)), 1: ((8, 34.0),)}))
        pictures.apply(b, "keys", entry, {"confirm": "cross"}, [])
        self.assertEqual(b, bflan("P_Dot", {0: ((8, 74.0), (9, 95.0)), 1: ((8, 34.0),)}))
        with self.assertRaisesRegex(Mistake, "no key"):
            pictures.apply(b, "keys", entry, {"confirm": "cross"}, [])

    def test_outline(self):
        b = bytearray(bffnt())
        pictures.apply(b, "font", {"files": "", "name": "a", "outline": 3}, {"confirm": "cross", "back": "circle"}, [])
        cell = pictures.Font(b, 0).part(0)[3][:, :, 0]
        self.assertEqual(set(np.unique(cell[4:-4] // 100)), {0, 1, 2})      # nothing, the rim, the button

    def test_within(self):
        """Archives in an archive: what has room stays in its place, what has not moves behind the others"""
        random.seed(3)
        noise = bytes(random.randrange(256) for _ in range(3000))
        inner = {"a.szs": szs(sarc({"x.bntx": bytes(self.two()), "n.bin": noise})), "b.szs": szs(sarc({"n.bin": noise}))}
        old = sarc(inner)
        with tempfile.TemporaryDirectory() as folder:
            lib = files.library(folder)
            used, entry = {}, {"files": "", "inside": "*", "icons": {"Btn": "L1"}}
            pieces = pictures.within(old, [("icon", entry)], {}, [], lib, used)
            self.assertEqual(used, {id(entry): True})
            new = Change("", 0, old, buttons.tidy(pieces, old), []).new()
            self.assertGreater(len(new), len(old))
            self.assertEqual(struct.unpack_from("<I", new, 8)[0], len(new))
            found = dict(files.sarc(new))
            self.assertEqual(found["b.szs"], inner["b.szs"])
            want = self.two()
            pictures.apply(want, "icon", entry, {}, [])
            self.assertEqual(dict(files.sarc(files.yaz0(found["a.szs"], lib))), {"x.bntx": bytes(want), "n.bin": noise})


TABLE = """
[[font]]
files = "lang/*/font.szs"
name = "in.bffnt"
[[text]]
files = "text.msbt"
name = "text.msbt"
texts = { hello = "PS4" }
"""


class Icons(unittest.TestCase):
    NAMES = [*icons.ICONS, "L", "R", "L up", "R down", "L left", "R right", "L left right", "R up down"]

    def test_drawn(self):
        """Each has a picture of its own in any size, square and in the middle"""
        for w, h in ((32, 32), (31, 32), (64, 64), (100, 40), (24, 24)):
            seen = set()
            for name in self.NAMES:
                im = icons.icon(name, w, h)
                self.assertEqual((im.shape, im.dtype), ((h, w, 4), np.uint8))
                rows, columns = np.nonzero(im[:, :, 3].max(1))[0], np.nonzero(im[:, :, 3].max(0))[0]
                side = min(w, h)
                self.assertGreater(max(rows[-1] - rows[0], columns[-1] - columns[0]), side * 0.8, name)
                self.assertGreaterEqual(columns[0], (w - side) // 2)
                self.assertLess(columns[-1], (w - side) // 2 + side)
                seen.add(im.tobytes())
            self.assertEqual(len(seen), len(self.NAMES))
        for name in ("", "M", "L sideways", "L3 up", "confirm", "dpad up"):
            self.assertIsNone(icons.drawing(name))

    def test_bleed(self):
        """What cannot be seen has the colour of its neighbours, what can stays"""
        im = np.zeros((9, 12, 4), np.uint8)
        im[4, 3], im[4, 8] = (200, 100, 50, 255), (0, 40, 80, 1)
        out = icons.bleed(im)
        self.assertTrue((out[:, :, 3] == im[:, :, 3]).all())
        self.assertEqual((out[0, 0].tolist(), out[8, 11].tolist()), ([200, 100, 50, 0], [0, 40, 80, 0]))
        self.assertFalse(icons.bleed(np.zeros((4, 4, 4), np.uint8)).any())


class Runs(unittest.TestCase):
    """A project made here, with buttons.bin of its RomFS, and the runtime's part that reads both as a game does"""

    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.TemporaryDirectory()
        cls.root = Path(cls.folder.name)
        cls.fill()
        cls.project = Project.load(cls.root)
        cls.project.write_generated()
        cls.index = cls.project.path("romfs_index")
        romfs.write_index(cls.root / "romfs", cls.index)
        with contextlib.redirect_stdout(io.StringIO()):
            cls.changes = buttons.make(cls.project)
        cls.program = cls.root / "buttons_test"
        r = TOOLKIT / "runtime"
        subprocess.run([build.tool("clang"), "-O1", "-g", "-std=gnu11", "-march=x86-64-v2", "-Wall", "-Wextra",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-I", r, "-I", cls.project.path("gen"),
                        TOOLKIT / "tests/buttons_test.c", r / "buttons.c", r / "fs_ahead.c", r / "fs_keep.c", r / "ff_cfg.c",
                        r / "platform_linux.c", "-lpthread", "-lm", "-o", cls.program], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.folder.cleanup()

    def read(self, file=None, index=None, **env):
        """(what the runtime says, {path: content} of the RomFS that the program sees)"""
        out = self.root / "image"
        env = {"PATH": os.environ["PATH"], "FF_BUTTONS": str(file or self.project.path("buttons")), **env}
        said = subprocess.run([self.program, index or self.index.parent, self.root / "romfs", out], env=env, check=True,
                              capture_output=True, text=True).stdout
        d = out.read_bytes()
        h = struct.unpack_from("<10Q", d)

        def files_of(folder, path):
            _, _, child, first, _, n = struct.unpack_from("<6I", d, h[3] + folder)
            path += d[h[3] + folder + 24:h[3] + folder + 24 + n].decode() + ("/" if n else "")
            while first != romfs.NONE:
                _, after, at, size, _, n = struct.unpack_from("<2I2Q2I", d, h[7] + first)
                yield path + d[h[7] + first + 32:h[7] + first + 32 + n].decode(), d[h[9] + at:h[9] + at + size]
                first = after
            while child != romfs.NONE:
                yield from files_of(child, path)
                child, = struct.unpack_from("<I", d, h[3] + child + 4)
        return said, dict(files_of(0, ""))

    def old(self):
        root = self.root / "romfs"
        return {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}


class Served(Runs):
    """The command and the runtime together, with archives"""

    @classmethod
    def fill(cls):
        rnd = random.Random(5)
        for lang in ("aa", "bb"):
            (cls.root / "romfs/lang" / lang).mkdir(parents=True)
            archive = sarc({"other": rnd.randbytes(30000), "in.bffnt": bffnt(), "more": rnd.randbytes(20000)})
            (cls.root / "romfs/lang" / lang / "font.szs").write_bytes(szs(archive))
        (cls.root / "romfs/text.msbt").write_bytes(msbt({"hello": "a text", "you": "another"}))
        (cls.root / "romfs/last").write_bytes(rnd.randbytes(5000))
        (cls.root / "game.toml").write_text('[game]\nid = "test"\nengine = "nintendoware"\n[ps4]\ntitle_id = "TEST00001"\n')
        (cls.root / "buttons.toml").write_text(TABLE)

    def test_served(self):
        # (with the read-ahead, which takes one segment here, with the cache of blocks, with neither)
        blocks = {"FF_ROMFS_AHEAD_MIB": "0"}
        for env, when, cache in (({}, 1, 32), ({"CIRCLE": "1"}, 2, 32), (blocks, 1, 64),
                                 (blocks | {"FF_ROMFS_CACHE_MIB": "0"}, 1, 0)):
            said, got = self.read(**env)
            self.assertIn(f"cache {cache} MiB", said)
            new = {c.path: c.new() for c in self.changes if c.when in (0, when)}
            self.assertEqual(sorted(new), ["lang/aa/font.szs", "lang/bb/font.szs", "text.msbt"])
            self.assertEqual(got, self.old() | new)
            self.assertIn(f"PS4 buttons in 3 files of the RomFS, {'Circle' if when == 2 else 'Cross'} confirms", said)

    def test_packed(self):
        """The same from the RomFS as a few large files, as a package with all of the game has it"""
        with contextlib.redirect_stdout(io.StringIO()):
            pack.make(self.root / "pack", self.index, self.root / "romfs", [])
        for env in {}, {"FF_ROMFS_AHEAD_MIB": "0"}:
            said, got = self.read(FF_ROMFS_PACK=str(self.root / "pack"), **env)
            self.assertIn("in 1 files of 1024 MiB at most", said)
            self.assertEqual(got, self.old() | {c.path: c.new() for c in self.changes if c.when in (0, 1)})

    def test_switched_off(self):
        said, got = self.read(FF_BUTTON_ICONS="switch")
        self.assertEqual(got, self.old())
        self.assertIn("the game's own pictures", said)
        self.assertEqual(self.read(self.root / "nowhere")[1], self.old())

    def test_other_game_data(self):
        """A file that is not the one buttons.bin was made from stays as it is, with zeros behind it, the others do not"""
        file = self.root / "romfs/lang/aa/font.szs"
        was = file.read_bytes()
        try:
            file.write_bytes(was[:-1] + bytes((was[-1] ^ 1,)))
            said, got = self.read()
            new = got["lang/aa/font.szs"]
            self.assertEqual(new, file.read_bytes().ljust(len(new), b"\0"))
            self.assertNotEqual(got["lang/bb/font.szs"], self.old()["lang/bb/font.szs"])
            self.assertIn("lang/aa/font.szs is not the file", said)
        finally:
            file.write_bytes(was)

    def test_damaged(self):
        """No buttons.bin, however broken, makes the runtime read where it should not"""
        good, rnd, bad = self.project.path("buttons").read_bytes(), random.Random(9), self.root / "bad.bin"
        head = 24 + 40 * len(self.changes) + 16 * 8
        for case in range(60):
            b = bytearray(good)
            if case % 3:
                for _ in range(3):
                    b[rnd.randrange(head)] = rnd.choice((0, 1, 255, rnd.randrange(256)))
            else:
                del b[rnd.randrange(len(b)):]
            bad.write_bytes(b)
            self.assertIn("last", self.read(bad)[1])

    def test_kept(self):
        """Made anew only when something it comes from changes"""
        out, table = self.project.path("buttons"), self.root / "buttons.toml"
        was = out.stat().st_mtime_ns
        self.assertEqual(buttons.ensure(self.project), out)
        self.assertEqual(out.stat().st_mtime_ns, was)
        table.write_text(TABLE + "\n# more\n")
        with contextlib.redirect_stdout(io.StringIO()):
            buttons.ensure(self.project)
        self.assertNotEqual(out.stat().st_mtime_ns, was)


if __name__ == "__main__":
    unittest.main()
