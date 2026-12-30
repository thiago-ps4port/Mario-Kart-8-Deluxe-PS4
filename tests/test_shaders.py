"""The shader tools on records, modules and a container made here, without any game's data:

    python3 -m unittest tests/test_shaders.py          from the toolkit's folder

A small script stands in for the translator (Linux only, as the runtime's own translator process is).
"""
import argparse
import contextlib
import hashlib
import importlib.util
import io
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

TOOLKIT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLKIT))

from nx2jaguar import build, package, shaders as command  # noqa: E402
from nx2jaguar.project import Project, ProjectError  # noqa: E402
from shaders import ShaderError, ahead, build_xlate, misses, pack, pipelines, recipes, spirv  # noqa: E402
from shaders.keys import (BUFFER, C2_LAYOUT, CONTROL, HOST, NO_IDENTITY, SHARED, TEX_2D, UINT, Record,  # noqa: E402
                          code_hash, control_section, effective_identity, final_key, plain_answers, provisional_key,
                          use_name, write)

LZ4 = importlib.util.find_spec("lz4") is not None
IDENTITY, OTHER = bytes(range(32)), bytes(range(100, 132))
SHIFTED = (0x40, 0x140, 0x188, 0x588)


def module(model, inputs=(), outputs=(), extra=()):
    """A SPIR-V module that declares an entry point and its interface, and has an empty function."""
    ids = {("in", n): 10 + n for n in inputs} | {("out", n): 50 + n for n in outputs}
    ops = [(spirv.CAPABILITY, 1), (spirv.ENTRY, model, 1, 0x6e69616d, 0)]
    ops += [(spirv.DECORATE, i, 30, n) for (_, n), i in ids.items()]
    ops += [*extra, (22, 2, 32), (32, 3, 1, 2), (32, 4, 3, 2)]
    ops += [(spirv.VARIABLE, 3 if k == "in" else 4, i, 1 if k == "in" else 3) for (k, _), i in ids.items()]
    ops += [(19, 5), (33, 6, 5), (spirv.FUNCTION, 5, 1, 0, 6), (248, 7), (253,), (56,)]
    return spirv.pack([spirv.MAGIC, 0x10300, 0, 100, 0] + [w for op, *a in ops for w in (len(a) + 1 << 16 | op, *a)])


TRANSLATOR = f"""#!{sys.executable}
import json, sys
sys.path.insert(0, {str(TOOLKIT)!r})
from tests.test_shaders import translate_like
if sys.argv[1:] != ["--serve"]:
    sys.exit("only --serve")
for line in sys.stdin:
    print(translate_like(json.loads(line)), flush=True)
"""


def translate_like(request):
    """What the translator does with a request, for the made-up code "ask <texture slots> [fail]"."""
    job, out = request["job"], request["out"]
    text = Path(job["code"]).read_bytes().split(b"\0")[0].decode().split()
    if "fail" in text:
        return "error no such instruction"
    asked = [int(s) for s in text[1].split(",")]
    stage = job["stage"]
    spv = module({"vs": 0, "ps": 4, "cs": 5}[stage], [0, 1] if stage == "vs" else [], [0] if stage == "ps" else [])
    res = {"key": job["key"], "textures": [{"binding": s, "type": job["tex"].get(str(s)), "array": 0} for s in asked],
           "tex_queried": asked, "img_queried": [], "layout": [job.get("comb_base"), job.get("samp_base")]}
    Path(out, job["key"] + ".spv").write_bytes(spv)
    Path(out, job["key"] + ".res.json").write_text(json.dumps(res))
    return "ok " + job["key"]


def program(stage, text, shared=0):
    """(control section, code up to its length) of a made-up shader"""
    code = (bytes(0x30) if stage != "cs" else b"") + text.encode().ljust(64, b"\0") + struct.pack("<2f", 1, 2)
    control = bytearray(CONTROL)
    struct.pack_into("<II", control, 0x700, len(code) - 8, len(code))
    struct.pack_into("<I", control, SHARED, shared)
    return bytes(control), code


def record(folder, stage, text, answers, identity=IDENTITY, layout=C2_LAYOUT):
    """Writes a miss record as the console does; returns it"""
    control, code = program(stage, text)
    r = Record.new(stage, control, code[-8:], code_hash(stage, control, code), answers, identity, HOST, layout)
    os.makedirs(os.path.join(folder, "code"), exist_ok=True)
    write(os.path.join(folder, "code", r.code.hex() + ".bin"), code[0 if stage == "cs" else 0x30:])
    write(os.path.join(folder, r.name + ".miss"), r.text().encode())
    return r


def state(colour=37, ncolor=1, blend=0, seed=0):
    s = bytearray(recipes.SIZE - recipes.STATE)
    struct.pack_into("<I", s, 0, colour)
    struct.pack_into("<3I", s, recipes.NCOLOR, ncolor, 1, seed)
    struct.pack_into("<I", s, recipes.BLENDING, blend)
    return bytes(s)


