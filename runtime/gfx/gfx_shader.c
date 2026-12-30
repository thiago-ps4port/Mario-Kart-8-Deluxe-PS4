// Shader translation client and cache of the graphics layer: an NVN program stage (control section, code,
// c1 constants) plus the translator's answers becomes SPIR-V and its reflection. Cut down from TotK Recomp
// runtime/gfx_shader.c (MIT, Copyright (c) 2026 Valiantsin Dzerakh): its code layout, cache keys with use masks,
// request format (build_request), .res.json / SPIR-V reflection (json_*, add_res, reflect_spirv) and file checks are
// kept; dropped are the translator pool, the async queue, stored inputs, prewarm and the answer recording.
//
// Translator: build/xlate/publish/totk_xlate(.exe) (nx2j shaders translator; FF_XLATE overrides, FF_XLATE=0 turns it
// off), one `--serve` child kept for the life of the process (Linux only). A Windows .exe runs from WSL through
// interop: the paths in its requests are then given as drive paths (/mnt/e/... -> E:\...). Without a translator (the
// PS4: it gets an offline pre-translated cache) only cached shaders are found; the rest count as failures.
//
// Cache: FF_SHADER_CACHE (default shader-cache in the user folder) holds <key>.spv and <key>.res.json, use/<name>.use
// (use masks) and code/<code hash>.bin (the code as the translator reads it). Keys:
//   code hash = sha256(stage u32, the control section (control_section), length u64, code[0..length], c1 length u32, c1)
//   use mask  = per code hash and translator: the texture and image slots the translation queried (.res.json
//               tex_queried / img_queried), the attribute Locations a VS reads and the colour Locations an FS writes
//   key       = sha256("FFSK", KEY_VERSION, translator identity, host answers, code hash, answers outside the mask zeroed)
// A code hash without a known mask is translated under a provisional key (full answers, "FFSP"), whose files are then
// renamed to the key and the mask stored. Translator identity: FF_XLATE_ID (64 hex digits), else <translator>.id with
// the c[2] layout mixed in (mix_layout), else <cache>/xlate.id (written there whenever the translator's is read, so a
// cache carries it), else the shader pack's. The host answers in the key ("f64=1 sg=64" on the PS4's RADV GFX7, "f64=1
// sg=8" on lavapipe) keep the entries of different GPUs apart in one cache; <key>.host beside an entry names them for
// the pack maker.
//
// The shader pack (the PS4, which runs no translator): one read-only file of use masks and entries, made from a
// cache by nx2j (FF_SHADER_PACK, default gfxp_default_shader_pack(); "0" none), entries read as
// they are asked for (the whole file in memory was a quarter of the PS4's C heap), and
// searched before the cache directory, which is then neither created nor written unless FF_SHADER_CACHE names one.
// A shader the pack and cache lack fails (its draw is skipped, vk_backend.c FF_GFX_FALLBACK) and is logged with its key;
// with a miss directory (FF_SHADER_MISS_DIR, default gfxp_default_miss_dir()) its request, code and answers are written
// there as <key>.miss + code/<code hash>.bin for `nx2j shaders` to translate on a PC. The directory
// outlives runs (a PS4 pull holds the misses of every run since it was last emptied; the tool skips the ones the cache
// already has). FF_SHADER_HARVEST=<dir> (gfx_shader_harvest) writes such records for every program the game sets.
// Pack layout (little endian): "FFSPACK1", u32 version 1, u32 uses, u32 shaders, u32 0, u8 translator identity[32],
// char host[16]; uses sorted by name {u8 name[32] (the use/ file name: sha256("FFSU", identity, code hash)), u32 tex,
// img, attrs, fouts}; shaders sorted by key {u8 key[32], u64 spv offset, u64 res.json offset, u32 spv bytes, u32
// res.json bytes}; then the blobs (offsets from the start of the file).
//
// Code layout: graphics code = program data + 0x30 (a 0x50-byte SPH,
// then instructions), compute code = data + 0; length at control +0x704, c1 offset at control +0x700, c1 =
// code[c1..length]. c[2] handle layout (handle_slot): c2.h; a layout that is not the default goes to the
// translator with each request (comb_base, img_base, tex_base, samp_base).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __linux__
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

#include "../ff_cfg.h"
#include "c2.h"
#include "gfx.h"
#include "gfx_platform.h"
#include "host.h"
#include "sha256.h"
#include "../ffz.h"

#define CONTROL_SIZE 0x880
#define CONTROL_USED 0x758   // the last field read here is at +0x754
#define CODE_SKIP 0x30                                     // graphics code starts after the first 0x30 bytes of the program
#define KEY_VERSION 1                                      // bump when the key layout or the use of the output changes here
#define BUCKETS 1024
#define PATH_CAP 1024
#define REPLY_CAP 4096
#define XLATE_TIMEOUT_MS 120000

struct GfxShader {
    struct GfxShader *next;
    uint8_t key[32];
    int stage;
    uint32_t *spirv;
    uint64_t words;
    char *reflection;
    uint64_t reflection_size;
    GfxShaderRes *res[GFX_RES_KINDS];
    int nres[GFX_RES_KINDS];
    uint32_t in_mask, out_mask;
    GfxShaderIo in[32], out[32];
    uint32_t local[3];
    void *user;
    int spirv_users;                                       // a pack entry's words stay while somebody reads them,
    uint8_t from_pack, idle;                               // then in the list of idle ones (spirv_idle)
};

typedef struct { uint32_t tex, img, attrs, fouts; } UseMask;
typedef struct UseEnt { struct UseEnt *next; uint8_t h[32]; UseMask m; } UseEnt;
typedef struct KeyEnt { struct KeyEnt *next; uint8_t key[32]; } KeyEnt;   // failed keys

static PlatMutex lock = PLAT_MUTEX_INIT;
static int inited;
static GfxShader *buckets[BUCKETS];
static UseEnt *use_buckets[BUCKETS];
static KeyEnt *fail_buckets[BUCKETS];
static uint64_t n_ok, n_fail, n_disk, n_xlated;
static char cache_dir[PATH_CAP], xlate_exe[PATH_CAP];
static int xlate_windows;                                  // the translator is a Windows .exe run through WSL interop
static uint8_t xlate_id[32];
static int host_f64 = 1;
static uint32_t host_sg[3] = {32, 32, 32};
static int cache_files = 1;                                // the cache directory is read and written (not: pack only)
static char miss_dir[PATH_CAP];
static uint64_t n_pack, n_miss;
static PlatCond read_done, read_more;                      // (pack_get, read_thread)
static char harvest_dir[PATH_CAP];                         // FF_SHADER_HARVEST (gfx_shader_harvest)
static int host_set;                                       // gfx_shader_set_host ran

// ---- the shader pack
typedef struct { uint8_t name[32]; uint32_t m[4]; } PackUse;
// The SPIR-V and, at res_at behind it, the res.json: one LZ4 block when fewer bytes are stored than they have
typedef struct { uint8_t key[32]; uint64_t off; uint32_t stored, spv_len, res_at, res_len; } PackShader;
typedef struct { uint8_t key[32]; uint64_t spv_off, res_off; uint32_t spv_len, res_len; } PackShader1;   // version 1
static uint8_t *pack;                                      // header and tables; the entries stay in pack_file
static PlatFile *pack_file;
static uint64_t pack_size;
static const PackUse *pack_uses;
static const PackShader *pack_shaders;
static uint32_t pack_nuse, pack_nsh;
static char pack_host[17];

static void key_hex(const uint8_t key[32], char out[65]) {
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) out[i * 2] = hex[key[i] >> 4], out[i * 2 + 1] = hex[key[i] & 15];
    out[64] = 0;
}

static uint32_t bucket(const uint8_t k[32]) { uint32_t b; memcpy(&b, k, 4); return b % BUCKETS; }

static int hex32(const char *h, uint8_t out[32]) {   // 64 hex digits, then nothing but white space
    for (int i = 0; i < 32; i++) {
        unsigned v;
        if (!isxdigit((unsigned char)h[2 * i]) || !isxdigit((unsigned char)h[2 * i + 1]) || sscanf(h + 2 * i, "%2x", &v) != 1)
            return 0;
        out[i] = (uint8_t)v;
    }
    for (const char *p = h + 64; *p; p++)
        if (!isspace((unsigned char)*p)) return 0;
    return 1;
}

static uint8_t *read_file(const char *path, uint64_t *size) {
    PlatFile *f = plat_open(path, 0);
    if (!f) return NULL;
    int64_t n = plat_file_size(f);
    uint8_t *b = n >= 0 ? malloc((size_t)n + 1) : NULL;
    if (b && plat_pread(f, b, (uint64_t)n, 0) != n) free(b), b = NULL;
    plat_close(f);
    if (!b) return NULL;
    b[n] = 0;
    *size = (uint64_t)n;
    return b;
}

static int write_file(const char *path, const void *p, uint64_t n) {
    char tmp[PATH_CAP + 32];
#ifdef __linux__
    snprintf(tmp, sizeof tmp, "%s.%d.tmp", path, (int)getpid());   // (two runs may share a cache)
#else
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
#endif
    PlatFile *f = plat_open(tmp, 1);
    if (!f) return 0;
    int ok = plat_pwrite(f, p, n, 0) == (int64_t)n;
    plat_close(f);
    return ok && plat_rename(tmp, path) == 0;
}

