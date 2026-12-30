"""What the Vulkan replay decides on the CPU (runtime/gfx/vk_backend.c), compiled from its own lines against a GPU that
answers when the test says so."""
import subprocess
import tempfile
import unittest
from pathlib import Path

from nx2jaguar import build

GFX = Path(__file__).resolve().parents[1] / "runtime/gfx"
SOURCE = (GFX / "vk_backend.c").read_text()
HEAD = """#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
"""


def cut(start, end):
    return SOURCE[SOURCE.index(start):SOURCE.index(end, SOURCE.index(start))]


def run(text):
    with tempfile.TemporaryDirectory() as d:
        exe = Path(d) / "test"
        subprocess.run([build.tool("clang"), "-Wall", "-Werror", "-Wno-unused-parameter", "-Wno-unused-variable",
                        "-Wno-unused-function", "-I", GFX, "-x", "c", "-", "-o", exe], input=HEAD + text, text=True, check=True)
        return subprocess.run([exe], capture_output=True, text=True, check=True).stdout.split()


class Conditions(unittest.TestCase):
    """nvnCommandBufferSetRenderEnableConditional: what is drawn, what is asked of the GPU, and when the replay waits"""

    TEXT = """
enum { NVN_CONDITIONAL_RENDER_MODE_RENDER_IF_EQUAL = 0, NVN_CONDITIONAL_RENDER_MODE_RENDER_IF_NOT_EQUAL = 1, HZ_RAW,
       VK_SUCCESS = 0, VK_NOT_READY = 1, VK_QUERY_RESULT_64_BIT = 1, VK_QUERY_RESULT_WAIT_BIT = 2,
       VK_QUERY_RESULT_WITH_AVAILABILITY_BIT = 4 };
typedef int VkResult;
typedef struct { uint64_t addr, carry; uint32_t seg0, seg1; int full; } OccRep;
typedef struct { uint64_t addr; int32_t mode; } p_render_cond;
static struct { int rendering, render_off; } S;
static struct { uint64_t cond_unasked, cond_waits, gpu_wait_ns; } ff_perf;
static struct { int dev; } g;
enum { KICK_MAX = 15 };
static int g_occ_pool, g_nocc_rep, kicks, syncs, g_recording = 1, g_in_op, dg_rec, g_kicked;
static void *g_cbs[KICK_MAX + 1] = {g_cbs, g_cbs, g_cbs, g_cbs};
static uint32_t g_occ_n, g_occ_sent, g_occ_got, gpu;     // gpu: the queries it has finished
static uint64_t samples[64], *g_occ_val, now;
static OccRep g_occ_rep[64];
static uint64_t plat_now_ns(void) { return now += 1000000; }
static uint64_t storage_all(uint64_t a, uint64_t n) { return a; }
static const uint8_t *cpu_src(uint64_t a, uint64_t n) { return (const uint8_t *)(uintptr_t)a; }
static const uint8_t *guest_src(uint64_t a, uint64_t n) { return a ? cpu_src(a, n) : NULL; }
static void rc_drain(void) {}
static void end_rendering(void) { S.rendering = 0; }
static uint64_t plat_direct_free(void) { return ~0ull; }
static void cb_kick(void) { kicks++, g_kicked++, g_occ_sent = g_occ_n; }
static void cb_sync(int why) { syncs++; }
static int vkGetQueryPoolResults(int dev, int pool, uint32_t at, uint32_t n, uint64_t size, void *out, uint64_t stride,
                                 int flags) {
    uint64_t (*r)[2] = out;
    if (flags & VK_QUERY_RESULT_WAIT_BIT && gpu < at + n) gpu = at + n;
    for (uint32_t i = 0; i < n; i++) r[i][1] = at + i < gpu, r[i][0] = r[i][1] ? samples[at + i] : 77;
    return at + n <= gpu ? VK_SUCCESS : VK_NOT_READY;
}
""" + cut("#define OCC_AT ", "static uint64_t g_occ_reports") + cut("static int kick_can(void) {", "// The replay loop, before a record") + \
        cut("static void occ_read(", "static void occ_resolve(") + cut("static struct { int open, mode;",
                                                                    "// ---------------------------------------------------------------- the replay") + """
static uint64_t mem[64][4];                              // a counter and, 16 bytes on, what it is compared with
static void box(int i, uint64_t seen) {                  // a box drawn into counter i
    samples[g_occ_n] = seen;
    occ_at_note((uintptr_t)mem[i], g_nocc_rep);
    g_occ_rep[g_nocc_rep++] = (OccRep){(uintptr_t)mem[i], 0, g_occ_n, g_occ_n + 1, 0};
    g_occ_n++;
}
static void when(int i, int mode) { op_render_cond(&(p_render_cond){(uintptr_t)mem[i], mode}); }
static void draw(int tested) {
    g_in_op = 1;                                         // (as the replay's loop)
    int drawn = cond_passes(tested);
    g_in_op = 0;
    printf("%d%s ", drawn, ff_perf.cond_waits ? "w" : ff_perf.cond_unasked ? "u" : "");
    ff_perf.cond_waits = ff_perf.cond_unasked = 0;
}
int main(void) {
    g_occ_val = calloc(64, 8);
    mem[0][0] = 5;                                       // counters of an earlier submission: no question to the GPU
    when(0, 1), draw(0), when(0, 0), draw(0), when(1, 1), draw(0), when(1, 0), draw(0);
    printf("| ");
    box(2, 9), box(3, 0), box(4, 0);
    when(2, 1), printf("k%d ", kicks), gpu = 2, draw(1); // the first condition sends them; answered: seen
    when(3, 1), draw(1), draw(0), when(3, 0), draw(1);   // answered: not seen
    when(4, 1), draw(1), draw(0), draw(1);               // not answered: tested pixels go, a clear waits, then it is known
    printf("k%d | ", kicks);
    box(5, 0), box(6, 1), S.rendering = 1;               // in a pass that goes on, and not with the GPU
    when(5, 1), draw(1), printf("k%d ", kicks), draw(0), printf("k%d r%d ", kicks, S.rendering);
    when(6, 0), draw(1), when(6, 1), draw(1);
    when(0, 1), S.render_off = 0, g_cond.open = 0, draw(0);   // SetRenderEnable ends a condition
}
"""

    def test_conditions(self):
        self.assertEqual(run(self.TEXT), "1 0 0 1 | k1 1 0 0 1 1u 0w 0 k1 | 1u k1 0w k2 r0 0w 1 1".split())


