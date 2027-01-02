"""Buttons in NintendoWare's files, for nx2j buttons: glyphs of a font (BFFNT), textures (BNTX) and texts (MSBT), in
archives (SARC, Yaz0) or not. Everything is changed in its place, so no file inside an archive moves.

The table (buttons.toml beside game.toml) has any number of these; `files` is a RomFS path or a list of them, * for any
name, and `name` a file or a texture in it:

  [[font]]      files, name                  the glyphs that have the codes of the Switch's own button font; codes =
                                             { E0AB = "confirm" } names more, or "" for one to leave alone
  [[picture]]   files, name, draw            a texture drawn anew: draw = "pad" or a list of buttons. Also back: its
                                             colours from top to bottom, none: it shows what is behind it; colour of
                                             the buttons, press, room and middle (nx2jaguar/buttons/draw.py picture)
  [[icon]]      files, icons                 textures of one button each that hold light and opacity (BC5, RG8) and are
                                             tinted by the game: { "Texture" = "button" }; hollow = true: without a plate
  [[signs]]     files, name, signs, radius   buttons that a texture shows small, as on the drawing of a controller:
                                             { cross = [x, y] } puts that sign on a disc in the disc's own colour
  [[keys]]      files, name, keys            key frames of an animation (BFLAN): [pane, what, frame, old, new], what: 0, 1
                                             its place, 8, 9 its size. when = "cross" or "circle": only if that confirms
  [[words]]     files, name, labels, words   in these messages of a text file each word on the left becomes the right one,
                                             in the order of the list; labels = "*": in all of them, and name may have
                                             a * too. They share their room then: one may grow where others shrink
  [[text]]      files, name, texts           whole messages, { label = "text" }; <group.tag:hex> is one of the game's tags

inside = "name.szs" in any of these: the file is in such a Yaz0 archive (or several, with *) within the archive.
[[font]] outline = 5: the glyphs have a rim of so many pixels at half strength, as fonts for text with an outline do.

BFFNT  "FFNT", u16 byte order, u16 start of the sections, at 16 u16 their number; each has a name and u32 bytes. TGLP: u8
       cell width and height, sheets, widest glyph, u32 bytes of a sheet, u16 base line, format, cells across and down,
       sheet width and height, u32 where the sheets are: on the Switch a BNTX, its layers the sheets, upside down. CWDH:
       u16 first and last glyph, u32 next, then {s8 left, u8 width, u8 advance} each. CMAP: u32 first and last code, u16
       kind, u16 0, u32 next.
BNTX   "BNTX", at 0x20 "NX  ", u32 textures, u64 where their addresses are. BRTI, the header of one: textures() below.
BFLAN  "FLAN", u16 byte order, u16 start of the sections, at 16 u16 their number; pai1: u16 frames, u8 loops, u8, u16
       textures, u16 entries, u32 where they are listed. Entry: name (28), u8 tags, u8 kind, u16, u32 each tag. Tag:
       4 letters (FLPA: a pane's place, size), u8 curves, 3 bytes, u32 each curve. Curve: u8 index, u8 what, u8 kind (2: with
       slopes), u8, u16 keys, u16, u32 where; a key {f32 frame, f32 value, f32 slope}.
MSBT   "MsgStdBn", u16 byte order, at 14 u16 sections, from 0x20 on: {name, u32 bytes, 8 bytes}, 16-byte aligned. LBL1:
       hash table of {u32 labels, u32 where}, a label {u8 length, name, u32 text}. TXT2: u32 texts, u32 where each is.
"""
import collections
import fnmatch
import re
import struct

import numpy as np

from nx2jaguar.buttons import Change, Mistake, differences, draw, pixels

from .files import U, inside, library, yaz0, yaz0_change

# What each code of the Switch's button font means on a DualShock 4. Not here, as they look alike or a DualShock 4 has
# no such thing: the sticks, SL and SR, the four-button signs of a Joy-Con held sideways, the power button.
CODES = {0xE0E0: "confirm", 0xE0E1: "back", 0xE0E2: "triangle", 0xE0E3: "square", 0xE0E4: "L1", 0xE0E5: "R1",
         0xE0E6: "L2", 0xE0E7: "R2", 0xE0EB: "up", 0xE0EC: "down", 0xE0ED: "left", 0xE0EE: "right", 0xE0EF: "options",
         0xE0F0: "touchpad", 0xE0F4: "home", 0xE0F5: "share", 0xE104: "L3", 0xE105: "R3", 0xE122: "controller",
         0xE124: "controller", 0xE127: "controller", 0xE12C: "controller"}
