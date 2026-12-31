"""PlayStation 4 buttons as pictures, drawn with PromptFont (Yukari Hafner, SIL Open Font License 1.1,
PROMPTFONT-LICENSE.txt beside this file).

  mask(name, w, h)               a button as fonts have them: 255 where it is, 0 around it and in its letter
  badge(name, w, h, hollow)      (light, opacity): a button as a plate with a rim, for textures that the game tints itself
  picture(w, h, what, back, ..)  a drawing in place of a whole picture of the game
"""
import functools
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

FONT = Path(__file__).with_name("promptfont.ttf")
SS = 8                                                      # drawing scale, for smooth edges
DARK, LIGHT, MID = (30, 32, 38), (236, 239, 243), (62, 66, 76)
SIGNS = {"cross": (0x21E3, (138, 184, 240)), "circle": (0x21E2, (255, 108, 108)), "square": (0x21E0, (240, 142, 222)),
         "triangle": (0x21E1, (72, 226, 164))}


@functools.lru_cache(64)
def font(size):
    return ImageFont.truetype(str(FONT), size)


def text(string, w, h, stretch=False):
    """A text as large as fits into w x h (stretch: filling it), centred, as a mask"""
    l, t, r, b = font(400).getbbox(string)
    k = h / (b - t) if stretch else min(w / (r - l), h / (b - t))
    f = font(max(1, int(400 * k)))
    l, t, r, b = f.getbbox(string)
    m = Image.new("L", (r - l, b - t), 0)
    ImageDraw.Draw(m).text((-l, -t), string, font=f, fill=255)
    if stretch:
        return m.resize((max(1, int(w)), max(1, int(h))), Image.LANCZOS)
    out = Image.new("L", (max(1, int(w)), max(1, int(h))), 0)
    out.paste(m, ((out.width - m.width) // 2, (out.height - m.height) // 2))
    return out


def bolder(m, by):
    """The mask grown by so many pixels all around, one at a time: a filter as wide as all of them takes far longer"""
    for _ in range(int(by)):
        m = m.filter(ImageFilter.MaxFilter(3))
    return m


class Mask:
    """A mask drawn SS times as large, in the coordinates of the finished one"""

    def __init__(self, w, h):
        self.w, self.h, self.im = w, h, Image.new("L", (w * SS, h * SS), 0)
        self.d = ImageDraw.Draw(self.im)

    def box(self, x0, y0, x1, y1, radius=0, fill=255):
        self.d.rounded_rectangle((x0 * SS, y0 * SS, x1 * SS - 1, y1 * SS - 1), radius * SS, fill)

    def disc(self, x, y, r, fill=255):
        self.d.ellipse(((x - r) * SS, (y - r) * SS, (x + r) * SS - 1, (y + r) * SS - 1), fill)

    def shape(self, points, fill=255):
        self.d.polygon([(x * SS, y * SS) for x, y in points], fill)

    def text(self, string, x0, y0, x1, y1, fill=255, stretch=False, bold=0):
        m = text(string, (x1 - x0) * SS, (y1 - y0) * SS, stretch)
        self.im.paste(fill, (round(x0 * SS), round(y0 * SS)), bolder(m, bold * SS))

    def done(self):
        return self.im.resize((self.w, self.h), Image.BOX)


def sign(name, size):
    """The sign of a face button as a mask: what the disc of its PromptFont glyph leaves open, a little bolder"""
    m = text(chr(SIGNS[name][0]), size, size)
    disc = Image.new("L", m.size, 0)
    ImageDraw.Draw(disc).ellipse((size * 0.17, size * 0.17, size * 0.83, size * 0.83), 255)
    return bolder(ImageChops.darker(ImageChops.invert(m), disc), size * 0.012)


def face(m, name):
    r = min(m.w, m.h) / 2
    m.disc(m.w / 2, m.h / 2, r)
    s = sign(name, int(2.3 * r * SS))
    m.im.paste(0, ((m.im.width - s.width) // 2, (m.im.height - s.height) // 2), s)


def shoulder(m, name):
    """L1, R1 flat, L2, R2 higher: the outer corner round, more so on the trigger"""
    m.box(0, 0, m.w, m.h, m.w * 0.05)
    around = Image.new("L", m.im.size, 255)
    ImageDraw.Draw(around).rounded_rectangle((0, 0, *(v - 1 for v in m.im.size)), m.im.width *
                                             (0.24 if name[1] == "1" else 0.44), 0,
                                             corners=(name[0] == "L", name[0] == "R", False, False))
    m.im.paste(0, (0, 0), around)
    m.text(name, m.w * 0.13, m.h * 0.24, m.w * 0.87, m.h * 0.84, 0)


def stick(m, name):
    """L3, R3: an arrow down onto the stick from above"""
    r = m.w / 2
    m.disc(r, m.h - r, r)
    m.disc(r, m.h - r, r * 0.86, 0)
    m.disc(r, m.h - r, r * 0.74)
    k = r * 0.5
    m.text(name, r - k * 1.1, m.h - r - k * 0.6, r + k * 1.1, m.h - r + k, 0)
    for grow, fill in ((m.w * 0.05, 0), (0, 255)):          # (the arrow with a gap around it)
        a, t, top = m.w * 0.23 + grow * 1.6, m.h * 0.36 + grow, m.h * 0.17
        m.shape(((r - a, top - grow / 2), (r + a, top - grow / 2), (r, t)), fill)
        m.box(r - m.w * 0.1 - grow, 0, r + m.w * 0.1 + grow, top, 0, fill)


def way(m, name):
    """A direction of the D-pad: the cross, the arm that is pressed filled"""
    code = {"up": 0x219F, "down": 0x21A1, "left": 0x219E, "right": 0x21A0}[name]
    m.text(chr(code), 0, 0, m.w, m.h, bold=m.w * 0.008)


def options(m, name):
    """OPTIONS in two lines unless there is much room: games show it 18 pixels wide, where a "+" was"""
    if name == "options" and m.w < 1.6 * m.h:
        m.box(0, m.h * 0.04, m.w, m.h * 0.96, m.h * 0.2)
        m.text("OPTI", m.w * 0.1, m.h * 0.16, m.w * 0.9, m.h * 0.47, 0, True)
        m.text("ONS", m.w * 0.14, m.h * 0.54, m.w * 0.86, m.h * 0.85, 0, True)
        return
    m.box(0, m.h * 0.2, m.w, m.h * 0.8, m.h * 0.3)
    m.text(name.upper(), m.w * 0.1, m.h * 0.36, m.w * 0.9, m.h * 0.64, 0, True)


def touchpad(m, name):
    """The touchpad with an arrow: it is pressed"""
    m.box(0, m.h * 0.1, m.w, m.h * 0.9, m.h * 0.13)
    m.box(m.w * 0.07, m.h * 0.2, m.w * 0.93, m.h * 0.25, 0, 0)
    m.text(chr(0x2193), 0, m.h * 0.34, m.w, m.h * 0.82, 0, bold=m.h * 0.01)


def home(m, name):
    r = min(m.w, m.h) / 2
    m.disc(m.w / 2, m.h / 2, r)
    m.text(chr(0xE000), m.w / 2 - r * 0.66, m.h / 2 - r * 0.62, m.w / 2 + r * 0.6, m.h / 2 + r * 0.58, 0)


def controller(m, name):
    m.text(chr(0x243C), 0, 0, m.w, m.h)


BUTTONS = {**dict.fromkeys(SIGNS, face), **dict.fromkeys(("L1", "R1", "L2", "R2"), shoulder),
           **dict.fromkeys(("L3", "R3"), stick), **dict.fromkeys(("up", "down", "left", "right"), way),
           **dict.fromkeys(("options", "share"), options), "touchpad": touchpad, "home": home, "controller": controller}


@functools.lru_cache(None)
def mask(name, w, h):
    m = Mask(w, h)
    BUTTONS[name](m, name)
    return m.done()


@functools.lru_cache(None)
def badge(name, w, h, hollow=False):
    """The button as large as w x h allow: a dark plate with a light rim and its sign or name in light (hollow: no plate).
    Two masks: how light, and how much is covered; around it lies a faint shadow"""
    plate, sign_ = Mask(w, h), Mask(w, h)
    x, y, r = w / 2, h / 2, min(w, h) / 2 - 1
    rim = max(1.6, r * 0.13)
    if name in SIGNS:
        plate.disc(x, y, r)
        s = sign(name, int(1.95 * r * SS))
        sign_.im.paste(s, ((sign_.im.width - s.width) // 2, (sign_.im.height - s.height) // 2))
    elif name == "controller":
        plate.im.paste(mask(name, w * SS, h * SS))
    else:
        long = name in ("options", "share", "touchpad")
        across, down = (w - 2, min(h - 2, (w - 2) * 0.5)) if long else (w - 2, min(h - 2, w * 0.9))
        if long:                                            # (a long word: more room for it)
            rim = max(1.2, r * 0.07)
        x0, y0 = x - across / 2, y - down / 2
        plate.box(x0, y0, x0 + across, y0 + down, down * (0.32 if long else 0.14))
        if not long:                                        # (the outer corner round, more so on the trigger)
            round_ = down * (0.32 if name[1] == "1" else 0.5)
            corner = Image.new("L", plate.im.size, 0)
            ImageDraw.Draw(corner).rounded_rectangle(
                [v * SS for v in (x0, y0, x0 + across, y0 + down)], round_ * SS, 255,
                corners=(name[0] == "L", name[0] == "R", False, False))
            plate.im = ImageChops.darker(plate.im, corner)
        k = rim * (1.7 if long else 2.1)
        above = down * 0.27 if name in ("options", "share") else k * 1.15
        k = down * 0.17 if name in ("options", "share") else k
        sign_.text(chr(0x2193) if name == "touchpad" else name.upper(), x0 + k, y0 + above, x0 + across - k,
                   y0 + down - above, stretch=long and name != "touchpad")
    inner = ImageChops.invert(bolder(ImageChops.invert(plate.im), rim * SS))
    ink = ImageChops.lighter(ImageChops.subtract(plate.im, inner), sign_.im)
    if name == "controller":
        ink = plate.im
    covered = ink if hollow else plate.im
    shadow = bolder(covered, SS).filter(ImageFilter.GaussianBlur(SS * 0.8)).point(lambda v: v * 2 // 5)
    size = (w, h)
    return ink.resize(size, Image.BOX), ImageChops.lighter(covered, shadow).resize(size, Image.BOX)


# ---------------------------------------------------------------- pictures in colour
def curve(points, n=14):
    """A closed smooth line through the points (Catmull-Rom)"""
    out = []
    for i in range(len(points)):
        a, b, c, d = (points[(i + k - 1) % len(points)] for k in range(4))
        for s in range(n):
            t = s / n
            out.append(tuple(0.5 * (2 * q + (r - p) * t + (2 * p - 5 * q + 4 * r - s_) * t * t +
                                    (3 * q - p - 3 * r + s_) * t ** 3) for p, q, r, s_ in zip(a, b, c, d)))
    return out


# The right half of the DualShock 4 seen from the front, its middle at x = 0, 200 wide and 124 high
OUTLINE = ((0, 6), (30, 6), (52, 4), (72, 8), (84, 20), (93, 52), (99, 90), (96, 113), (84, 121), (72, 112), (60, 90),
           (50, 80), (30, 78), (0, 78))


def pad(im, x, y, k, press=()):
    """The controller, its middle at x and k times 200 wide, from y down; `press`: what lights up"""
    m = Image.new("L", im.size, 0)
    d = ImageDraw.Draw(m)

    def put(colour):
        where = m.getbbox()
        im.paste(colour, where, m.crop(where))
        d.rectangle(where, 0)

    def at(px, py):
        return x + px * k, y + py * k

    def box(x0, y0, x1, y1, r, colour, line=0):
        d.rounded_rectangle((*at(x0, y0), *at(x1, y1)), r * k, 255)
        if line:
            d.rounded_rectangle((*at(x0 + line, y0 + line), *at(x1 - line, y1 - line)), max(0, r - line) * k, 0)
        put(colour)

    def disc(px, py, r, colour):
        d.ellipse((*at(px - r, py - r), *at(px + r, py + r)), 255)
        put(colour)

    def write(string, px, py, w, h, colour):
        t = text(string, w * k, h * k)
        im.paste(colour, tuple(round(v) for v in at(px - w / 2, py - h / 2)), t)

    lit = {b: (255, 196, 60) for b in press}
    for s, one, two in ((-1, "L1", "L2"), (1, "R1", "R2")):
        a, b = sorted((s * 50, s * 80))
        box(a + 2, -9, b - 2, 12, 5, lit.get(two, (52, 55, 63)))
        box(a - 1, -1, b + 1, 16, 5, lit.get(one, (74, 78, 88)))
    half = [at(*p) for p in curve([*OUTLINE, *((-a, b) for a, b in OUTLINE[-2:0:-1])])]
    d.polygon(half, 255)
    put(DARK)
    box(-29, 8, 29, 40, 4, lit.get("touchpad", MID))
    box(-29, 8, 29, 40, 4, (90, 150, 240), 0.8)
    for name, px in (("share", -35), ("options", 35)):
        box(px - 2, 14, px + 2, 24, 2, lit.get(name, (150, 155, 166)))
    write("SHARE", -37, 10.5, 11, 2.6, (170, 175, 186))
    write("OPTIONS", 37, 10.5, 13, 2.6, (170, 175, 186))
    for px, name in ((-28, "L3"), (28, "R3")):
        disc(px, 62, 14.5, (18, 19, 23))
        disc(px, 62, 12, lit.get(name, (92, 97, 108)))
        disc(px, 62, 8.6, tuple(v * 4 // 5 for v in lit.get(name, (92, 97, 108))))
        write(name, px, 62, 10, 6, (18, 19, 23) if name in lit else LIGHT)
    disc(0, 62, 4, lit.get("home", MID))
    disc(-61, 38, 19.5, (24, 26, 31))
    for name, dx, dy in (("up", 0, -1), ("down", 0, 1), ("left", -1, 0), ("right", 1, 0)):
        cx, cy = -61 + dx * 10.5, 38 + dy * 10.5
        box(cx - 4.6 - abs(dx) * 1.4, cy - 4.6 - abs(dy) * 1.4, cx + 4.6 + abs(dx) * 1.4, cy + 4.6 + abs(dy) * 1.4, 1.6,
            lit.get(name, (104, 109, 120)))
    disc(61, 38, 21.5, (24, 26, 31))
    for name, dx, dy in (("triangle", 0, -1), ("cross", 0, 1), ("square", -1, 0), ("circle", 1, 0)):
        cx, cy = 61 + dx * 13, 38 + dy * 13
        disc(cx, cy, 6.9, lit.get(name, MID))
        g = sign(name, int(16.4 * k))
        im.paste(SIGNS[name][1], tuple(round(v - g.width / 2) for v in at(cx, cy)), g)


def background(w, h, colours):
    """From top to bottom through the colours, evenly"""
    im = Image.new("RGB", (1, h))
    for y in range(h):
        at = y / max(1, h - 1) * (len(colours) - 1)
        i = min(int(at), len(colours) - 2) if len(colours) > 1 else 0
        a, b = colours[i], colours[min(i + 1, len(colours) - 1)]
        im.putpixel((0, y), tuple(round(p + (q - p) * (at - i)) for p, q in zip(a, b)))
    return im.resize((w, h), Image.NEAREST)


@functools.lru_cache(8)
def picture(w, h, what, back, colour, press, room, middle=0.5):
    """what: "pad", or a list of buttons to stand side by side. back: colours from top to bottom, none: a picture with
    opacity (RGBA) that shows what is behind it. press: what the pad shows lit up. room: the part of the picture it
    takes; middle: how far down it stands"""
    if not back:                                            # what shows through is what black and white do not agree on
        black, white = (picture(w, h, what, ((v,) * 3,), colour, press, room, middle) for v in (0, 255))
        through = ImageChops.difference(black, white).convert("L")
        plain = Image.composite(Image.new("RGB", (w, h), DARK if what == "pad" else colour), black, through.point(
            lambda v: 255 if v else 0))                     # (its edge has the colour of the thing, not that of a back)
        return Image.merge("RGBA", (*plain.split(), ImageChops.invert(through)))
    im = background(w, h, back).resize((w * 4, h * 4), Image.NEAREST)
    if what == "pad":
        k = min(w * room / 200, h * room / 134)
        pad(im, w * 2, (h * middle - 58 * k) * 4, k * 4, press)
    else:
        size = min(round(h * room), round(w * room / len(what)))
        for i, name in enumerate(what):
            m = mask(name, size * 4, size * 4)
            im.paste(colour, (round(w * 4 * (i + 0.5) / len(what)) - size * 2, round(h * middle * 4) - size * 2), m)
    return im.resize((w, h), Image.BOX)