class Timestamps(unittest.TestCase):
    """What a program reads as the GPU's time (time_run): the GPU's own, on a clock that never goes back"""

    TEXT = """
#define VKPOOL 1
enum { KICK_MAX = 15, VK_SUCCESS = 0, VK_QUERY_RESULT_64_BIT = 1, TIME_REPORTS = 64 };
typedef int VkQueryPool;
typedef struct { uint32_t op; const void *a; uint32_t q; int cb; } Deferred;
static struct { int dev; struct { struct { double timestampPeriod; } limits; } props; } g = {0, {{10}}};
static Deferred g_def[64];
static int g_ndef;
static uint64_t now, ticks[64];
static uint64_t kern_now_ns(void) { return now; }
static int vkGetQueryPoolResults(int dev, int pool, uint32_t at, uint32_t n, uint64_t size, void *out, uint64_t stride,
                                 int flags) { memcpy(out, ticks + at, n * 8); return VK_SUCCESS; }
""" + cut("static VkQueryPool g_tr_pool;", "// What the command buffer has bound") + \
        cut("static uint64_t time_ns[TIME_REPORTS];", "static void cb_run(void) {") + """
static void at(int cb, uint64_t tick) { ticks[g_tr_n] = tick; g_def[g_ndef++] = (Deferred){0, 0, ++g_tr_n, cb}; }
static void done(uint64_t ns, uint64_t t0, uint64_t n0, uint64_t t1, uint64_t n1) {   // two command buffers' times
    uint64_t from[16] = {t0, t1}, before[17] = {0, n0, n0 + n1};
    now = ns;
    time_run(from, before, 2);
    for (int i = 0; i < g_ndef; i++) printf("%llu ", (unsigned long long)time_ns[i]);
    printf("| ");
    g_ndef = 0, g_tr_n = 0;
}
int main(void) {
    at(0, 1000), at(1, 1950), done(100000, 1000, 500, 1900, 100);     // 400 ticks between them the GPU had nothing to do
    g_tr_cont = 0, at(0, 5000), at(1, 5600), done(200000, 5000, 500, 5500, 100);
    at(0, 9000), at(1, 9100), done(300000, 9000, 50, 9050, 50);       // the same submission goes on: no gap in the clock
    g_tr_cont = 0, at(0, 9500), at(1, 9600), done(300100, 9500, 50, 9550, 50);   // it never passes now, nor goes back
    g_tr_cont = 0, g_tr_scale = 2, at(0, 100), at(1, 200), done(900000, 100, 50, 150, 50);
    g_tr_cont = 0, g_tr_scale = 0, at(0, 300), at(1, 400), done(990000, 300, 50, 350, 50);
}
"""

    def test_clock(self):
        runs = [[int(x) for x in r.split()] for r in " ".join(run(self.TEXT)).split("|") if r.strip()]
        self.assertEqual(runs[0], [94000, 99500])        # 550 of its 600 busy ticks of 10 ns lie between the two
        self.assertEqual(runs[1], [194000, 200000])
        self.assertEqual(runs[2], [200000, 201000])
        self.assertTrue(runs[2][1] <= runs[3][0] <= runs[3][1] <= 300100, runs)
        self.assertEqual(runs[4][1] - runs[4][0], 2000)  # share: the time stretched
        self.assertEqual(runs[5][1] - runs[5][0], 0)     # none


