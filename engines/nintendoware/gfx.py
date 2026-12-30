"""The SDK's shader files (nn::gfx, nn::g3d), little endian: BNSH, a list of compiled programs, and BFSHA, which finds a
program of such a list by the options of a material.

  header         {8 bytes magic, u32 version, u16 byte order, u8 alignment, u8 address size, u32 name, u16 flags,
                 u16 first block, u32 relocations, u32 bytes}. Addresses are u64, from the start of the file
  string         u16 length, the characters, NUL
  dictionary     "_DIC", u32 entries, then entries + 1 nodes {u32 bit, u16 left, u16 right, u64 name}; the first is
                 empty

  BNSH           "BNSH"; at 0x60 "grsc" {.., +0x1c u32 variations, +0x20 their address}
  variation      0x40 bytes: +0x10 the program with binaries
  program        +8 per stage (vertex, tessellation control and evaluation, geometry, pixel, compute) its code, +0x78
                 its reflection
  code           +8 control section, +0x10 program data, +0x18 u32 bytes of the data, +0x1c u32 bytes of the section
  reflection     per stage, in the same order, 0x60 bytes: dictionaries of attributes, outputs, samplers, uniform
                 buffers, storage buffers; +0x28 u32 first slots of outputs, samplers, uniform and storage buffers;
                 +0x38 slots, i32[]; +0x40 u32[3] workgroup; +0x4c u32 first slot of images; +0x50 dictionary of images

  BFSHA          "FSHA    "; +0x48 the shading models, +0x50 their dictionary; +0x78 u16 how many
  shading model  0xe8 bytes: addresses and dictionaries of static options, dynamic options, attributes, samplers and
                 uniform blocks; +0x70 programs, +0x80 their keys, +0x98 the BNSH; from +0xd0 on the default program and
                 how many there are of each
  option         0x28 bytes: name, dictionary of its choices, values, u16 choices, u16 default, .., +0x1e u8 word and u8
                 shift, u32 mask of it in a key
  program        0x38 bytes: slots of the samplers (i32 per stage: vertex, geometry, pixel, compute), of the uniform
                 blocks and storage blocks, the variation; +0x28 u32 bits of the attributes it reads
"""
import struct
import sys
from typing import NamedTuple

from shaders import ShaderError

from . import nvn

U = struct.unpack_from
STAGES = ("vs", "tcs", "tes", "gs", "ps", "cs")


def text(b, o):
    if not o:
        return ""
    n, = U("<H", b, o)
    return sys.intern(b[o + 2:o + 2 + n].decode("utf-8", "replace"))


def dictionary(b, o):
    """The names of a dictionary in their order"""
    if not o:
        return []
    magic, n = U("<4sI", b, o)
    if magic not in (b"_DIC", bytes(4)) or n > 1 << 20:
        raise ShaderError("a damaged dictionary")
    return [text(b, U("<Q", b, o + 16 * i + 16)[0]) for i in range(1, n + 1)]


def header(b, magic):
    if b[:8] != magic or U("<H", b, 12)[0] != 0xfeff:
        raise ShaderError(f"no {magic.decode().strip(chr(0))} file, or a big endian one")
    return U("<I", b, 8)[0]


class Bnsh:
    """The BNSH that starts at a place of b"""

    def __init__(self, b, start=0):
        self.start, b = start, b[start:]
        self.version = header(b, b"BNSH\0\0\0\0")
        if b[0x60:0x64] != b"grsc":
            raise ShaderError("a BNSH without its shaders")
        self.b, self.seen = b, {}
        self.count, self.at = U("<IQ", b, 0x7c)

    def __len__(self):
        return self.count

    def names(self, reflection, i):
        """nvn.KINDS of a stage"""
        at = U("<Q", self.b, reflection + 8 * i)[0] if reflection else 0
        if not at:
            return ((),) * len(nvn.KINDS)
        inputs, outputs, samplers, uniforms, storages = U("<5Q", self.b, at)
        first = dict(zip(("outputs", "samplers", "uniforms", "storages"), U("<4I", self.b, at + 0x28)), attributes=0)
        slots, = U("<Q", self.b, at + 0x38)
        first["images"], images = U("<IQ", self.b, at + 0x4c)
        lists = dict(attributes=inputs, outputs=outputs, samplers=samplers, images=images, uniforms=uniforms,
                     storages=storages)
        out = []
        for kind in nvn.KINDS:
            n = dictionary(self.b, lists[kind])
            at = U(f"<{len(n)}i", self.b, slots + 4 * first[kind]) if n else ()
            out.append([(s, name) for s, name in zip(at, n) if s >= 0])
        return out

    def stages(self, i):
        """The stages of variation i as nvn.Stage; none when it was not compiled"""
        if not 0 <= i < self.count:
            raise ShaderError("a shader variation outside its file")
        if i not in self.seen:
            program, = U("<Q", self.b, self.at + 0x40 * i + 0x10)
            codes = U("<6Q", self.b, program + 8) if program else ()
            reflection = U("<Q", self.b, program + 0x78)[0] if program else 0
            self.seen[i] = [nvn.stage(self.b, *U("<2Q", self.b, c + 8), self.names(reflection, k), self.start)
                            for k, c in enumerate(codes) if c]
        return self.seen[i]


