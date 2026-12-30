"""What the instructions of a program say about its textures, images and vertex attributes, and which features it uses.

A program names a texture by the place of its handle in the uniform buffer c[2] (in words, bits 36-48), and nearly every
instruction also says of which type it is: that is as certain as the program itself. Only two do not: a size query (TXQ)
says nothing, and a fetch from a 1D texture (TLD, TLDS) may be from a buffer. The translator asks about just those.
Image loads and stores that convert (SULD.P, SUST.P) do not say the format, which is the bound image's. The components
of a vertex attribute are loaded as they are; that they are integers shows in what is done with them first.

Instructions are 64 bits; every fourth, from the first on, holds the scheduling of the next three. The encodings are
those of Ryujinx's shader decoder (MIT), which the translator is made of.
"""
import collections
from typing import NamedTuple

import numpy as np

from shaders.keys import C1_OFFSET, C2_LAYOUT

HEADER = 0x80                               # graphics: program data before the first instruction
ATTRIBUTES = 0x80                           # where attribute 0 is among a vertex shader's inputs, 16 bytes each
DIM = ("1d", "1darray", "2d", "2darray", "3d", None, "cube", "cubearray")
TEXS = ("1d",) + ("2d",) * 6 + ("2darray",) * 3 + ("3d",) * 2 + ("cube",) * 4
TLDS = {0: "1d", 1: "1d", 2: "2d", 4: "2d", 5: "2d", 6: "2dms", 7: "3d", 8: "2darray", 12: "2d"}
IMAGE = ("1d", "buffer", "1darray", "2d", "2darray", "3d", None, None)


def pattern(text):
    """(bits that count, their value) of the first digits of an instruction"""
    text = text.ljust(64, "x")
    return int(text.translate({120: 48, 48: 49}), 2), int(text.replace("x", "0"), 2)


# name: (encoding, where its type is)
TEXTURES = {
    "TEX": ("11000", "dim"), "TLD4": ("110010", "dim"), "TEXS": ("1101x00", "texs"), "TLDS": ("1101x01", "tlds"),
    "TLD4S": ("11011111x0", "2d"), "TLD": ("11011100", "tld"), "TXD": ("1101111000", "dim"),
    "TMML": ("1101111101011", "dim"), "TXQ": ("1101111101001", None), "TXA": ("1101111101000", None),
}
IMAGES = {"SULD.D": "1110101100011", "SULD.P": "1110101100001", "SUST.D": "1110101100111", "SUST.P": "1110101100101",
          "SUATOM": "11101010x0", "SUCAS": "1110101x1"}
CONVERTS = ("SULD.P", "SUST.P")             # these need the format of the image
FEATURES = {
    "bindless textures": ("1101111010", "11011101", "1101111011xxxxxxxxxxxxx0", "1101111101100", "1101111001",
                          "1101111101010"),
    "bindless images": ("1110101100010", "1110101100000", "1110101100110", "1110101100100", "1110101001110",
                        "1110101110", "1110101011010"),
    "storage buffers": ("1110111011010", "1110111011011", "11101101", "111011101111"),
    "shared memory": ("1110111101001", "1110111101011", "11101100", "111011100"),
    "local memory": ("1110111101000", "1110111101010"),
    "votes": ("0101000011011", "0101000011100"),
    "lane shuffles": ("1110111100010",),
    "quad swizzles": ("0101000011111",),
    "barriers": ("1111000010101",),
    "indirect branches": ("111000100101",),
    "discards": ("111000110011",),
    "vertex output": ("1111101111100", "1111011x11100", "1110101111100"),
    "indirect attributes": ("1110111110100",),
}
ALD = pattern("1110111111011")
INTEGER = [pattern(p) for p in (
    "0101101100", "010100010", "0100111", "0011011x00",                                      # XMAD
    "0101110000011", "0100110000011", "0011100x00011", "0101110001001", "0100110001001", "0011100x01001",  # ISCADD, SHL
    "0101110000010", "0100110000010", "0011100x00010", "0101110010111", "0100110010111", "0011100x10111")]  # IADD, I2F