class Streams(unittest.TestCase):
    """stream_limit: what the GPU may read of a vertex stream when a draw asks for more than the program bound"""

    TEXT = """
#define VK_WHOLE_SIZE (~0ull)
static struct { uint64_t presents; } st;
#define rt_log(...) 0
""" + cut("static uint64_t stream_limit(", "// A draw with the game's shaders") + """
static void limit(uint64_t rows, uint64_t stride, uint64_t attr_end, uint64_t have) {
    printf("%lld ", (long long)stream_limit(rows, stride, attr_end, have));
}
int main(void) {
    limit(3, 12, 12, 36), limit(9, 12, 12, 36);          // a triangle's 3 vertices drawn with a count of 3, and of 9
    limit(9, 12, 16, 36);                                // the same fetched as xyzw: the third vertex stays whole
    limit(100, 12, 16, 1200), limit(101, 32, 28, 3200);
    limit(UINT64_MAX, 32, 28, 3200);                     // the highest index is not known
    limit(9, 0, 16, 16), limit(9, 12, 12, 0);            // one element for all; a range without a size
}
"""

    def test_limit(self):
        self.assertEqual(run(self.TEXT), "-1 36 40 -1 3196 3196 -1 -1".split())


class Targets(unittest.TestCase):
    """Render targets a program gives up (tex_park): what is read of one afterwards, and when its image goes"""

    TEXT = """
enum { NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS = 1, VK_IMAGE_ASPECT_COLOR_BIT = 1, VK_IMAGE_LAYOUT_GENERAL = 0, PART_IMAGES,
       VK_REMAINING_MIP_LEVELS = 0, VK_REMAINING_ARRAY_LAYERS = 0 };
typedef struct { float f[4]; } VkClearColorValue;
typedef struct { int aspect, l0, l, a0, a; } VkImageSubresourceRange;
typedef struct { uint8_t *mem; int d; uint32_t pool_flags; } tex_t;
typedef struct { int d, desc, img, aspect, compressed, gpu_written, by_rt, by_shader; uint64_t addr, parked, again_at, last_use, write_at, failed_at; uint32_t fails, again_run; } VTex;
static struct { uint64_t presents; } st = {100};
static VTex *g_tex[4], pool[8];
static uint32_t g_tex_n, g_tex_cap = 4;
static int g_recording, dg_rec, g_in_run, g_cb, made, holds[8];   // holds: what is in an image
static VTex **tex_slot(uint64_t addr, const int *d) { return &g_tex[*d]; }
static void dg_tex_touch(VTex *v, int w) {}
static int tex_retry(VTex *v) { return 0; }
static void tex_remove(VTex **s) { *s = NULL, g_tex_n--; }
static int part_to(int p) { return 0; }
static void end_rendering(void) {}
static void cb_begin(void) {}
static void barrier(void) {}
static int env_off(const char *n) { return 0; }
static void vkCmdClearColorImage(int cb, int img, int layout, const void *c, int n, const void *r) { holds[img] = 0; }
static VTex *tex_make(const tex_t *t, VTex **s, uint32_t fails) {
    made++;
    pool[made] = (VTex){.d = t->d, .desc = t->d, .img = made, .aspect = 1, .last_use = st.presents};
    g_tex_n++;
    return *s = &pool[made];
}
static void tex_uses(void) {}
""" + cut("static void run_seen(", "static VTex *tex_make(") + \
        cut("static uint64_t g_missed_at;", "static VTex *tex_make(const tex_t *t, VTex **s, uint32_t fails) {") + \
        cut("#define TEX_PARK", "// The images of textures the GPU only reads freed") + """
static void draw(const tex_t *t, int what) {             // what: 0 when its pipeline is missing
    VTex *v = tex_get_dst(t);
    v->by_rt = 1;
    if (what) holds[v->img] = what;
    else g_missed_at = st.presents + 1;
}
static void copied(const tex_t *t, int what) {           // from another texture
    VTex *v = tex_get_dst(t);
    v->gpu_written = 1, v->write_at = st.presents + 1, holds[v->img] = what;
}
static void read(const tex_t *t) { printf("%d ", holds[tex_get(t)->img]); }
static void given_up(const tex_t *t) { if (!tex_park(g_tex[t->d], t)) tex_remove(&g_tex[t->d]); }
static void present(int n) { while (n--) st.presents++, tex_parked_free(); }
int main(void) {
    const tex_t a = {NULL, 1, 1}, b = {NULL, 2, 1}, c = {NULL, 3, 1}, d = {NULL, 3, 0};
    draw(&a, 7), present(1);
    given_up(&a), draw(&b, 0), read(&a);                 // a draw is missing, but not in what was drawn before
    present(1), read(&a), present(30);
    printf("%d%d | ", g_tex[1] != NULL, g_tex[2] != NULL);
    draw(&a, 7), given_up(&a);
    for (int i = 0; i < 20; i++) present(1), read(&a);   // read on in every picture
    printf("| ");
    draw(&b, 5);                                         // described anew in every picture, and its draws are missing
    for (int i = 0; i < 2; i++) given_up(&b), present(1), draw(&b, 0);
    read(&b);
    given_up(&b), present(9), draw(&b, 6), given_up(&b), present(1), draw(&b, 3), read(&b);
    printf("%d | ", made);
    tex_get_dst(&c)->by_shader = 1, holds[made] = 4, given_up(&c), read(&c);   // written by a shader
    given_up(&d), read(&d);                              // the program's CPU reaches its storage: read from there again
    printf("| "), memset(g_tex, 0, sizeof g_tex), g_tex_n = made = 0;
    for (int i = 0; i < 4; i++) copied(&a, 8), given_up(&a), present(1);   // a copy of every picture, described anew
    read(&a), printf("%d ", made);
    copied(&b, 9), present(9), given_up(&b), printf("%d ", g_tex[2] != NULL);   // one the program kept goes at once
    copied(&d, 9), given_up(&d), printf("%d", g_tex[3] != NULL);
}
"""

    def test_given_up(self):
        self.assertEqual(run(self.TEXT), ("7 7 01 | " + "7 " * 20 + "| 0 3 3 | 4 0 | 8 1 0 0").split())


