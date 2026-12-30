"""The NintendoWare plug-in on archives, shaders and models put together here, without any game's data:

    python3 -m unittest tests/test_nintendoware.py     from the toolkit's folder
"""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLKIT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLKIT))

from engines.nintendoware import agl, draws, files, g3d, gfx, index, maxwell, nvn, vfx  # noqa: E402
from nx2jaguar.project import Project, engine_of  # noqa: E402
from shaders import ShaderError, recipes  # noqa: E402
from shaders.keys import C2_LAYOUT, CONTROL, FMT, TEX, UINT, code_hash, control_section, records  # noqa: E402
from tests.programs import program  # noqa: E402

NONE = 0xffffffff


# ---------------------------------------------------------------- shaders
def op(bits, **fields):
    """An instruction from its first digits and {bit: value} fields named b<bit>"""
    return maxwell.pattern(bits)[1] | sum(v << int(k[1:]) for k, v in fields.items())


def handle(slot, base=0x20):
    return (base + 8 * slot) // 4


TEX_CUBE = op("11000", b36=handle(3), b28=6)                        # tex cube, combined slot 3
TEX_CUBES = op("11000", b36=handle(3), b28=7)                       # tex cube array, combined slot 3
TEXS_2D = op("1101100", b36=handle(0x10), b53=1)                    # texs 2D.LZ, slot 16
SIZE = op("1101111101001", b36=handle(2), b22=1)                    # txq, slot 2
STORE_3D = op("1110101100101", b33=5, b36=(0x120 + 8) // 4)         # sust.p 3D, image 1
LOAD_SEPARATE = op("11011100", b36=(0x168 + 40) // 4, b28=2, b55=1)  # tld 2D of a texture without a sampler, slot 5
ALD_0 = op("1110111111011", b0=8, b20=0x80, b47=3)                  # a[0x80] .. a[0x8c] to r8 .. r11
ALD_2 = op("1110111111011", b0=12, b20=0xa0, b47=3)
FMUL = [op("0101110001101", b0=0, b8=r, b20=r) for r in range(8, 12)]
XMAD = [op("0101101100", b0=0, b8=r, b20=255, b39=255) for r in range(12, 16)]
VERTEX, PIXEL, GEOMETRY, COMPUTE = 0, 1, 2, 5


def shader(kind, *code, size=0x7d1, shared=0, local=(1, 1, 1)):
    """(control section, program data) as the compiler makes them"""
    words = []
    for w in code or (FMUL[0],):
        if len(words) % 4 == 0:
            words.append(0x1f8000fc0007e0)          # scheduling, which no reader may take for an instruction
        words.append(w)
    data = bytes(0 if kind == COMPUTE else 0x80) + struct.pack(f"<{len(words)}Q", *words)
    control = bytearray(size)
    struct.pack_into("<I", control, 0, nvn.MAGIC)
    struct.pack_into("<I", control, 0x20, size)
    struct.pack_into("<2I", control, 0x700, len(data), len(data) + 8)
    struct.pack_into("<I", control, 0x714, kind)
    struct.pack_into("<3I", control, 0x748, *local)
    struct.pack_into("<I", control, 0x754, shared)
    return bytes(control), data + struct.pack("<2f", 1, 2)


class File:
    """A file with addresses: blocks are added one after the other, and what they point to before them."""

    def __init__(self, size=0):
        self.b = bytearray(size)

    def put(self, data, align=8):
        self.b += bytes(-len(self.b) % align)
        at = len(self.b)
        self.b += data
        return at

    def pack(self, form, *values):
        return self.put(struct.pack("<" + form, *values))

    def text(self, s):
        return self.put(struct.pack("<H", len(s.encode())) + s.encode() + b"\0")

    def texts(self, names):
        return self.pack(f"{len(names)}Q", *map(self.text, names)) if names else 0

    def names(self, names):
        """a dictionary"""
        nodes = b"".join(struct.pack("<IHHQ", 0, 0, 0, a) for a in [0, *map(self.text, names)])
        return self.put(struct.pack("<4sI", b"_DIC", len(names)) + nodes)

    def set(self, at, form, *values):
        struct.pack_into("<" + form, self.b, at, *values)

    def header(self, magic, version):
        self.set(0, "8sIHBB", magic, version, 0xfeff, 12, 64)
        self.set(0x1c, "I", len(self.b))
        return bytes(self.b)


def bnsh(variations):
    """variations: per variation {"vs" or other stage: (shader, {kind of nvn.KINDS: {name: slot}})}"""
    f, rows = File(0x90), b""
    for v in variations:
        codes, reflections = [0] * 6, [0] * 6
        for stage, ((control, data), names) in v.items():
            i = gfx.STAGES.index(stage)
            c, d = f.put(control), f.put(data, 0x100)
            codes[i] = f.pack("4Q", 0, c, d, len(data) | len(control) << 32)
            lists = {k: names.get(k, {}) for k in nvn.KINDS}
            order, first, slots = ("attributes", "outputs", "samplers", "uniforms", "storages", "images"), {}, []
            for k in order:
                first[k] = len(slots)
                slots += lists[k].values()
            at = {k: f.names(list(lists[k])) if lists[k] else 0 for k in order}
            slot = f.pack(f"{len(slots)}i", *slots)
            reflections[i] = f.pack("5Q4IQ4IQ", *(at[k] for k in order[:5]), *(first[k] for k in order[1:5]), slot,
                                    1, 1, 1, first["images"], at["images"])
        reflection = f.pack("6Q", *reflections)
        program = f.put(struct.pack("<Q6Q", 0, *codes).ljust(0x78, b"\0") + struct.pack("<Q", reflection))
        rows += bytes(0x10) + struct.pack("<Q", program) + bytes(0x28)
    f.set(0x60, "4s", b"grsc")
    f.set(0x7c, "IQ", len(variations), f.put(rows))
    return f.header(b"BNSH", 0x20000)


def bfsha(name, model, static, dynamic, attributes, samplers, programs):
    """static, dynamic: {option: choices}. programs: [(choices in the options' order, variation, {sampler: slots})],
    then the BNSH. All read every attribute."""
    f = File(0x80)
    programs, inner = programs

    def options(given, shift):
        rows = b""
        for option, choices in given.items():
            rows += struct.pack("<3QHHHBBI", f.text(option), f.names(choices), 0, len(choices), 0, 0, 0, shift,
                                (1 << 4) - 1 << shift) + bytes(4)
            shift += 4
        return rows
    statics, dynamics = options(static, 0), options(dynamic, 4 * len(static))
    at_static, at_dynamic = f.put(statics), f.put(dynamics)
    bnsh_at = f.put(inner, 0x1000)
    variations, = struct.unpack_from("<Q", inner, 0x80)
    places = [f.pack(f"{4 * len(samplers)}i", *(s for n in samplers for s in slots.get(n, (-1,) * 4)))
              for _, _, slots in programs]
    reads = (1 << len(attributes)) - 1
    rows = f.put(b"".join(struct.pack("<5QI", p, 0, 0, bnsh_at + variations + 0x40 * v, 0, reads).ljust(0x38, b"\0")
                          for p, (_, v, _) in zip(places, programs)))
    every = [*static.values(), *dynamic.values()]
    keys = f.pack(f"{len(programs)}I", *(sum(every[i].index(c) << 4 * i for i, c in enumerate(cs))
                                         for cs, _, _ in programs))
    locations = f.put(b"".join(struct.pack("<2b", i, at) for i, at in enumerate(attributes.values())))
    row = [f.text(model), at_static, f.names(list(static)), at_dynamic, f.names(list(dynamic)), locations,
           f.names(list(attributes)), 0, f.names(samplers), 0, 0, 0, 0, 0, rows, 0, keys, 0, 0, bnsh_at]
    counts = 0, len(static), len(dynamic), len(programs), 1, 0, len(attributes), len(samplers), 0
    m = f.put(struct.pack("<20Q", *row).ljust(0xd0, b"\0") + struct.pack("<i3H5B", *counts).ljust(0x18, b"\0"))
    f.set(0x38, "Q", f.text(name))
    f.set(0x48, "2Q", m, f.names([model]))
    f.set(0x78, "H", 1)
    return f.header(b"FSHA    ", 7 << 16)


def bfres(name, archive, model, options, bones=0, attributes=(("_p0", 5, 0x18, 0, 0), ("_i0", 3, 2, 12, 2))):
    """A model with one material and one shape; attributes: (name, nn::gfx's type and channels, offset, buffer)"""
    f = File(0xd0)
    rows = f.put(b"".join(struct.pack("<QBBHHH", f.text(n), kind, channels, 0, *at)
                          for n, kind, channels, *at in attributes))
    names, one = [n for n, *_ in attributes], lambda d: (f.texts(list(d.values())), f.names(list(d)))
    vertex = f.put(struct.pack("<4s12xQ", b"FVTX", rows).ljust(0x54, b"\0") + struct.pack("<I8x", len(attributes)))
    shape = f.put(struct.pack("<4s12x2Q", b"FSHP", f.text("shape"), vertex).ljust(0x66, b"\0") + bytes([bones, 1]) +
                  bytes(8))
    used = f.pack("8Q", f.text(archive), f.text(model), *one(dict(zip(names, names))), *one({"_a0": "_a0"}),
                  *one(options))
    said = f.pack("2QHBBI", f.text("face"), f.texts(["both"]), 1, 2, 0, 0)
    material = f.put(struct.pack("<4s12x4Q", b"FMAT", f.text("mat"), said, f.names(["face"]), used).ljust(0xb8, b"\0"))
    m = f.put(struct.pack("<4s12x7Q", b"FMDL", f.text(name), 0, 0, vertex, shape, 0, material).ljust(0x68, b"\0") +
              struct.pack("<3H10x", 1, 1, 1))
    f.set(0x28, "Q", m)
    f.set(0xbc, "H", 1)
    return f.header(b"FRES    ", 8 << 16)


def sharcb(programs):
    """programs: [(name, {option: choices}, [stage name], [per variation and stage: (shader, {kind: {name: slot}})])]"""
    names, code, binaries, rows, codes, first = b"\0", b"", [], [], {}, 0
    for name, options, stages, made in programs:
        for i, ((control, data), lists) in enumerate(made):
            if data not in codes:
                codes[data] = len(code)
                code += data.ljust(len(data) + 255 & ~255, b"\0")
            body, tables, at = b"", b"", 0x10 + 12 * len(agl.LISTS)
            for kind, size in agl.LISTS:
                rows_, tables = lists.get(kind, {}) if kind else {}, tables + struct.pack("<3I", len(
                    lists.get(kind, {}) if kind else {}), at + 4 + len(body), 0)
                for n, slot in rows_.items():
                    body += struct.pack("<IIi", len(names), 0, slot).ljust(size, b"\0")
                    names += n.encode() + b"\0"
            head = struct.pack("<4Ii", codes[data], 0, len(data), at + 4 + len(body), 0)
            whole = head + tables + body + control + bytes(-len(control) % 4)
            binaries.append(struct.pack("<4I", len(whole) + 16, agl.STAGES.index(stages[i % len(stages)]), 0,
                                        len(whole)) + whole)
        chosen = b"".join(struct.pack("<4I", 16 + len(o) + 1 + sum(len(c) + 1 for c in cs), len(o) + 1, len(cs), 0) +
                          o.encode() + b"\0" + b"".join(c.encode() + b"\0" for c in cs) for o, cs in options.items())
        chosen = struct.pack("<2I", len(chosen) + 8, len(options)) + chosen
        rows.append(struct.pack("<4I", 17 + len(name) + len(chosen), len(name) + 1,
                                sum(1 << agl.STAGES.index(s) for s in stages), first) + name.encode() + b"\0" + chosen)
        first += len(made)
    table = lambda rows: struct.pack("<2I", 8 + sum(map(len, rows)), len(rows)) + b"".join(rows)
    b = bytes(agl.NAMES) + names + table(binaries) + table(rows)
    at = len(b) + 255 & ~255
    b = bytearray(b.ljust(at, b"\0") + code)
    struct.pack_into("<4s7I", b, 0, b"BAHS", 9, len(b), 5, 0, len(names), len(code), at)
    return bytes(b)


def ptcl(graphics, compute, emitters, primitives=()):
    """emitters: [(name, graphics variation, compute variation, path, how it blends or None, primitive)] of one set, the
    last three may be missing; primitives: the BFRES and [(number, places of its attributes)]"""
    def block(kind, child=b"", data=b"", after=False, count=0, aligned=0):
        at = 0x20 + len(child)
        pad = -(at + aligned) % 0x1000 if aligned else 0
        whole = child + bytes(pad) + data
        size = 0x20 + len(whole)
        return struct.pack("<4s7I", kind, size, 0x20 if child else NONE, size if after else NONE, NONE,
                           at + pad if data else NONE, 0, count) + whole
    rows = b""
    for i, (name, own, dispatch, *more) in enumerate(emitters):
        path, blend, primitive = more or (0, None, NONE << 32 | NONE)
        e = bytearray(0x940)
        e[0x10:0x10 + len(name)] = name.encode()
        struct.pack_into("<4i", e, 0x914, own, dispatch, -1, -1)
        struct.pack_into("<I", e, 0x764, path)
        struct.pack_into("<Q", e, 0x8c8, primitive)
        e[0x898], e[0x89e] = blend is not None, blend or 0
        rows += block(b"EMTR", b"", bytes(e), i + 1 < len(emitters))
    sets = block(b"ESTA", block(b"ESET", rows, bytes(0x10) + b"set\0" + bytes(12), count=len(emitters)), b"", True, 1)
    if primitives:
        model, called = primitives
        rows = b"".join(struct.pack("<Q2I", n, (16 + len(p)) * (i + 1 < len(called)), len(p)) + bytes(p)
                        for i, (n, p) in enumerate(called))
        sets += block(b"G3PR", block(b"G3NT", b"", rows), model, True, 1)
    shaders = block(b"GRSN", block(b"GRSC", b"", compute), graphics)
    head = bytearray(0x40)
    struct.pack_into("<8sI", head, 0, b"VFXB    ", 0x16 << 16)
    struct.pack_into("<H", head, 0x16, 0x40)
    return bytes(head) + sets + shaders


def byml(*strings):
    at = [4 * len(strings) + 8]
    for t in strings:
        at.append(at[-1] + len(t) + 1)
    table = struct.pack(f"<{len(at) + 1}I", len(strings) << 8 | 0xc2, *at) + "\0".join([*strings, ""]).encode()
    return struct.pack("<2sH3I", b"YB", 2, 0, 16, 0) + table


def sarc(content):
    names, nodes, data = b"", b"", b""
    for name, b in content.items():
        data += bytes(-len(data) % 16)
        nodes += struct.pack("<4I", 0, 1 << 24 | len(names) // 4, len(data), len(data) + len(b))
        data += b
        names += (name.encode() + b"\0").ljust(len(name) + 4 & ~3, b"\0")
    head = struct.pack("<4s2HI", b"SFAT", 12, len(content), 101) + nodes + struct.pack("<4s2H", b"SFNT", 8, 0) + names
    at = 0x14 + len(head) + 15 & ~15
    return (struct.pack("<4s2H3I", b"SARC", 0x14, 0xfeff, at + len(data), at, 0x100) + head).ljust(at, b"\0") + data


def yaz0(b):
    """Compressed as little as the format allows: every item a literal, but runs of zeros"""
    out, i = b"Yaz0" + struct.pack(">I8x", len(b)), 0
    while i < len(b):
        flags, items = 0, b""
        for bit in range(7, -1, -1):
            run = 0
            while i and run < 273 and i + run < len(b) and b[i + run] == b[i - 1]:
                run += 1
            if run >= 3:
                items += struct.pack(">H", 0) + bytes([run - 18]) if run >= 18 else struct.pack(">H", run - 2 << 12)
                i += run
            elif i < len(b):
                flags |= 1 << bit
                items += b[i:i + 1]
                i += 1
        out += bytes([flags]) + items
    return out


# ---------------------------------------------------------------- the tests
class Case(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(prefix="nx2j_nintendoware_"))
        self.addCleanup(shutil.rmtree, self.dir)


class Archives(Case):
    def test_yaz0(self):
        data = b"abc" + bytes(700) + bytes(range(256)) * 3 + b"xy" + b"z" * 17
        packed = yaz0(data)
        lib = files.library(self.dir)
        self.assertTrue(lib)
        for how in (None, lib):
            self.assertEqual(files.yaz0(packed, how), data)
            self.assertEqual(files.yaz0(packed, how, 5), data[:5])
            with self.assertRaises(ShaderError):
                files.yaz0(packed[:-9], how)
            with self.assertRaises(ShaderError):        # a copy from before the start
                files.yaz0(b"Yaz0" + struct.pack(">I8x", 4) + b"\0\x20\x05" + bytes(8), how)

    def test_nested(self):
        inner = sarc({"c.bin": b"12345", "d": b""})
        whole = yaz0(sarc({"a/b.arc": yaz0(inner), "e.txt": b"text"}))
        self.assertEqual(list(files.walk(whole)),
                         [("a/b.arc//c.bin", b"12345"), ("a/b.arc//d", b""), ("e.txt", b"text")])
        with self.assertRaises(ShaderError):
            files.sarc(inner[:40])


class Stages(Case):
    def test_short_control_section(self):
        """Neither the key of a shader nor what is read of it depends on what lies behind its control section"""
        control, code = shader(PIXEL, TEX_CUBE)
        one, two = (nvn.stage(control + junk * 400 + code, 0, len(control) + 400) for junk in (b"\0", b"\xaa"))
        self.assertEqual(one, two)
        self.assertEqual((one.stage, one.hash), ("ps", code_hash("ps", control.ljust(CONTROL, b"\0"), code)))
        self.assertEqual(len(one.control), CONTROL)
        whole = shader(PIXEL, TEX_CUBE, size=CONTROL)[0]
        self.assertEqual(control_section(whole + b"more"), whole)
        for size in (0, 0x100, 0x7fffffff):             # no size at all: as it is
            odd = whole[:0x20] + struct.pack("<I", size) + whole[0x24:-1] + b"\7"
            self.assertEqual(control_section(odd), odd)
        for size in (0, 0x100, 0x757):                  # (and in a file)
            odd = whole[:0x20] + struct.pack("<I", size) + whole[0x24:-1] + b"\7"
            self.assertEqual(nvn.stage(odd + code, 0, CONTROL).control, odd)
        with self.assertRaises(ShaderError):
            nvn.stage(bytes(0x1000), 0, 0x900)
        with self.assertRaises(ShaderError):            # the code first, and the file ends within the section
            nvn.stage(code + control[:-1], len(code), 0)

    def test_types(self):
        s = nvn.stage(b"".join(shader(PIXEL, TEX_CUBE, TEXS_2D, SIZE, LOAD_SEPARATE)), 0, 0x7d1)
        f = maxwell.scan(s)
        self.assertEqual((f.textures, f.images, f.elsewhere), ({3: {"cube"}, 16: {"2d"}, 2: {None}, 5: {"2d"}}, {}, 0))
        self.assertEqual(maxwell.scan(s, (0x1000, 0x1100, 0x1200, 0x1300)).elsewhere, 4)
        f = maxwell.scan(nvn.stage(b"".join(shader(COMPUTE, STORE_3D, op("11011100", b36=handle(1), b28=0))), 0, 0x7d1))
        self.assertEqual((f.textures, f.images), ({1: {"1d?"}}, {1: {("3d", "SUST.P")}}))
        self.assertEqual(f.features, {"image stores": 1})

    def test_attributes(self):
        s = nvn.stage(b"".join(shader(VERTEX, ALD_0, ALD_2, *FMUL, *XMAD)), 0, 0x7d1)
        self.assertEqual(maxwell.scan(s).integers, {2})
        mixed = nvn.stage(b"".join(shader(VERTEX, ALD_2, *XMAD[:2], *(w + (4 << 8) for w in FMUL))), 0, 0x7d1)
        self.assertEqual(maxwell.scan(mixed).integers, set())


VS, VS_SKIN = shader(VERTEX, ALD_0, *FMUL), shader(VERTEX, ALD_0, ALD_2, *FMUL, *XMAD)
PS, PS_CUBE = shader(PIXEL, TEXS_2D), shader(PIXEL, TEX_CUBE, op("11000", b36=handle(2), b28=4))
CLEAR = shader(COMPUTE, STORE_3D, shared=64, local=(8, 8, 1))
THROUGH = shader(GEOMETRY, op("1111101111100"))


class Damaged(Case):
    """Files of which a reader must say that it cannot read them"""

    def damaged(self):
        whole = lambda control, code: (control[:0x700] + struct.pack("<2I", *[len(code)] * 2) + control[0x708:], code)
        effects = bytearray(ptcl(bnsh([{"vs": (VS, {})}]), bnsh([]), [("smoke", 0, -1)]))
        struct.pack_into("<I", effects, 0x40 + 0xc, 0)                      # the block after the first is the first
        tools = bytearray(sharcb([("draw", {}, ["vs", "ps"], [(VS, {}), (PS, {})])]))
        at = agl.NAMES + struct.unpack_from("<I", tools, 0x14)[0]
        struct.pack_into("<3I", tools, at, 8, NONE, 0)                      # 4 thousand million binaries of 0 bytes
        model = bytearray(bfres("rock", "lit", "world", {}))
        struct.pack_into("<Q", model, 0x28, 1 << 63)                        # an address no Python index can be
        inner = bytearray(sarc({"a": b"1234", "b": b"5678"}))
        struct.pack_into("<I", inner, 0x20 + 16 + 12, 0x1000)               # ends behind the archive
        return {"loop.ptcl": bytes(effects), "loop.sharcb": bytes(tools), "far.bfres": bytes(model),
                "cut.szs": b"Yaz0\0", "cut.sarc": bytes(inner), "other.zs": index.ZSTD + bytes(20),
                "short.bnsh": bnsh([{"ps": (whole(shader(PIXEL)[0], bytes(0x40)), {})}])}

    def test_every_one_is_named(self):
        good = "good.bnsh", bnsh([{"vs": (VS, {}), "ps": (PS, {})}])
        for name, b in [*self.damaged().items(), good]:
            (self.dir / name).write_bytes(b)
            found = index._file((self.dir / name, name, None, C2_LAYOUT, ("", "")))
            self.assertEqual((len(found.passed), len(found.programs), len(found.stages)),
                             (0, 1, 2) if name == good[0] else (1, 0, 0), name)
            self.assertTrue(name == good[0] or found.passed[0].startswith(name), found.passed)

    def test_older_versions(self):
        """Files of SDK 4: their own layout is not known, the BNSH in them is; a .sharcb has four lists a binary"""
        effects = bytearray(ptcl(bnsh([{"vs": (VS, {}), "ps": (PS, {})}]), bnsh([]), [("smoke", 0, -1)]))
        struct.pack_into("<H", effects, 10, 0x15)
        model = bytearray(b"FRES    " + struct.pack("<2H", 0, 5) + bytes(0xff4) + bnsh([{"vs": (VS, {})}]))
        at = 0x1000 + 0x1c
        struct.pack_into("<I", model, at, len(model) - 0x1000)
        inner = effects.index(b"BNSH")
        struct.pack_into("<I", effects, inner + 0x1c, len(effects) - inner)
        lists, agl.LISTS = agl.LISTS, agl.OLD_LISTS
        try:
            tools = sharcb([("draw", {}, ["vs", "ps"], [(VS, {}), (PS, {"samplers": {"cTex": 3}})])])
        finally:
            agl.LISTS = lists
        for name, b, programs, stages in (("old.ptcl", effects, 1, 2), ("old.bfres", model, 1, 1)):
            (self.dir / name).write_bytes(b)
            found = index._file((self.dir / name, name, None, C2_LAYOUT, ("", "")))
            self.assertEqual((found.passed, len(found.programs), len(found.stages)), ([], programs, stages), name)
        self.assertIs(agl.Sharcb(tools).lists, agl.OLD_LISTS)
        self.assertIs(agl.Sharcb(sharcb([("draw", {}, ["vs"], [(VS, {})])])).lists, agl.LISTS)
        self.assertEqual(agl.Sharcb(tools).stages(agl.Sharcb(tools).programs[0], 0)[1].named("samplers"), {3: "cTex"})

    def test_shaders_nobody_reads(self):
        """Found by their places: many shaders have the same control section. In files of any kind, but not where only
        its first four bytes turn up"""
        lost = PS[0], PS[1][:-8] + struct.pack("<2f", 3, 4)
        own = sharcb([("draw", {}, ["vs", "ps"], [(VS, {}), (PS, {})])])
        noise = b"\xff" * 9 + index.MAGIC + b"\xff" * 5000
        table = bytes(index.PIECE - 0x700) + b"".join(lost)                 # (over the end of a piece that is read)
        for b, n in ((own + b"".join(lost), 1), (own + noise, 0), (table, 1), (table + noise + b"".join(lost), 2),
                     (noise, 0), (b"".join(lost)[:0x500], 0)):
            if b.startswith(b"BAHS"):
                b = b[:8] + struct.pack("<I", len(b)) + b[12:]
            (self.dir / "x").write_bytes(b)
            found = index._file((self.dir / "x", "x", None, C2_LAYOUT, ("", "")))
            self.assertEqual(found.passed, [f"x: {n} control sections that belong to no known program"] * bool(n))


class Files(Case):
    def test_bnsh(self):
        b = gfx.Bnsh(bnsh([{"vs": (VS, {"attributes": {"aPosition": 0}}),
                            "ps": (PS_CUBE, {"samplers": {"cSky": 3, "cBase": 2, "cUnused": -1}, "outputs": {"o": 0}})},
                           {"cs": (CLEAR, {"images": {"uOut": 1}, "uniforms": {"b": 4}})}]))
        self.assertEqual(len(b), 2)
        vs, ps = b.stages(0)
        self.assertEqual((vs.stage, vs.named("attributes"), ps.named("samplers"), ps.named("outputs")),
                         ("vs", {0: "aPosition"}, {3: "cSky", 2: "cBase"}, {0: "o"}))
        cs, = b.stages(1)
        self.assertEqual((cs.shared, cs.named("images"), cs.named("uniforms")), (64, {1: "uOut"}, {4: "b"}))
        self.assertEqual((ps.code, ps.c1), (PS_CUBE[1], PS_CUBE[1][-8:]))
        with self.assertRaises(ShaderError):
            b.stages(2)

    def test_sharcb(self):
        every = VS, PS, VS, PS_CUBE, VS_SKIN, PS, VS_SKIN, PS_CUBE
        made = [(s, {"samplers": {"uTex": i}}) for i, s in enumerate(every)]
        a = agl.Sharcb(sharcb([("draw", {"SKIN": ["0", "1"], "SKY": ["no", "yes"]}, ["vs", "ps"], made),
                               ("clear", {}, ["cs"], [(CLEAR, {"images": {"uOut": 1}})])]))
        draw, clear = a.programs
        self.assertEqual((draw.variations, draw.choices(1), draw.choices(2)),
                         (4, {"SKIN": "0", "SKY": "yes"}, {"SKIN": "1", "SKY": "no"}))
        self.assertEqual([s.code for s in a.stages(draw, 2)], [VS_SKIN[1], PS[1]])
        self.assertEqual(a.stages(draw, 1)[1].named("samplers"), {3: "uTex"})
        self.assertEqual(a.stages(clear, 0)[0].named("images"), {1: "uOut"})

    def test_effects(self):
        p = vfx.Ptcl(ptcl(bnsh([{"vs": (VS, {}), "ps": (PS, {})}] * 3), bnsh([{"cs": (CLEAR, {})}]),
                          [("smoke", 2, 0), ("spark", 1, -1)]))
        self.assertEqual((len(p.graphics), len(p.compute)), (3, 1))
        self.assertEqual([tuple(e) for e in p.emitters], [("set", "smoke", (2, -1, -1), 0, 0, 0, 0, 2 ** 64 - 1),
                                                          ("set", "spark", (1, -1, -1), -1, 0, 0, 0, 2 ** 64 - 1)])
        self.assertEqual(p.primitives, {})

    def test_effects_of_a_primitive(self):
        """A second pair of texture coordinates makes one attribute of four channels."""
        cube = bfres("cube", "", "", {}, attributes=(("_p0", 5, 0x18, 0, 0), ("_u0", 5, 0x17, 12, 0)))
        for second, form in (255, 103), (1, 109):
            p = vfx.Ptcl(ptcl(bnsh([{"vs": (VS, {})}]), bnsh([]), [("smoke", 0, -1, 7, 1, 5)],
                              (cube, [(5, (0, 255, 255, 255, 1, second))])))
            self.assertEqual(tuple(p.emitters[0])[4:], (7, 1, 1, 5))
            self.assertEqual(p.primitives, {5: {"sysPosAttr": (106, 0, 0), "sysTexCoordAttr": (form, 12, 0)}})

    def test_strings(self):
        self.assertEqual(files.strings(byml("Fire", "Smoke")), ["Fire", "Smoke"])
        self.assertEqual(files.strings(b"other" * 9), [])

    def test_tree(self):
        for e, magic, end in (("<", b"YB", "little"), (">", b"BY", "big")):
            def table(*words):
                at = [4 + 4 * (len(words) + 1) + sum(len(w) + 1 for w in words[:i]) for i in range(len(words) + 1)]
                b = b"\xc2" + len(words).to_bytes(3, end) + struct.pack(f"{e}{len(at)}I", *at) + b"".join(w + b"\0" for w in words)
                return b + bytes(-len(b) % 4)
            keys, words = table(b"List", b"Name", b"Size"), table(b"Cap", b"Sea")
            root = 16 + len(keys) + len(words)
            inner = root + 4 + 3 * 8
            entry = lambda key, kind, value: key.to_bytes(3, end) + bytes([kind]) + struct.pack(e + "I", value)
            b = (struct.pack(e + "2sHIII", magic, 3, 16, 16 + len(keys), root) + keys + words +
                 b"\xc1" + (3).to_bytes(3, end) + entry(0, 0xc0, inner) + entry(1, 0xa0, 1) + entry(2, 0xd1, 0xffffffff) +
                 b"\xc0" + (5).to_bytes(3, end) + bytes([0xa0, 0xd0, 0xd2, 0xff, 0xd3, 0, 0, 0]) +
                 struct.pack(e + "IIfII", 0, 1, 1.5, 0, 7))
            self.assertEqual(files.tree(b), {"List": ["Cap", True, 1.5, None, 7], "Name": "Sea", "Size": -1})
            for bad in (b[:-1], b[:inner + 6], b"??" + b[2:]):
                self.assertRaises(ShaderError, files.tree, bad)


def archive(anything=False):
    """A shading model whose option "bones" the shape decides, and "mirror" the program. anything: with one program"""
    bones, sky, mirror = ["0", "1", "2"], ["off", "on"], ["0", "1"]
    inner = bnsh([{"vs": (VS, {"attributes": {"aPosition": 0}}), "ps": (PS, {})},
                  {"vs": (VS_SKIN, {"attributes": {"aPosition": 0, "aIndex": 2}}),
                   "ps": (PS_CUBE, {"samplers": {"cSky": 3, "cBase": 2}})},
                  {"vs": (VS_SKIN, {}), "ps": (PS, {})}])
    programs = [(("0", "off", "0"), 0, {}), (("2", "on", "0"), 1, {"_a0": (-1, -1, 3, -1)}), (("2", "on", "1"), 1, {}),
                (("1", "off", "0"), 2, {})]
    if anything:
        programs, inner = [(("2", "on", "0"), 0, {})], bnsh([{"vs": (VS_SKIN, {}), "ps": (PS, {})}])
    return bfsha("lit", "world", {"bones": bones, "sky": sky}, {"mirror": mirror}, {"_p0": 0, "_i0": 2}, ["_a0"],
                 (programs, inner))


class Materials(Case):
    def test_shading_model(self):
        m, = gfx.Bfsha(archive()).models
        self.assertEqual((m.name, m.attributes, m.samplers, m.count), ("world", {"_p0": 0, "_i0": 2}, ["_a0"], 4))
        self.assertEqual(m.choices(2), {"bones": "2", "sky": "on", "mirror": "1"})
        self.assertEqual((m.variation(2), m.slots(1)["_a0"], m.slots(2)["_a0"]), (1, (-1, -1, 3, -1), (-1,) * 4))
        self.assertEqual([s.code for s in m.bnsh.stages(m.variation(3))], [VS_SKIN[1], PS[1]])

    def test_materials(self):
        m, = g3d.materials(bfres("rock", "lit", "world", {"bones": "0", "sky": "on"}, bones=2))
        self.assertEqual((m.name, m.archive, m.model, m.samplers), ("rock/mat", "lit", "world", ("_a0",)))
        self.assertEqual((m.options, m.render), ({"bones": "0", "sky": "on"}, {"face": ["both"]}))
        self.assertEqual(m.shapes, ((2, (("_i0", 13, 12, 2), ("_p0", 106, 0, 0))),))


PARTICLE = shader(VERTEX, FMUL[2])
KEYS = lambda h: [bytes.fromhex(h[2:]) if isinstance(h, str) else h[-32:]]      # what Draws asks for: a key per code
PASSES = """
effect_names = { objects = "Init.byml", lists = "Effects/" }
[[passes]]
materials = "world"
when = { sky = "on", face = "both" }
choose = { mirror = ["0", "1"] }
colours = [122, 37]
depth = 126
clamp = [2, 3]
[[passes]]
materials = "world"
when = { sky = "off" }
[[effects]]
guess = true
paths = [1]
colours = [122]
blends = [[], [1, 6, 1, 0, 6, 1, 0, 15]]
"""


class Engine(Case):
    """nx2j shaders engine on a project with a RomFS made of all of this"""

    def nx2j(self, *words, code=0):
        r = subprocess.run([sys.executable, "-m", "nx2jaguar", "shaders", "--game", self.dir, "engine", *words],
                           capture_output=True, text=True,
                           env=dict(os.environ, PYTHONPATH=str(TOOLKIT), FF_XLATE="0", NX2J_XLATE=""))
        self.assertEqual(r.returncode, code, r.stdout + r.stderr)
        return r.stdout + r.stderr

    def project(self, extra=b""):
        romfs = self.dir / "romfs"
        (romfs / "Shader").mkdir(parents=True)
        cube = nvn.MAGIC.to_bytes(4, "little")
        contents = {
            "Shader/lit.szs": yaz0(sarc({"lit.bfsha": archive()})),
            "Shader/tools.szs": yaz0(sarc({"x.sharcb": sharcb([
                ("clear", {}, ["cs"], [(CLEAR, {"images": {"uOut": 1}})]),
                ("bolt", {}, ["vs", "ps", "gs"], [(VS, {}), (PS, {}), (THROUGH, {})]),
                ("sky", {}, ["vs", "ps"], [(shader(VERTEX, SIZE), {"samplers": {"uSky": 2}}),
                                           (shader(PIXEL, TEX_CUBE), {"samplers": {"uSky": 3}})]),
                ("skies", {}, ["vs", "ps"], [(shader(VERTEX, SIZE), {"samplers": {"uSky": 2}}),
                                             (shader(PIXEL, TEX_CUBES), {"samplers": {"uSky": 3}})])])})),
            "rock.szs": yaz0(sarc({"rock.bfres": bfres("rock", "lit", "world", {"bones": "0", "sky": "on"}, 2)})),
            "notes.txt": b"nothing" + cube, **({"extra.szs": yaz0(sarc({"extra": extra}))} if extra else {})}
        for name, b in contents.items():
            (romfs / name).write_bytes(b)
        self.assertEqual(engine_of(romfs.rglob("*")), "nintendoware")
        own = ", ".join(map(str, bnsh([{"ps": (shader(PIXEL, LOAD_SEPARATE), {})}])))
        program(self.dir / "exefs", ["main"], more={
            "main": f"__attribute__((used, aligned(4096))) const unsigned char shaders[] = {{{own}}};"})
        (self.dir / "game.toml").write_text('[game]\nid = "sample"\nengine = "nintendoware"\n[ps4]\n'
                                            'title_id = "NXJP00001"\n')
        (self.dir / "nintendoware.toml").write_text('skin_option = "bones"\n')
        return Project.load(self.dir)

    def test_records(self):
        project = self.project()
        self.assertIn("make the index first", self.nx2j("report", code=2))
        said = self.nx2j("index", "--jobs", "2")
        self.assertIn("9 programs of 10 distinct shaders in 3 files, 1 materials", said)
        self.assertNotIn("passed over", said)
        said = self.nx2j("report")
        self.assertIn("3 vertex, 5 pixel, 1 compute, 1 geometry", said)
        self.assertIn("1 materials with world of lit: 1 have a program for their options", said)
        self.assertIn("vertex output: 1 shaders (1 geometry) of x.sharcb bolt", said)
        self.assertIn("the format of image uOut (1 shaders)", said)
        said = self.nx2j("records")
        self.assertIn("9 shaders; records of 9 that are not in", said)
        found = {}
        for r in records([project.path("shaders") / "records"]):
            found.setdefault(r.stage + r.code.hex(), []).append(r)
        self.assertEqual(len(found), 9)

        def answers(stage, made, n=1):
            control, code = made
            given = [r.answers for r in found[stage + code_hash(stage, control.ljust(CONTROL, b"\0"), code).hex()]]
            self.assertEqual(len(given), n)
            return given[0] if n == 1 else given
        self.assertEqual(answers("vs", VS_SKIN)[96:99], bytes([0, 0, UINT]))
        cube, ps = TEX.index("cube"), answers("ps", PS_CUBE)
        self.assertEqual((ps[3], ps[2]), (cube, TEX.index("3d")))
        self.assertEqual({a[2] for a in answers("vs", shader(VERTEX, SIZE), 2)},    # as the pixel stages read it
                         {cube, TEX.index("cubearray")})
        formats = {FMT[r.answers[64 + i]] for rs in found.values() if rs[0].stage == "cs" for r in rs for i in range(32)}
        self.assertLess({"R8G8B8A8Unorm", "R11G11B10Float", "R32Uint"}, formats)
        r = next(rs[0] for rs in found.values() if rs[0].stage != "cs")
        self.assertEqual(Path(r.code_file).read_bytes()[:0x50], bytes(0x50))
        self.nx2j("list", str(self.dir / "list.tsv"))
        rows = [line.split("\t") for line in (self.dir / "list.tsv").read_text().splitlines()[1:]]
        self.assertEqual((len(rows), {r[0] for r in rows}), (9, {"g3d", "agl", "gfx"}))
        self.assertIn("bones=2 sky=on mirror=1", {r[-1] for r in rows})
        said = self.nx2j("validate", "--misses", str(project.path("shaders") / "records"))
        self.assertIn("17 recorded shaders: 17 found in the game's files, 17 with the same translator job", said)

    def index(self, more="", scenes={}):
        """scenes: {RomFS path: the strings in it}"""
        project = self.project()
        particle = bnsh([{"vs": (PARTICLE, {"attributes": {"sysPosAttr": 0, "sysScaleAttr": 3, "sysColorAttr": 5}}),
                          "ps": (PS, {})}])
        square = bfres("square", "", "", {}, attributes=(("_p0", 5, 0x18, 4, 0),))
        emitters = [("smoke", 0, -1, 1, 1, 9), ("odd", 0, -1, 2, None, 9)]
        for name, b in (("Shader/effects.szs", {"e.ptcl": ptcl(particle, bnsh([]), emitters, (square, [(9, (0,))]))}),
                        ("Shader/any.szs", {"any.bfsha": archive(anything=True)}),
                        ("man.szs", {"Init.byml": byml("Man")}), ("Effects/Man.szs", {"Man.byml": byml("a", "set")}),
                        *((path, {"Scene.byml": byml(*names)}) for path, names in scenes.items())):
            (self.dir / "romfs" / name).parent.mkdir(exist_ok=True)
            (self.dir / "romfs" / name).write_bytes(yaz0(sarc(b)))
        with open(self.dir / "nintendoware.toml", "a") as f:
            f.write('scenes = "Scenes/*"\n' * bool(scenes) + PASSES + more)
        self.nx2j("index", "--jobs", "1")
        return index.Index(index.Game.of(project))

    def test_pipelines(self):
        """The programs a shape's bones and its material's options choose, with the vertex buffers those read from; of two
        archives with the shading model the one that has more variations"""
        ix = self.index()
        key = {h: bytes.fromhex(h[2:]) if isinstance(h, str) else h[-32:] for h in ix.stages}
        d = draws.Draws(ix, lambda h: [key[h]])
        self.assertEqual(sorted(d.files), ["man.szs", "rock.szs"])
        code = {what: code_hash(kind, made[0].ljust(CONTROL, b"\0"), made[1])
                for what, kind, made in (("vs", "vs", PARTICLE), ("skin", "vs", VS_SKIN), ("cube", "ps", PS_CUBE), ("ps", "ps", PS))}
        rows = list(d.files["rock.szs"])
        self.assertEqual([recipes.shaders(r) for r in rows], [(code["skin"], code["cube"])] * 2)    # (the same for mirror)
        whole = lambda clamp: recipes.graphics_state([122, 37], 126, [(0, 0, 106, 0), (2, 1, 13, 12)],
                                                     [(0, 0, 0), (1, 0, 0)], [draws.OPAQUE] * 2, clamp)
        self.assertEqual([recipes.state(r) for r in rows], [whole(2), whole(3)])
        row, = d.files["man.szs"]
        self.assertEqual(recipes.shaders(row), (code["vs"], code["ps"]))
        self.assertEqual(recipes.state(row), recipes.graphics_state(
            [122], 0, [(0, 0, 106, 4), (3, 1, 109, 0), (5, 2, 109, 0)], [(0, 0, 0), (1, 0, 1), (2, 0, 1)],
            [(1, 6, 1, 0, 6, 1, 0, 15)]))
        self.assertEqual([set(d.files[f].values()) for f in ("rock.szs", "man.szs")], [{True}, {False}])
        self.assertEqual((len(d.all()), d.rest, dict(d.lost)),
                         (3, {}, {"effects: an emitter of path 2 that nothing draws": 1}))
        d = draws.Draws(ix, lambda h: [])
        self.assertEqual((d.all(), d.lost["models: shaders the pack lacks"]), ({}, 2))

    def test_handheld_mode(self):
        """Its further target is written by a pass that treats all alike and left alone by effects; each mode has its files"""
        ix = self.index("[[handheld]]\ncolours = [122, 37]\nmore = [78]\n[[handheld]]\ncolours = [122]\nmore = [78]\n")
        d = draws.Draws(ix, KEYS)
        self.assertEqual((len(d.handheld), len(d.all())), (3, 6))
        for file, colours, last in (("rock.szs", [122, 37, 78], 15), ("man.szs", [122, 78], 0)):
            for docked in d.files[file]:
                a, b = recipes.state(docked), recipes.state(d.handheld[docked])
                self.assertEqual(recipes.shaders(docked), recipes.shaders(d.handheld[docked]))
                n = len(colours)
                self.assertEqual([recipes.u32(b, 4 * i) for i in range(n)], colours)
                self.assertEqual((recipes.u32(b, recipes.NCOLOR), recipes.u32(b, recipes.BLENDING + 32 * n - 4)), (n, last))
                self.assertEqual(a[recipes.NCOLOR + 4:recipes.BLENDING + 32 * (n - 1)],
                                 b[recipes.NCOLOR + 4:recipes.BLENDING + 32 * (n - 1)])
        said, rows = d.announced(), list(d.files["rock.szs"])
        self.assertEqual([said["rock.szs" + mode] for mode in ("", ":docked", ":handheld")],
                         [[], rows, [d.handheld[r] for r in rows]])

    def test_changes(self):
        """What takes the place of a model's pipeline while the model is on the screen, in each mode; the file announces a
        program of a change unless that is for some scenes, and no other file or none does"""
        code = {what: code_hash(kind, made[0].ljust(CONTROL, b"\0"), made[1])
                for what, kind, made in (("skin", "vs", VS_SKIN), ("cube", "ps", PS_CUBE), ("ps", "ps", PS))}
        other = 'choose = { bones = "1", sky = "off" }\n'
        plain = "[[changes]]\nhandheld = false\nfile = false\n"
        hand = "[[handheld]]\ncolours = [122, 37]\nmore = [78]\n"

        def drawn(more, scenes={}):
            self.dir = Path(tempfile.mkdtemp(dir=self.dir))
            d = draws.Draws(self.index(hand + more, scenes), KEYS)
            self.assertLessEqual({r for form in d.next.values() for r in form}, set(d.all()))
            return d, {path: [recipes.shaders(r)[1] for r in rows] for path, rows in d.files.items()}
        d, by = drawn("[[changes]]\n" + other + plain)
        self.assertEqual(by["rock.szs"], [code["cube"]] * 2 + [code["ps"]] * 2)
        first, _, second, _ = d.files["rock.szs"]
        self.assertEqual(recipes.state(first), recipes.state(second))
        docked, handheld = (d.next[mode] for mode in draws.MODES)
        self.assertEqual((list(docked[first]), list(docked[second])), ([second], [first]))
        self.assertEqual(set(handheld[d.handheld[first]]), {d.handheld[second], first})
        self.assertEqual(set(handheld[first]), {d.handheld[first], second})
        d, by = drawn("[[changes]]\n" + other + "file = false\n")
        self.assertEqual((by["rock.szs"], len(d.next[":docked"])), ([code["cube"]] * 2, 4))
        d, by = drawn("[[changes]]\n" + other + 'scenes = ["Scenes/W*"]\n',
                      {"Scenes/Wet.szs": ["rock", "x"], "Scenes/Dry.szs": ["rock"], "Scenes/Wide.szs": ["other"]})
        self.assertEqual({path: rows for path, rows in by.items() if rows},
                         {"rock.szs": [code["cube"]] * 2, "Scenes/Wet.szs": [code["ps"]] * 2, "man.szs": [code["ps"]]})
        self.assertEqual([len(n) for n in d.next.values()], [0, 0])

    def test_scenes_name_effects(self):
        """An effect that no object has is announced by the scenes that name it"""
        ix = self.index(scenes={"Scenes/One.szs": ["set"], "Scenes/Two.szs": ["sets"]})
        d = draws.Draws(ix, KEYS)
        self.assertEqual(len(d.files["man.szs"]), 1)
        self.assertNotIn("Scenes/One.szs", d.files)
        ix.effects = {}
        d = draws.Draws(ix, KEYS)
        self.assertEqual(({p: len(r) for p, r in d.files.items() if r}, d.rest), ({"rock.szs": 2, "Scenes/One.szs": 1}, {}))

    def test_what_no_buffer_has(self):
        """An attribute the shader reads and the shape lacks comes from the renderer's buffer of zeros"""
        self.assertEqual(draws.layout([(0, 106, 4, 3, 0), (2, 13, 0, 5, 1)], missing={7}),
                         ([(0, 0, 106, 4), (2, 1, 13, 0), (7, draws.NOTHING, draws.FLOAT, 0)],
                          [(0, 0, 0), (1, 0, 1), (draws.NOTHING, 0, 0)]))

    def test_unknown_words_in_the_toml(self):
        project = self.project()
        for toml, said in ("pases = 1", "unknown key 'pases'"), ("[[passes]]\ncolour = [37]", "colour"):
            (self.dir / "nintendoware.toml").write_text(toml)
            with self.assertRaisesRegex(ShaderError, said):
                index.Game.of(project)

    def test_only_what_materials_choose(self):
        self.project()
        self.nx2j("index", "--jobs", "1")
        some, less = str(self.dir / "some"), str(self.dir / "less")
        self.assertIn("4 shaders; records of 4", self.nx2j("records", some, "--kind", "g3d"))
        self.assertIn("2 shaders; records of 2", self.nx2j("records", less, "--kind", "g3d", "--chosen"))

    def test_nothing_is_lost_silently(self):
        self.project(extra=b"other" + b"".join(shader(PIXEL, TEXS_2D, TEXS_2D)))
        said = self.nx2j("index", "--jobs", "1", code=1)
        self.assertIn("extra.szs extra: 1 control sections that belong to no known program", said)
        self.assertIn("extra.szs extra: 1 ", (self.dir / "build/shaders/nintendoware/passed.txt").read_text())
        with open(self.dir / "game.toml", "a") as f:    # what was looked for at other places counts no more
            f.write("[gfx]\nc2_layout = [32, 288, 368, 1392]\n")
        self.assertIn("make it again", self.nx2j("records", code=2))

    def test_plug_in_offers_its_programs(self):
        project = self.project()
        self.nx2j("index", "--jobs", "1")
        from engines import load
        programs = list(load("nintendoware").programs(project))
        size = (self.dir / "romfs/Shader/lit.szs").stat().st_size
        self.assertEqual(len(programs), 9)              # not the geometry shader
        self.assertIn((("Shader/lit.szs", 0, size),), {p.places for p in programs})
        self.assertIn((), {p.places for p in programs})                     # the module's
        self.assertEqual({p.shared for p in programs}, {0, 64})


if __name__ == "__main__":
    unittest.main()