// ---- paths and the translator's identity
static void pack_load(const char *path) {
    PlatFile *f = plat_open(path, 0);
    int64_t size = f ? plat_file_size(f) : -1;
    uint64_t n = size > 0 ? (uint64_t)size : 0, head = 0;
    uint8_t h[72], *b = NULL;
    const char *why = !f || size < 0 ? "cannot be read" : NULL;
    if (!why && (n < sizeof h || plat_pread(f, h, sizeof h, 0) != sizeof h || memcmp(h, "FFSPACK1", 8))) why = "not a shader pack";
    uint32_t ver = 0, nu = 0, ns = 0;
    if (!why) {
        memcpy(&ver, h + 8, 4), memcpy(&nu, h + 12, 4), memcpy(&ns, h + 16, 4);
        head = sizeof h + (uint64_t)nu * sizeof(PackUse) + (uint64_t)ns * sizeof(PackShader);
        if (ver != 1 && ver != 2) why = "another pack version";
        else if (head > n) why = "truncated";
        else if (!(b = malloc(head)) || plat_pread(f, b, head, 0) != (int64_t)head) why = "cannot be read";
    }
    PackShader *sh = why ? NULL : (PackShader *)(b + sizeof h + (uint64_t)nu * sizeof(PackUse));
    _Static_assert(sizeof(PackShader) == sizeof(PackShader1), "version 1's rows are turned into version 2's in place");
    for (uint32_t i = 0; !why && i < ns; i++) {
        if (ver == 1) {   // (stored as they are, the res.json at the next multiple of 8)
            PackShader1 o;
            memcpy(&o, &sh[i], sizeof o);
            if (o.res_off < o.spv_off + o.spv_len || o.res_off - o.spv_off > 64u << 20 || o.res_len > 64u << 20) why = "damaged";
            else sh[i].off = o.spv_off, sh[i].spv_len = o.spv_len, sh[i].res_at = (uint32_t)(o.res_off - o.spv_off),
                 sh[i].res_len = o.res_len, sh[i].stored = sh[i].res_at + o.res_len;
        }
        if (!why && (sh[i].off > n || sh[i].stored > n - sh[i].off)) why = "an entry lies outside the file";
        if (!why && (sh[i].res_at < sh[i].spv_len || sh[i].res_at > 64u << 20 || sh[i].res_len > 64u << 20 ||
                     sh[i].stored > sh[i].res_at + sh[i].res_len)) why = "damaged";
    }
    if (why) {
        rt_log("gfx_shader: shader pack %s %s: not used", path, why);
        free(b);
        if (f) plat_close(f);
        return;
    }
    pack = b, pack_file = f, pack_size = n;
    pack_nuse = nu, pack_nsh = ns;
    pack_uses = (const PackUse *)(b + sizeof h);
    pack_shaders = sh;
    memcpy(pack_host, b + 56, 16);
    pack_host[16] = 0;
    rt_log("gfx_shader: shader pack %s: %u use masks, %u shaders, %.1f MiB (%.1f in memory, the rest read as needed), built for \"%s\"",
           path, nu, ns, n / 1048576.0, head / 1048576.0, pack_host);
}

// Bytes of the pack, for one shader. The two of a pipeline mostly lie side by side (shaders/pack.py): each thread reads
// PACK_PAIR bytes at once, which takes a disk no longer than finding the place of the second one.
#define PACK_PAIR (64u << 10)
int keep_read(uint8_t *out, uint64_t off, uint64_t n) __attribute__((weak));   // fs_keep.c: the pack in memory
void ahead_disk_wanted(int on) __attribute__((weak));   // fs_ahead.c gives way to these reads
static _Thread_local int pack_idle;                     // ... not to this thread's just now (gfx_shader_packed)
static int pack_pread(uint8_t *out, uint64_t off, uint64_t n) {
    if (keep_read && keep_read(out, off, n)) return 1;
    const int wanted = ahead_disk_wanted && !pack_idle;
    if (wanted) ahead_disk_wanted(1);
    const int64_t r = plat_pread(pack_file, out, n, off);
    if (wanted) ahead_disk_wanted(-1);
    return r == (int64_t)n;
}
static int pack_read(uint8_t *out, uint64_t off, uint64_t n) {
    static _Thread_local struct { uint8_t *b; uint64_t off, len; } w;
    if (keep_read && keep_read(out, off, n)) return 1;
    if (n <= PACK_PAIR && (w.b || (w.b = malloc(PACK_PAIR)))) {
        if (off < w.off || off + n > w.off + w.len) {
            const uint64_t len = pack_size - off < PACK_PAIR ? pack_size - off : PACK_PAIR;
            w.off = off, w.len = pack_pread(w.b, off, len) ? len : 0;
        }
        if (off + n <= w.off + w.len) {
            memcpy(out, w.b + (off - w.off), n);
            return 1;
        }
    }
    return pack_pread(out, off, n);
}

// An entry's SPIR-V (malloc) and, when res is given, its res.json (malloc, ends with a NUL). have: its stored bytes when
// they are in memory already. Any thread
static uint32_t *pack_entry(const PackShader *e, const uint8_t *have, char **res) {
    uint64_t size = (uint64_t)e->res_at + e->res_len;
    int pressed = e->stored < size, ok = 1;
    uint8_t *b = malloc(size + 1), *in = have ? NULL : pressed ? malloc(e->stored + 1) : b;
    if (!b || !(have || in)) ok = 0;
    for (int i = 0; ok && !have; i++) {
        if (pack_read(in, e->off, e->stored)) have = in;
        else ok = i < 1;   // (a second try)
    }
    if (ok && pressed) ok = ffz_lz4_decode(have, e->stored, b, size) == (int64_t)size;
    else if (ok && have != b) memcpy(b, have, size);
    if (in != b) free(in);
    if (ok && res && (ok = (*res = malloc((size_t)e->res_len + 1)) != NULL)) {
        memcpy(*res, b + e->res_at, e->res_len);
        (*res)[e->res_len] = 0;
    }
    if (!ok) {
        free(b);
        rt_log("gfx_shader: an entry of the shader pack cannot be read");
        return NULL;
    }
    return (uint32_t *)b;
}

static const PackShader *pack_shader(const uint8_t key[32]) {
    uint32_t lo = 0, hi = pack_nsh;
    while (lo < hi) {
        uint32_t m = (lo + hi) / 2;
        int c = memcmp(pack_shaders[m].key, key, 32);
        if (!c) return &pack_shaders[m];
        if (c < 0) lo = m + 1;
        else hi = m;
    }
    return NULL;
}

static const PackUse *pack_use(const uint8_t name[32]) {
    uint32_t lo = 0, hi = pack_nuse;
    while (lo < hi) {
        uint32_t m = (lo + hi) / 2;
        int c = memcmp(pack_uses[m].name, name, 32);
        if (!c) return &pack_uses[m];
        if (c < 0) lo = m + 1;
        else hi = m;
    }
    return NULL;
}

// The identity in the keys, the cache and the pack is the translator's own, with the c[2] layout mixed in when that is
// not the default: the layout is an input of the translation which nothing else in a key shows (shaders/keys.py).
static void mix_layout(uint8_t id[32]) {
    if (C2_DEFAULT) return;
    const uint32_t layout[4] = {C2_COMB, C2_IMG, C2_TEX, C2_SAMP};
    Sha256 c;
    sha256_init(&c);
    sha256_update(&c, id, 32);
    sha256_update(&c, "c2", 2);
    sha256_update(&c, layout, sizeof layout);
    sha256_final(&c, id);
}

static void init_paths(void) {
    const char *pk = plat_getenv("FF_SHADER_PACK");
    if (!pk) pk = gfxp_default_shader_pack();
    if (pk && *pk && strcmp(pk, "0")) {
        if (plat_exists(pk) == 1) pack_load(pk);
        else rt_log("gfx_shader: no shader pack at %s", pk);
    }
    const char *md = plat_getenv("FF_SHADER_MISS_DIR");
    if (!md) md = gfxp_default_miss_dir();
    if (md && *md && strcmp(md, "0")) snprintf(miss_dir, sizeof miss_dir, "%s", md);
    const char *hv = plat_getenv("FF_SHADER_HARVEST");
    if (hv && *hv && strcmp(hv, "0")) {
        snprintf(harvest_dir, sizeof harvest_dir, "%s", hv);
        plat_mkdir_p(harvest_dir);
    }
    const char *c = plat_getenv("FF_SHADER_CACHE");
    cache_files = !pack || (c && *c);
    snprintf(cache_dir, sizeof cache_dir, "%s", c && *c ? c : NX_HOST_USER_DIR "/shader-cache");
#ifdef __linux__
    if (cache_dir[0] != '/') {
        char cwd[PATH_CAP - 64];
        if (getcwd(cwd, sizeof cwd)) {
            char t[PATH_CAP];
            snprintf(t, sizeof t, "%s/%s", cwd, cache_dir);
            snprintf(cache_dir, sizeof cache_dir, "%s", t);
        }
    }
#endif
    char p[PATH_CAP + 16];
    if (cache_files) {
        plat_mkdir_p(cache_dir);
        snprintf(p, sizeof p, "%s/use", cache_dir), plat_mkdir_p(p);
        snprintf(p, sizeof p, "%s/code", cache_dir), plat_mkdir_p(p);
    }
    const char *x = plat_getenv("FF_XLATE");
    if (x && !strcmp(x, "0")) x = "";
    snprintf(xlate_exe, sizeof xlate_exe, "%s", x ? x : "build/xlate/publish/totk_xlate.exe");
#ifdef __linux__
    if (xlate_exe[0] && xlate_exe[0] != '/') {
        char r[PATH_MAX];
        if (realpath(xlate_exe, r)) snprintf(xlate_exe, sizeof xlate_exe, "%s", r);
    }
#else
    xlate_exe[0] = 0;   // no child processes: the cache only
#endif
    if (!cache_files) xlate_exe[0] = 0;   // (a translator writes into the cache)
    if (xlate_exe[0] && plat_exists(xlate_exe) != 1) {
        rt_log("gfx_shader: no translator at %s: cached shaders only", xlate_exe);
        xlate_exe[0] = 0;
    }
    size_t l = strlen(xlate_exe);
    xlate_windows = l > 4 && !strcmp(xlate_exe + l - 4, ".exe");
    // identity
    int have = 0;
    const char *e = plat_getenv("FF_XLATE_ID");
    if (e && hex32(e, xlate_id)) have = 1;
    char idp[PATH_CAP + 16];
    snprintf(idp, sizeof idp, "%s/xlate.id", cache_dir);
    if (!have && xlate_exe[0]) {
        char tp[PATH_CAP + 16];
        snprintf(tp, sizeof tp, "%s", xlate_exe);
        if (xlate_windows) tp[l - 4] = 0;
        strcat(tp, ".id");
        uint64_t n;
        char *t = (char *)read_file(tp, &n);
        if (t && hex32(t, xlate_id)) {
            have = 1;
            mix_layout(xlate_id);
            char hx[66];
            key_hex(xlate_id, hx), strcat(hx, "\n");
            if (cache_files) write_file(idp, hx, 65);
        }
        free(t);
    }
    if (!have && cache_files) {
        uint64_t n;
        char *t = (char *)read_file(idp, &n);
        if (t && hex32(t, xlate_id)) have = 1;
        free(t);
    }
    if (!have && pack) memcpy(xlate_id, pack + 24, 32), have = 1;
    else if (pack && memcmp(xlate_id, pack + 24, 32))
        rt_log("gfx_shader: the shader pack was made by another translator: its entries will not be found");
    if (!have) rt_log("gfx_shader: no translator identity (beside the translator, %s, NX2J_XLATE_ID): keys use zeros", idp);
    char hx[65];
    key_hex(xlate_id, hx);
    rt_log("gfx_shader: cache %s%s, translator %s%s, identity %.16s%s%s", cache_dir, cache_files ? "" : " (not used: pack only)",
           xlate_exe[0] ? xlate_exe : "(none)", xlate_windows ? " (Windows, through interop)" : "", hx,
           miss_dir[0] ? ", misses to " : "", miss_dir);
}

