"""Shader keys, answers and miss records: the Python side of runtime/gfx/gfx_shader.c, which has the same formulas.

  code hash   sha256(stage u32, control section (control_section), length u64, code[0 .. length], c1 length u32, c1)
  use mask    per code: the texture and image slots the translation asked about, the attribute locations a vertex shader
              reads and the colour outputs a fragment shader writes. Stored under sha256("FFSU", identity, code hash)
  key         sha256("FFSK", version, identity, host answers, code hash, answers with what the mask leaves out zeroed)
  provisional the same with "FFSP" and every answer: the name of a shader whose mask is not known yet
  identity    the translator's (build_xlate.py), or the project's own; see effective_identity

The marks FFSK, FFSU and FFSP are hashed: another name would make every existing pack and recipe useless.
"""
import hashlib
import json
import os
import struct

VERSION = 1
HOST = "f64=1 sg=64"                        # what the PS4's driver answers: shaderFloat64, subgroups of 64
C2_LAYOUT = (0x20, 0x120, 0x168, 0x568)     # combined, image, texture and sampler handles in c[2]
NO_IDENTITY = bytes(32)                     # what a runtime without a pack and a translator uses

CONTROL = 0x880                             # the NVN control section: c1 offset, length, stage, early depth, ...
C1_OFFSET, LENGTH, EARLY, LOCAL, SHARED = 0x700, 0x704, 0x718, 0x748, 0x754
CODE_SKIP = 0x30                            # graphics code starts after the first 0x30 bytes of the program
STAGES = {"vs": 0, "ps": 4, "cs": 5}        # NVNshaderStage

# Answers as key bytes: tex[32], image type[32], image format[32], attribute[32], colour output[8], shared bytes u32
ANSWERS = 140
TEX = (None, "1d", "1darray", "buffer", "2d", "2darray", "2dms", "2dmsarray", "3d", "cube", "cubearray")
FMT = (None, "R8Unorm", "R8Snorm", "R8Uint", "R8Sint", "R16Float", "R16Unorm", "R16Snorm", "R16Uint", "R16Sint",
       "R32Float", "R32Uint", "R32Sint", "R8G8Unorm", "R8G8Snorm", "R8G8Uint", "R8G8Sint", "R16G16Float", "R16G16Unorm",
       "R16G16Snorm", "R16G16Uint", "R16G16Sint", "R32G32Float", "R32G32Uint", "R32G32Sint", "R8G8B8A8Unorm",
       "R8G8B8A8Snorm", "R8G8B8A8Uint", "R8G8B8A8Sint", "R16G16B16A16Float", "R16G16B16A16Unorm", "R16G16B16A16Snorm",
       "R16G16B16A16Uint", "R16G16B16A16Sint", "R32G32B32A32Float", "R32G32B32A32Uint", "R32G32B32A32Sint",
       "R10G10B10A2Unorm", "R10G10B10A2Uint", "R11G11B10Float")
KIND = ("float", "sint", "uint")
BUFFER, TEX_2D, UINT = TEX.index("buffer"), TEX.index("2d"), KIND.index("uint")


def read(path, mode="rb"):
    with open(path, mode) as f:
        return f.read()


def write(path, data):
    """Writes a file so that nobody ever sees half of it."""
    tmp = f"{path}.{os.getpid()}.tmp"
    try:
        with open(tmp, "wb") as f:
            f.write(data)
        os.replace(tmp, path)
    except BaseException:                   # (a full disk gets back what was taken of it)
        if os.path.exists(tmp):
            os.remove(tmp)
        raise


def effective_identity(identity, c2_layout=C2_LAYOUT):
    """The identity the keys hold. The c[2] layout is an input of the translation that the answers do not show, so one
    that is not the default is mixed in; with the default the identity stays as it is."""
    if tuple(c2_layout) == C2_LAYOUT:
        return identity
    return hashlib.sha256(identity + b"c2" + struct.pack("<4I", *c2_layout)).digest()


def control_section(b):
    """The control section at the start of b as the keys have it: the bytes it says it has at +0x20 (0x880 of recent
    compilers, fewer of older ones), zeros after them. What lies behind a short one in the game's memory is not its
    own: other shaders, or addresses that are new in every run."""
    size, = struct.unpack_from("<I", b, 0x20)
    return b[:size].ljust(CONTROL, b"\0") if SHARED + 4 <= size < CONTROL else b[:CONTROL]


def code_hash(stage, control, code):
    """code: the NVN program data up to the length the control section names (graphics: with the first 0x30 bytes)"""
    c1 = code[struct.unpack_from("<I", control, C1_OFFSET)[0]:]
    return hashlib.sha256(struct.pack("<I", STAGES[stage]) + control_section(control) + struct.pack("<Q", len(code)) +
                          code + struct.pack("<I", len(c1)) + c1).digest()


def use_name(identity, code):
    return hashlib.sha256(b"FFSU" + identity + code).digest()


def make_key(magic, identity, host, code, answers):
    return hashlib.sha256(magic + struct.pack("<I", VERSION) + identity + host.encode() + code + answers).digest()


def provisional_key(identity, host, code, answers):
    return make_key(b"FFSP", identity, host, code, answers)


def final_key(identity, host, code, answers, mask):
    return make_key(b"FFSK", identity, host, code, masked(answers, mask))


