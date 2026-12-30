"""NintendoWare Vfx effect files (.ptcl) of version 0x16, little endian: blocks within blocks.

  file      "VFXB    ", u32 version << 16, .., +0x16 u16 first block
  block     char[4] kind, u32 bytes, then u32 places from the start of the block, ~0 for none: first child, next block,
            attributes, data; u32 0, u32 children
  "ESTA"    the emitter sets "ESET", with their emitters "EMTR", which may have emitters of their own
  "EMTR"    data +0x10 char[] name, +0x764 u32 the draw path, a number of the program's; +0x898 u8 1: it blends,
            +0x89e u8 how; +0x8c8 u64 the primitive its particles are, ~0 for none; +0x914 the emitter's variation in
            the graphics shaders, +0x918 in the compute shaders, +0x91c and +0x920 in the graphics shaders, for further
            passes; -1 for none
  "G3PR"    data: a BFRES of the primitives; its child "G3NT" says per model, in their order, {u64 the number emitters
            call it by, u32 bytes to the next one or 0, u32 bytes that follow: per name of PRIMITIVE its place among the
            attributes of the vertex buffer, then that of the second texture coordinates; 0xff for none}. With those the
            shader reads both pairs as one attribute of four channels
  "GRSN"    data: a BNSH of all graphics shaders; its child "GRSC", which it does not count, has the compute shaders
"""
import struct
from typing import NamedTuple

from shaders import ShaderError

from . import g3d
from .gfx import Bnsh

U = struct.unpack_from
NONE = 0xffffffff
PRIMITIVE = ("sysPosAttr", "sysNormalAttr", "sysTangentAttr", "sysVertexColor0Attr", "sysTexCoordAttr")


class Block(NamedTuple):
    at: int
    kind: bytes
    child: int
    data: int
    children: int


class Emitter(NamedTuple):
    set: str
    name: str
    graphics: tuple                         # variations: its own and those of further passes, -1 for none
    compute: int                            # variation, -1 for none
    path: int                               # the program's number of the way it is drawn
    blends: int
    blend: int                              # how, when it blends: 0 as something see-through, 1 adds light
    primitive: int                          # of Ptcl.primitives, or none of them


class Ptcl:
    """.graphics and .compute, two Bnsh or None; .emitters [Emitter]; .primitives {number: {attribute of the shaders:
    (VkFormat, offset, buffer)}}"""

    def __init__(self, b):
        self.version = U("<I", b, 8)[0] >> 16
        if b[:8] != b"VFXB    " or self.version != 0x16:
            raise ShaderError(f"no effect file of version 0x16, the only one known ({self.version:#x})")
        self.b, self.emitters = b, []
        top = {x.kind: x for x in self._blocks(U("<H", b, 0x16)[0])}
        shaders, sets = top.get(b"GRSN"), top.get(b"ESTA")
        compute = next(iter(self._blocks(shaders.child, 1)), None) if shaders and shaders.child else None
        self.graphics = Bnsh(b, shaders.data) if shaders else None
        self.compute = Bnsh(b, compute.data) if compute and compute.kind == b"GRSC" else None
        for s in self._blocks(sets.child, sets.children) if sets else ():
            self._emitters(self._name(s.data + 0x10), s)
        self.primitives = self._primitives(top[b"G3PR"]) if b"G3PR" in top else {}

    def _blocks(self, at, count=None):
        while count is None or count:
            kind, _, child, after, _, data, _, children = U("<4s7I", self.b, at)
            yield Block(at, kind, at + child if child != NONE else 0, at + data, children)
            if after == NONE:
                return
            if not after:
                raise ShaderError("a block that is followed by itself")
            at += after
            count = count and count - 1

    def _name(self, at):
        return self.b[at:self.b.index(b"\0", at)].decode("utf-8", "replace")

    def _emitters(self, name, block):
        for e in self._blocks(block.child, block.children) if block.children else ():
            if e.kind != b"EMTR":
                raise ShaderError("a block in an emitter set that is no emitter")
            own, compute, *more = U("<4i", self.b, e.data + 0x914)
            self.emitters.append(Emitter(name, self._name(e.data + 0x10), (own, *more), compute,
                                         *U("<I", self.b, e.data + 0x764), self.b[e.data + 0x898],
                                         self.b[e.data + 0x89e], *U("<Q", self.b, e.data + 0x8c8)))
            self._emitters(name, e)

    def _primitives(self, block):
        names = next(self._blocks(block.child, block.children), None) if block.children else None
        if not names or names.kind != b"G3NT":
            return {}
        out, at = {}, names.data
        for attributes in map(list, map(dict.items, g3d.primitives(self.b[block.data:]))):
            number, after, n = U("<Q2I", self.b, at)
            places = self.b[at + 16:at + 16 + n]
            out[number] = {name: attributes[i][1] for name, i in zip(PRIMITIVE, places) if i < len(attributes)}
            if places[5:6] < b"\xff" and PRIMITIVE[4] in out[number]:
                form, *where = out[number][PRIMITIVE[4]]
                out[number][PRIMITIVE[4]] = g3d.PAIRS.get(form, 0), *where
            at += after
        return out