static void ensure_init(void) {
    if (__atomic_load_n(&inited, __ATOMIC_ACQUIRE)) return;
    static PlatMutex init_lock = PLAT_MUTEX_INIT;
    plat_mutex_lock(&init_lock);
    if (!inited) {
        plat_cond_init(&read_done), plat_cond_init(&read_more);
        init_paths();
        __atomic_store_n(&inited, 1, __ATOMIC_RELEASE);
    }
    plat_mutex_unlock(&init_lock);
}

void gfx_shader_set_host(int float64, uint32_t sbuf_align, const uint32_t subgroup[3], uint32_t gather_bits, int zero_locals) {
    (void)sbuf_align, (void)gather_bits, (void)zero_locals;   // Not asked (Vulkan 1.3 storage alignment <= 16 here)
    host_f64 = float64 != 0;
    if (subgroup) memcpy(host_sg, subgroup, sizeof host_sg);
    host_set = 1;
    ensure_init();
    char h[32];
    snprintf(h, sizeof h, "f64=%d sg=%u", host_f64, host_sg[0]);
    if (pack && strcmp(h, pack_host))
        rt_log("gfx_shader: the shader pack is for \"%s\", this GPU asks \"%s\": its entries will not be found", pack_host, h);
}

// ---- the translator child (Linux)
#ifdef __linux__
static struct { pid_t pid; int in, out; char buf[REPLY_CAP]; size_t have; int dead; } X = {.pid = -1, .in = -1, .out = -1};

static void child_stop(void) {
    if (X.in >= 0) close(X.in);
    if (X.out >= 0) close(X.out);
    if (X.pid > 0) kill(X.pid, SIGKILL), waitpid(X.pid, NULL, 0);
    X.pid = -1, X.in = X.out = -1, X.have = 0;
}

static int child_start(void) {
    if (X.pid > 0) return 1;
    if (X.dead >= 3) return 0;   // started and lost three times: give up
    int to[2], from[2];
    if (pipe(to) || pipe(from)) return 0;
    signal(SIGPIPE, SIG_IGN);   // a translator that dies must not take the runtime with it (write gets EPIPE)
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, to[0], 0);
    posix_spawn_file_actions_adddup2(&fa, from[1], 1);
    char log[PATH_CAP + 32];
    snprintf(log, sizeof log, "%s/xlate.stderr.log", cache_dir);
    posix_spawn_file_actions_addopen(&fa, 2, log, O_WRONLY | O_CREAT | O_APPEND, 0644);
    posix_spawn_file_actions_addclose(&fa, to[1]);
    posix_spawn_file_actions_addclose(&fa, from[0]);
    char *argv[] = {xlate_exe, "--serve", NULL};
    pid_t pid;
    int r = posix_spawn(&pid, xlate_exe, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(to[0]), close(from[1]);
    if (r) {
        close(to[1]), close(from[0]);
        rt_log("gfx_shader: cannot start %s: %s", xlate_exe, strerror(r));
        X.dead = 3;
        return 0;
    }
    fcntl(to[1], F_SETFD, FD_CLOEXEC), fcntl(from[0], F_SETFD, FD_CLOEXEC);
    X.pid = pid, X.in = to[1], X.out = from[0], X.have = 0;
    rt_log("gfx_shader: translator started (pid %d)", (int)pid);
    return 1;
}

// One request line out, one reply line back (without its newline). 0 when the child is gone or too slow.
static int child_exchange(const char *line, char *reply, size_t cap) {
    if (!child_start()) return 0;
    size_t n = strlen(line);
    for (size_t o = 0; o < n;) {
        ssize_t w = write(X.in, line + o, n - o);
        if (w <= 0) { if (errno == EINTR) continue; goto lost; }
        o += (size_t)w;
    }
    if (write(X.in, "\n", 1) != 1) goto lost;
    for (;;) {
        char *nl = memchr(X.buf, '\n', X.have);
        if (nl) {
            size_t k = (size_t)(nl - X.buf), c = k < cap - 1 ? k : cap - 1;
            memcpy(reply, X.buf, c);
            reply[c] = 0;
            if (c && reply[c - 1] == '\r') reply[c - 1] = 0;
            memmove(X.buf, nl + 1, X.have - k - 1);
            X.have -= k + 1;
            return 1;
        }
        if (X.have == sizeof X.buf) X.have = 0;   // an over-long line: dropped
        struct pollfd pf = {X.out, POLLIN, 0};
        int pr = poll(&pf, 1, XLATE_TIMEOUT_MS);
        if (pr == 0) { rt_log("gfx_shader: the translator gave no reply in %d s: restarted", XLATE_TIMEOUT_MS / 1000); goto lost; }
        if (pr < 0) { if (errno == EINTR) continue; goto lost; }
        ssize_t r = read(X.out, X.buf + X.have, sizeof X.buf - X.have);
        if (r <= 0) { if (r < 0 && errno == EINTR) continue; goto lost; }
        X.have += (size_t)r;
    }
lost:
    rt_log("gfx_shader: lost the translator");
    child_stop();
    X.dead++;
    return 0;
}

// A path as the translator opens it: drive form for a Windows translator run from WSL.
static void host_path(const char *in, char *out, size_t cap) {
    if (xlate_windows && !strncmp(in, "/mnt/", 5) && isalpha((unsigned char)in[5]) && (in[6] == '/' || !in[6])) {
        size_t o = (size_t)snprintf(out, cap, "%c:", toupper((unsigned char)in[5]));
        for (const char *p = in + 6; *p && o + 1 < cap; p++) out[o++] = *p == '/' ? '\\' : *p;
        if (o == 2 && o + 1 < cap) out[o++] = '\\';
        out[o < cap ? o : cap - 1] = 0;
        return;
    }
    snprintf(out, cap, "%s", in);
}
#else
static int child_exchange(const char *line, char *reply, size_t cap) { (void)line, (void)reply, (void)cap; return 0; }
static void host_path(const char *in, char *out, size_t cap) { snprintf(out, cap, "%s", in); }
#endif

// ---- requests
static const char *const tex_names[] = {NULL, "1d", "1darray", "buffer", "2d", "2darray", "2dms", "2dmsarray", "3d",
                                        "cube", "cubearray"};   // GfxShaderAnswers tex_type / img_type codes
static const char *const fmt_names[] = {   // img_format codes: Ryujinx TextureFormat enum order
    NULL, "R8Unorm", "R8Snorm", "R8Uint", "R8Sint", "R16Float", "R16Unorm", "R16Snorm", "R16Uint", "R16Sint", "R32Float",
    "R32Uint", "R32Sint", "R8G8Unorm", "R8G8Snorm", "R8G8Uint", "R8G8Sint", "R16G16Float", "R16G16Unorm", "R16G16Snorm",
    "R16G16Uint", "R16G16Sint", "R32G32Float", "R32G32Uint", "R32G32Sint", "R8G8B8A8Unorm", "R8G8B8A8Snorm",
    "R8G8B8A8Uint", "R8G8B8A8Sint", "R16G16B16A16Float", "R16G16B16A16Unorm", "R16G16B16A16Snorm", "R16G16B16A16Uint",
    "R16G16B16A16Sint", "R32G32B32A32Float", "R32G32B32A32Uint", "R32G32B32A32Sint", "R10G10B10A2Unorm",
    "R10G10B10A2Uint", "R11G11B10Float"};
#define COUNT(a) ((int)(sizeof a / sizeof *a))
static const char *attr_name(uint8_t t) { return t == 1 ? "sint" : t == 2 ? "uint" : "float"; }

static void json_esc(char **o, const char *s) {
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') *(*o)++ = '\\';
        *(*o)++ = *s;
    }
}

static int stage_index(int stage) { return stage == GFX_STAGE_VS ? 0 : stage == GFX_STAGE_CS ? 2 : 1; }

static size_t build_request(char *o0, const char *name, const char *stage, const char *code_path, const uint8_t *c1,
                            uint32_t c1_len, const GfxShaderAnswers *a, const uint8_t *control, int si) {
    char *o = o0, hp[PATH_CAP + 8];
    o += sprintf(o, "{\"job\":{\"key\":\"");
    json_esc(&o, name);
    o += sprintf(o, "\",\"stage\":\"%s\",\"debug\":false,\"code\":\"", stage);
    host_path(code_path, hp, sizeof hp);
    json_esc(&o, hp);
    o += sprintf(o, "\",\"c1\":\"");
    for (uint32_t i = 0; i < c1_len; i++) o += sprintf(o, "%02x", c1[i]);
    o += sprintf(o, "\"");
    const char *sep = "";
    o += sprintf(o, ",\"tex\":{");
    for (int i = 0; i < 32; i++)
        if (a->tex_type[i] && a->tex_type[i] < COUNT(tex_names)) o += sprintf(o, "%s\"%d\":\"%s\"", sep, i, tex_names[a->tex_type[i]]), sep = ",";
    sep = "";
    o += sprintf(o, "},\"img\":{");
    for (int i = 0; i < 32; i++)
        if (a->img_type[i] && a->img_type[i] < COUNT(tex_names)) {
            const char *f = a->img_format[i] && a->img_format[i] < COUNT(fmt_names) ? fmt_names[a->img_format[i]] : "R8G8B8A8Unorm";
            o += sprintf(o, "%s\"%d\":{\"type\":\"%s\",\"fmt\":\"%s\"}", sep, i, tex_names[a->img_type[i]], f), sep = ",";
        }
    sep = "";
    o += sprintf(o, "},\"attr\":{");
    for (int i = 0; i < 32; i++)
        if (a->attr_type[i]) o += sprintf(o, "%s\"%d\":\"%s\"", sep, i, attr_name(a->attr_type[i])), sep = ",";
    sep = "";
    o += sprintf(o, "},\"fout\":{");
    for (int i = 0; i < 8; i++)
        if (a->frag_out_type[i]) o += sprintf(o, "%s\"%d\":\"%s\"", sep, i, attr_name(a->frag_out_type[i])), sep = ",";
    o += sprintf(o, "},\"shared\":%u", a->shared_bytes);
    if (!strcmp(stage, "cs")) {
        uint32_t l[3];
        memcpy(l, control + 0x748, 12);
        o += sprintf(o, ",\"local\":[%u,%u,%u]", l[0], l[1], l[2]);
    }
    // Control byte +0x718 of a fragment shader: early fragment tests (the NVN driver's early-Z-force). Part of the code
    // hash already (the whole control section).
    if (!strcmp(stage, "ps") && (control[0x718] & 1)) o += sprintf(o, ",\"early_fragment_tests\":true");
    if (!host_f64) o += sprintf(o, ",\"softfloat64\":true");
    if (host_sg[si] != 32) o += sprintf(o, ",\"subgroup\":%u", host_sg[si]);
    if (!C2_DEFAULT)
        o += sprintf(o, ",\"comb_base\":%d,\"img_base\":%d,\"tex_base\":%d,\"samp_base\":%d", C2_COMB, C2_IMG, C2_TEX,
                     C2_SAMP);
    o += sprintf(o, "},\"out\":\"");
    host_path(cache_dir, hp, sizeof hp);
    json_esc(&o, hp);
    o += sprintf(o, "\"}");
    return (size_t)(o - o0);
}