class Shapes(unittest.TestCase):
    """The Vulkan image a texture target is. The translator declares 1D textures as 2D ones with the row 0, so they are
    images one row high: a view that does not fit reads as zeros, which nothing but the picture shows."""

    TEXT = """
enum { NVN_TEXTURE_TARGET_1D, NVN_TEXTURE_TARGET_2D, NVN_TEXTURE_TARGET_3D, NVN_TEXTURE_TARGET_1D_ARRAY,
       NVN_TEXTURE_TARGET_2D_ARRAY, NVN_TEXTURE_TARGET_2D_MULTISAMPLE, NVN_TEXTURE_TARGET_2D_MULTISAMPLE_ARRAY,
       NVN_TEXTURE_TARGET_RECTANGLE, NVN_TEXTURE_TARGET_CUBEMAP, NVN_TEXTURE_TARGET_CUBEMAP_ARRAY,
       NVN_TEXTURE_TARGET_BUFFER };
typedef enum { VK_IMAGE_TYPE_1D, VK_IMAGE_TYPE_2D, VK_IMAGE_TYPE_3D } VkImageType;
typedef enum { VK_IMAGE_VIEW_TYPE_1D, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_3D, VK_IMAGE_VIEW_TYPE_CUBE,
               VK_IMAGE_VIEW_TYPE_1D_ARRAY, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_CUBE_ARRAY } VkImageViewType;
typedef struct { int target; uint32_t w, h, d, levels, layers, depth3d; VkImageType type; uint8_t cube; } VTex;
typedef struct { int set_levels, set_layers; uint32_t base_level, min_layer, nlayers; } view_t;
typedef struct { int xoffset, yoffset, zoffset, width, height, depth; } NVNcopyRegion;
""" + cut("static int is_1d(", "static int is_int_format(") + cut("static uint32_t mip(uint32_t x", "// The storage's contents") + \
        cut("static void view_of(", "// Starts a pass") + cut("typedef struct { uint32_t level, layer, nlayers;",
                                                             "static VkImageAspectFlags copy_aspect(") + """
int main(void) {
    for (int target = 0; target <= NVN_TEXTURE_TARGET_BUFFER; target++) {
        VTex v = {target, 256, 12, 6, 9};
        uint32_t h = tex_shape(&v);
        v.cube = target == NVN_TEXTURE_TARGET_CUBEMAP;
        printf("%d:%dD,%ux%u,%u,", target, v.type + 1, h, v.depth3d, v.layers);
        static const uint32_t types[] = {1, 0x101, 3, 0x103, 4, 5, 0x105};       // 1D, 2D, 3D, cube; 0x100: an array
        for (int i = 0; h && i < 7; i++)
            if (view_fits(&v, view_type_of(types[i]), v.layers)) printf("%x,", types[i]);
        printf(" ");
    }
    VTex rows = {NVN_TEXTURE_TARGET_1D_ARRAY, 256, 12, 1, 9}, flat = {NVN_TEXTURE_TARGET_2D, 256, 12, 1, 9};
    view_t second = {1, 0, 1};
    tex_shape(&rows), tex_shape(&flat);
    NVNcopyRegion some = {16, 3, 0, 32, 4, 1}, over = {0, 10, 0, 256, 4, 1};
    Sub s;
    VTex *of[2] = {&rows, &flat};
    for (int i = 0; i < 2; i++) {
        printf("%d,", sub_of(of[i], NULL, 0, &some, &s));
        printf("%u+%u,%d+%u ", s.layer, s.nlayers, s.y, s.h);
        printf("%d,", sub_of(of[i], &second, 1, &some, &s));                    // level 1: half as wide, as many layers
        printf("%u+%u,%d+%u ", s.layer, s.nlayers, s.y, s.h);
        printf("%d ", sub_of(of[i], NULL, 0, &over, &s));
    }
}
"""

    def test_shapes(self):
        out = run(self.TEXT.replace("static int is_1d(", cut("static VkImageViewType view_type_of(", "// Dummy images") +
                                    "static int is_1d(", 1))
        self.assertEqual(out[:11], [                     # image, height x depth, layers, shader types that can read it
            "0:2D,1x1,1,3,103,", "1:2D,12x1,1,3,103,", "2:3D,12x6,1,4,", "3:2D,1x1,12,3,103,", "4:2D,12x1,6,3,103,",
            "5:2D,12x1,1,3,103,", "6:2D,12x1,6,3,103,", "7:2D,12x1,1,3,103,", "8:2D,12x1,6,3,103,5,105,",
            "9:2D,12x1,6,3,103,", "10:2D,0x1,1,"])
        self.assertEqual(out[11:14], ["1,3+4,0+1", "1,3+4,0+1", "0"])   # a 1D array's rows are its layers
        self.assertEqual(out[14:], ["1,0+1,3+4", "1,0+1,3+3", "1"])     # a 2D image's are rows


