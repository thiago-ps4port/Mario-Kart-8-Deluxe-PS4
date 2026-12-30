"""Models (.bfres, nn::g3d version 0.8, little endian), as far as they say which shaders they are drawn with: the
options and textures of every material, and the vertex formats of the shapes that have it.

  "FRES    "  the header of gfx.py; +0x28 the models, 0x78 bytes each; +0xbc u16 how many
  "FMDL"      +0x10 name, +0x28 vertex buffers (0x60 bytes), +0x30 shapes (0x70), +0x40 materials (0xb8); +0x68 u16
              how many of each
  "FVTX"      +0x10 attributes {name, u8 type, u8 channels, u16 0, u16 place, u16 buffer}; +0x54 u8 how many
              (type and channels: FORMATS)
  "FSHP"      +0x10 name, +0x18 its vertex buffer, +0x5e u16 material, +0x66 u8 bones that move a vertex
  "FMAT"      +0x10 name, +0x18 render information {name, values, u16 count, u8 type (2: strings)}, +0x20 its
              dictionary, +0x28 shaders: archive, shading model, then values and dictionary of attributes {the shader's:
              the vertex buffer's}, samplers {the shader's: the material's} and options {name: choice}
"""
import struct
from typing import NamedTuple

from shaders import ShaderError

from .gfx import dictionary, header, text

U = struct.unpack_from
# nn::gfx::AttributeFormat as VkFormat: {channels: {type: format}}; the types are unorm, snorm, uint, sint and float
FORMATS = {channels: {kind + 1: first + step for kind, step in enumerate((0, 1, 4, 5, 6))} for channels, first in
           {2: 9, 9: 16, 0xb: 37, 0xe: 64, 0xa: 70, 0x12: 77, 0x15: 91}.items()} | \
          {channels: {3: first, 4: first + 1, 5: first + 2} for channels, first in
           {0x14: 98, 0x17: 101, 0x18: 104, 0x19: 107}.items()}
PAIRS = {FORMATS[two][kind]: form for two, four in ((9, 0xb), (0x12, 0x15), (0x17, 0x19))      # two channels: four
         for kind, form in FORMATS[four].items()}


class Attribute(NamedTuple):
    name: str                               # the shader's
    format: int                             # VkFormat, 0 for one that is not known
    offset: int
    buffer: int                             # its place among the vertex buffers of the shape


class Material(NamedTuple):
    name: str                               # model/material
    archive: str
    model: str                              # the shading model
    options: dict
    samplers: tuple                         # those of the shader the material has a texture for
    shapes: tuple                           # with this material: (bones per vertex, (Attribute, ...))
    render: dict                            # the game's own words about blending, depth and passes


def _strings(b, o, n):
    return [text(b, x) for x in U(f"<{n}Q", b, o)] if n else []


def _assigned(b, o):
    values, names = U("<2Q", b, o)
    names = dictionary(b, names)
    return dict(zip(names, _strings(b, values, len(names))))


def _render(b, o, names):
    out = {}
    for i, name in enumerate(dictionary(b, names)):
        _, values, n, kind = U("<2QHB", b, o + 0x18 * i)
        out[name] = _strings(b, values, n) if kind == 2 else \
            list(U(f"<{n}{'if'[kind == 1]}", b, values)) if n and kind < 2 else []
    return out


def vertices(b, at):
    """{name in the vertex buffer: (VkFormat, offset, buffer)} of an FVTX"""
    if b[at:at + 4] != b"FVTX":
        raise ShaderError("a vertex buffer of another layout")
    rows, = U("<Q", b, at + 0x10)
    return {text(b, n): (FORMATS.get(channels, {}).get(kind, 0), offset, buffer) for n, kind, channels, _, offset, buffer
            in (U("<Q2B3H", b, r) for r in range(rows, rows + 16 * b[at + 0x54], 16))}


def models(b):
    """Where the models start"""
    version = header(b, b"FRES    ")
    if version >> 16 != 8:
        raise ShaderError(f"a BFRES of version {version >> 16 & 0xff}.{version >> 8 & 0xff}; only 0.8 is known")
    first, = U("<Q", b, 0x28)
    out = range(first, first + 0x78 * U("<H", b, 0xbc)[0], 0x78)
    if any(b[m:m + 4] != b"FMDL" for m in out):
        raise ShaderError("a BFRES of another layout")
    return out


def primitives(b):
    """vertices() of the first shape of every model, in their order"""
    return [vertices(b, U("<Q", b, U("<Q", b, m + 0x30)[0] + 0x18)[0]) for m in models(b)]


def materials(b):
    out = []
    for m in models(b):
        name, _, _, _, shapes, _, mats = U("<7Q", b, m + 0x10)
        _, nshapes, nmats = U("<3H", b, m + 0x68)
        drawn = [set() for _ in range(nmats)]
        for s in range(shapes, shapes + 0x70 * nshapes, 0x70):
            at, = U("<Q", b, s + 0x18)
            which, = U("<H", b, s + 0x5e)
            if b[s:s + 4] != b"FSHP" or which >= nmats:
                raise ShaderError("a shape of another layout")
            drawn[which].add((b[s + 0x66], tuple(vertices(b, at).items())))
        for i, a in enumerate(range(mats, mats + 0xb8 * nmats, 0xb8)):
            own, render, names, shader = U("<4Q", b, a + 0x10)
            archive, model = U("<2Q", b, shader) if shader else (0, 0)
            if b[a:a + 4] != b"FMAT":
                raise ShaderError("a material of another layout")
            if not model:
                continue
            wanted = _assigned(b, shader + 0x10)
            shapes = {(bones, tuple(sorted(Attribute(k, *dict(v)[n]) for k, n in wanted.items() if n in dict(v))))
                      for bones, v in drawn[i]}
            out.append(Material(f"{text(b, name)}/{text(b, own)}", text(b, archive), text(b, model),
                                _assigned(b, shader + 0x30), tuple(_assigned(b, shader + 0x20)), tuple(sorted(shapes)),
                                _render(b, render, names)))
    return out
