"""An NVN shader stage as the files hold it: the compiler's control section and the program data, and what the files
around it say about its bindings.

The control section starts with 0x98761234; at +0x20 is its size, which is not the same with every version of the
compiler (0x7d1, 0x848 and 0x880 have been seen, more where the source in NVN assembly is kept behind it). Its fields
are in shaders/keys.py. The names are the ones the shaders' authors gave: samplers, images and buffers by binding,
attributes and colour outputs by location.
"""
import collections
import functools
import hashlib
import struct

from shaders import ShaderError
from shaders.keys import C1_OFFSET, CODE_SKIP, CONTROL, SHARED, STAGES, code_hash, control_section

U = struct.unpack_from
MAGIC = 0x98761234
STAGE = 0x714                               # in the control section, one of:
NVN_STAGES = ("vs", "ps", "gs", "tcs", "tes", "cs")
KINDS = ("attributes", "outputs", "samplers", "images", "uniforms", "storages")


class Stage(collections.namedtuple("Stage", "stage control code names")):
    """stage: of NVN_STAGES. code: as long as the control section says, graphics with the first 0x30 bytes. names: per
    KINDS ((binding or location, name), ...)"""

    @property
    def c1(self):
        return self.code[U("<I", self.control, C1_OFFSET)[0]:]

    @property
    def shared(self):
        return U("<I", self.control, SHARED)[0] if self.stage == "cs" else 0

    @property
    def translated(self):
        return self.stage in STAGES

    @functools.cached_property
    def hash(self):
        """The code hash of shaders/keys.py. A stage that is not translated has none there: another hash, no less
        unique."""
        if self.translated:
            return code_hash(self.stage, self.control, self.code)
        return hashlib.sha256(self.stage.encode() + self.control + self.code).digest()

    @property
    def binary(self):
        """The code as the translator reads it"""
        return self.code[0 if self.stage == "cs" else CODE_SKIP:]

    def named(self, kind):
        return dict(self.names[KINDS.index(kind)])


def stage(b, control, code, names=((),) * len(KINDS), start=0):
    """The stage whose control section and program data start at two places of b, which itself starts at `start` of a
    file. Its .at: where the control section is in that."""
    if control < 0 or control + 0x24 > len(b) or U("<I", b, control)[0] != MAGIC:
        raise ShaderError("no NVN control section where one has to be")
    size, = U("<I", b, control + 0x20)
    section = control_section(b[control:control + (size if SHARED + 4 <= size < CONTROL else CONTROL)])
    if len(section) != CONTROL or control + min(size, CONTROL) > len(b):
        raise ShaderError("an NVN control section that is cut off")
    c1, length = U("<2I", section, C1_OFFSET)
    kind = U("<I", section, STAGE)[0]
    if kind >= len(NVN_STAGES) or c1 > length or code + length > len(b) or length <= (CODE_SKIP if kind < 5 else 0):
        raise ShaderError("a damaged NVN control section")
    s = Stage(NVN_STAGES[kind], section, b[code:code + length], tuple(tuple(sorted(n)) for n in names))
    s.at = start + control
    return s


def is_section(b):
    """Whether what starts with MAGIC can be a control section: those four bytes turn up in textures and sound too"""
    if len(b) < STAGE + 4:
        return False
    c1, length = U("<2I", b, C1_OFFSET)
    return c1 <= length < 1 << 26 and U("<I", b, STAGE)[0] < len(NVN_STAGES)


def is_drawer(b):
    """Whether b is the shader file of sead's primitive drawer: u32 places of the control sections and of the program
    data of a vertex and a pixel shader, then those."""
    return len(b) >= 0x14 and U("<I", b)[0] == 0x10 and U("<I", b, 0x10)[0] == MAGIC


def drawer(b):
    vertex, pixel, vertex_code, pixel_code = U("<4I", b)
    return [stage(b, vertex, vertex_code), stage(b, pixel, pixel_code)]