// ---- reflection
static const char *json_key(const char *o, const char *e, const char *name) {
    char pat[40];
    int n = snprintf(pat, sizeof pat, "\"%s\":", name);
    for (const char *p = o; p + n <= e; p++)
        if (*p == '"' && !memcmp(p, pat, (size_t)n)) {
            p += n;
            while (p < e && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++;
            return p;
        }
    return NULL;
}

static long json_int(const char *o, const char *e, const char *name, long def) {
    const char *p = json_key(o, e, name);
    return p ? strtol(p, NULL, 10) : def;
}

static void json_str(const char *o, const char *e, const char *name, char *buf, size_t n) {
    const char *p = json_key(o, e, name);
    size_t k = 0;
    if (p && *p == '"')
        for (p++; p < e && *p != '"' && k + 1 < n; p++) buf[k++] = *p;
    buf[k] = 0;
}

static int json_objects(const char *js, const char *name, void (*fn)(GfxShader *, int, const char *, const char *),
                        GfxShader *s, int kind) {
    const char *end = js + strlen(js), *p = json_key(js, end, name);
    if (!p || *p != '[') return 0;
    int n = 0;
    for (p++; p < end && *p != ']'; p++) {
        if (*p != '{') continue;
        const char *q = memchr(p, '}', (size_t)(end - p));
        if (!q) break;
        if (fn) fn(s, kind, p, q);
        n++;
        p = q;
    }
    return n;
}

static int fmt_code(const char *name) {
    for (int i = 1; i < COUNT(fmt_names); i++)
        if (!strcmp(fmt_names[i], name)) return i;
    return 0;
}

// Texture / image slots of a packed handle in c[2] (both offsets of a separate handle are tried; see the top).
static void handle_slots(int kind, int cbuf_slot, uint32_t handle, int16_t *slot, int16_t *samp) {
    *slot = -1, *samp = -1;
    if (cbuf_slot >= 0 && (cbuf_slot & 0xffff) != 2) return;
    uint32_t off[2] = {(handle & 0x3fff) * 4, (handle >> 14 & 0x3fff) * 4}, type = handle >> 28;
    int n = type == 1 ? 2 : 1;   // SeparateSamplerHandle: c[off0] | c[off1]
    for (int i = 0; i < n; i++) {
        uint32_t b = off[i];
        if (b % 8) continue;
        if (kind == GFX_RES_IMG) {
            if (b >= C2_IMG && b < C2_TEX && *slot < 0) *slot = (int16_t)((b - C2_IMG) / 8);
        } else if (b >= C2_COMB && b < C2_IMG && *slot < 0) {
            *slot = (int16_t)((b - C2_COMB) / 8);
        } else if (b >= C2_TEX && b < C2_SAMP && *slot < 0) {
            *slot = (int16_t)((b - C2_TEX) / 8);
        } else if (b >= C2_SAMP && b < C2_SAMP + 8 * C2_SAMPS && *samp < 0) {
            *samp = (int16_t)((b - C2_SAMP) / 8);
        }
    }
}

static void add_res(GfxShader *s, int kind, const char *o, const char *e) {
    GfxShaderRes *r = &s->res[kind][s->nres[kind]++];
    memset(r, 0, sizeof *r);
    r->binding = (uint16_t)json_int(o, e, "binding", 0);
    r->samp_slot = -1;
    if (kind == GFX_RES_UBO || kind == GFX_RES_SSBO) {
        r->slot = (int16_t)json_int(o, e, "slot", -1);
        r->count = 1;
        if (kind == GFX_RES_SSBO) {
            r->cbuf_slot = (int32_t)json_int(o, e, "cb_slot", -1);
            r->handle = (uint32_t)json_int(o, e, "cb_offset", 0);
            r->flags = (uint8_t)json_int(o, e, "flags", 0);
        }
        return;
    }
    char buf[32];
    json_str(o, e, "format", buf, sizeof buf);
    const char *sep = json_key(o, e, "separate");
    r->type = (uint16_t)json_int(o, e, "type", 0);
    r->format = (uint8_t)fmt_code(buf);
    r->flags = (uint8_t)json_int(o, e, "flags", 0);
    r->cbuf_slot = (int32_t)json_int(o, e, "cbuf_slot", -1);
    r->handle = (uint32_t)json_int(o, e, "handle", 0);
    r->count = (uint16_t)json_int(o, e, "array", 1);
    r->separate = sep && *sep == 't';
    handle_slots(kind, r->cbuf_slot, r->handle, &r->slot, &r->samp_slot);
}

enum { OP_EXECUTION_MODE = 16, OP_TYPE_INT = 21, OP_TYPE_FLOAT = 22, OP_TYPE_VECTOR = 23, OP_TYPE_ARRAY = 28,
       OP_TYPE_POINTER = 32, OP_VARIABLE = 59, OP_DECORATE = 71, DEC_LOCATION = 30, DEC_COMPONENT = 31, SC_INPUT = 1,
       SC_OUTPUT = 3, EM_LOCAL_SIZE = 17 };

static void reflect_spirv(GfxShader *s) {
    const uint32_t *w = s->spirv;
    uint64_t n = s->words;
    s->local[0] = s->local[1] = s->local[2] = 1;
    if (n < 5) return;
    uint32_t bound = w[3] < (1u << 20) ? w[3] : (1u << 20);
    int32_t *loc = calloc(bound, sizeof *loc);
    uint8_t *packed = calloc(bound, 1), *ttype = calloc(bound, 1), *tcomps = calloc(bound, 1);
    uint32_t *pointee = calloc(bound, sizeof *pointee);
    if (!loc || !packed || !ttype || !tcomps || !pointee) goto out;
    for (uint64_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > n) break;
        const uint32_t *a = w + i + 1;
        uint32_t id = len > 1 ? a[0] : 0;
        if (op == OP_EXECUTION_MODE && len >= 6 && a[1] == EM_LOCAL_SIZE) {
            s->local[0] = a[2], s->local[1] = a[3], s->local[2] = a[4];
        } else if (op == OP_DECORATE && len >= 4 && id < bound) {
            if (a[1] == DEC_LOCATION) loc[id] = (int32_t)a[2] + 1;
            else if (a[1] == DEC_COMPONENT) packed[id] = 1;
        } else if (op == OP_TYPE_INT && len >= 4 && id < bound) {
            ttype[id] = a[2] ? GFX_TYPE_SINT : GFX_TYPE_UINT, tcomps[id] = 1;
        } else if (op == OP_TYPE_FLOAT && len >= 3 && id < bound) {
            ttype[id] = GFX_TYPE_FLOAT, tcomps[id] = 1;
        } else if (op == OP_TYPE_VECTOR && len >= 4 && id < bound && a[1] < bound) {
            ttype[id] = ttype[a[1]], tcomps[id] = (uint8_t)a[2];
        } else if (op == OP_TYPE_ARRAY && len >= 4 && id < bound && a[1] < bound) {
            ttype[id] = ttype[a[1]], tcomps[id] = tcomps[a[1]];
        } else if (op == OP_TYPE_POINTER && len >= 4 && id < bound) {
            pointee[id] = a[2];
        } else if (op == OP_VARIABLE && len >= 4) {
            uint32_t type = a[0], var = a[1], sc = a[2];
            if ((sc == SC_INPUT || sc == SC_OUTPUT) && var < bound && type < bound && loc[var] > 0 && loc[var] <= 32) {
                int l = loc[var] - 1;
                uint32_t t = pointee[type] < bound ? pointee[type] : 0;
                GfxShaderIo io = {ttype[t], tcomps[t] ? tcomps[t] : 4, packed[var]};
                if (sc == SC_INPUT) s->in_mask |= 1u << l, s->in[l] = io;
                else s->out_mask |= 1u << l, s->out[l] = io;
            }
        }
        i += len;
    }
out:
    free(loc), free(packed), free(ttype), free(tcomps), free(pointee);
}

static void reflect(GfxShader *s) {
    static const char *const kinds[GFX_RES_KINDS] = {"cbufs", "sbufs", "textures", "images"};
    const char *js = s->reflection;
    char stage[8];
    json_str(js, js + strlen(js), "stage", stage, sizeof stage);
    s->stage = !strcmp(stage, "cs") ? GFX_STAGE_CS : !strcmp(stage, "ps") ? GFX_STAGE_FS : GFX_STAGE_VS;
    for (int k = 0; k < GFX_RES_KINDS; k++) {
        int count = json_objects(js, kinds[k], NULL, s, k);
        s->res[k] = calloc(count ? (size_t)count : 1, sizeof *s->res[k]);
        json_objects(js, kinds[k], add_res, s, k);
    }
    reflect_spirv(s);
}

static int reflection_valid(const char *res, uint64_t size) {
    if (strlen(res) != size) return 0;
    const char *b = res, *e = res + size;
    while (b < e && isspace((unsigned char)*b)) b++;
    while (e > b && isspace((unsigned char)e[-1])) e--;
    if (e - b < 2 || *b != '{' || e[-1] != '}') return 0;
    const char *st = strstr(b, "\"stage\"");
    if (!st) return 0;
    st = strchr(st + 7, '"');
    return st && (!strncmp(st, "\"vs\"", 4) || !strncmp(st, "\"ps\"", 4) || !strncmp(st, "\"cs\"", 4));
}

static int spirv_complete(const uint32_t *w, uint64_t n) {
    uint64_t i = 5;
    while (i < n) {
        uint32_t len = w[i] >> 16;
        if (!len) return 0;
        i += len;
    }
    return i == n;
}

// <key>.host beside a cache entry: the host answers its key holds (the pack maker picks entries by them)
static void host_note(const char *hex) {
    if (!cache_files) return;
    char p[PATH_CAP + 80], t[48];
    snprintf(p, sizeof p, "%s/%s.host", cache_dir, hex);
    if (plat_exists(p) == 1) return;
    int n = snprintf(t, sizeof t, "f64=%d sg=%u\n", host_f64, host_sg[0]);
    write_file(p, t, (uint64_t)n);
}

