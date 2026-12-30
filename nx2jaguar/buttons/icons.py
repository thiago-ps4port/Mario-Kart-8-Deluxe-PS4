"""Buttons as pictures in colour, for games that show each one with a small texture of its own: the face buttons as a dark
disc with the sign in its colour, the others white, all with a thin dark edge, so that they read on any background.

  icon(name, w, h)      the picture, an array as pixels.py has it. The names, where L stands for the left stick:

  cross circle square triangle   L1 R1 L2 R2   L3 R3   options share touchpad home controller   up down left right
  "L" "L up" "L left right" "L up down" ... and the same with R     dpad  "dpad up down"  "dpad left right"
"""
import functools

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

from . import draw

WHITE, DARK, RIM = (255, 255, 255), (22, 24, 30), draw.LIGHT
WAYS = {"up", "down", "left", "right"}


class Icon:
    """A drawing of 32 x 32 units, k pixels each"""

    def __init__(self, k):
        self.k, self.im = k, Image.new("RGBA", (32 * k, 32 * k))

    def put(self, mask, x, y, colour):
        self.im.paste((*colour, 255), (round(x * self.k), round(y * self.k)), mask)

    def shape(self, colour, *drawn):
        """drawn: (a method of ImageDraw, its places in units, what else it takes)"""
        m = Image.new("L", self.im.size, 0)
        d = ImageDraw.Draw(m)
        for method, places, more in drawn:
            getattr(d, method)([(x * self.k, y * self.k) for x, y in places], fill=255, **more)
        self.put(m, 0, 0, colour)

    def disc(self, x, y, r, colour):
        self.shape(colour, ("ellipse", ((x - r, y - r), (x + r, y + r)), {}))

    def bar(self, x0, y0, x1, y1, r, colour):
        self.shape(colour, self.rounded(x0, y0, x1, y1, r))

    def rounded(self, x0, y0, x1, y1, r):
        one = 1 / self.k                                    # (ImageDraw draws the last pixel too)
        return "rounded_rectangle", ((x0, y0), (x1 - one, y1 - one)), {"radius": r * self.k}

    def text(self, string, x0, y0, x1, y1, colour, stretch=False):
        self.put(draw.text(string, (x1 - x0) * self.k, (y1 - y0) * self.k, stretch), x0, y0, colour)

    def edge(self, wide=0.75):
        """A thin dark edge around all that is drawn"""
        a = draw.bolder(self.im.getchannel("A"), wide * self.k)
        under = Image.new("RGBA", self.im.size, DARK)
        under.putalpha(a.filter(ImageFilter.GaussianBlur(self.k * 0.15)))
        under.alpha_composite(self.im)
        self.im = under


def face(p, name):
    p.disc(16, 16, 15.9, RIM)
    p.disc(16, 16, 13.7, DARK)
    p.put(draw.sign(name, 40 * p.k), -4, -4, draw.SIGNS[name][1])


def shoulder(p, name):
    """L1, R1: a flat bar. L2, R2: straight on top, round below"""
    if name[1] == "1":
        p.bar(1, 5, 31, 27, 5, WHITE)
        p.text(name, 4.5, 9, 27.5, 23, DARK)
    else:
        p.shape(WHITE, p.rounded(1, 1, 31, 31, 11), p.rounded(1, 1, 31, 20, 3))
        p.text(name, 4.5, 8, 27.5, 22, DARK)
    p.edge()


def small(p, name):
    """OPTIONS, SHARE: the word above the button"""
    p.text(name.upper(), 0.5, 1, 31.5, 9.5, WHITE, True)
    p.bar(11.5, 12, 20.5, 31, 4.5, WHITE)
    p.edge()


def touchpad(p, name):
    p.bar(1, 5, 31, 28, 4, WHITE)
    p.shape(DARK, ("rectangle", ((3.6, 9), (28.4, 10.6)), {}))
    p.text(chr(0x2193), 10.5, 12.2, 21.5, 26, DARK)
    p.edge()


def ring(p, x, y, r, letter):
    for less, colour in ((0, WHITE), (1.6, DARK), (3.1, WHITE)):
        p.disc(x, y, r - less, colour)
    k = r * 0.46
    p.text(letter, x - k, y - k, x + k, y + k, DARK)