WIDE = ("options", "touchpad", "share")                     # these take all of the glyph's cell
FORMATS = {0x02: "R8", 0x09: "RG8", 0x0b: "RGBA8", 0x0c: "BGRA8", 0x1a: "BC1", 0x1c: "BC3", 0x1d: "BC4", 0x1e: "BC5",
           0x20: "BC7", 0x2d: "ASTC4x4", 0x2e: "ASTC5x4"}
Texture = collections.namedtuple("Texture", "name format width height layers high size levels")


# ---------------------------------------------------------------- textures
def textures(b, at):
    """The textures of the BNTX at `at`"""
    n, table = U("<IQ", b, at + 0x24)
    out = []
    for i in range(n):
        p = at + U("<Q", b, at + table + 8 * i)[0]
        _, dim, linear, _, mips, samples, kind, _, w, h, depth, layers, layout = U("<BBHHHH2x2I4iI", b, p + 0x10)
        size, _, _ = U("<IIi", b, p + 0x50)
        name, _, levels = U("<QQQ", b, p + 0x60)
        length, = U("<H", b, at + name)
        name = bytes(b[at + name + 2:at + name + 2 + length]).decode()
        plain = b[p:p + 4] == b"BRTI" and not linear and dim == 2 and depth == samples == 1
        out.append(Texture(name, FORMATS.get(kind >> 8, hex(kind)) if plain else "of another kind", w, h, layers,
                           1 << (layout & 7), size, [at + U("<Q", b, at + levels + 8 * m)[0] for m in range(mips)]))
    return out