class Case(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(prefix="nx2j_shaders_")
        self.addCleanup(shutil.rmtree, self.dir)
        self.said = io.StringIO()
        quiet = contextlib.redirect_stdout(self.said)
        quiet.__enter__()
        self.addCleanup(quiet.__exit__, None, None, None)

    def at(self, *names):
        return os.path.join(self.dir, *names)

    def cache(self, shaders, identity=IDENTITY, uses=(), name="cache", host=HOST):
        """A shader cache with {key: SPIR-V} and [(code hash, mask)]"""
        os.makedirs(self.at(name, "use"), exist_ok=True)
        write(self.at(name, "xlate.id"), identity.hex().encode())
        for key, spv in shaders.items():
            for ending, data in ((".spv", spv), (".res.json", b'{"textures": []}'), (".host", host.encode())):
                write(self.at(name, key.hex() + ending), data)
        for code, mask in uses:
            file = self.at(name, "use", use_name(identity, code).hex() + ".use")
            write(file, ("%08x %08x %08x %08x\n" % mask).encode())
        return self.at(name)

    def pack(self, *caches, identity=IDENTITY, compress=LZ4, **options):
        pack.make(self.at("shaders.pack"), caches, identity, compress=compress, **options)
        return pack.Pack(self.at("shaders.pack"))


class Keys(Case):
    """The formulas are shared with the runtime and with every pack that was made: these values must never change."""

    def test_formulas(self):
        control, code = program("ps", "ask 1")
        h = code_hash("ps", control, code)
        self.assertEqual(h, hashlib.sha256(struct.pack("<I", 4) + control + struct.pack("<Q", len(code)) + code +
                                           struct.pack("<I", 8) + code[-8:]).digest())
        a = bytes(range(140))
        self.assertEqual(provisional_key(IDENTITY, HOST, h, a),
                         hashlib.sha256(b"FFSP\1\0\0\0" + IDENTITY + b"f64=1 sg=64" + h + a).digest())
        self.assertEqual(use_name(IDENTITY, h), hashlib.sha256(b"FFSU" + IDENTITY + h).digest())
        m = bytearray(140)
        m[1], m[32 + 2], m[64 + 2], m[96 + 3], m[128 + 4], m[136:] = 1, 34, 66, 99, 132, bytes(range(136, 140))
        self.assertEqual(final_key(IDENTITY, HOST, h, a, (2, 4, 8, 16)),
                         hashlib.sha256(b"FFSK\1\0\0\0" + IDENTITY + b"f64=1 sg=64" + h + m).digest())

    def test_code_hash_as_the_runtime_has_it(self):
        """gfx_shader.c's own lines, compiled: also for a control section that is shorter than the usual one and has
        something else behind it"""
        source = (TOOLKIT / "runtime/gfx/gfx_shader.c").read_text()
        cut = lambda start, end: source[source.index(start):source.index(end, source.index(start))]
        test = "#include <stdint.h>\n#include <stdio.h>\n#include <string.h>\n#include \"sha256.h\"\n" + \
            cut("#define CONTROL_SIZE", "\n\n") + "\n" + \
            cut("// The control section as the keys have it", "// The sha256 above reads") + """
int main(void) {
    static uint8_t b[1 << 16], whole[CONTROL_SIZE], h[32];
    size_t n = fread(b, 1, sizeof b, stdin);
    uint32_t c1, len;
    memcpy(&c1, b + 0x700, 4), memcpy(&len, b + 0x704, 4);
    if (n != CONTROL_SIZE + len) return 1;
    code_sha(4, control_section(b, whole), b + CONTROL_SIZE, len, b + CONTROL_SIZE + c1, len - c1, h);
    for (int i = 0; i < 32; i++) printf("%02x", h[i]);
}
"""
        subprocess.run([build.tool("clang"), "-Wall", "-Werror", "-I", TOOLKIT / "runtime/gfx", "-x", "c", "-", "-o",
                        self.at("hash"), TOOLKIT / "runtime/gfx/sha256.c"], input=test, text=True, check=True)
        control, code = program("ps", "ask 1")
        hashes = {}
        for size in (CONTROL, 0x7d1, 0x758, 0x757, 0, 0xc28):
            for junk in (b"\0", b"\xaa"):
                c = bytearray(control)
                struct.pack_into("<I", c, 0x20, size)
                if size < CONTROL:
                    c[max(size, 0x758):] = junk * (CONTROL - max(size, 0x758))
                said = subprocess.run([self.at("hash")], input=bytes(c) + code, capture_output=True, check=True).stdout
                for given in (bytes(c), control_section(bytes(c))):
                    self.assertEqual(said.decode(), code_hash("ps", given, code).hex(), hex(size))
                hashes.setdefault(size, set()).add(said)
        self.assertEqual({size: len(h) for size, h in hashes.items()},
                         {CONTROL: 1, 0x7d1: 1, 0x758: 1, 0x757: 2, 0: 2, 0xc28: 1})

    def test_shader_loaded_to_the_place_of_another(self):
        """vk_backend.c's own lines, compiled: a draw gets the shader its program was made of, also when a game has
        freed another one of the same length there. Programs that are drawn again cost no look at their code. A draw
        that can do without its shader is told to come back while that is read, the others get it."""
        source = (TOOLKIT / "runtime/gfx/vk_backend.c").read_text()
        cut = lambda start, end: source[source.index(start):source.index(end, source.index(start))]
        stage = next(x for x in (TOOLKIT / "runtime/gfx/nvn_obj.h").read_text().splitlines() if "} p_prog_stage;" in x)
        test = "#include <stdint.h>\n#include <stdio.h>\n#include <string.h>\n" + stage + """
typedef int VkFormat, GfxShaderAnswers, GfxShader;
typedef struct { const void *prog; int stages; unsigned present; uint64_t serial; p_prog_stage st[3]; } p_bind_program;
enum { NVN_SHADER_STAGE_VERTEX, NVN_SHADER_STAGE_FRAGMENT, NVN_SHADER_STAGE_COMPUTE = 5, GFX_STAGE_VS = 0,
       NVN_SHADER_STAGE_GEOMETRY_BIT = 4, GFX_STAGE_FS = 4, GFX_STAGE_CS = 5, NX_GFX_GEOMETRY_LAYER = 0,
       OP_BIND_PROGRAM, PART_SHADERS };
static const int prog_bits[3] = {1, 2, 32};
static struct { uint64_t prog; p_prog_stage sh[3]; int gs; } S;
static GfxShader shaders[256];
static int looks, reading;
static struct { int shaders_got; } ff_perf;
static int part_to(int part) { return part; }
static int gfx_shader_reading(int st, const uint8_t *ctl, const uint8_t *code, uint64_t n, const GfxShaderAnswers *a) { return reading; }
static int guest_src(uintptr_t a, uint64_t n) { return a && n; }
static int gfx_shader_unread(void) { return 0; }
static uint64_t hash64(const void *p, uint64_t n) { uint64_t h; memcpy(&h, p, 8); return h / 64 + n; }
static const GfxShader *gfx_shader_get(int st, const uint8_t *ctl, const uint8_t *code, uint64_t n, const uint8_t *c1,
                                       const GfxShaderAnswers *a) { looks++; return &shaders[code[n - 1]]; }
""" + cut("typedef struct {\n    uint64_t tex[32], img[16], reg;", "static AnswersMemo *answers_memo(") + """
static AnswersMemo *answers_memo(int k, int st, const uint8_t *ctl) { return &g_ans[k]; }
""" + cut("// Last results of gfx_shader_get by", "// ---- graphics pipelines") + """
static int state_can_miss(const DrawWait *d) { return d->n[0]; }
static void bind(const void *a) { switch (OP_BIND_PROGRAM) {
""" + cut("    case OP_BIND_PROGRAM: {", "    case OP_BIND_STATE: {") + """} }
static uint8_t ctl[0x880], code[2][64];
static void draw(uint64_t serial, int at) {
    p_bind_program b = {ctl, 1, 1, serial, {{ctl, code[at], 64, 0}}};
    int unbound;
    bind(&b);
    const GfxShader *s = stage_shader(0, &unbound, NULL);
    printf("%d:%d ", (int)(s - shaders), looks);
}
int main(void) {
    code[0][63] = 1, code[1][63] = 2;
    draw(5, 0), draw(5, 0), draw(6, 1), draw(5, 0), draw(6, 1);
    draw(8, 0), draw(5, 0), draw(8, 0);              // one more program of the first shader
    code[0][63] = 3;                                 // the archive is freed, another one loaded to its place
    draw(9, 0), draw(9, 0), draw(6, 1), draw(9, 0);
    code[0][63] = 4, reading = 1;
    for (int may = 1; may >= 0; may--) {
        p_bind_program b = {ctl, 1, 1, 10, {{ctl, code[0], 64, 0}}};
        DrawWait w = {2, {may, 36, 1}, 0};
        int unbound;
        bind(&b);
        const GfxShader *s = stage_shader(0, &unbound, &w);
        printf("%d:%d ", s ? (int)(s - shaders) : -1, w.later);
    }
}
"""
        subprocess.run([build.tool("clang"), "-Wall", "-Werror", "-Wno-unused-parameter", "-x", "c", "-", "-o",
                        self.at("memo")], input=test, text=True, check=True)
        said = subprocess.run([self.at("memo")], capture_output=True, text=True, check=True).stdout.split()
        self.assertEqual(said, ["1:1", "1:1", "2:2", "1:2", "2:2", "1:3", "1:3", "1:3", "3:4", "3:4", "2:4", "3:4", "-1:1", "4:0"])

    def test_draws_that_may_be_left_out(self):
        """vk_backend.c's own lines, compiled: a draw is left out for a moment only where the next frame draws anew, and
        one that turns out to stay is said"""
        source = (TOOLKIT / "runtime/gfx/vk_backend.c").read_text()
        cut = lambda start, end: source[source.index(start):source.index(end, source.index(start))]
        test = "#include <stdint.h>\n#include <stdio.h>\n" + """
typedef struct { uint32_t w, h, rt_run, clear_run, again_run; uint64_t rt_at, clear_at, again_at, miss_at, last_use; struct { int vk; } tf; } VTex;
typedef struct { int cls, n[3], later; } DrawWait;
static struct { int ncolor; VTex *ct[8], *dt; struct { int dt, dw; } ds; struct { int blend_en; } color; } S;
static struct { uint64_t presents; } st;
static struct { int pipeline_skips; } ff_perf;
static uint64_t g_missed_at;
enum { SKIP_NONE, SKIP_EFFECTS, SKIP_ANY };
static struct { int skip; } pb = {SKIP_ANY};
static VTex scene = {1600, 900}, dynamic = {960, 540}, atlas = {512, 512}, shadow = {1024, 1024}, moving = {256, 256}, once = {256, 256}, *all[] = {&scene, &atlas, 0};
static VTex **g_tex = all;
static uint32_t g_tex_cap = 3;
#define rt_log(...) printf(__VA_ARGS__)
static void tex_uses(void) {}
""" + cut("#define SKIP_RUN 8", "static int key_is_effect") + \
            cut("static void run_seen(", "static VTex *tex_make(") + \
            cut("static uint32_t g_shown_w, g_shown_h;", "static int is_key_object(") + """
static int into(VTex *c, VTex *z) {
    S.ncolor = c != 0, S.ct[0] = c, S.dt = z;
    if (c) run_seen(&c->rt_run, &c->rt_at), c->last_use = st.presents;
    return targets_anew();
}
int main(void) {
    printf("%d ", into(&scene, 0));                      // nothing was shown yet
    g_shown_w = 1600, g_shown_h = 900;
    printf("%d%d%d ", into(&scene, 0), into(&dynamic, 0), into(&atlas, 0));
    pb.skip = SKIP_EFFECTS;                              // a single effect: only colour drawn in many presents in a row
    printf("%d ", into(&scene, 0));
    pb.skip = SKIP_ANY;
    for (st.presents = 1; st.presents <= 9; st.presents++) {   // one drawn in every present, one cleared too, one put away
        run_seen(&moving.again_run, &moving.again_at);
        printf("%d%d", into(&atlas, 0), into(0, &shadow));
        run_seen(&shadow.clear_run, &shadow.clear_at);
        printf("%d ", into(0, &shadow));
    }
    printf("%d%d ", into(&moving, 0), into(0, &moving));
    run_seen(&once.again_run, &once.again_at);           // described anew for the first time: may stay for good
    printf("%d%d ", into(&once, 0), into(0, &once));
    st.presents = 20;                                    // drawn once again
    printf("%d%d ", into(&atlas, 0), into(0, &shadow));
    DrawWait quad = {2, {0, 4, 1}}, box = {2, {1, 36, 1}}, lines = {1, {1, 36, 1}};
    S.ds.dt = S.ds.dw = 1;
    printf("%d%d%d%d", is_object(&quad, 0), is_object(&quad, 1), is_object(&box, 0), is_object(&lines, 1));
    S.ds.dw = 0;
    printf("%d", is_object(&box, 0));                    // the sky
    S.color.blend_en = 1;
    printf("%d ", is_object(&box, 0));
    into(&scene, 0), draw_missed(), into(&atlas, 0), draw_missed();
    for (st.presents++; st.presents <= 64; st.presents++) {
        into(&scene, 0), atlas.last_use = st.presents;
        tex_misses_check();
    }
}
"""
        subprocess.run([build.tool("clang"), "-Wall", "-Werror", "-Wno-missing-field-initializers", "-x", "c", "-", "-o",
                        self.at("rule")], input=test, text=True, check=True)
        said = subprocess.run([self.at("rule")], capture_output=True, text=True, check=True).stdout.split(" ", 16)
        self.assertEqual(said[:16], ["0", "110", "0", *["000"] * 6, "100", "101", "111", "11", "00", "00", "011001"])
        self.assertEqual(said[16].count("a target of"), 1)
        self.assertTrue(said[16].startswith("vk: a target of 512x512"))

    def test_fixed_values(self):
        a = plain_answers(TEX_2D, 16)
        self.assertEqual(final_key(IDENTITY, HOST, OTHER, a, (3, 0, 0, 1)).hex(),
                         "ed9f5741654e78ff9b03036a5251f712b4d15e35f6419e1ba0ab5523a9dbb297")
        self.assertEqual(effective_identity(IDENTITY, SHIFTED).hex(),
                         "f70b61f89942c8a673e48b6a56f71ee098cbf33397cd725f550c31853b845887")

    def test_layout_is_part_of_the_identity(self):
        self.assertEqual(effective_identity(IDENTITY), IDENTITY)
        self.assertEqual(effective_identity(IDENTITY, list(C2_LAYOUT)), IDENTITY)
        mixed = hashlib.sha256(IDENTITY + b"c2" + struct.pack("<4I", *SHIFTED)).digest()
        self.assertEqual(effective_identity(IDENTITY, SHIFTED), mixed)

    def test_identity_does_not_depend_on_the_system(self):
        """The order of the translator's files in its identity is by their names as written, on Windows too"""
        names = ["B.cs", "a.cs", "b/Z.cs", "b/a.cs"]
        for n in names:
            os.makedirs(os.path.dirname(self.at("vendor", n)), exist_ok=True)
            write(self.at("vendor", n), n.encode())
        write(self.at("x.csproj"), b"")
        project, h = Path(self.at("x.csproj")), hashlib.sha256()
        for n, p in [(p.name, p) for p in (build_xlate.HERE / "Program.cs", project)] + \
                    [("vendor/" + n, Path(self.at("vendor", n))) for n in names]:
            data = p.read_bytes().replace(b"\r\n", b"\n")
            h.update(f"{n}\0{hashlib.sha256(data).hexdigest()}\n".encode())
        self.assertEqual(build_xlate.identity(Path(self.at("vendor")), project, []), h.hexdigest())

    def test_record_text(self):
        answers = bytearray(plain_answers(BUFFER))
        answers[32 + 1], answers[64 + 1], answers[96 + 2], answers[128] = TEX_2D, 10, UINT, UINT
        r = record(self.at("m"), "ps", "ask 1", bytes(answers))
        again = Record.read(self.at("m", r.name + ".miss"))
        self.assertEqual(again.text(), r.text())
        self.assertEqual(again.name, provisional_key(IDENTITY, HOST, r.code, bytes(answers)).hex())
        self.assertEqual(list(again.job), ["key", "stage", "debug", "code", "c1", "tex", "img", "attr", "fout",
                                           "shared", "subgroup"])
        self.assertEqual((again.job["img"], again.job["attr"], again.job["fout"]),
                         ({"1": {"type": "2d", "fmt": "R32Float"}}, {"2": "uint"}, {"0": "uint"}))
        r = record(self.at("m"), "ps", "ask 1", bytes(answers), layout=SHIFTED)
        self.assertEqual(list(r.job)[-5:], ["subgroup", "comb_base", "img_base", "tex_base", "samp_base"])
        write(self.at("m", "00.miss"), b"request {")
        self.assertEqual(len(list(misses.records([self.at("m")]))), 1)
        self.assertIn("not a whole miss record", self.said.getvalue())


class Files(Case):
    def test_full_disk(self):
        """Neither the file nor a part of it is left, and it is said"""
        small = ("import resource, sys; from shaders.keys import write\n"
                 "resource.setrlimit(resource.RLIMIT_FSIZE, (5000, 5000))\nwrite(sys.argv[1], bytes(9999))")
        said = subprocess.run([sys.executable, "-c", small, self.at("x")], capture_output=True, text=True, cwd=TOOLKIT)
        self.assertNotEqual(said.returncode, 0)
        self.assertIn("OSError", said.stderr)
        self.assertEqual(os.listdir(self.dir), [])


class Packs(Case):
    def test_empty(self):
        for caches in ((), (self.at("nothing"),)):
            p = self.pack(*caches)
            self.assertEqual((p.identity, p.host, p.uses, p.keys, len(p.data)), (IDENTITY, HOST, {}, {}, 72))

    def test_contents(self):
        a, b, c = (bytes([i]) * 32 for i in (1, 2, 3))
        cache = self.cache({a: module(4), b: module(5)}, uses=[(OTHER, (1, 2, 3, 4))])
        self.cache({c: module(0)}, name="linux", host="f64=1 sg=8")
        for compress in {False, LZ4}:
            p = self.pack(cache, self.at("linux"), compress=compress)
            self.assertEqual([(k, spirv.model(s), json.loads(r)) for k, s, r in p.entries()],
                             [(a, 4, {"textures": []}), (b, 5, {"textures": []})])
            self.assertEqual((p.version, p.mask(OTHER), p.mask(a)), (1 + compress, (1, 2, 3, 4), None))
        self.assertIn("1 for other hosts", self.said.getvalue())

    def test_first(self):
        a, b = bytes([1]) * 32, bytes([2]) * 32
        write(self.at("list.nxj"), recipes.graphics(b, a, state()))
        p = self.pack(self.cache({a: module(4), b: module(0)}), compress=False, first=[self.at("list.nxj")])
        offset = lambda k: struct.unpack_from("<Q", p.data, p.keys[k] + 32)[0]
        self.assertLess(offset(b), offset(a))

    def test_reorder(self):
        """Only the places change: the shaders of the recipes come first, in their order"""
        keys = [bytes([i]) * 32 for i in range(5)]
        cache = self.cache({k: module(0 if i % 2 else 4, range(i)) for i, k in enumerate(keys)},
                           uses=[(OTHER, (1, 2, 3, 4))])
        lists = [self.at("list.nxj")]
        write(lists[0], recipes.graphics(keys[3], keys[4], state()) + recipes.graphics(keys[1], keys[4], state()))
        self.assertFalse(pack.reorder(self.pack(cache, compress=False).path, lists))    # (version 1 has no fixed order)
        if LZ4:
            p = self.pack(cache)
            self.assertTrue(pack.reorder(p.path, lists))
            new = pack.Pack(p.path)
            self.assertEqual(pack.seeks(new, lists), (0, 3))
            self.assertEqual((list(new.entries()), new.uses, new.identity, new.host, len(new.data)),
                             (list(p.entries()), p.uses, p.identity, p.host, len(p.data)))
            offset = lambda k: struct.unpack_from("<Q", new.data, new.keys[k] + 32)[0]
            self.assertEqual(sorted(keys, key=offset), [keys[i] for i in (3, 4, 1, 0, 2)])
            self.assertFalse(pack.reorder(p.path, lists))

    def test_half_written_entries_stay_out(self):
        whole = module(spirv.FRAGMENT, [], [0])
        cache = self.cache({IDENTITY: whole, OTHER: whole[:-8], bytes(32): whole})
        write(self.at("cache", bytes(32).hex() + ".res.json"), b'{"textures": [')
        self.assertEqual(list(self.pack(cache).keys), [IDENTITY])
        self.assertIn("left out: 1 with a damaged res.json; left out: 1 that are not SPIR-V", self.said.getvalue())

    def test_damaged_use_mask_is_said(self):
        cache = self.cache({}, uses=[(IDENTITY, (1, 0, 0, 0)), (OTHER, (2, 0, 0, 0))])
        write(self.at("cache", "use", use_name(IDENTITY, OTHER).hex() + ".use"), b"0000")
        p = self.pack(cache)
        self.assertEqual((p.mask(IDENTITY), p.mask(OTHER)), ((1, 0, 0, 0), None))
        self.assertIn("left out: 1 use masks that cannot be read", self.said.getvalue())

    def test_other_identity(self):
        with self.assertRaisesRegex(ShaderError, "filled under identity"):
            self.pack(self.cache({OTHER: module(4)}, identity=OTHER))

    @unittest.skipUnless(LZ4, "no python-lz4")
    def test_lz4_without_the_package(self):
        data = b"abcabcabcabcabcabcabc" * 50 + os.urandom(300) + bytes(1000)
        import lz4.block
        small = lz4.block.compress(data, store_size=False)
        hidden = {n: sys.modules.pop(n) for n in list(sys.modules) if n.split(".")[0] == "lz4"}
        sys.modules["lz4"] = None
        try:
            self.assertEqual(pack.lz4_block(small, len(data)), data)
        finally:
            sys.modules.update(hidden)


class Fixes(Case):
    def fixes(self, *rows):
        write(self.at("fixes.json"), json.dumps({"fixes": rows}).encode())
        return self.at("fixes.json")

    def test_matches_nothing(self):
        cache = self.cache({OTHER: module(4)})
        file = self.fixes({"name": "the lost one", "apply": "bound_texel_buffers", "keys": ["0" * 16]})
        with self.assertRaisesRegex(ShaderError, "the lost one"):
            self.pack(cache, fixes_file=file)
        self.assertFalse(os.path.exists(self.at("shaders.pack")))
        self.assertEqual(len(self.pack(cache, fixes_file=file, partial=True).keys), 1)
        self.assertEqual(len(self.pack(fixes_file=file).keys), 0)   # with nothing recorded there is nothing to match

    def test_does_not_fit(self):
        file = self.fixes({"name": "buffers", "apply": "bound_texel_buffers", "keys": [OTHER.hex()[:16]]})
        with self.assertRaisesRegex(ShaderError, "buffers: does not fit shader"):
            self.pack(self.cache({OTHER: module(4)}), fixes_file=file)

    def test_file(self):
        for row, what in (({"name": "x", "apply": "magic", "keys": ["0" * 16]}, "'apply' can be"),
                          ({"name": "x", "apply": "texture_as_3d", "keys": ["0" * 16]}, "needs binding"),
                          ({"name": "x", "apply": "bound_texel_buffers"}, "which shaders"),
                          ({"name": "x", "apply": "bound_texel_buffers", "keys": ["12"]}, "16 or more"),
                          ({"name": "x", "apply": "bound_texel_buffers", "keys": ["0" * 16], "key": 1},
                           "unknown key 'key'")):
            with self.assertRaisesRegex(ShaderError, what):
                self.pack(fixes_file=self.fixes(row))

    def test_formats_are_declared(self):
        image = (spirv.TYPE_IMAGE, 90, 2, 1, 0, 0, 0, 2, 13)            # R16f: needs StorageImageExtendedFormats
        capability = lambda spv: [a[0] for op, a in spirv.declarations(spirv.words(spv)) if op == spirv.CAPABILITY]
        a, b = bytes([1]) * 32, bytes([2]) * 32
        p = self.pack(self.cache({a: module(5, extra=[image]), b: module(5)}))
        self.assertEqual([capability(p.entry(k)[0]) for k in (a, b)], [[49, 1], [1]])


@unittest.skipIf(os.name == "nt", "the stand-in translator is a script")
class Misses(Case):
    def translator(self):
        write(self.at("xlate"), TRANSLATOR.encode())
        os.chmod(self.at("xlate"), 0o755)
        return self.at("xlate")

    def translate(self, *folders, identity=IDENTITY, **options):
        return misses.translate(folders, self.at("cache"), self.translator(), identity, jobs=2, **options)

    def looked_up(self, r, mask):
        return final_key(IDENTITY, HOST, r.code, r.answers, mask)

    def test_rekeyed(self):
        """Records of no identity and of another one end up under this project's keys."""
        rows = [record(self.at("m"), "ps", "ask 1", plain_answers(), NO_IDENTITY),
                record(self.at("m"), "vs", "ask 2", plain_answers(), OTHER),
                record(self.at("m"), "cs", "ask 3", plain_answers(BUFFER, 64))]
        self.assertEqual(self.translate(self.at("m")), 0)
        self.assertIn("1 records were written without an identity", self.said.getvalue())
        p = self.pack(self.at("cache"))
        self.assertEqual(set(p.keys), {self.looked_up(rows[0], (2, 0, 0, 1)), self.looked_up(rows[1], (4, 0, 3, 0)),
                                       self.looked_up(rows[2], (8, 0, 0, 0))})
        self.assertEqual(misses.check([self.at("m")], p.path), 0)
        self.assertEqual(self.translate(self.at("m")), 0)
        self.assertIn("0 translated, 0 failed, 3 already there", self.said.getvalue())

    def test_equal_answers_make_one_shader(self):
        other = bytearray(plain_answers())
        other[9] = BUFFER                                               # a slot the shader does not ask for
        a, b = record(self.at("m"), "ps", "ask 1", plain_answers()), record(self.at("m"), "ps", "ask 1", bytes(other))
        self.assertNotEqual(a.name, b.name)
        self.translate(self.at("m"))
        self.assertEqual(len(self.pack(self.at("cache")).keys), 1)

    def test_failures_are_counted(self):
        record(self.at("m"), "ps", "ask 1 fail", plain_answers())
        gone = record(self.at("m"), "ps", "ask 2", plain_answers())
        os.remove(self.at("m", "code", gone.code.hex() + ".bin"))
        write(self.at("m", "zz.miss"), b"torn")
        self.assertEqual(self.translate(self.at("m")), 3)
        for text in ("no such instruction", "its code is missing", "not a whole miss record"):
            self.assertIn(text, self.said.getvalue())

    def test_identity_changed(self):
        record(self.at("m"), "ps", "ask 1", plain_answers())
        self.translate(self.at("m"))
        with self.assertRaisesRegex(ShaderError, "filled under identity"):
            self.translate(self.at("m"), identity=OTHER)
        with self.assertRaisesRegex(ShaderError, "no translator identity"):
            misses.translate([self.at("m")], self.at("new"), self.translator(), NO_IDENTITY)

    def test_half_written_shader_is_made_again(self):
        r = record(self.at("m"), "ps", "ask 1", plain_answers())
        self.translate(self.at("m"))
        at = lambda e: self.at("cache", self.looked_up(r, (2, 0, 0, 1)).hex() + e)
        whole = {e: Path(at(e)).read_bytes() for e in (".spv", ".res.json", ".host")}
        for damaged, host, force, made in (("", False, False, 0), (".spv", False, False, 1),
                                           (".res.json", False, False, 1), (".spv", True, True, 1)):
            if damaged:
                write(at(damaged), whole[damaged][:-8])
            if not host:
                os.remove(at(".host"))
            self.assertEqual(self.translate(self.at("m"), force=force), 0)
            self.assertIn(f"{made} translated, 0 failed", self.said.getvalue().splitlines()[-1])
            self.assertEqual({e: Path(at(e)).read_bytes() for e in whole}, whole, damaged)

    def test_layout_reaches_the_translator(self):
        r, ident = record(self.at("m"), "ps", "ask 1", plain_answers()), effective_identity(IDENTITY, SHIFTED)
        self.translate(self.at("m"), identity=ident, c2_layout=SHIFTED)
        p = self.pack(self.at("cache"), identity=ident)
        res = json.loads(p.entry(final_key(ident, HOST, r.code, r.answers, (2, 0, 0, 1)))[1])
        self.assertEqual(res["layout"], [0x40, 0x588])

    def test_missing_shader_is_reported(self):
        record(self.at("m"), "ps", "ask 1", plain_answers())
        self.assertEqual(misses.check([self.at("m")], self.pack().path), 1)


class Pipelines(Case):
    def history(self, name, *rows, torn=b""):
        write(self.at(name), b"".join(r + struct.pack("<Q", recipes.checksum(r)) for r in rows) + torn)
        return self.at(name)

    def test_merge(self):
        v, f, c, d = (bytes([i]) * 32 for i in (1, 2, 3, 4))
        p = self.pack(self.cache({v: module(0), f: module(4), c: module(5), d: module(5)})).path
        one, two = recipes.graphics(v, f, state()), recipes.graphics(v, None, state(seed=1))
        write(self.at("old.nxj"), one + recipes.compute(c, guess=True) + recipes.compute(d, guess=True))
        session = self.history("new.history", two, one, recipes.compute(c), torn=b"half a row")
        pipelines.merge(self.at("out.nxj"), [self.at("old.nxj"), session], pack_file=p, guesses=True)
        self.assertEqual(recipes.read(self.at("out.nxj")),
                         [one, two, recipes.compute(c), recipes.compute(d, guess=True)])
        pipelines.merge(self.at("out.nxj"), [self.at("old.nxj"), session], pack_file=p)
        self.assertEqual(recipes.read(self.at("out.nxj")), [one, two, recipes.compute(c)])
        self.assertIn("damaged and left out", self.said.getvalue())

    def test_depth_of_a_pc(self):
        """A session on a PC names depth formats that the PS4 does not have"""
        v, f = (bytes([i]) * 32 for i in (1, 2))
        pc = [recipes.graphics(v, f, state()[:32] + struct.pack("<2I", *d) + state()[40:])
              for d in ((0, 0), (125, 0), (126, 0), (129, 129))]
        read = recipes.read(self.history("pc.history", *pc, recipes.compute(v)))
        self.assertEqual([recipes.u32(recipes.state(r), recipes.DEPTH, 2) for r in read[:4]],
                         [(0, 0), (126, 0), (126, 0), (130, 130)])
        self.assertEqual((read[0], read[2], read[4]), (pc[0], pc[2], recipes.compute(v)))

    def test_translated_since(self):
        r, v = record(self.at("m"), "ps", "ask 1", plain_answers()), bytes([1]) * 32
        mask, key = (2, 0, 0, 1), final_key(IDENTITY, HOST, r.code, r.answers, (2, 0, 0, 1))
        p = self.pack(self.cache({v: module(0), key: module(4)}, uses=[(r.code, mask)])).path
        lost = self.history("missed.history", recipes.graphics(v, bytes.fromhex(r.name), state()),
                            recipes.graphics(v, OTHER, state()))
        pipelines.merge(self.at("out.nxj"), [], [lost], [self.at("m")], p)
        self.assertEqual(recipes.read(self.at("out.nxj")), [recipes.graphics(v, key, state())])

    def test_ahead(self):
        """The table names the group of each shader and leaves out what the boot makes or the file does not hold."""
        code = {k: bytes([0xc0 + k]) * 32 for k in range(4)}
        mask = (1, 0, 0, 0)
        key = {k: final_key(IDENTITY, HOST, c, plain_answers(), mask) for k, c in code.items()}
        spv = {key[k]: module(0 if k == 0 else 4) for k in code}
        p = self.pack(self.cache(spv, uses=[(c, mask) for c in code.values()])).path
        see_through = bytearray(state())
        struct.pack_into("<I", see_through, recipes.DEPTH, 126)
        struct.pack_into("<I", see_through, recipes.BLENDING, 1)
        struct.pack_into("<2I", see_through, recipes.BLENDING + 16, 0, 7)
        rows = [recipes.graphics(key[0], key[1], state()), recipes.graphics(key[0], key[2], bytes(see_through)),
                recipes.graphics(key[0], key[3], state(seed=7))]
        write(self.at("want.nxj"), b"".join(rows)), write(self.at("boot.nxj"), rows[0])

        class Program:
            def __init__(self, k, file):
                self.code, self.shared, self.places = code[k], 0, ((file, 4096 * (k + 1), 100 + k),)
        programs = [Program(k, "Content/a.bin" if k < 3 else "Content/b.bin") for k in code]
        ahead.build(self.at("t.nxa"), programs, [self.at("want.nxj")], [self.at("boot.nxj")], p, stream="/a.bin")
        d = Path(self.at("t.nxa")).read_bytes()
        self.assertEqual(d[:8], b"FFAHEAD1")
        self.assertEqual(struct.unpack_from("<8I", d, 8), (1, 2, 2, 2, 1, 1, recipes.SIZE - recipes.STATE, 0))
        self.assertEqual([struct.unpack_from("<QII", d, 40 + 16 * i) for i in range(2)],
                         [(4096, 100, 0), (12288, 102, 1)])
        self.assertEqual([d[80 + 64 * i:144 + 64 * i] for i in range(2)], [key[0] + code[0], key[2] + code[2]])
        self.assertEqual(struct.unpack_from("<4I", d, 208), (0, 1, 0, 2))
        self.assertEqual(self.runtime("read 4100", "file a.bin", "next", "read 12288", "next", "next"),
                         ["-", f"{key[0][0]} {key[2][0]} 0", "-", "2 2 1 1 1 0"])
        self.assertEqual(self.runtime("program " + code[2].hex(), "next", "program " + code[0].hex(), "next"),
                         [f"key {key[2][0]}", "-", f"key {key[0][0]}", f"{key[0][0]} {key[2][0]} 0", "2 0 1 1 1 0"])
        with self.assertRaisesRegex(ShaderError, "files.stream"):
            ahead.build(self.at("t.nxa"), programs, [self.at("want.nxj")], [], p, stream="/c.bin")

    @unittest.skipUnless(LZ4, "needs python-lz4")
    def test_pack_add(self):
        """A pack takes what it lacks from a cache without the one it was made from"""
        key = [bytes([i]) * 32 for i in range(4)]
        whole = {k: module(4, inputs=range(i)) for i, k in enumerate(key)}
        p = self.pack(self.cache({k: whole[k] for k in (key[0], key[2])})).path
        old, more = pack.Pack(p), self.cache({k: whole[k] for k in key[1:]}, uses=[(key[3], (1, 2, 3, 4))], name="more")
        self.assertEqual(pack.add(p, [more]), 2)
        new = pack.Pack(p)
        self.assertEqual(list(new.keys), key)
        self.assertEqual([new.entry(k)[0] for k in key], [whole[k] for k in key])
        self.assertEqual((new.entry(key[2]), new.mask(key[3]), old.mask(key[3])), (old.entry(key[2]), (1, 2, 3, 4), None))
        self.assertEqual(pack.add(p, [more]), 0)

    def test_ahead_by_files(self):
        """Files share pipelines; what the boot makes and what the pack lacks is left out, and files without any more"""
        key = [bytes([i]) * 32 for i in range(4)]
        p = self.pack(self.cache({k: module(0 if i == 0 else 4) for i, k in enumerate(key[:3])})).path
        a, b, boot, lost = (recipes.graphics(key[0], key[i], state(seed=n)) for i, n in ((1, 0), (2, 1), (1, 2), (3, 3)))
        write(self.at("boot.nxj"), boot)
        codes = {k: bytes([0xc0 - i]) * 32 for i, k in enumerate(key)}
        files = {"x/b.szs": [a, b, lost], "a.szs": [b, boot], "none.szs": [boot]}
        ahead.by_files(self.at("t.nxa"), files, codes, [self.at("boot.nxj")], p)
        self.assertIn("1 not in the pack, 2 known", self.said.getvalue())
        d = Path(self.at("t.nxa")).read_bytes()
        self.assertEqual(struct.unpack_from("<8I", d, 8), (2, 2, 3, 3, 2, 2, recipes.SIZE - recipes.STATE, 0))
        groups = sorted([(ahead.path_hash("x/b.szs"), [0, 1]), (ahead.path_hash("a.szs"), [1])])
        self.assertEqual([struct.unpack_from("<QII", d, 40 + 16 * i) for i in range(2)],
                         [(groups[0][0], 0, 0), (groups[1][0], 0, len(groups[0][1]))])
        self.assertEqual(struct.unpack_from("<3I", d, 72), (*groups[0][1], *groups[1][1]))
        self.assertEqual([d[88 + 64 * i:152 + 64 * i] for i in range(3)], [key[i] + codes[key[i]] for i in (2, 1, 0)])
        self.assertEqual(ahead.path_hash("a"), 0xaf63dc4c8601ec8c)             # FNV-1a, as published
        self.assertEqual(self.runtime("file x/b.szs", "next", "file none.szs", "file a.szs", "file x/b.szs", "next",
                                      "next", "read 0", "program " + codes[key[0]].hex()),
                         [f"{key[0][0]} {key[1][0]} 0", f"{key[0][0]} {key[2][0]} 1", "-", "2 2 2 2 2 0"])

    def test_ahead_by_mode(self):
        key = [bytes([i]) * 32 for i in range(4)]
        p = self.pack(self.cache({k: module(0 if i == 0 else 4) for i, k in enumerate(key)})).path
        both, docked, handheld = (recipes.graphics(key[0], key[i], state(seed=i)) for i in (1, 2, 3))
        ahead.by_files(self.at("t.nxa"), {"a.szs": [both], "a.szs:docked": [docked], "a.szs:handheld": [handheld]},
                       {k: k for k in key}, [], p)
        for mode, other in (("", 2), ("1", 3)):
            with mock.patch.dict(os.environ, HANDHELD=mode):
                self.assertEqual(self.runtime("file a.szs", "next", "next", "next")[:3],
                                 [f"0 {other} {other}", "0 1 1", "-"])

    def test_ahead_own(self):
        """What the console has drawn before goes first, also what waits already; what the table lacks is told"""
        key = [bytes([i]) * 32 for i in range(6)]
        p = self.pack(self.cache({k: module(0 if i == 0 else 4) for i, k in enumerate(key)})).path
        row = [recipes.graphics(key[0], key[i], state(seed=i)) for i in range(1, 6)]
        ahead.by_files(self.at("t.nxa"), {"a.szs": row[:3], "b.szs": row[3:4]}, {k: k for k in key}, [], p)
        write(self.at("own.nxj"), row[2] + row[4] + recipes.graphics(key[0], key[2], state(seed=9)) + row[3])
        first = "first", "first"
        self.assertEqual(self.runtime("file a.szs", "own own.nxj", *first, "next", "next", "next", "file b.szs", *first)[:-1],
                         ["own 1001", "0 3 3", "-", "0 1 1", "0 2 2", "-", "0 4 4", "-"])

    def test_ahead_by_draws(self):
        """What may follow on a drawn pipeline comes after all that files bring, and again once it was dropped"""
        key = [bytes([i]) * 32 for i in range(4)]
        p = self.pack(self.cache({k: module(0 if i == 0 else 4) for i, k in enumerate(key)})).path
        drawn, always, docked, handheld = (recipes.graphics(key[0], key[i % 4], state(seed=i)) for i in (1, 2, 3, 4))
        write(self.at("boot.nxj"), drawn)
        ahead.by_files(self.at("t.nxa"), {"a.szs": [always, drawn], "b.szs": [docked]}, {k: k for k in key}, [self.at("boot.nxj")],
                       p, {":docked": {drawn: {always: None, docked: None}}, ":handheld": {drawn: {always: None, handheld: None}}})
        self.assertIn("in 5 groups", self.said.getvalue())
        said = f"drawn {recipes.checksum(drawn)}"
        self.assertEqual(self.runtime(said, "loaded", "next", "next", "next"), ["-", "0 3 3", "0 2 2", "-", "5 0 3 2 2 0"])
        with mock.patch.dict(os.environ, HANDHELD="1"):
            self.assertEqual(self.runtime(said, "next", "next", "next")[:3], ["0 0 4", "0 2 2", "-"])
        # (waiting as a guess, then brought by a file: it goes with the file's)
        self.assertEqual(self.runtime(said, "file b.szs", "loaded", "loaded", "next", "next")[:4], ["0 3 3", "-", "0 2 2", "-"])
        self.assertEqual(self.runtime("file a.szs", "next", "file a.szs", "next", "drop 0", "next", "file a.szs", "next")[:4],
                         ["0 2 2", "-", "-", "0 2 2"])

    def runtime(self, *orders):
        """What pipe_ahead.c makes of the table t.nxa when the game reads files ("file PATH", "read OFFSET"), creates
        programs, draws pipelines ("drawn CHECKSUM") or has drawn some before ("own FILE"), the builders ask for the
        next pipeline ("next", "loaded", "first") or drop one: its shaders and the seed of its state, then the counts"""
        test = r"""
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pipe_ahead.h"
#include "../rt.h"
void rt_log(const char *fmt, ...) { va_list a; va_start(a, fmt), vfprintf(stderr, fmt, a), va_end(a), fputc(10, stderr); }
const char *plat_getenv(const char *name) { return !strcmp(name, "FF_PIPELINE_AHEAD") ? "t.nxa" : NULL; }
PlatFile *plat_open(const char *path, int write) { return write ? NULL : (PlatFile *)fopen(path, "rb"); }
int64_t plat_file_size(PlatFile *f) { return fseek((FILE *)f, 0, SEEK_END) ? -1 : ftell((FILE *)f); }
int64_t plat_pread(PlatFile *f, void *b, uint64_t n, uint64_t off) {
    return fseek((FILE *)f, (long)off, SEEK_SET) ? -1 : (int64_t)fread(b, 1, n, (FILE *)f);
}
void plat_close(PlatFile *f) { fclose((FILE *)f); }
void *plat_alloc_pages(uint64_t n) { return calloc(1, n); }
void plat_mutex_lock(PlatMutex *m) { (void)m; }
void plat_mutex_unlock(PlatMutex *m) { (void)m; }
int ff_handheld(void) { return *getenv("HANDHELD") != 0; }
int main(int n, char **v) {
    if (!ahead_init(STATE)) return 1;
    for (int i = 1; i < n; i++) {
        AheadPipe p;
        uint8_t code[32], key[32];
        if (!strncmp(v[i], "file ", 5)) ahead_rom_file(v[i] + 5);
        else if (!strncmp(v[i], "read ", 5)) ahead_rom_read(strtoull(v[i] + 5, NULL, 0), 1);
        else if (!strncmp(v[i], "program ", 8)) {
            for (int k = 0; k < 32; k++) sscanf(v[i] + 8 + 2 * k, "%2hhx", &code[k]);
            if (ahead_program(code, key)) printf("key %d\n", key[0]);
        } else if (!strncmp(v[i], "own ", 4)) {
            static uint8_t row[8][80 + STATE], there[8];
            AheadPipe own[8];
            FILE *f = fopen(v[i] + 4, "rb");
            const int n = (int)fread(row, sizeof *row, 8, f);
            for (int k = 0; k < n; k++) own[k] = (AheadPipe){row[k] + 16, row[k] + 48, row[k] + 80, 0};
            ahead_own(own, (uint32_t)n, there);
            printf("own ");
            for (int k = 0; k < n; k++) printf("%d", there[k]);
            puts("");
            fclose(f);
        } else if (!strncmp(v[i], "drawn ", 6)) ahead_drawn(strtoull(v[i] + 6, NULL, 0));
        else if (!strncmp(v[i], "drop ", 5)) ahead_dropped((uint32_t)atoi(v[i] + 5));
        else if (ahead_next(&p, !strcmp(v[i], "first") ? AHEAD_MADE : !strcmp(v[i], "loaded") ? AHEAD_LOADED : AHEAD_ALL))
            printf("%d %d %d\n", p.vs[0], p.fs ? p.fs[0] : -1, p.state ? p.state[SEED] : -1);
        else puts("-");
    }
    uint32_t s[6];
    ahead_stats(s);
    printf("%u %u %u %u %u %u\n", s[0], s[1], s[2], s[3], s[4], s[5]);
}
"""
        gfx = TOOLKIT / "runtime/gfx"
        subprocess.run([build.tool("clang"), "-Wall", "-Werror", "-fsanitize=address,undefined", f"-DSTATE={recipes.SIZE - recipes.STATE}",
                        f"-DSEED={recipes.NCOLOR + 8}", '-DNX_STREAM_FILE="/a.bin"', "-I", gfx, "-I", gfx / "third_party",
                        "-x", "c", "-", "-o", self.at("ahead"), gfx / "pipe_ahead.c"], input=test, text=True, check=True)
        return subprocess.run([self.at("ahead"), *orders], cwd=self.dir, capture_output=True, text=True,
                              env={"HANDHELD": ""} | os.environ, check=True).stdout.splitlines()


class Command(Case):
    """nx2j shaders on a project without an engine"""

    def nx2j(self, *words, code=0):
        r = subprocess.run([sys.executable, "-m", "nx2jaguar", "shaders", "--game", self.dir, *words],
                           capture_output=True, text=True,
                           env=dict(os.environ, PYTHONPATH=str(TOOLKIT), FF_XLATE="0", NX2J_XLATE=""))
        self.assertEqual(r.returncode, code, r.stdout + r.stderr)
        return r.stdout + r.stderr

    def test_project(self):
        write(self.at("game.toml"), b'[game]\nid = "sample"\n[ps4]\ntitle_id = "NXJP00001"\n')
        self.nx2j("pack")
        p = pack.Pack(self.at("build", "shaders", "shaders.pack"))
        self.assertEqual((p.identity, len(p.keys)), (NO_IDENTITY, 0))
        self.assertIn("no miss records", self.nx2j("misses", code=2))
        record(self.at("build", "shaders", "misses"), "ps", "ask 1", plain_answers(), NO_IDENTITY)
        self.assertIn("no shader translator", self.nx2j("misses", code=2))
        self.assertIn("1 with an unknown use mask", self.nx2j("check", code=1))
        self.assertIn("no recorded pipelines", self.nx2j("pipelines", code=2))
        self.assertIn("does not exist", self.nx2j("pipelines", "no.nxj", code=2))
        self.assertIn("game.engine", self.nx2j("engine", "index", code=2))

    def test_driver_cache_takes_the_packages_driver(self):
        write(self.at("game.toml"), b'[game]\nid = "sample"\n[ps4]\ntitle_id = "NXJP00001"\n')
        parser = argparse.ArgumentParser()
        command.arguments(parser)
        with mock.patch.dict(os.environ, NX2J_MESA_BUILD=self.at("ours"), PS4_MESA_BUILD=self.at("other")), \
                mock.patch.object(command.subprocess, "run") as ran:
            for words, wanted in (([], package.driver_build()), (["--mesa", self.at("mine")], self.at("mine"))):
                command.run(Project.load(self.dir), parser.parse_args(["driver-cache", *words]))
                self.assertEqual(ran.call_args.args[0][2], str(wanted))

    def test_a_mix_of_driver_cache_files_is_refused(self):
        """What driver-cache notes of the files it was made from, and what package makes of the note"""
        write(self.at("game.toml"), b'[game]\nid = "sample"\n[ps4]\ntitle_id = "NXJP00001"\n')
        self.nx2j("pack")
        project, vs, fs = Project.load(self.dir), bytes([1] * 32), bytes([2] * 32)
        row, table = recipes.graphics(vs, fs, state()), project.path("ahead")
        write(project.path("pipelines"), b"")
        write(self.at("list.nxj"), row)
        ahead.store(str(table), 2, [(1, 0, [0])], [vs, fs], {vs: vs, fs: fs}, [ahead.parts(row)])
        self.assertEqual(ahead.pipelines_of(table), {ahead.parts(row)})
        cache, sha = str(project.path("driver_cache")), lambda *data: hashlib.sha256(b"".join(data)).hexdigest()
        ends = [".foz", "_idx.foz", "-more.foz", "-more_idx.foz", "-own.db", "-own.idx"]

        def made(*_, **__):                 # (as make_driver_cache.sh)
            for end in ends:
                write(cache + end, end.encode())
            write(cache + ".txt", "\n".join((
                "driver code", "shaders " + sha(pack.read(project.path("shader_pack"))), "recipes " + sha(b""),
                "files " + sha(*(end.encode() for end in ends)), "")).encode())
        parser = argparse.ArgumentParser()
        command.arguments(parser)
        with mock.patch.object(command.subprocess, "run", made), self.assertRaisesRegex(ProjectError, "make it again"):
            command.run(project, parser.parse_args(["driver-cache"]))
        with mock.patch.object(command.subprocess, "run", made):
            command.run(project, parser.parse_args(["driver-cache", "--more", self.at("list.nxj")]))
        files = {"shaders.pack": project.path("shader_pack"), "pipelines.nxj": project.path("pipelines"),
                 "pipelines.nxa": table}
        with mock.patch.object(package.subprocess, "run", return_value=mock.Mock(stdout="code\n")):
            problem = lambda: package.cache_problem(cache, files, "driver")
            self.assertIsNone(problem())
            for file, why in ((project.path("shader_pack"), "other shaders"), (project.path("pipelines"), "other shaders"),
                              (table, "another pipelines.nxa"), (cache + "-own.db", "made together"),
                              (cache + "-more.foz", "made together")):
                before = pack.read(file)
                write(file, before + b"x")
                self.assertRegex(problem(), why)
                write(file, before)
            self.assertIsNone(problem())

    @unittest.skipUnless(LZ4, "needs python-lz4")
    def test_after_a_linux_run(self):
        """What a run fills the cache with can be packed, and its pipelines listed"""
        write(self.at("game.toml"), b'[game]\nid = "sample"\n[gfx]\nc2_layout = [64, 320, 392, 1416]\n'
                                    b'[ps4]\ntitle_id = "NXJP00001"\n')
        write(self.at("totk_xlate"), b"")
        write(self.at("totk_xlate.id"), IDENTITY.hex().encode())
        project, vs, fs = Project.load(self.dir), bytes([1] * 32), bytes([2] * 32)
        with mock.patch.dict(os.environ, NX2J_XLATE=self.at("totk_xlate")):
            env = command.run_env(project)
            self.assertEqual(env["FF_XLATE_ID"], effective_identity(IDENTITY, SHIFTED).hex())
            for k, spv in ((vs, module(0)), (fs, module(4))):
                for ending, data in ((".spv", spv), (".res.json", b"{}"), (".host", HOST.encode())):
                    write(os.path.join(env["FF_SHADER_CACHE"], k.hex() + ending), data)
            row = recipes.graphics(vs, fs, state())
            write(env["FF_PIPELINE_HISTORY"], row + struct.pack("<Q", recipes.checksum(row)))
            self.assertIn("no shader pack", self.nx2j("pipelines", code=2))
            self.assertEqual(set(pack.Pack(command.ensure_pack(project)).keys), {vs, fs})
            self.nx2j("pipelines")
            self.assertEqual(recipes.read(self.at("build", "shaders", "pipelines.nxj")), [row])
            write(self.at("totk_xlate.id"), OTHER.hex().encode())
            with self.assertRaisesRegex(ProjectError, "filled under identity"):
                command.run_env(project)

    def test_no_engine_is_imported(self):
        write(self.at("game.toml"), b'[game]\nid = "sample"\n[ps4]\ntitle_id = "NXJP00001"\n')
        script = ("import sys; from nx2jaguar.project import Project; from nx2jaguar import shaders; "
                  "shaders.ensure_pack(Project.load(sys.argv[1])); "
                  "sys.exit('engines.nintendoware' in sys.modules or 'unicorn' in sys.modules)")
        subprocess.run([sys.executable, "-c", script, self.dir], cwd=TOOLKIT, check=True, capture_output=True)


if __name__ == "__main__":
    unittest.main()