def pressed(p, name):
    """L3, R3: an arrow down onto the stick from above"""
    ring(p, 16, 20, 11, name[0])
    p.edge()
    arrow = Icon(p.k)
    arrow.text(chr(0x2193), 9, 0.8, 23, 12.6, WHITE)
    arrow.edge(1.2)
    p.im.alpha_composite(arrow.im)


def stick(p, name):
    """The stick with an arrow for each way it is moved"""
    letter, *ways = name.split()
    if not ways:
        ring(p, 16, 16, 15, letter)
        p.edge()
        return
    (x0, y0), (x1, y1) = ((6.6 if w in ways else 0.8 for w in pair) for pair in (("left", "up"), ("right", "down")))
    x1, y1 = 32 - x1, 32 - y1                               # what the arrows leave
    r = min(x1 - x0, y1 - y0) / 2
    x = 16 if ("left" in ways) == ("right" in ways) else x0 + r if "left" in ways else x1 - r
    y = 16 if ("up" in ways) == ("down" in ways) else y0 + r if "up" in ways else y1 - r
    ring(p, x, y, r, letter)
    for dx, dy, way in ((-1, 0, "left"), (1, 0, "right"), (0, -1, "up"), (0, 1, "down")):
        if way in ways:                                     # (5.2 long, 12.8 wide, its point 0.8 from the edge)
            tip = (16 + 15.2 * dx if dx else x, 16 + 15.2 * dy if dy else y)
            foot = tip[0] - 5.2 * dx, tip[1] - 5.2 * dy
            p.shape(WHITE, ("polygon", (tip, *((foot[0] + s * dy, foot[1] + s * dx) for s in (6.4, -6.4))), {}))
    p.edge(0.6)


def glyph(code, x=0.9, y=0.9, edge=0.75):
    """A sign of PromptFont as it is, so far from the picture's edges"""
    def drawn(p, name):
        p.text(chr(code), x, y, 32 - x, 32 - y, WHITE)
        p.edge(edge)
    return drawn


ICONS = {**dict.fromkeys(draw.SIGNS, face), **dict.fromkeys(("L1", "R1", "L2", "R2"), shoulder),
         **dict.fromkeys(("L3", "R3"), pressed), **dict.fromkeys(("options", "share"), small), "touchpad": touchpad,
         "home": glyph(0xE000), "controller": glyph(0x243C, 1.5, 5, 0.5),
         "up": glyph(0x219F), "down": glyph(0x21A1), "left": glyph(0x219E), "right": glyph(0x21A0),
         "dpad": glyph(0x21CE), "dpad up down": glyph(0x21A3), "dpad left right": glyph(0x21A2)}


def drawing(name):
    """What draws the icon of that name; None: there is none"""
    first, *ways = name.split() or [""]
    return ICONS.get(name) or (stick if first in ("L", "R") and WAYS.issuperset(ways) else None)


@functools.lru_cache(None)
def icon(name, w, h):
    side = min(w, h)
    p = Icon(max(16, -(-side // 8)))                        # (at least four pixels for each of the finished picture)
    drawing(name)(p, name)
    # made small with the colours weighted by their opacity, so that no dark or light fringe appears
    im, out = p.im.convert("RGBa").resize((side, side), Image.BOX).convert("RGBA"), Image.new("RGBA", (w, h))
    out.paste(im, ((w - side) // 2, (h - side) // 2))
    return bleed(np.asarray(out))


def bleed(im):
    """What is transparent takes the colour of what is next to it: the game's filter mixes them at the edges"""
    im, known = im.astype(int), im[:, :, 3] > 0
    while known.any() and not known.all():
        there = np.pad(np.dstack([im[:, :, :3], np.ones_like(known)]) * known[:, :, None], ((1, 1), (1, 1), (0, 0)))
        around = there[:-2, 1:-1] + there[2:, 1:-1] + there[1:-1, :-2] + there[1:-1, 2:]
        new = ~known & (around[:, :, 3] > 0)
        im[new, :3] = around[new, :3] // around[new, 3:]
        known |= new
    return im.astype(np.uint8)