class LeftOut(unittest.TestCase):
    """The draws that may be left out for a moment while their pipeline is made (gfx_pipeline_skip): none of a pass whose
    result stays, such as a table that a program draws once. Every state and shape of a draw is tried."""

    TEXT = """
enum { VK_FORMAT_UNDEFINED, VK_BLEND_FACTOR_ZERO = 0, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA = 7, VK_VERTEX_INPUT_RATE_INSTANCE = 1 };
enum { SKIP_NONE, SKIP_EFFECTS, SKIP_ANY, GFX_RES_SSBO, GFX_RES_IMG };
typedef struct { uint32_t w, h, rt_run, clear_run, again_run; uint64_t rt_at, clear_at, again_at, miss_at, last_use; struct { int vk; } tf; } VTex;
typedef struct { int cls, n[3], later; } DrawWait;
typedef struct { int stores; } GfxShader;
typedef struct { uint32_t flags; } GfxShaderRes;
typedef struct { uint32_t blendEnable, srcAlphaBlendFactor, dstAlphaBlendFactor; } VkPipelineColorBlendAttachmentState;
typedef struct {
    const GfxShader *vs, *fs;
    int dfmt;
    uint32_t ncolor, topo_class, nattr, nbind, layered, batched;
    struct { uint32_t inputRate; } bind[2];
    VkPipelineColorBlendAttachmentState cb[1];
} GKey;
typedef struct { uint32_t fmt : 8, offset : 19, stream : 5; } va_st;
static struct {
    int ncolor, gs;
    VTex *ct[8], *dt;
    struct { int dt, dw; } ds;
    struct { int blend_en; } color;
    uint32_t va[16];
    struct { uint32_t divisor; } vs[16];
    struct { const uint8_t *ctl, *code; uint32_t len; } sh[3];
} S;
static struct { uint64_t presents; } st = {100};
static struct { int pipeline_skips; } ff_perf;
static struct { int threads, skip; } pb = {3};
static VTex *g_tex[1];
static uint32_t g_tex_cap;
static uint64_t g_missed_at;
static int dg_rec;
static int begin_rendering(void) { return 1; }
static int guest_src(uint64_t a, uint64_t n) { return 1; }
static int gfx_shader_resources(const GfxShader *s, int kind, const GfxShaderRes **r) {
    static const GfxShaderRes stores = {1};
    *r = &stores;
    return s->stores && kind == GFX_RES_SSBO;
}
#define rt_log(...) printf(__VA_ARGS__)
static void tex_uses(void) {}
""" + cut("static void run_seen(", "static VTex *tex_make(") + cut("#define SKIP_RUN 8", "static int origin_upper_left(") + """
static uint8_t code[0x80];
static void draws(const char *what, VTex *c, VTex *z, int stores) {   // how many of all kinds may be left out
    int by_state = 0, by_key = 0;
    const GfxShader sh = {stores};
    const uint32_t header = stores ? 1u << 26 : 0;            // (DoesGlobalStore)
    memcpy(code + 0x30, &header, 4);
    S.ncolor = c != NULL, S.ct[0] = c, S.dt = z;
    for (int k = 0; k < 2; k++) S.sh[k].ctl = S.sh[k].code = code, S.sh[k].len = sizeof code;
    for (int i = 0; i < 2 * 2 * 2 * 2 * 3 * 2 * 3 * 2; i++) {
        static const int counts[] = {3, 6, 3000};
        int n = i;
        S.ds.dt = n % 2, n /= 2;
        S.ds.dw = n % 2, n /= 2;
        S.color.blend_en = n % 2, n /= 2;
        S.vs[1].divisor = n % 2, n /= 2;
        const va_st va = {1, 0, 1};
        memcpy(&S.va[0], &va, 4);
        const DrawWait d = {n % 3, {n / 3 % 2, counts[n / 6 % 3], n / 18 ? 8 : 1}, 0};
        const GKey key = {&sh, &sh, z ? 1 : VK_FORMAT_UNDEFINED, c != NULL, d.cls, 4, 1, 0, 0, {{S.vs[1].divisor}},
                          {{S.color.blend_en, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA}}};
        by_state += state_can_miss(&d), by_key += draw_can_miss(&key, &d);
    }
    printf("%s:%d+%d ", what, by_state, by_key);             // without its shader, without its pipeline
}
int main(void) {
    g_shown_w = 1600, g_shown_h = 900;
    for (pb.skip = SKIP_EFFECTS; pb.skip <= SKIP_ANY; pb.skip++) {
        VTex scene = {1600, 900, 50}, table = {256, 256}, depth = {256, 256}, again = {256, 256}, one_row = {1600, 1};
        scene.rt_at = st.presents;
        draws("table", &table, NULL, 0);
        draws("row", &one_row, NULL, 0);
        draws("menu", &scene, NULL, 0);                      // drawn all the time, but in no pass with depth
        draws("table+depth", &table, &depth, 0);
        draws("depth", NULL, &depth, 0);
        run_seen(&again.again_run, &again.again_at);          // its storage had another texture a moment ago
        draws("again", &again, &depth, 0);
        draws("scene", &scene, &depth, 0);
        draws("stores", &scene, &depth, 1);
        printf("\\n");
    }
}
"""

    def test_what_stays(self):
        said = [g.split(":") for g in run(self.TEXT)]
        self.assertEqual(len(said), 16)
        for setting, passes in (("effects", said[:8]), ("objects", said[8:])):
            with self.subTest(setting):
                self.assertEqual([what for what, n in passes if n != "0+0"], ["scene"])