// have: pack_entry's
static GfxShader *disk_load(const uint8_t key[32], const uint8_t *have) {
    char hex[65], p[PATH_CAP + 80];
    key_hex(key, hex);
    uint64_t spv_size = 0, res_size = 0;
    uint8_t *res = NULL, *spv = NULL;
    const PackShader *ps = pack ? pack_shader(key) : NULL;
    if (ps) {
        if (!(spv = (uint8_t *)pack_entry(ps, have, (char **)&res))) return NULL;
        spv_size = ps->spv_len, res_size = ps->res_len;
        __atomic_add_fetch(&n_pack, 1, __ATOMIC_RELAXED);
        if (!reflection_valid((const char *)res, res_size)) {
            rt_log("gfx_shader: pack entry %s has a malformed res.json", hex);
            free(res);
            free(spv);
            return NULL;
        }
        goto have_spv;
    }
    if (!cache_files) return NULL;
    snprintf(p, sizeof p, "%s/%s.res.json", cache_dir, hex);
    res = read_file(p, &res_size);
    if (!res) return NULL;
    if (!reflection_valid((const char *)res, res_size)) {
        rt_log("gfx_shader: %s.res.json is malformed: translated again", hex);
        free(res);
        return NULL;
    }
    snprintf(p, sizeof p, "%s/%s.spv", cache_dir, hex);
    spv = read_file(p, &spv_size);
    host_note(hex);
have_spv:;
    uint32_t magic = 0;
    if (spv && spv_size >= 20) memcpy(&magic, spv, 4);
    if (!spv || spv_size % 4 || magic != 0x07230203 || !spirv_complete((const uint32_t *)spv, spv_size / 4)) {
        free(res);
        free(spv);
        return NULL;
    }
    GfxShader *s = calloc(1, sizeof *s);
    memcpy(s->key, key, 32);
    s->spirv = (uint32_t *)spv;
    s->words = spv_size / 4;
    s->reflection = (char *)res;
    s->reflection_size = res_size;
    s->from_pack = ps != NULL;
    reflect(s);
    return s;
}

// ---- use masks
static uint32_t json_slot_mask(const char *js, const char *name) {
    const char *end = js + strlen(js), *p = json_key(js, end, name);
    uint32_t m = 0;
    if (!p || *p != '[') return 0;
    for (p++; p < end && *p != ']';) {
        char *q;
        long v = strtol(p, &q, 10);
        if (q == p) { p++; continue; }
        if (v >= 0 && v < 32) m |= 1u << v;
        p = q;
    }
    return m;
}

static UseMask use_of(const GfxShader *s) {
    UseMask m = {json_slot_mask(s->reflection, "tex_queried"), json_slot_mask(s->reflection, "img_queried"), 0, 0};
    if (s->stage == GFX_STAGE_VS) m.attrs = s->in_mask;
    else if (s->stage == GFX_STAGE_FS) m.fouts = s->out_mask & 0xff;
    return m;
}

static void use_name(const uint8_t h[32], uint8_t name[32]) {
    Sha256 c;
    sha256_init(&c);
    sha256_update(&c, "FFSU", 4);
    sha256_update(&c, xlate_id, 32);
    sha256_update(&c, h, 32);
    sha256_final(&c, name);
}

static void use_path(const uint8_t h[32], char *p, size_t cap) {
    uint8_t name[32];
    char hex[65];
    use_name(h, name);
    key_hex(name, hex);
    snprintf(p, cap, "%s/use/%s.use", cache_dir, hex);
}

static void use_remember(const uint8_t h[32], const UseMask *m) {
    UseEnt *e = calloc(1, sizeof *e);
    memcpy(e->h, h, 32);
    e->m = *m;
    e->next = use_buckets[bucket(h)];
    use_buckets[bucket(h)] = e;
}

static int use_find(const uint8_t h[32], UseMask *m) {
    for (UseEnt *e = use_buckets[bucket(h)]; e; e = e->next)
        if (!memcmp(e->h, h, 32)) { *m = e->m; return 1; }
    if (pack) {
        uint8_t name[32];
        use_name(h, name);
        const PackUse *u = pack_use(name);
        if (u) {
            m->tex = u->m[0], m->img = u->m[1], m->attrs = u->m[2], m->fouts = u->m[3];
            use_remember(h, m);
            return 1;
        }
    }
    if (!cache_files) return 0;
    char p[PATH_CAP + 128];
    use_path(h, p, sizeof p);
    uint64_t n;
    char *t = (char *)read_file(p, &n);
    if (!t) return 0;
    int ok = sscanf(t, "%x %x %x %x", &m->tex, &m->img, &m->attrs, &m->fouts) == 4;
    free(t);
    if (!ok) return 0;
    use_remember(h, m);
    return 1;
}

static void use_store(const uint8_t h[32], const UseMask *m) {
    char p[PATH_CAP + 128], t[64];
    use_path(h, p, sizeof p);
    int n = snprintf(t, sizeof t, "%08x %08x %08x %08x\n", m->tex, m->img, m->attrs, m->fouts);
    if (cache_files) write_file(p, t, (uint64_t)n);
    use_remember(h, m);
}

// ---- keys
static size_t pack_answers(uint8_t *o, const GfxShaderAnswers *a, const UseMask *m) {
    uint8_t *p = o;
    for (int i = 0; i < 32; i++) *p++ = !m || (m->tex >> i & 1) ? a->tex_type[i] : 0;
    for (int i = 0; i < 32; i++) *p++ = !m || (m->img >> i & 1) ? a->img_type[i] : 0;
    for (int i = 0; i < 32; i++) *p++ = !m || (m->img >> i & 1) ? a->img_format[i] : 0;
    for (int i = 0; i < 32; i++) *p++ = !m || (m->attrs >> i & 1) ? a->attr_type[i] : 0;
    for (int i = 0; i < 8; i++) *p++ = !m || (m->fouts >> i & 1) ? a->frag_out_type[i] : 0;
    memcpy(p, &a->shared_bytes, 4), p += 4;
    return (size_t)(p - o);
}

static void make_key(const char magic[4], const uint8_t code_hash[32], const GfxShaderAnswers *a, const UseMask *m,
                     int si, uint8_t key[32]) {
    uint8_t buf[256];
    char host[48];
    uint32_t v = KEY_VERSION;
    int hn = snprintf(host, sizeof host, "f64=%d sg=%u", host_f64, host_sg[si]);
    Sha256 c;
    sha256_init(&c);
    sha256_update(&c, magic, 4);
    sha256_update(&c, &v, 4);
    sha256_update(&c, xlate_id, 32);
    sha256_update(&c, host, (size_t)hn);
    sha256_update(&c, code_hash, 32);
    sha256_update(&c, buf, pack_answers(buf, a, m));
    sha256_final(&c, key);
}

// ---- memory cache and failures
static GfxShader *mem_find(const uint8_t key[32]) {
    for (GfxShader *s = buckets[bucket(key)]; s; s = s->next)
        if (!memcmp(s->key, key, 32)) return s;
    return NULL;
}

// The words of pack entries that nobody reads: the latest 8 MiB are kept, for the module about to be made of a shader just
// loaded and for its next pipeline; more are read from the pack again. While the boot's recipes are made, 40 MiB: they load
// all their shaders (35 MiB) before the first pipeline (gfx_shader_booted). Under `lock`.
#define IDLE_MAX 1024u
static uint64_t idle_cap = 40ull << 20;
static GfxShader *idle[IDLE_MAX];
static uint32_t idle_first, idle_n;
static uint64_t idle_bytes;
static void idle_trim(uint64_t more) {
    while (idle_n && (idle_n == IDLE_MAX || idle_bytes + more > idle_cap)) {
        GfxShader *o = idle[idle_first];
        idle_first = (idle_first + 1) % IDLE_MAX, idle_n--;
        idle_bytes -= o->words * 4;
        o->idle = 0;
        if (!o->spirv_users) free(o->spirv), o->spirv = NULL;
    }
}
static void spirv_idle(GfxShader *s) {
    if (s->idle || !s->from_pack || !s->spirv) return;
    idle_trim(s->words * 4);
    idle[(idle_first + idle_n++) % IDLE_MAX] = s;
    idle_bytes += s->words * 4;
    s->idle = 1;
}

static void mem_insert(GfxShader *s) {
    spirv_idle(s);
    s->next = buckets[bucket(s->key)];
    buckets[bucket(s->key)] = s;
}

static void shader_free(GfxShader *s) {
    free(s->spirv);
    free(s->reflection);
    for (int k = 0; k < GFX_RES_KINDS; k++) free(s->res[k]);
    free(s);
}

// The boot's pipelines are made: the words kept for them go
void gfx_shader_booted(void) {
    plat_mutex_lock(&lock);
    idle_cap = 8ull << 20;
    idle_trim(0);
    plat_mutex_unlock(&lock);
}

// The shader of a pack entry: from memory, or read. Under `lock`, which it gives up while it reads (10 to 20 ms on the
// PS4's disk); a thread that wants what another one reads just now waits for that. NULL: it cannot be read
typedef struct Read { struct Read *next; const PackShader *e; } Read;
static Read *reads;   // under `lock`: the entries being read
static Read **read_find(const PackShader *e) {
    Read **r = &reads;
    while (*r && (*r)->e != e) r = &(*r)->next;
    return r;
}
static GfxShader *pack_get(const PackShader *e, const uint8_t *have) {
    GfxShader *s;
    for (; !(s = mem_find(e->key)) && *read_find(e);) plat_cond_wait(&read_done, &lock);
    if (s) return s;
    Read me = {reads, e};
    reads = &me;
    plat_mutex_unlock(&lock);
    s = disk_load(e->key, have);
    plat_mutex_lock(&lock);
    *read_find(e) = me.next;
    if (s) mem_insert(s), n_disk++, n_ok++;
    plat_cond_broadcast(&read_done);
    return s;
}
const GfxShader *gfx_shader_packed(const uint8_t key[32], int idle) {
    ensure_init();
    pack_idle = idle;
    plat_mutex_lock(&lock);
    const PackShader *e = pack ? pack_shader(key) : NULL;
    const GfxShader *s = e ? pack_get(e, NULL) : mem_find(key);
    plat_mutex_unlock(&lock);
    pack_idle = 0;
    return s;
}