class Option(NamedTuple):
    name: str
    choices: list
    default: int
    word: int
    shift: int
    mask: int


class Model:
    """A shading model: .name, .static and .dynamic options, .attributes {name: location}, .samplers, .blocks, .bnsh"""

    def __init__(self, b, o):
        self.b, at = b, U("<20Q", b, o)
        self.name = text(b, at[0])
        self.default, statics, dynamics, self.count, words, more, attributes, samplers, blocks = \
            U("<i3H5B", b, o + 0xd0)
        self.static, self.dynamic = self._options(at[1], statics), self._options(at[3], dynamics)
        self.words = words + more
        self.attributes = {n: U("<b", b, at[5] + 2 * i + 1)[0] for i, n in enumerate(dictionary(b, at[6]))}
        self.samplers, self.blocks = dictionary(b, at[8]), dictionary(b, at[10])
        if (len(self.attributes), len(self.samplers), len(self.blocks)) != (attributes, samplers, blocks):
            raise ShaderError("a shading model of another layout")
        self.programs, self.keys, self.bnsh_at = at[14], at[16], at[19]
        self.bnsh = Bnsh(b, self.bnsh_at)

    def _options(self, o, n):
        out = []
        for i in range(o, o + 0x28 * n, 0x28):
            name, choices, _, count, default = U("<3Q2H", self.b, i)
            word, shift, mask = U("<2BI", self.b, i + 0x1e)
            out.append(Option(text(self.b, name), dictionary(self.b, choices), default, word, shift, mask))
            if len(out[-1].choices) != count & 0xff:
                raise ShaderError("a shader option of another layout")
        return out

    def key(self, i):
        return U(f"<{self.words}I", self.b, self.keys + 4 * self.words * i)

    def choices(self, i, options=None):
        """{option: choice} of program i"""
        k = self.key(i)
        return {o.name: o.choices[(k[o.word] & o.mask) >> o.shift] for o in options or self.static + self.dynamic}

    def variation(self, i):
        """The number in .bnsh of program i"""
        at, = U("<Q", self.b, self.programs + 0x38 * i + 0x18)
        return (at - self.bnsh_at - self.bnsh.at) // 0x40

    def reads(self, i):
        """The attributes that program i reads"""
        bits, = U("<I", self.b, self.programs + 0x38 * i + 0x28)
        return tuple(n for k, n in enumerate(self.attributes) if bits >> k & 1)

    def slots(self, i):
        """{sampler: its bindings in the vertex, geometry, pixel and compute stage} of program i"""
        at, = U("<Q", self.b, self.programs + 0x38 * i)
        return {n: U("<4i", self.b, at + 16 * k) for k, n in enumerate(self.samplers)}


class Bfsha:
    def __init__(self, b):
        self.version, self.b = header(b, b"FSHA    "), b
        if self.version >> 16 != 7:
            raise ShaderError(f"a BFSHA of version {self.version >> 16}; only 7 is known")
        self.name = text(b, U("<Q", b, 0x38)[0])
        at, names = U("<2Q", b, 0x48)
        self.models = [Model(b, at + 0xe8 * i) for i in range(U("<H", b, 0x78)[0])]
        if [m.name for m in self.models] != dictionary(b, names):
            raise ShaderError("a BFSHA of another layout")