class Seen(unittest.TestCase):
    """What was in the picture a moment ago and lacks its pipeline now (vk_seen.h): it is drawn with a former pipeline that
    fits, else waited for, within bounds, else left out, its depth as well"""

    TEXT = """
enum { SKIP_ANY = 2, PB_PREPARING = 0, PB_QUEUED, PB_BUILDING, PB_READY, PB_FAILED, PQ_MUST = 0, PART_PIPES = 1, GFX_RES_KINDS = 4 };
typedef struct { int type, slot, count, cbuf_slot, samp_slot; } GfxShaderRes;
typedef struct { uint8_t key[32]; int reads; } GfxShader;          // reads: this many textures
typedef struct { uint32_t blendEnable; } Blend;
typedef struct { const GfxShader *vs, *fs; int cfmt[8]; uint32_t ncolor, nattr; int attr[2]; Blend cb[1]; } GKey;
typedef struct { int state; uint8_t told; uint64_t missed_at; } PipeBuild;
typedef struct GPipe { PipeBuild b; GKey k; } GPipe;
static struct { int m, work, done, threads, thread[3], skip; uint64_t instead, held, held_ns, held_vain, holes, holes_new, depths_out; } pb = {.threads = 3, .skip = SKIP_ANY};
static struct { uint64_t presents; } st = {100};
static struct { struct { struct { int depth, stencil; } tf; } *dt; int ncolor; struct { uint32_t mask; } chmask; struct { const void *ctl, *code; } sh[3]; } S;
static uint64_t now = 1000000000;
static int raised, missed;
static GPipe *making;                                              // done at making_until
static uint64_t making_until;
static uint64_t plat_now_ns(void) { return now; }
static void *plat_alloc_pages(size_t n) { return calloc(1, n); }
static int ff_cfg_on(const char *key, int def) { return def; }
static int part_to(int part) { return 0; }
static void plat_mutex_lock(int *m) {}
static void plat_mutex_unlock(int *m) {}
static void plat_cond_signal(int *c) {}
static void plat_thread_urgent(int t, int on) { raised += on ? 1 : -1; }
static void plat_cond_wait_until(int *c, int *m, uint64_t until) {
    now = making && making_until < until ? making_until : until;
    if (making && now >= making_until) making->b.state = PB_READY;
}
static void pq_remove(PipeBuild *b) {}
static void pq_push(PipeBuild *b, int q) { b->state = PB_BUILDING; }
static int draw_missed(void) { missed++; return 0; }
static const uint8_t *gfx_shader_key(const GfxShader *s) { return s->key; }
static int gfx_shader_resources(const GfxShader *s, int kind, const GfxShaderRes **r) {
    static const GfxShaderRes slots[] = {{2, 8}, {2, 9}, {2, 10}};
    *r = slots;
    return kind == 2 ? s->reads : 0;
}
static GPipe pipes[8];
static int npipes;
static void key_form(GKey *k, const GfxShader *vs, const GfxShader *fs, int cls, int depth, int stencil) {
    memset(k, 0, sizeof *k);
    k->vs = vs, k->fs = fs, k->ncolor = (uint32_t)S.ncolor, k->cfmt[0] = 122, k->nattr = 1;
}
static uint64_t gkey_hash(const GKey *k) { return 0; }
static GPipe *gpipe_find(const GKey *k, uint64_t h) {
    for (int i = 0; i < npipes; i++) if (!memcmp(&pipes[i].k, k, sizeof *k)) return &pipes[i];
    return NULL;
}
static char said[4096];
#define rt_log(...) snprintf(said + strlen(said), sizeof said - strlen(said), __VA_ARGS__)
#include "vk_seen.h"

static GfxShader vs = {{1}}, one = {{2}, 1}, two = {{3}, 2}, none = {{4}, 0}, depth_fs = {{5}};
static GPipe *pipe_of(const GfxShader *fs, int state) {
    GKey k;
    key_form(&k, &vs, fs, 0, 1, 0);
    GPipe *gp = gpipe_find(&k, 0);
    if (!gp) gp = &pipes[npipes++], gp->k = k, gp->b.state = state;
    return gp;
}
static const char *draw(uint64_t indices, const GfxShader *fs, int state) {   // what draw_real does with it
    GPipe *gp = pipe_of(fs, state);
    const GfxShader *v, *f;
    const uint64_t mesh = seen_mesh(indices, 300, 0);
    if ((mesh & SEEN_DEPTH) && seen_is_out(mesh)) return "depth-out";
    if (gp->b.state != PB_READY) {
        GPipe *had = seen_instead(mesh, &gp->k, 0, &v, &f);
        if (had) { seen_tell(gp, TOLD_INSTEAD, had, 0); seen_note(mesh, had, NULL); return f == &one ? "former" : "other"; }
        if (!seen_there(mesh)) { seen_leave(mesh, gp); return "left-new"; }
        if (!seen_wait(&gp->b)) { seen_leave(mesh, gp); return "left"; }
        seen_note(mesh, gp, NULL);
        return "waited";
    }
    if (gp->b.told && !(gp->b.told & TOLD_THERE)) seen_told_there(gp);
    seen_note(mesh, gp, NULL);
    return "drawn";
}
#define SAY(what) printf("%s ", what)
int main(void) {
    static __typeof__(*S.dt) dt;
    enum { WALL = 0x10000, MAN = 0x20000, ROCK = 0x30000 };
    seen_start();
    S.dt = &dt, S.ncolor = 1, S.chmask.mask = 0xf;
    SAY(draw(WALL, &one, PB_READY)), SAY(draw(MAN, &one, PB_READY));
    st.presents++;
    SAY(draw(WALL, &two, PB_PREPARING));                             // reads what the former one reads and more
    SAY(draw(ROCK, &two, PB_PREPARING));                             // nobody has seen it
    st.presents++;
    pipe_of(&two, 0)->b.state = PB_READY;
    SAY(draw(WALL, &two, 0)), SAY(draw(ROCK, &two, 0));
    making = pipe_of(&none, PB_PREPARING), making_until = now + 15000000;
    SAY(draw(MAN, &none, 0));                                        // was drawn two presents ago; what it had reads too much
    printf("%d ", (int)(pb.held_ns / 1000000));
    st.presents++;
    making->b.state = PB_BUILDING, making_until = now + 900000000;
    SAY(draw(MAN, &none, 0));                                        // the rest of the time
    printf("%d %d ", (int)(pb.held_ns / 1000000), raised);
    const uint64_t before = now;
    SAY(draw(WALL, &none, 0));                                       // the time is used up
    printf("%d ", now == before);
    S.chmask.mask = 0;                                               // the depth before the colours
    SAY(draw(MAN, &depth_fs, PB_READY));                             // (in the same present it had colours a moment before)
    st.presents++;
    SAY(draw(MAN, &depth_fs, 0)), SAY(draw(ROCK, &depth_fs, 0));
    making->b.state = PB_READY;
    SAY(draw(MAN, &depth_fs, 0));
    S.chmask.mask = 0xf;
    SAY(draw(MAN, &none, 0));
    st.presents += 3, now += 1000000000;
    making->b.state = PB_PREPARING, making = NULL;
    SAY(draw(MAN, &none, 0));                                        // away for some presents: new again
    printf("%d\\n", missed);
    fputs(said, stderr);
}
"""

    def test_nothing_disappears(self):
        self.assertEqual(run(self.TEXT),
                         "drawn drawn former left-new drawn drawn waited 15 left 40 0 left 1 depth-out depth-out drawn drawn drawn "
                         "left-new 4".split())


if __name__ == "__main__":
    unittest.main()
