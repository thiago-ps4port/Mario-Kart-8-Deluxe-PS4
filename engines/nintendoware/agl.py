"""agl's compiled shader archives (.sharcb), little endian:

  header    "BAHS", u32 version 9, u32 bytes, u32 5, u32 0, u32 bytes of the names, u32 bytes of the code, u32 its start
  0x150     the names, NUL terminated; others give their offset here
  then      u32 bytes, u32 count, the binaries: {u32 bytes, u32 stage (0 vertex, 1 pixel, 2 geometry, 3 compute), u32 0,
            u32 bytes - 16}, and from there on {u32 program data, from the start of the code, u32 0, u32 bytes and i32
            place of the control section (binaries share them), u32 0, six lists {u32 count, u32 place, u32 0}: uniform
            blocks {name, 0, binding, bytes}, storage buffers {name, 0, binding, 0}, attributes {name, 0, location},
            uniforms {name, block, offset}, samplers {name, 0, binding}, images {name, 0, binding}}. Older games have
            four lists, without storage buffers and images; the header before the control section is that much shorter
  then      u32 bytes, u32 count, the programs: {u32 bytes, u32 bytes of the name, u32 bits of its stages, u32 first
            binary, name, u32 bytes, u32 count, options {u32 bytes, u32 bytes of the name, u32 choices, u32 default,
            name, choices}, ..}

A program has its stages' binaries for every combination of its options' choices, those of the last option next to each
other.
"""
import math
import struct
import sys
from typing import NamedTuple

from shaders import ShaderError

from . import nvn

U = struct.unpack_from
NAMES = 0x150
STAGES = ("vs", "ps", "gs", "cs")
LISTS = (("uniforms", 16), ("storages", 16), ("attributes", 12), (None, 12), ("samplers", 12), ("images", 12))
OLD_LISTS = (LISTS[0], *LISTS[2:5])          # of SDK 4
HEADER = 0x14 + 12 * len(LISTS)             # no control section of a binary of its own starts before the end of six lists


class Program(NamedTuple):
    name: str
    stages: tuple                           # of STAGES
    first: int                              # binary
    options: list                           # [(name, [choices], default)]

    @property
    def variations(self):
        return math.prod(len(c) for _, c, _ in self.options)

    def choices(self, i):
        """{option: choice} of variation i"""
        out = {}
        for name, c, _ in reversed(self.options):
            i, k = divmod(i, len(c))
            out[name] = c[k]
        return out


class Sharcb:
    def __init__(self, b):
        magic, self.version, size, _, _, names, _, self.code = U("<4s7I", b)
        if magic != b"BAHS" or self.version != 9 or size != len(b):
            raise ShaderError("no .sharcb of version 9")
        self.b, self.seen, at = b, {}, NAMES + names
        self.binaries, at = self._rows(at)
        rows, _ = self._rows(at)
        old = self.binaries and U("<i", b, self.binaries[0] + 16 + 12)[0] < HEADER
        self.lists = OLD_LISTS if old else LISTS
        self.programs = [self._program(o) for o in rows]
        if sum(len(p.stages) * p.variations for p in self.programs) != len(self.binaries):
            raise ShaderError("a .sharcb of another layout")

    def _rows(self, at):
        size, n = U("<2I", self.b, at)
        rows, o = [], at + 8
        for _ in range(n):
            rows.append(o)
            o += self._size(o)
        if o != at + size:
            raise ShaderError("a damaged .sharcb")
        return rows, o

    def _size(self, o):
        size, = U("<I", self.b, o)
        if size < 16:                       # (none is so small, and one of 0 bytes would never end)
            raise ShaderError("a damaged .sharcb")
        return size

    def _name(self, o):
        return sys.intern(self.b[o:self.b.index(b"\0", o)].decode("utf-8", "replace"))

    def _program(self, o):
        _, n, bits, first = U("<4I", self.b, o)
        at = o + 16 + n
        options, p = [], at + 8
        for _ in range(U("<I", self.b, at + 4)[0]):
            size, (m, count, default) = self._size(p), U("<3I", self.b, p + 4)
            values = self.b[p + 16 + m:p + size].split(b"\0")[:count]
            options.append((self._name(p + 16), [v.decode("utf-8", "replace") for v in values], default))
            p += size
        return Program(self._name(o + 16), tuple(s for i, s in enumerate(STAGES) if bits >> i & 1), first, options)

    def stage(self, i):
        """Binary i as nvn.Stage"""
        o = self.binaries[i] + 16
        kind = STAGES[U("<I", self.b, o - 12)[0]]
        code, _, _, control = U("<3Ii", self.b, o)
        lists = {k: [] for k in nvn.KINDS}
        for n, (what, size) in enumerate(self.lists):
            count, at, _ = U("<3I", self.b, o + 0x14 + 12 * n)
            for r in range(o + at, o + at + size * count, size) if what else ():
                name, _, binding = U("<IIi", self.b, r)
                if binding >= 0:            # (not gl_VertexID and its like)
                    lists[what].append((binding, self._name(NAMES + name)))
        key = o + control, code, repr(lists)
        if key not in self.seen:
            self.seen[key] = nvn.stage(self.b, o + control, self.code + code, lists.values())
        if self.seen[key].stage != kind:
            raise ShaderError("a .sharcb whose binaries are of other stages than it says")
        return self.seen[key]

    def stages(self, program, variation):
        n = len(program.stages)
        return [self.stage(program.first + n * variation + i) for i in range(n)]