def masked(answers, mask):
    """The answers with those outside the use mask (tex, img, attributes, colour outputs) zeroed."""
    tex, img, attrs, fouts = mask
    o = bytearray(answers)
    for i in range(32):
        if not tex >> i & 1:
            o[i] = 0
        if not img >> i & 1:
            o[32 + i] = o[64 + i] = 0
        if not attrs >> i & 1:
            o[96 + i] = 0
    for i in range(8):
        if not fouts >> i & 1:
            o[128 + i] = 0
    return bytes(o)


def plain_answers(texture=TEX_2D, shared=0):
    """What most draws answer, and the runtime's harvest writes: every texture of one type, no images, floats."""
    return bytes([texture] * 32) + bytes(104) + struct.pack("<I", shared)


def job(name, stage, control, c1, code_path, answers, c2_layout=C2_LAYOUT):
    """The translator's job of a shader, its keys in the order gfx_shader.c build_request writes them."""
    a = answers
    img = {str(i): {"type": TEX[a[32 + i]], "fmt": FMT[a[64 + i]] if 0 < a[64 + i] < len(FMT) else "R8G8B8A8Unorm"}
           for i in range(32) if a[32 + i]}
    j = {"key": name, "stage": stage, "debug": False, "code": code_path, "c1": c1.hex(),
         "tex": {str(i): TEX[a[i]] for i in range(32) if a[i]}, "img": img,
         "attr": {str(i): KIND[a[96 + i]] for i in range(32) if a[96 + i]},
         "fout": {str(i): KIND[a[128 + i]] for i in range(8) if a[128 + i]},
         "shared": struct.unpack_from("<I", a, 136)[0]}
    if stage == "cs":
        j["local"] = list(struct.unpack_from("<3I", control, LOCAL))
    if stage == "ps" and control[EARLY] & 1:
        j["early_fragment_tests"] = True
    j["subgroup"] = 64
    return with_layout(j, c2_layout)


def with_layout(j, c2_layout):
    """A job with the c[2] layout as its last keys, unless that is the default one."""
    j = {k: v for k, v in j.items() if k not in ("comb_base", "img_base", "tex_base", "samp_base")}
    if tuple(c2_layout) != C2_LAYOUT:
        j.update(zip(("comb_base", "img_base", "tex_base", "samp_base"), c2_layout))
    return j


class Record:
    """A miss record: <dir>/<name>.miss beside <dir>/code/<code hash>.bin (the code as the translator reads it)."""

    def __init__(self, fields, path=""):
        self.path = str(path)
        self.job = json.loads(fields["request"])["job"]
        raw = lambda k: bytes.fromhex(fields[k])
        self.code, self.answers, self.identity = raw("code_hash"), raw("answers"), raw("xlate_id")
        self.host, self.magic, self.stage = fields["host"], fields["magic"], fields["stage"]
        if len(self.code) != 32 or len(self.answers) != ANSWERS or len(self.identity) != 32 or \
                self.stage not in STAGES or self.magic not in ("FFSK", "FFSP"):
            raise ValueError("fields of another size")

    @classmethod
    def read(cls, path):
        """ValueError for a file that is not a whole record."""
        try:
            return cls(dict(line.partition(" ")[::2] for line in read(path, "r").splitlines()), path)
        except (KeyError, ValueError, TypeError) as e:
            raise ValueError(f"{path} is not a whole miss record ({e})") from None

    def text(self):
        """As gfx_shader.c miss_write makes it, byte for byte."""
        req = json.dumps({"job": self.job, "out": ""}, separators=(",", ":"))
        return (f"request {req}\ncode_hash {self.code.hex()}\nanswers {self.answers.hex()}\nhost {self.host}\n"
                f"xlate_id {self.identity.hex()}\nmagic {self.magic}\nstage {self.stage}\n")

    @classmethod
    def new(cls, stage, control, c1, code, answers, identity, host=HOST, c2_layout=C2_LAYOUT):
        """The provisional record of a shader; its .name is the file's."""
        name = provisional_key(identity, host, code, answers).hex()
        j = job(name, stage, control, c1, f"code/{code.hex()}.bin", answers, c2_layout)
        return cls({"request": json.dumps({"job": j}), "code_hash": code.hex(), "answers": answers.hex(), "host": host,
                    "xlate_id": identity.hex(), "magic": "FFSP", "stage": stage})

    @property
    def name(self):
        return self.job["key"]

    @property
    def code_file(self):
        return os.path.join(os.path.dirname(self.path), "code", self.code.hex() + ".bin")

    def provisional(self, identity):
        return provisional_key(identity, self.host, self.code, self.answers)

    def key(self, identity, mask):
        """The key the runtime looks for under this identity once the code's use mask is known; None without one."""
        return final_key(identity, self.host, self.code, self.answers, mask) if mask else None


def record_files(folders):
    """The .miss files below some folders, sorted within each."""
    out = []
    for d in folders:
        found = [os.path.join(p, n) for p, _, names in os.walk(d) for n in names if n.endswith(".miss")]
        out += sorted(found)
    return out


def records(folders):
    """Every whole record below some folders; one line for each that is damaged."""
    for p in record_files(folders):
        try:
            yield Record.read(p)
        except ValueError as e:
            print(f"passed over: {e}")