// Many shaders of the pack at once (the boot's pipelines), in the order of the file: read one by one as the recipes name
// them, each is a seek, and 475 of them took the PS4 9 s. What lies close together is one read; several threads read,
// unpack and parse.
#define WARM_READ (1u << 20)   // the bytes of one read
#define WARM_GAP (64u << 10)   // a hole that is read with its neighbours: less than another seek
typedef struct { const PackShader **e; uint32_t n, at; PlatMutex m; } Warm;
static void warm_run(void *arg) {
    Warm *w = arg;
    uint8_t *b = malloc(WARM_READ);
    for (;;) {
        plat_mutex_lock(&w->m);
        uint32_t i = w->at, n = 0;
        uint64_t off = 0, end = 0;
        for (; i + n < w->n; n++) {
            const PackShader *e = w->e[i + n];
            if (!n) off = e->off;
            else if (e->off > end + WARM_GAP || e->off + e->stored > off + WARM_READ) break;
            if (!n || e->off + e->stored > end) end = e->off + e->stored;
        }
        w->at += n;
        plat_mutex_unlock(&w->m);
        if (!n) break;
        int have = b && end - off <= WARM_READ && pack_pread(b, off, end - off);
        plat_mutex_lock(&lock);
        for (uint32_t k = i; k < i + n; k++) pack_get(w->e[k], have ? b + (w->e[k]->off - off) : NULL);
        plat_mutex_unlock(&lock);
    }
    free(b);
}
static int by_place(const void *a, const void *b) {
    uint64_t x = (*(const PackShader *const *)a)->off, y = (*(const PackShader *const *)b)->off;
    return (x > y) - (x < y);
}
void gfx_shader_warm(const uint8_t *const *keys, uint32_t n) {
    ensure_init();
    Warm w = {.e = pack && n ? malloc(n * sizeof *w.e) : NULL};
    if (!w.e) return;
    plat_mutex_lock(&lock);
    for (uint32_t i = 0; i < n; i++) {
        const PackShader *e = mem_find(keys[i]) ? NULL : pack_shader(keys[i]);
        if (e) w.e[w.n++] = e;
    }
    plat_mutex_unlock(&lock);
    qsort(w.e, w.n, sizeof *w.e, by_place);
    plat_mutex_init(&w.m);
    PlatThread *t[3] = {0};
    for (int i = 0; i < 3 && w.n > 32; i++) t[i] = plat_thread_start(warm_run, &w, "shader reads", 1u << 20);
    warm_run(&w);
    for (int i = 0; i < 3; i++) if (t[i]) plat_thread_join(t[i]);
    free(w.e);
}

static int failed(const uint8_t key[32]) {
    for (KeyEnt *e = fail_buckets[bucket(key)]; e; e = e->next)
        if (!memcmp(e->key, key, 32)) return 1;
    return 0;
}

static const GfxShader *fail(const uint8_t key[32], const char *what, const char *why) {
    KeyEnt *e = calloc(1, sizeof *e);
    memcpy(e->key, key, 32);
    e->next = fail_buckets[bucket(key)];
    fail_buckets[bucket(key)] = e;
    uint64_t n = ++n_fail;
    if (n <= 20 || !(n & (n - 1))) rt_log("gfx_shader: %s failed: %s (%llu failures so far)", what, why, (unsigned long long)n);
    return NULL;
}

// A shader neither the pack nor the cache has, with no translator: logged with its key, and written to the miss
// directory as <name>.miss (the request with the code path relative to the directory, the code hash, all answers as
// key bytes, host answers, translator identity, the key's magic) and code/<code hash>.bin for nx2j shaders misses.
static void miss_write(const char *dir, const char *name, const char *stage_name, int si, const uint8_t *control,
                       const uint8_t *code, uint32_t length, uint32_t skip, const uint8_t *c1, uint32_t c1_len,
                       const uint8_t code_hash[32], const GfxShaderAnswers *a, int provisional);

static int unread;   // under `lock`: gfx_shader_get gave NULL for an entry the pack has
int gfx_shader_unread(void) {
    plat_mutex_lock(&lock);
    int r = unread;
    unread = 0;
    plat_mutex_unlock(&lock);
    return r;
}

static char missed_name[65];   // of the last miss, until gfx_shader_missed takes it
int gfx_shader_missed(uint8_t name[32]) {
    plat_mutex_lock(&lock);
    int have = missed_name[0] != 0;
    for (int i = 0; have && i < 32; i++) {
        unsigned v = 0;
        sscanf(missed_name + 2 * i, "%2x", &v);
        name[i] = (uint8_t)v;
    }
    missed_name[0] = 0;
    plat_mutex_unlock(&lock);
    return have;
}

static void miss_note(const char *name, const char *stage_name, int si, const uint8_t *control, const uint8_t *code,
                      uint32_t length, uint32_t skip, const uint8_t *c1, uint32_t c1_len, const uint8_t code_hash[32],
                      const GfxShaderAnswers *a, int provisional) {
    char hex[65];
    key_hex(code_hash, hex);
    uint64_t n = ++n_miss;
    snprintf(missed_name, sizeof missed_name, "%s", name);
    if (n <= 50 || !(n & (n - 1)))
        rt_log("gfx_shader: miss: %s code %s key %s (%s; %llu misses so far)", stage_name, hex, name,
               provisional ? "use mask unknown" : "use mask known", (unsigned long long)n);
    if (miss_dir[0]) miss_write(miss_dir, name, stage_name, si, control, code, length, skip, c1, c1_len, code_hash, a, provisional);
}

// <dir>/<name>.miss and <dir>/code/<code hash>.bin (a record already there is kept: the directory outlives runs).
// The texts are made by the caller; the files (a miss cost 24 ms of the PS4's replay thread on average, 201 ms at worst)
// are written by a thread of their own, started at the first miss.
typedef struct MissJob {
    struct MissJob *next;
    char record[PATH_CAP + 128], code_dir[PATH_CAP + 128], code_file[PATH_CAP + 128];
    uint8_t *code;
    char *text;
    uint64_t code_n, text_n;
} MissJob;
static PlatMutex miss_lock = PLAT_MUTEX_INIT;
static PlatCond miss_cond;
static MissJob *miss_head, *miss_tail;

static void miss_run(MissJob *j) {
    if (plat_exists(j->record) != 1) {
        plat_mkdir_p(j->code_dir);
        if (plat_exists(j->code_file) != 1) write_file(j->code_file, j->code, j->code_n);
        write_file(j->record, j->text, j->text_n);
    }
    free(j->code), free(j->text), free(j);
}

static void miss_thread(void *arg) {
    (void)arg;
    plat_thread_name("shader misses");
    plat_thread_background();
    plat_mutex_lock(&miss_lock);
    for (;;) {
        MissJob *j = miss_head;
        if (!j) { plat_cond_wait(&miss_cond, &miss_lock); continue; }
        miss_head = j->next;
        plat_mutex_unlock(&miss_lock);
        miss_run(j);
        plat_mutex_lock(&miss_lock);
    }
}

static void miss_write(const char *dir, const char *name, const char *stage_name, int si, const uint8_t *control,
                       const uint8_t *code, uint32_t length, uint32_t skip, const uint8_t *c1, uint32_t c1_len,
                       const uint8_t code_hash[32], const GfxShaderAnswers *a, int provisional) {
    char hex[65], idhex[65], rel[96];
    key_hex(code_hash, hex);
    key_hex(xlate_id, idhex);
    MissJob *j = calloc(1, sizeof *j);
    size_t cap = 8192 + 2 * (size_t)c1_len;
    char *t = malloc(cap);
    uint8_t *copy = malloc(length - skip);
    if (!j || !t || !copy) { free(j), free(t), free(copy); return; }
    snprintf(rel, sizeof rel, "code/%s.bin", hex);
    snprintf(j->record, sizeof j->record, "%s/%s.miss", dir, name);
    snprintf(j->code_dir, sizeof j->code_dir, "%s/code", dir);
    snprintf(j->code_file, sizeof j->code_file, "%s/%s", dir, rel);
    memcpy(copy, code + skip, length - skip);
    j->code = copy, j->code_n = length - skip;
    char *o = t;
    o += sprintf(o, "request ");
    char saved[PATH_CAP];
    snprintf(saved, sizeof saved, "%s", cache_dir);
    cache_dir[0] = 0;   // "out": filled in by the tool
    o += build_request(o, name, stage_name, rel, c1, c1_len, a, control, si);
    snprintf(cache_dir, sizeof cache_dir, "%s", saved);
    uint8_t ans[256];
    size_t an = pack_answers(ans, a, NULL);
    o += sprintf(o, "\ncode_hash %s\nanswers ", hex);
    for (size_t i = 0; i < an; i++) o += sprintf(o, "%02x", ans[i]);
    o += sprintf(o, "\nhost f64=%d sg=%u\nxlate_id %s\nmagic %s\nstage %s\n", host_f64, host_sg[si], idhex,
                 provisional ? "FFSP" : "FFSK", stage_name);
    j->text = t, j->text_n = (uint64_t)(o - t);
    static int started;   // (callers hold `lock`)
    if (!started) {
        plat_cond_init(&miss_cond);
        started = plat_thread_start(miss_thread, NULL, "shader misses", 256u << 10) ? 1 : -1;
    }
    if (started < 0) { miss_run(j); return; }
    plat_mutex_lock(&miss_lock);
    if (miss_head) miss_tail->next = j;
    else miss_head = j;
    miss_tail = j;
    plat_cond_signal(&miss_cond);
    plat_mutex_unlock(&miss_lock);
}

// Translates into <cache>/<name>.{spv,res.json}; NULL on success, else the reason (static storage).
static const char *translate(const char *name, const char *stage_name, int si, const uint8_t *control,
                             const uint8_t *code, uint32_t length, uint32_t skip, const uint8_t *c1, uint32_t c1_len,
                             const uint8_t code_hash[32], const GfxShaderAnswers *a, int provisional) {
    static char why[REPLY_CAP + 64];
    if (!xlate_exe[0]) {
        miss_note(name, stage_name, si, control, code, length, skip, c1, c1_len, code_hash, a, provisional);
        return pack ? "not in the shader pack (no translator)" : "no translator (cache only)";
    }
    char hex[65], cp[PATH_CAP + 96];
    key_hex(code_hash, hex);
    snprintf(cp, sizeof cp, "%s/code/%s.bin", cache_dir, hex);
    if (plat_exists(cp) != 1 && !write_file(cp, code + skip, length - skip)) return "cannot write the code file";
    size_t cap = 4096 + 2 * (size_t)c1_len + 2 * PATH_CAP;
    char *line = malloc(cap), reply[REPLY_CAP];
    if (!line) return "out of memory";
    build_request(line, name, stage_name, cp, c1, c1_len, a, control, si);
    uint64_t t0 = plat_now_ns();
    int ok = child_exchange(line, reply, sizeof reply);
    free(line);
    if (!ok) return "the translator is not running";
    n_xlated++;
    if (rt_trace & RT_TRACE_GFX)
        rt_log("gfx_shader: %s %s in %.0f ms: %s", stage_name, name, (double)(plat_now_ns() - t0) / 1e6, reply);
    if (!strncmp(reply, "ok ", 3)) return NULL;
    snprintf(why, sizeof why, "%s", reply);
    return why;
}