def put(b, t, layer, image, corner=(0, 0), old=None):
    """Draws a picture (an array as pixels.py has it) into every level of a texture. A part of one, in a texture of one
    level: its corner stands at a block's, and only the blocks that differ from `old` are written"""
    from PIL import Image
    size, bw, bh = pixels.block(t.format)
    bytes_ = np.frombuffer(b, np.uint8)
    for mip, start in enumerate(t.levels):
        _, _, places = pixels.level(t.format, t.width, t.height, t.high, mip)
        part, (x, y) = image, corner
        if mip:
            shape = max(1, t.width >> mip), max(1, t.height >> mip)
            part = np.asarray(Image.fromarray(image).resize(shape, Image.BOX))
        places = places[y // bh:-(-(y + part.shape[0]) // bh), x // bw:-(-(x + part.shape[1]) // bw)]
        at = start + layer * (t.size // t.layers) + places.reshape(-1, 1) + np.arange(size)
        new = pixels.encode(part, t.format)
        other = slice(None) if old is None else (pixels.cut(part, bw, bh) != pixels.cut(old, bw, bh)).any((1, 2))
        bytes_[at[other]] = new[other]


def get(b, t, layer, x, y, w, h):
    """The blocks of level 0 that hold a part of a texture, as a picture: (picture, its x, its y)"""
    size, bw, bh = pixels.block(t.format)
    _, _, places = pixels.level(t.format, t.width, t.height, t.high, 0)
    x0, y0 = x // bw, y // bh
    places = places[y0:(y + h + bh - 1) // bh, x0:(x + w + bw - 1) // bw]
    at = t.levels[0] + layer * (t.size // t.layers) + places.reshape(-1, 1) + np.arange(size)
    return pixels.decode(np.frombuffer(b, np.uint8)[at], places.shape, t.format), x0 * bw, y0 * bh


# ---------------------------------------------------------------- fonts
class Font:
    """The font at b[start:]"""

    def __init__(self, b, start):
        self.b, self.codes, self.widths = b, {}, {}
        at = start + U("<H", b, start + 6)[0]
        for _ in range(U("<H", b, start + 16)[0]):
            kind, size = bytes(b[at:at + 4]), U("<I", b, at + 4)[0]
            if kind == b"TGLP":
                (self.width, self.height, _, _, _, _, _, self.across, self.down, _, _, image) = U("<4BI6HI", b, at + 8)
                if b[start + image:start + image + 4] != b"BNTX":
                    raise Mistake("its glyphs are not in a BNTX")
                self.sheet, = textures(b, start + image)
            elif kind == b"CWDH":
                first, last = U("<HH", b, at + 8)
                self.widths |= {i: at + 16 + 3 * (i - first) for i in range(first, last + 1)}
            elif kind == b"CMAP":
                first, last, how = U("<IIH", b, at + 8)
                at_ = at + 24
                if how == 0:
                    pairs = zip(range(first, last + 1), range(U("<H", b, at_)[0], 1 << 16))
                elif how == 1:
                    pairs = zip(range(first, last + 1), U(f"<{last - first + 1}H", b, at_))
                else:
                    pairs = (U("<IH", b, at_ + 4 + 8 * i) for i in range(U("<H", b, at_)[0]))
                self.codes |= {code: glyph for code, glyph in pairs if glyph != 0xffff}
            at += size

    def cell(self, glyph):
        """(layer, x, y) of a glyph's cell in the sheet as it is stored, upside down"""
        layer, k = divmod(glyph, self.across * self.down)
        x, y = k % self.across * (self.width + 1), k // self.across * (self.height + 1)
        return layer, x, self.sheet.height - y - self.height

    def part(self, glyph):
        """What get() gives of a glyph's cell, and the cell in it, the right way up: a view"""
        layer, x, y = self.cell(glyph)
        image, x0, y0 = get(self.b, self.sheet, layer, x, y, self.width, self.height)
        return layer, image, (x0, y0), image[y - y0:y - y0 + self.height, x - x0:x - x0 + self.width][::-1]

    def draw(self, glyph, button, outline=0):
        """The button in place of a glyph, as wide and as high as that is; WIDE ones as wide as the cell allows.
        Returns the cell before and after, None for a glyph that is empty"""
        layer, image, corner, cell = self.part(glyph)
        ink = 3 if self.sheet.format in ("RGBA8", "BGRA8") else 0       # (the others say how much is covered in red)
        before, old = image.copy(), cell[:, :, ink].copy()
        rows, columns = np.nonzero(old.max(1) > 40)[0], np.nonzero(old.max(0) > 40)[0]
        if not len(rows):
            return None
        left, width, advance = U("<bBB", self.b, self.widths[glyph])
        x, y, w, h = int(columns[0]), int(rows[0]), int(columns[-1] - columns[0]) + 1, int(rows[-1] - rows[0]) + 1
        if button in WIDE:
            x, w = 0, min(self.width, round(max(w, h) * 1.25))
        elif button == "controller":                        # (what it replaces may be a single Joy-Con, high and narrow)
            h, y, w = round(self.height * 0.6), y + (h - round(self.height * 0.6)) // 2, round(self.width * 0.83)
            x = min(x, self.width - w)
        if x + w > width:                                   # wider than the old one: the space around it stays
            struct.pack_into("<bBB", self.b, self.widths[glyph], left, x + w, min(255, advance + x + w - width))
        new = np.zeros_like(old)
        if outline:
            from PIL import Image
            whole = Image.new("L", (w, h), 0)
            whole.paste(draw.mask(button, w - 2 * outline, h - 2 * outline), (outline, outline))
            new[y:y + h, x:x + w] = np.maximum(np.asarray(draw.bolder(whole, outline)) // 2, np.asarray(whole))
        else:
            new[y:y + h, x:x + w] = np.asarray(draw.mask(button, w, h))
        if ink:
            cell[:] = 255
        cell[:, :, ink] = new
        put(self.b, self.sheet, layer, image, corner, before)
        return old, new


# ---------------------------------------------------------------- texts
def messages(b, start):
    """{label: (first byte, the byte behind it)} of the MSBT at b[start:]"""
    if U("<H", b, start + 8)[0] != 0xfeff or b[start + 12] != 1:
        raise Mistake("its texts are not UTF-16, little endian")
    at, labels, texts = start + 0x20, {}, []
    for _ in range(U("<H", b, start + 14)[0]):
        kind, size, p = bytes(b[at:at + 4]), U("<I", b, at + 4)[0], at + 16
        if kind == b"LBL1":
            for group in range(U("<I", b, p)[0]):
                n, q = U("<II", b, p + 4 + 8 * group)
                q += p
                for _ in range(n):
                    name = q + 1 + b[q]
                    labels[bytes(b[q + 1:name]).decode()], q = U("<I", b, name)[0], name + 4
        elif kind == b"TXT2":
            starts = [*U(f"<{U('<I', b, p)[0]}I", b, p + 4), size]
            texts = [(p + a, p + z) for a, z in zip(starts, starts[1:])]
        at = -(-(p + size) // 16) * 16
    return {label: texts[i] for label, i in labels.items()}


def message(text):
    """A text as the file has it; <group.tag:hex> becomes the tag with these bytes"""
    out = b""
    for i, part in enumerate(re.split(r"<(\d+\.\d+:[0-9a-f]*)>", text)):
        if i % 2:
            group, tag, data = re.split("[.:]", part)
            data = bytes.fromhex(data)
            out += struct.pack("<4H", 14, int(group), int(tag), len(data)) + data
        else:
            out += part.encode("utf-16-le")
    return out + b"\0\0"


LETTER = "[A-Za-z\u00c0-\u00d6\u00d8-\u00f6\u00f8-\u024f]"


def words(b, words):
    """A text with other words. Tags stay as they are"""
    out, i, plain = b"", 0, ""

    def done():
        text = plain
        for old, new in words.items():
            text = re.sub(rf"(?<!{LETTER}){re.escape(old)}(?!{LETTER})", new, text)
        return text.encode("utf-16-le", "surrogatepass")
    while i + 1 < len(b):
        code, = U("<H", b, i)
        size = 8 + U("<H", b, i + 6)[0] if code == 14 else 6 if code == 15 else 0
        if size:
            out, plain = out + done() + b[i:i + size], ""
        else:
            plain += chr(code)
        i += size or 2
    return out + done()


def words_all(b, start, change, what):
    """Every text of the MSBT at b[start:] with other words, packed anew into the room that all have together"""
    messages(b, start)                                      # (it is one this can read)
    at = start + 0x20
    for _ in range(U("<H", b, start + 14)[0]):
        size, p = U("<I", b, at + 4)[0], at + 16
        if bytes(b[at:at + 4]) == b"TXT2":
            n, = U("<I", b, p)
            starts = [*U(f"<{n}I", b, p + 4), size]
            new, where = b"", []
            for a, z in zip(starts, starts[1:]):
                where.append(4 + 4 * n + len(new))
                new += words(bytes(b[p + a:p + z]), change)
            write(b, p, p + size, struct.pack(f"<{n + 1}I", n, *where) + new, what)
        at = -(-(p + size) // 16) * 16


def write(b, start, end, new, what):
    if len(new) > end - start:
        raise Mistake(f"the text for {what} needs {len(new)} bytes, there are {end - start}")
    b[start:end] = new + bytes(end - start - len(new))


# ---------------------------------------------------------------- textures of light and opacity
def two(b, t, layer=0):
    """The whole of such a texture"""
    if t.format not in ("BC5", "RG8"):
        raise Mistake(f"{t.name} is {t.format}: light and opacity are read from BC5 and RG8 only")
    return get(b, t, layer, 0, 0, t.width, t.height)[0][:t.height, :t.width]


def icon(b, t, button, hollow):
    """The button in place of the one a texture shows, as wide and as high as that. (before, after) for a look"""
    old = two(b, t)
    rows, columns = (np.nonzero(old[:, :, 1].max(axis) > 160)[0] for axis in (1, 0))
    if not len(rows):
        raise Mistake(f"{t.name} is empty")
    x, y, w, h = int(columns[0]), int(rows[0]), int(columns[-1] - columns[0]) + 1, int(rows[-1] - rows[0]) + 1
    if button in WIDE:                                      # as wide as there is room
        x, w = 1, t.width - 2
        y, h = (0, t.height) if h < t.height // 2 else (y, h)
    grow = 1                                                # (for the shadow)
    x, y = max(0, x - grow), max(0, y - grow)
    w, h = min(t.width - x, w + 2 * grow), min(t.height - y, h + 2 * grow)
    new = np.zeros_like(old)
    new[y:y + h, x:x + w, 0], new[y:y + h, x:x + w, 1] = (np.asarray(m) for m in draw.badge(button, w, h, hollow))
    new[:, :, 3] = 255
    for layer in range(t.layers):
        put(b, t, layer, new)
    look = lambda a: np.dstack([a[:, :, 0]] * 3 + [a[:, :, 1]])
    return look(old), look(new)


def signs_on(b, t, places, radius):
    """Signs of face buttons over the letters of a controller's drawing"""
    from PIL import Image, ImageDraw
    old, k = two(b, t), draw.SS
    light = Image.fromarray(old[:, :, 0].copy())
    for name, (x, y) in places.items():
        if name not in draw.SIGNS:
            raise Mistake(f"signs: '{name}' is no face button")
        half = radius + 1
        colour = int(np.median(old[round(y - radius):round(y + radius), round(x - radius):round(x + radius), 0]))
        disc = Image.new("L", (2 * half * k, 2 * half * k), 0)
        ImageDraw.Draw(disc).ellipse((k, k, disc.width - k - 1, disc.height - k - 1), 255)
        sign = draw.sign(name, int(2.6 * radius * k))
        ink = Image.new("L", disc.size, 0)
        ink.paste(sign, ((ink.width - sign.width) // 2, (ink.height - sign.height) // 2))
        at = round(x - half), round(y - half)
        for m, value in ((disc, colour), (ink, 255)):
            light.paste(value, at, m.resize((2 * half, 2 * half), Image.BOX))
    new = old.copy()
    new[:, :, 0] = np.asarray(light)
    for layer in range(t.layers):
        put(b, t, layer, new, old=old if len(t.levels) == 1 else None)
    look = lambda a: np.dstack([a[:, :, 0]] * 3 + [a[:, :, 1]])
    return look(new),


# ---------------------------------------------------------------- animations
def curves(b, start):
    """{(pane, what): [where each key is]} of the places and sizes in the BFLAN at b[start:]"""
    at, out = start + U("<H", b, start + 6)[0], {}
    for _ in range(U("<H", b, start + 16)[0]):
        if b[at:at + 4] == b"pai1":
            entries, table = U("<HI", b, at + 14)
            for entry in U(f"<{entries}I", b, at + table):
                e = at + entry
                pane = bytes(b[e:e + 28]).split(b"\0")[0].decode()
                for tag in U(f"<{b[e + 28]}I", b, e + 32):
                    if b[e + tag:e + tag + 4] != b"FLPA":
                        continue
                    for curve in U(f"<{b[e + tag + 4]}I", b, e + tag + 8):
                        c = e + tag + curve
                        what, kind, count, keys = U("<xBBxH2xI", b, c)
                        if kind == 2:
                            out[pane, what] = [c + keys + 12 * i for i in range(count)]
        at += U("<I", b, at + 4)[0]
    return out


def set_keys(b, start, keys):
    found = curves(b, start)
    for pane, what, frame, old, new in keys:
        places = [p for p in found.get((pane, what), ()) if abs(U("<f", b, p)[0] - frame) < 0.01 and
                  abs(U("<f", b, p + 4)[0] - old) < 0.01]
        if not places:
            raise Mistake(f"the animation has no key of {pane}, {what}, at {frame} with {old}")
        for p in places:
            struct.pack_into("<f", b, p + 4, new)


# ---------------------------------------------------------------- the table
KEYS = {"font": (("files", "name"), ("codes", "outline")), "text": (("files", "name", "texts"), ()),   # needed, possible
        "icon": (("files", "icons"), ("hollow",)), "signs": (("files", "name", "signs"), ("radius",)),
        "keys": (("files", "name", "keys"), ("when",)),
        "picture": (("files", "name", "draw"), ("back", "colour", "press", "room", "middle")),
        "words": (("files", "name", "labels", "words"), ())}


SIGNS = {"confirm": "cross", "back": "circle"}, {"confirm": "circle", "back": "cross"}


def colour(text):
    return tuple(bytes.fromhex(text.removeprefix("#")))


def parts(b, start=0, end=None, name=""):
    """(name, start, end) of every file in b, also in archives in it"""
    end = len(b) if end is None else end
    if b[start:start + 4] != b"SARC":
        yield name, start, end
        return
    for inner, a, z in inside(b[start:end]):
        yield from parts(b, start + a, start + z, inner)


class Missing(Mistake):
    """What an entry changes is not in this file"""


def apply(b, kind, entry, signs, shown):
    """Makes one entry's change in a file's content; signs: what "confirm" and "back" are"""
    if kind == "icon":
        there = {t.name: t for _, a, z in parts(b) if b[a:a + 4] == b"BNTX" for t in textures(b, a)}
        for name, button in entry["icons"].items():
            button = signs.get(button, button)
            if button not in draw.BUTTONS:
                raise Mistake(f"icons: there is no button '{button}'")
            if name in there:
                shown.append((f"{name} {button}", icon(b, there[name], button, entry.get("hollow", False))))
        if not entry["icons"].keys() & there.keys():
            raise Missing("none of its icons is in it")
        return
    name = entry["name"]
    if kind == "words" and entry["labels"] == "*":
        found = [(n, a) for n, a, z in parts(b) if fnmatch.fnmatchcase(n or name, name) and b[a:a + 8] == b"MsgStdBn"]
        if not found:
            raise Missing(f"there is no {name} in it")
        for n, a in found:
            words_all(b, a, entry["words"], n or name)
        return
    if kind in ("picture", "signs"):
        found = [t for _, a, z in parts(b) if b[a:a + 4] == b"BNTX" for t in textures(b, a) if t.name == name]
    else:
        found = [a for n, a, z in parts(b) if n == name or not n]
    if not found:
        raise Missing(f"there is no {name} in it")
    if kind == "font":
        font = Font(b, found[0])
        codes = CODES | {int(code, 16): button for code, button in entry.get("codes", {}).items()}
        done = {}
        for code, glyph in sorted(font.codes.items()):
            button = signs.get(codes.get(code), codes.get(code))
            if button and glyph not in done:
                if button not in draw.BUTTONS:
                    raise Mistake(f"codes.{code:X}: there is no button '{button}'")
                done[glyph] = font.draw(glyph, button, entry.get("outline", 0))
                shown.append((f"{code:X} {button}", done[glyph]))
        if not any(done.values()):
            raise Mistake(f"{name} has none of the buttons")
    elif kind == "signs":
        for t in found:
            shown.append((name, signs_on(b, t, entry["signs"], entry.get("radius", 12))))
    elif kind == "keys":
        if entry.get("when", signs["confirm"]) == signs["confirm"]:
            set_keys(b, found[0], entry["keys"])
    elif kind == "picture":
        for t in found:
            what = entry["draw"]
            image = np.asarray(draw.picture(
                t.width, t.height, what if isinstance(what, str) else tuple(what),
                tuple(colour(c) for c in entry.get("back", ())), colour(entry.get("colour", "#1e2026")),
                tuple(entry.get("press", ())), entry.get("room", 0.8), entry.get("middle", 0.5)))
            if image.shape[2] == 3:
                image = np.dstack([image, np.full(image.shape[:2], 255, np.uint8)])
            for layer in range(t.layers):
                put(b, t, layer, image)
            shown.append((name, (image,)))
    else:
        texts = messages(b, found[0])
        for label in entry["labels"] if kind == "words" else entry["texts"]:
            if label not in texts:
                raise Mistake(f"{name} has no message {label}")
            a, z = texts[label]
            write(b, a, z, words(bytes(b[a:z]), entry["words"]) if kind == "words" else message(entry["texts"][label]),
                  label)


def within(plain, entries, signs, shown, lib, used):
    """The pieces of a SARC in which files of Yaz0 archives change. One that has become longer than it was moves behind
    the others, so that these stay where they are; used: which entries have found something"""
    b, tail, end = bytearray(plain), [], len(plain)
    head, = U("<H", b, 4)
    for i, (name, a, z) in enumerate(inside(plain)):
        mine = [e for e in entries if fnmatch.fnmatchcase(name, e[1]["inside"])]
        if not mine or plain[a:a + 4] != b"Yaz0":
            continue
        old, some = bytearray(yaz0(plain[a:z], lib)), False
        new = bytearray(old)
        for kind, entry in mine:
            try:
                apply(new, kind, entry, signs, shown)
                some = used[id(entry)] = True
            except Missing:
                pass
            except (Mistake, ValueError, struct.error) as e:
                raise Mistake(f"{name}: {e}") from None
        if not some or new == old:
            continue
        pieces = yaz0_change(plain[a:z], bytes(new), lib)
        made = b"".join(plain[a + p[0]:a + sum(p)] if isinstance(p, tuple) else p for p in pieces)
        if yaz0(made, lib) != new:
            raise Mistake(f"{name} was not packed as it should be")
        if len(made) <= z - a:
            b[a:z] = made + bytes(z - a - len(made))
            continue
        gap = -end % 256
        tail += [bytes(gap), *((a + p[0], p[1]) if isinstance(p, tuple) else p for p in pieces)]
        end += gap
        data, = U("<I", b, 12)
        struct.pack_into("<II", b, head + U("<H", b, head + 4)[0] + 16 * i + 8, end - data, end - data + len(made))
        end += len(made)
    struct.pack_into("<I", b, 8, end if tail else U("<I", b, 8)[0])
    return [*differences(plain, bytes(b)), *tail]


def changes(project, table):
    """A Change for every file that the table names, two where the picture depends on the button that confirms"""
    root, work, lib = project.path("romfs"), collections.defaultdict(list), library(project.path("buttons").parent)
    if not lib:
        raise Mistake("the archives cannot be packed without a compiler")
    for kind, entries in table.items():
        if kind not in KEYS:
            raise Mistake(f"there is no [[{kind}]]")
        for entry in entries:
            needed, possible = KEYS[kind]
            if unknown := entry.keys() - {*needed, *possible, "inside"}:
                raise Mistake(f"[[{kind}]] has no {', '.join(sorted(unknown))}")
            if missing := [key for key in needed if key not in entry]:
                raise Mistake(f"[[{kind}]] needs {', '.join(missing)}")
            for pattern in [entry["files"]] if isinstance(entry["files"], str) else entry["files"]:
                files = sorted(root.glob(pattern))
                if not files:
                    raise Mistake(f"the RomFS has no {pattern}")
                for file in files:
                    work[file].append((kind, entry))
    used = {}
    for file, all_ in sorted(work.items()):
        packed = file.read_bytes()
        entries, deep = ([e for e in all_ if ("inside" in e[1]) == k] for k in (False, True))
        if deep:
            if entries or packed[:4] != b"SARC":
                raise Mistake(f"{file.relative_to(root).as_posix()}: `inside` is for archives in a SARC that is not packed "
                              "itself, and for all entries of the file or none")
            made = []
            for signs in SIGNS:
                shown = []
                try:
                    made.append((within(packed, deep, signs, shown, lib, used), shown))
                except Mistake as e:
                    raise Mistake(f"{file.relative_to(root).as_posix()}: {e}") from None
            same = made[0][0] == made[1][0]
            for when, (pieces, shown) in enumerate(made[:1] if same else made, 0 if same else 1):
                yield Change(file.relative_to(root).as_posix(), when, packed, pieces, shown)
            continue
        plain = yaz0(packed, lib) if packed[:4] == b"Yaz0" else packed
        made = []
        for signs in SIGNS:
            b, shown = bytearray(plain), []
            for kind, entry in entries:
                try:
                    apply(b, kind, entry, signs, shown)
                except (Mistake, ValueError, struct.error) as e:
                    raise Mistake(f"{file.relative_to(root).as_posix()}: {e}") from None
            made.append((bytes(b), shown))
        same = made[0][0] == made[1][0]
        for when, (b, shown) in enumerate(made[:1] if same else made, 0 if same else 1):
            pieces = yaz0_change(packed, b, lib) if packed is not plain else differences(packed, b)
            change = Change(file.relative_to(root).as_posix(), when, packed, pieces, shown)
            if packed is not plain and yaz0(change.new(), lib) != b:
                raise Mistake(f"{change.path} was not packed as it should be")
            yield change
    for kind, entries in table.items():
        for entry in entries:
            if "inside" in entry and id(entry) not in used:
                raise Mistake(f"[[{kind}]]: none of {entry['files']} has {entry.get('name', 'its icons')} in {entry['inside']}")