THREE = (0b0101101, 0b0100100, 0b0101000, 0b0011001)   # first bits of those with a third operand


class Facts(NamedTuple):
    textures: dict                          # slot: set of types; in it None: asked for its size, "1d?": 1D or a buffer
    images: dict                            # slot: set of (type, instruction)
    elsewhere: int                          # texture and image instructions whose handle is not where c[2] has them
    integers: frozenset                     # vertex attributes: locations
    features: dict                          # name: instructions


def instructions(stage):
    """The instructions of an nvn.Stage, without the scheduling"""
    start = 0 if stage.stage == "cs" else HEADER
    end = int.from_bytes(stage.control[C1_OFFSET:C1_OFFSET + 4], "little")
    w = np.frombuffer(stage.code, "<u8", max(end - start, 0) // 8, start)
    return w[np.arange(len(w)) % 4 != 0]


def integers(code):
    """The locations whose components all go into an integer instruction first"""
    code, first = code.tolist(), collections.defaultdict(set)
    for i, w in enumerate(code):
        if w & ALD[0] != ALD[1] or w >> 32 & 1:
            continue
        for k in range((w >> 47 & 3) + 1):
            at, r = (w >> 20 & 0x7ff) + 4 * k - ATTRIBUTES >> 4, (w & 255) + k
            for x in code[i + 1:i + 200] if 0 <= at < 16 else ():
                if x >> 8 & 255 == r or x >> 20 & 255 == r and x >> 60 == 5 or x >> 39 & 255 == r and x >> 57 in THREE:
                    first[at].add(any(x & mask == value for mask, value in INTEGER))
                    break
                if x & 255 == r:
                    break
    return frozenset(at for at, kinds in first.items() if kinds == {True})


def scan(stage, c2_layout=C2_LAYOUT):
    code = instructions(stage)
    combined, images, separate, samplers = c2_layout
    textures, bound, features = collections.defaultdict(set), collections.defaultdict(set), collections.Counter()
    elsewhere = 0

    def of(*texts):
        found = np.zeros(len(code), bool)
        for mask, value in map(pattern, texts):
            found |= (code & np.uint64(mask)) == np.uint64(value)
        return code[found].tolist()

    def slot(w, *ranges):
        at = (w >> 36 & 0x1fff) * 4
        return next(((at - start) // 8 for start, end in ranges if start <= at < end and not (at - start) & 7), None)

    for name, (text, where) in TEXTURES.items():
        for w in of(text):
            short, s = w >> 53 & 15, slot(w, (combined, images), (separate, samplers))
            kind = {"dim": DIM[w >> 28 & 7], "tld": DIM[w >> 28 & 7], "texs": TEXS[short], "tlds": TLDS.get(short),
                    "2d": "2d", None: None}[where]
            if where == "tlds" and not short or where == "tld" and kind == "1d" and not w >> 55 & 1:
                kind = "1d?"
            elif where == "tld" and w >> 50 & 1:
                kind = {"2d": "2dms", "2darray": "2dmsarray"}.get(kind)
            if s is None:
                elsewhere += 1
            else:
                textures[s].add(kind)
    unbound = set(of(*FEATURES["bindless images"]))
    for name, text in IMAGES.items():
        for w in (w for w in of(text) if w not in unbound):   # (SUCAS has the first bits of two of them)
            s = slot(w, (images, separate))
            if s is None:
                elsewhere += 1
            else:
                bound[s].add((IMAGE[w >> 33 & 7], name))
            features["image " + ("loads" if "LD" in name else "stores" if "ST" in name else "atomics")] += 1
    for name, texts in FEATURES.items():
        features[name] = len(of(*texts))
    return Facts(dict(textures), dict(bound), elsewhere, integers(code) if stage.stage == "vs" else frozenset(),
                 {k: n for k, n in features.items() if n})