static void rename_files(const uint8_t from[32], const uint8_t to[32], int keep_target) {
    static const char *const ext[] = {".spv", ".res.json"};
    char a[65], b[65], pa[PATH_CAP + 96], pb[PATH_CAP + 96];
    key_hex(from, a), key_hex(to, b);
    for (int i = 0; i < 2; i++) {
        snprintf(pa, sizeof pa, "%s/%s%s", cache_dir, a, ext[i]);
        snprintf(pb, sizeof pb, "%s/%s%s", cache_dir, b, ext[i]);
        if (keep_target) plat_remove(pa);
        else plat_rename(pa, pb);
    }
}

// The control section as the keys have it: the bytes it says it has at +0x20 (0x880 of recent compilers, fewer of older
// ones), zeros after them. What lies behind a short one in the game's memory is not its own: other shaders, or a
// reflection table with addresses that are new in every run, with which its key would be new too.
static const uint8_t *control_section(const uint8_t *control, uint8_t whole[CONTROL_SIZE]) {
    uint32_t n;
    memcpy(&n, control + 0x20, 4);
    if (n < CONTROL_USED || n >= CONTROL_SIZE) return control;
    memcpy(whole, control, n);
    memset(whole + n, 0, CONTROL_SIZE - n);
    return whole;
}

static void code_sha(int stage, const uint8_t *control, const uint8_t *code, uint32_t length, const uint8_t *c1,
                     uint32_t c1_len, uint8_t h[32]) {
    Sha256 c;
    uint32_t st = (uint32_t)stage;
    uint64_t len = length;
    sha256_init(&c);
    sha256_update(&c, &st, 4);
    sha256_update(&c, control, CONTROL_SIZE);
    sha256_update(&c, &len, 8);
    sha256_update(&c, code, length);
    sha256_update(&c, &c1_len, 4);
    sha256_update(&c, c1, c1_len);
    sha256_final(&c, h);
}

// The sha256 above reads the control section and all of the code, 0.2 to 0.5 ms on the PS4. Codes hashed before are
// known again by two 64-bit sums of the same bytes, about 20 times faster (gfx_shader_note, on a background thread,
// hashes a program when the game makes it).
typedef struct { uint64_t a, b; uint32_t len, stage; uint8_t h[32]; } HashSeen;
#define HASH_SEEN 2048u
static HashSeen *hash_seen;                                // under `lock`
static void sum_words(uint64_t s[2], const uint8_t *p, uint64_t n) {
    uint64_t a = s[0], b = s[1], v;
    for (; n >= 8; p += 8, n -= 8) {
        memcpy(&v, p, 8);
        a = (a ^ v) * 0xff51afd7ed558ccdull;
        a ^= a >> 32;
        b = (b + v) * 0x9E3779B97F4A7C15ull;
        b ^= b >> 29;
    }
    v = 0;
    memcpy(&v, p, n);
    s[0] = (a ^ v) * 0xc4ceb9fe1a85ec53ull, s[1] = (b + v + n) * 0xbf58476d1ce4e5b9ull;
}
static void code_hash_of(int stage, const uint8_t *control, const uint8_t *code, uint32_t length, const uint8_t *c1,
                         uint32_t c1_len, uint8_t h[32]) {
    uint8_t whole[CONTROL_SIZE];
    control = control_section(control, whole);
    if (c1 + c1_len != code + length) {   // (constants of their own: not in the sums)
        code_sha(stage, control, code, length, c1, c1_len, h);
        return;
    }
    uint64_t s[2] = {0x243f6a8885a308d3ull + c1_len, 0x13198a2e03707344ull};
    sum_words(s, control, CONTROL_SIZE);
    sum_words(s, code, length);
    HashSeen e = {0};
    plat_mutex_lock(&lock);
    if (hash_seen) e = hash_seen[s[0] % HASH_SEEN];
    plat_mutex_unlock(&lock);
    if (e.len == length && e.a == s[0] && e.b == s[1] && e.stage == (uint32_t)stage + 1) {
        memcpy(h, e.h, 32);
        return;
    }
    code_sha(stage, control, code, length, c1, c1_len, h);
    e = (HashSeen){s[0], s[1], length, (uint32_t)stage + 1, {0}};
    memcpy(e.h, h, 32);
    plat_mutex_lock(&lock);
    if (!hash_seen) hash_seen = calloc(HASH_SEEN, sizeof *hash_seen);
    if (hash_seen) hash_seen[s[0] % HASH_SEEN] = e;
    plat_mutex_unlock(&lock);
}

// A program stage the game has just made (a copy of its control section and code; a background thread): its code hash
// is worked out now, not at its first draw. 0: not a program stage this layer translates.
int gfx_shader_note(int stage, const uint8_t *control, const uint8_t *code, uint64_t code_size, uint8_t h[32]) {
    ensure_init();
    uint32_t c1_off, length;
    memcpy(&c1_off, control + 0x700, 4), memcpy(&length, control + 0x704, 4);
    if (!code || length > code_size || c1_off > length || (stage == GFX_STAGE_CS ? 0u : CODE_SKIP) >= length) return 0;
    code_hash_of(stage, control, code, length, code + c1_off, length - c1_off, h);
    return 1;
}

// gfx_shader_get for a draw that has not come yet: the shader when it is in memory, the pack or the cache under these
// answers, else NULL. Nothing is translated, recorded as missing or remembered as failed.
const GfxShader *gfx_shader_peek(int stage, const uint8_t *control, const uint8_t *code, uint64_t code_size,
                                 const GfxShaderAnswers *a) {
    uint8_t h[32], key[32];
    if (!gfx_shader_note(stage, control, code, code_size, h)) return NULL;
    UseMask m;
    plat_mutex_lock(&lock);
    int known = use_find(h, &m);
    GfxShader *s = NULL;
    if (known) {
        make_key("FFSK", h, a, &m, stage_index(stage), key);
        s = mem_find(key);
        if (!s && cache_files && !(pack && pack_shader(key)) && !failed(key) && (s = disk_load(key, NULL))) {
            mem_insert(s);
            n_disk++;
            n_ok++;
        }
    }
    plat_mutex_unlock(&lock);
    return s ? s : known ? gfx_shader_packed(key, 0) : NULL;
}

// What most draws answer: every texture slot 2D, no images, float attributes and colour outputs, compute shared memory
// from the control section. (A slot the translation queries is keyed with the answer: a draw that binds e.g. a 3D texture
// there asks for another shader.)
static void usual_answers(int stage, const uint8_t *control, GfxShaderAnswers *a) {
    memset(a, 0, sizeof *a);
    for (int i = 0; i < 32; i++) a->tex_type[i] = GFX_TEX_2D;
    if (stage == GFX_STAGE_CS) memcpy(&a->shared_bytes, control + 0x754, 4);
}

// ---- reads ahead of the draws (gfx_shader_ahead): the shaders of programs the game binds for the first time are read by
// two threads of their own while it still records the frame, not by the replay thread one after another when that comes
// to them. A shader is a seek of the PS4's disk.
#define AHEAD_BYTES (8u << 20)   // of code waiting to be looked up: more than any frame's new programs
typedef struct ReadJob {
    struct ReadJob *next;
    const PackShader *e;         // NULL: the entry of the code below, under the usual answers
    int stage;
    uint32_t len;
    uint8_t ctl[];               // the control section, the code
} ReadJob;
static ReadJob *read_jobs, **read_jobs_end = &read_jobs;   // all of this under `lock`
static uint64_t read_bytes, n_ahead, n_ahead_none, n_ahead_lost;
static int readers;                                        // -1: gfx_shader_ahead is off
static void read_thread(void *arg) {
    (void)arg;
    plat_thread_name("shader reads");
    plat_mutex_lock(&lock);
    for (;;) {
        ReadJob *j = read_jobs;
        if (!j) { plat_cond_wait(&read_more, &lock); continue; }
        if (!(read_jobs = j->next)) read_jobs_end = &read_jobs;
        read_bytes -= j->len;
        const PackShader *e = j->e;
        if (!e) {
            plat_mutex_unlock(&lock);
            uint8_t h[32], key[32];
            int known = gfx_shader_note(j->stage, j->ctl, j->ctl + CONTROL_SIZE, j->len, h);
            plat_mutex_lock(&lock);
            GfxShaderAnswers a;
            UseMask m;
            usual_answers(j->stage, j->ctl, &a);
            if (known && use_find(h, &m)) {
                make_key("FFSK", h, &a, &m, stage_index(j->stage), key);
                e = pack_shader(key);
            }
            if (e) n_ahead += !mem_find(key);
            else n_ahead_none++;
        }
        if (e && !pack_get(e, NULL)) n_ahead_lost++;
        free(j);
    }
}
static void read_job(ReadJob *j) {   // under `lock`
    if (!readers) {
        readers = -1;
        if (ff_cfg_on("gfx_shader_ahead", 1))
            for (int i = 0; i < 2; i++) if (plat_thread_start(read_thread, NULL, "shader reads", 1u << 20)) readers = 1;
    }
    if (readers < 0) { free(j); return; }
    *read_jobs_end = j, read_jobs_end = &j->next;
    read_bytes += j->len;
    plat_cond_signal(&read_more);
}
// A program stage the game is about to use for the first time (any thread; the code is copied)
void gfx_shader_ahead(int stage, const uint8_t *control, const uint8_t *code, uint32_t len) {
    ensure_init();
    if (!pack || __atomic_load_n(&readers, __ATOMIC_RELAXED) < 0) return;
    ReadJob *j = malloc(sizeof *j + CONTROL_SIZE + len);
    if (!j) return;
    *j = (ReadJob){.stage = stage, .len = len};
    memcpy(j->ctl, control, CONTROL_SIZE), memcpy(j->ctl + CONTROL_SIZE, code, len);
    plat_mutex_lock(&lock);
    if (read_bytes + len <= AHEAD_BYTES) read_job(j), j = NULL;
    plat_mutex_unlock(&lock);
    free(j);
}
// For a draw that can do without its shader for a moment. 1: it is in the pack and not in memory yet; one of the threads
// above reads it. 0: gfx_shader_get will not read a disk, or it alone can tell (also when reads keep failing)
int gfx_shader_reading(int stage, const uint8_t *control, const uint8_t *code, uint64_t code_size, const GfxShaderAnswers *a) {
    uint8_t h[32], key[32];
    if (!gfx_shader_note(stage, control, code, code_size, h) || !pack || n_ahead_lost >= 64) return 0;
    UseMask m;
    int r = 0;
    plat_mutex_lock(&lock);
    if (use_find(h, &m)) {
        make_key("FFSK", h, a, &m, stage_index(stage), key);
        const PackShader *e = mem_find(key) ? NULL : pack_shader(key);
        ReadJob *j = read_jobs;
        while (e && j && j->e != e) j = j->next;
        if (e && !(r = j || *read_find(e)) && (j = calloc(1, sizeof *j))) {
            j->e = e;
            read_job(j);
            r = readers > 0;
        }
    }
    plat_mutex_unlock(&lock);
    return r;
}
void gfx_shader_ahead_stats(uint64_t *ahead, uint64_t *none) { *ahead = n_ahead, *none = n_ahead_none; }

// ---- harvest (FF_SHADER_HARVEST=<dir>, Linux): every program stage the game sets (nvnProgramSetShaders), drawn yet or
// not, that neither the pack nor the cache holds under the default answers, written to <dir> as a miss record for
// `nx2j shaders misses <dir>` (default answers: usual_answers). The host answers are
// the device's (FF_XLATE_SUBGROUP=64 on Linux for the PS4's), or "f64=1 sg=<FF_XLATE_SUBGROUP>" without a device.
static KeyEnt *harvest_seen[BUCKETS];
static uint64_t n_harvest, n_harvest_have;

int gfx_shader_harvesting(void) {
    ensure_init();
    return harvest_dir[0] != 0;
}

void gfx_shader_harvest(int stage, const uint8_t *control, const uint8_t *code, uint64_t code_size) {
    if (!gfx_shader_harvesting()) return;
    const char *stage_name = stage == GFX_STAGE_VS ? "vs" : stage == GFX_STAGE_FS ? "ps" : stage == GFX_STAGE_CS ? "cs" : NULL;
    if (!stage_name || !control || !code) return;
    uint32_t c1_off, length;
    memcpy(&c1_off, control + 0x700, 4), memcpy(&length, control + 0x704, 4);
    uint32_t skip = stage == GFX_STAGE_CS ? 0 : CODE_SKIP;
    if (length > code_size || c1_off > length || skip >= length) return;
    uint32_t c1_len = length - c1_off;
    const uint8_t *c1 = code + c1_off;
    int si = stage_index(stage);
    uint8_t h[32], key[32];
    code_hash_of(stage, control, code, length, c1, c1_len, h);
    GfxShaderAnswers a;
    usual_answers(stage, control, &a);
    plat_mutex_lock(&lock);
    for (KeyEnt *e = harvest_seen[bucket(h)]; e; e = e->next)
        if (!memcmp(e->key, h, 32)) { plat_mutex_unlock(&lock); return; }
    KeyEnt *e = calloc(1, sizeof *e);
    memcpy(e->key, h, 32);
    e->next = harvest_seen[bucket(h)];
    harvest_seen[bucket(h)] = e;
    if (!host_set) {
        const char *sg = plat_getenv("FF_XLATE_SUBGROUP");
        uint32_t v = sg ? (uint32_t)strtoul(sg, NULL, 0) : 0;
        if (v) host_sg[0] = host_sg[1] = host_sg[2] = v;
    }
    UseMask m;
    int known = use_find(h, &m);
    make_key(known ? "FFSK" : "FFSP", h, &a, known ? &m : NULL, si, key);
    char kh[65], p[PATH_CAP + 96];
    key_hex(key, kh);
    snprintf(p, sizeof p, "%s/%s.spv", cache_dir, kh);
    if (known && ((pack && pack_shader(key)) || (cache_files && plat_exists(p) == 1))) {
        n_harvest_have++;
    } else {
        n_harvest++;
        miss_write(harvest_dir, kh, stage_name, si, control, code, length, skip, c1, c1_len, h, &a, !known);
    }
    uint64_t n = n_harvest + n_harvest_have;
    if (!(n & (n - 1)) || !(n % 1000))
        rt_log("gfx_shader: harvest: %llu program stages seen, %llu written to %s, %llu already packed or cached",
               (unsigned long long)n, (unsigned long long)n_harvest, harvest_dir, (unsigned long long)n_harvest_have);
    plat_mutex_unlock(&lock);
}

const GfxShader *gfx_shader_get(int stage, const uint8_t *control, const uint8_t *code, uint64_t code_size,
                                const uint8_t *c1_in, const GfxShaderAnswers *a) {
    static uint32_t pack_lost;   // under `lock`
    ensure_init();
    const char *stage_name = stage == GFX_STAGE_VS ? "vs" : stage == GFX_STAGE_FS ? "ps" : stage == GFX_STAGE_CS ? "cs" : NULL;
    static const uint8_t zero_key[32];
    if (!stage_name) return fail(zero_key, "a shader", "stage is not translated");
    uint32_t c1_off, length;
    memcpy(&c1_off, control + 0x700, 4), memcpy(&length, control + 0x704, 4);
    uint32_t skip = stage == GFX_STAGE_CS ? 0 : CODE_SKIP;
    if (!code || length > code_size || c1_off > length || skip >= length) return fail(zero_key, stage_name, "bad control section");
    uint32_t c1_len = length - c1_off;
    const uint8_t *c1 = c1_in ? c1_in : code + c1_off;
    int si = stage_index(stage);
    uint8_t h[32], key[32], pkey[32];
    code_hash_of(stage, control, code, length, c1, c1_len, h);
    plat_mutex_lock(&lock);
    const GfxShader *r = NULL;
    UseMask m;
    char hx[65], what[96];
    key_hex(h, hx);
    snprintf(what, sizeof what, "%s %.16s", stage_name, hx);
    if (use_find(h, &m)) {
        make_key("FFSK", h, a, &m, si, key);
        if ((r = mem_find(key))) goto done;
        if (failed(key)) goto done;
        const PackShader *e = pack ? pack_shader(key) : NULL;
        if (e && (r = pack_get(e, NULL))) goto done;
        GfxShader *s = e ? NULL : disk_load(key, NULL);
        if (s) {
            n_disk++;
        } else if (e && pack_lost++ < 64) {
            unread = 1;
            goto done;   // (a failed read or no memory just now: the next draw tries again, this one is left out)
        } else {
            char kh[65];
            key_hex(key, kh);
            const char *why = translate(kh, stage_name, si, control, code, length, skip, c1, c1_len, h, a, 0);
            if (why) { r = fail(key, what, why); goto done; }
            if (!(s = disk_load(key, NULL))) { r = fail(key, what, "the translator's output is missing or malformed"); goto done; }
        }
        mem_insert(s);
        n_ok++;
        r = s;
        goto done;
    }
    // no mask yet: a provisional translation with every answer
    make_key("FFSP", h, a, NULL, si, pkey);
    if (failed(pkey)) goto done;
    GfxShader *s = disk_load(pkey, NULL);
    if (!s) {
        char kh[65];
        key_hex(pkey, kh);
        const char *why = translate(kh, stage_name, si, control, code, length, skip, c1, c1_len, h, a, 1);
        if (why) { r = fail(pkey, what, why); goto done; }
        if (!(s = disk_load(pkey, NULL))) { r = fail(pkey, what, "the translator's output is missing or malformed"); goto done; }
    }
    m = use_of(s);
    use_store(h, &m);
    make_key("FFSK", h, a, &m, si, key);
    GfxShader *have = mem_find(key);
    char kp[65];
    key_hex(key, kp);
    char probe[PATH_CAP + 96];
    snprintf(probe, sizeof probe, "%s/%s.spv", cache_dir, kp);
    if (cache_files) rename_files(pkey, key, have || plat_exists(probe) == 1);
    if (have) {
        shader_free(s);
        r = have;
        goto done;
    }
    memcpy(s->key, key, 32);
    mem_insert(s);
    n_ok++;
    r = s;
    if (cache_files) host_note(kp);
done:
    plat_mutex_unlock(&lock);
    return r;
}

// ---- accessors
int gfx_shader_stage(const GfxShader *s) { return s->stage; }
// The words are the caller's until gfx_shader_spirv_done (NULL: they cannot be read, nothing to give back): the driver keeps what it needs of them, and the copies here of
// what a session had drawn were 40 MiB of the PS4's C heap. A pack entry may be read again for another module.
const uint32_t *gfx_shader_spirv(const GfxShader *cs, uint64_t *words) {
    GfxShader *s = (GfxShader *)cs;
    *words = s->words;
    if (!s->from_pack) return s->spirv;
    plat_mutex_lock(&lock);
    if (!s->spirv) {
        plat_mutex_unlock(&lock);
        const PackShader *e = pack_shader(s->key);
        uint32_t *w = NULL;
        for (int i = 0; e && !w && i < 5; i++) {   // (no memory or a failed read just now: the pipeline would be lost for good)
            if (i) plat_sleep_ms(20);
            w = pack_entry(e, NULL, NULL);
        }
        plat_mutex_lock(&lock);
        if (!s->spirv) s->spirv = w;
        else free(w);
    }
    const uint32_t *r = s->spirv;
    if (r) s->spirv_users++;
    plat_mutex_unlock(&lock);
    return r;
}
void gfx_shader_spirv_done(const GfxShader *cs) {
    GfxShader *s = (GfxShader *)cs;
    if (!s->from_pack) return;
    plat_mutex_lock(&lock);
    if (!--s->spirv_users) spirv_idle(s);
    plat_mutex_unlock(&lock);
}
const uint8_t *gfx_shader_key(const GfxShader *s) { return s->key; }
int gfx_shader_resources(const GfxShader *s, int kind, const GfxShaderRes **res) {
    if (kind < 0 || kind >= GFX_RES_KINDS) return 0;
    *res = s->res[kind];
    return s->nres[kind];
}
uint32_t gfx_shader_slot_mask(const GfxShader *s) { UseMask m = use_of(s); return m.tex | m.img; }
uint32_t gfx_shader_inputs(const GfxShader *s, GfxShaderIo io[32]) { if (io) memcpy(io, s->in, sizeof s->in); return s->in_mask; }
uint32_t gfx_shader_outputs(const GfxShader *s, GfxShaderIo io[32]) { if (io) memcpy(io, s->out, sizeof s->out); return s->out_mask; }
void gfx_shader_local_size(const GfxShader *s, uint32_t local[3]) { memcpy(local, s->local, sizeof s->local); }
uint64_t gfx_shader_failures(void) { return n_fail; }
void gfx_shader_pack_stats(uint64_t *from_pack, uint64_t *misses) { *from_pack = n_pack, *misses = n_miss; }
void gfx_shader_stats(uint64_t *ok, uint64_t *failed_, uint64_t *disk_hits, uint64_t *translated) {
    *ok = n_ok, *failed_ = n_fail, *disk_hits = n_disk, *translated = n_xlated;
}
