// fsp-srv: the RomFS as IStorage (OpenDataStorageByCurrentProcess) and save data as an IFileSystem on a host
// directory. The build lays the RomFS image out from the extracted tree, at the offsets of the original, and describes
// it as extents (romfs_index.bin); file extents are read from the tree on demand. Interfaces and command ids are
// Horizon's public ones (switchbrew "Filesystem services").
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ff_cfg.h"
#include "fs_ahead.h"
#include "fs_keep.h"
#include "ipc.h"

#define FS_PATH_NOT_FOUND RT_RESULT(2, 1)
#define FS_PATH_EXISTS RT_RESULT(2, 2)
#define FS_NOT_EMPTY RT_RESULT(2, 8)
#define FS_NO_SPACE RT_RESULT(2, 30)
#define FS_NO_ROMFS RT_RESULT(2, 1001)
#define FS_OUT_OF_RANGE RT_RESULT(2, 3005)
#define FS_INVALID_PATH RT_RESULT(2, 6001)
#define FS_NO_APPEND RT_RESULT(2, 6201)   // the three about the mode a file was opened with
#define FS_NO_READ RT_RESULT(2, 6202)
#define FS_NO_WRITE RT_RESULT(2, 6203)
#define FS_UNSUPPORTED RT_RESULT(2, 6300)

// ---------------------------------------------------------------- RomFS image
typedef struct Extent {
    uint64_t off, size;
    int kind;            // 0 bytes, 1 file
    uint8_t *bytes;
    char *path;
    const char *mod;       // it is read from there instead (fs_mods.inc)
    struct Extent *of;     // a piece of what is served in place of that extent's file (fs_rom_replace), if it is of the
    uint64_t from;         // file itself from there on
    uint64_t sum, moved;   // of a file that has such pieces: what tells that it is the right one, and where they begin
    struct Extent *with;   // it is only the right one if that one is too
    atomic_int known;      // 0 not looked at yet, 1 it is the right one, 2 it is another: served as it is
    uint64_t place;        // where the file begins in the pack, when there is one
    PlatFile *f;           // while it is open, the four below too
    struct Extent *next;   // in g_open
    uint64_t used;
    atomic_int pins;       // threads reading it
    atomic_uint told;      // the second in which ahead_rom_file heard of it, 0: not yet
} Extent;

static Extent *g_ext;
static uint32_t g_next, g_ext_max;
#define ROM_SEEN 4096u   // (nx2jaguar/buttons/__init__.py)
#define ROM_MORE 1024u   // room for what is served behind the end of the image: ue_cmdline_patch, fs_rom_replace
static uint32_t g_stream = 0xffffffffu;   // the extent of NX_STREAM_FILE
static uint64_t g_rom_size;
static uint64_t g_rom_image;   // the two as the index gives them, before anything is added: what the read-ahead's lists are of
static uint32_t g_rom_files;
static PlatMutex g_rom_lock;   // the open files
static uint64_t g_rom_reads, g_rom_bytes, g_rom_ns;      // the game's reads
static uint64_t g_disk_reads, g_disk_bytes, g_disk_ns;   // what they and the read-ahead took from the disk

static void rom_read(uint64_t off, uint8_t *out, uint64_t n);
static int rom_is_other(Extent *f);
static void ue_cmdline_patch(void);
static void rc_init(void);
static void warm_thread(void *arg);
static void extent_read_all(Extent *e, uint8_t *out, uint64_t o, uint64_t n);
static int64_t disk_took(int64_t bytes, uint64_t since);

static int is_stream_file(const char *path) {
    size_t n = strlen(path), k = sizeof NX_STREAM_FILE - 1;
    return k && n >= k && !strcmp(path + n - k, NX_STREAM_FILE);
}

static void rom_damaged(const char *index) { rt_fatal("fs: %s is cut off or damaged (nx2j images makes it)", index); }

// The RomFS as a few large files (nx2j pack; a package with all of the game's data has it so): its files one after another
// in the order in which the game reads them, cut into parts. romfs_pack.bin beside the index says where each begins,
// counted through all parts, and is of one index only. Then no file is opened any more, and none is read from the tree.
typedef struct { char magic[4]; uint32_t version, extents, none; uint64_t part, total, sum; } PackHead;
static PlatFile *g_pack[256];
static uint64_t g_pack_part, g_pack_total;

static void pack_open(uint64_t sum) {
    const char *dir = plat_getenv("FF_ROMFS_PACK");
    if (!dir) dir = rt_config()->romfs;
    char path[1024];
    snprintf(path, sizeof path, "%s/romfs_pack.bin", dir);
    PlatFile *f = plat_open(path, 0);
    if (!f) return;
    PackHead h = {0};
    uint64_t *place = malloc(g_next * 8ull + 8);
    if (plat_pread(f, &h, sizeof h, 0) != sizeof h || memcmp(h.magic, "NXRF", 4) || h.version != 1 || h.extents != g_next ||
        h.sum != sum || !h.part || (h.total + h.part - 1) / h.part > sizeof g_pack / sizeof *g_pack ||
        plat_pread(f, place, g_next * 8ull, sizeof h) != (int64_t)(g_next * 8ull))
        rt_fatal("fs: %s is damaged or of another RomFS (nx2j pack makes it)", path);
    plat_close(f);
    for (uint32_t i = 0; i < g_next; i++) {
        if (g_ext[i].kind && (place[i] > h.total || g_ext[i].size > h.total - place[i])) rt_fatal("fs: %s is damaged", path);
        g_ext[i].place = place[i];
    }
    free(place);
    for (uint64_t at = 0; at < h.total; at += h.part) {
        const uint64_t i = at / h.part, size = h.total - at < h.part ? h.total - at : h.part;
        snprintf(path, sizeof path, "%s/romfs.%03u", dir, (unsigned)i);
        if (!(g_pack[i] = plat_open(path, 0)) || (uint64_t)plat_file_size(g_pack[i]) != size)
            rt_fatal("fs: %s is %s", path, g_pack[i] ? "cut off" : "missing");
    }
    g_pack_part = h.part, g_pack_total = h.total;
    rt_log("fs: the files lie in the order in which they are read, in %llu files of %llu MiB at most in %s (%.1f MiB)",
           (unsigned long long)((h.total + h.part - 1) / h.part), (unsigned long long)(h.part >> 20), dir, h.total / 1048576.0);
}

static int64_t pack_pread(void *out, uint64_t n, uint64_t at) {   // across the parts; past the end there is nothing
    uint64_t done = 0;
    if (at >= g_pack_total) return 0;
    if (n > g_pack_total - at) n = g_pack_total - at;
    plat_wait_begins();
    while (done < n) {
        const uint64_t off = (at + done) % g_pack_part, k = n - done < g_pack_part - off ? n - done : g_pack_part - off;
        const int64_t r = plat_pread(g_pack[(at + done) / g_pack_part], (uint8_t *)out + done, k, off);
        if (r <= 0) return done ? (int64_t)done : r;
        done += (uint64_t)r;
    }
    return (int64_t)done;
}

static uint32_t mods_find(void);
static void mods_serve(void);

static int rom_load(void) {   // 0: the program has no RomFS
    const RtConfig *cfg = rt_config();
    char path[1024];
    snprintf(path, sizeof path, "%s/romfs_index.bin", cfg->romfs ? cfg->romfs : "");
    PlatFile *f = cfg->romfs && *cfg->romfs ? plat_open(path, 0) : NULL;
    if (!f) {
        rt_log("fs: no RomFS index %s: the program gets no RomFS (nx2j images makes it)", path);
        return 0;
    }
    int64_t n = plat_file_size(f);
    uint8_t *d = malloc((size_t)n);
    if (!d || plat_pread(f, d, (uint64_t)n, 0) != n) rt_fatal("fs: cannot read %s", path);
    plat_close(f);
    if (n < 4 || memcmp(d, "FFRI", 4)) rt_fatal("fs: %s is not a RomFS index", path);
    uint64_t p = 20, end = (uint64_t)n;
    if (end < p) rom_damaged(path);
    memcpy(&g_rom_size, d + 8, 8);
    memcpy(&g_next, d + 16, 4);
    if (g_next > (end - p) / 24) rom_damaged(path);   // 24: a record without its bytes
    g_ext_max = g_next + ROM_MORE + mods_find();
    g_ext = calloc(g_ext_max, sizeof *g_ext);
    for (uint32_t i = 0; i < g_next; i++) {
        Extent *e = &g_ext[i];
        uint32_t kind, len;
        if (end - p < 24) rom_damaged(path);
        memcpy(&e->off, d + p, 8);
        memcpy(&e->size, d + p + 8, 8);
        memcpy(&kind, d + p + 16, 4);
        memcpy(&len, d + p + 20, 4);
        p += 24;
        if (len > end - p || (kind == 0 && e->size > len)) rom_damaged(path);
        e->kind = (int)kind;
        if (kind == 0) {
            e->bytes = malloc(len);
            memcpy(e->bytes, d + p, len);
        } else {
            e->path = malloc(strlen(cfg->romfs_root) + len + 2);
            sprintf(e->path, "%s/%.*s", cfg->romfs_root, (int)len, (const char *)d + p);
            if (is_stream_file(e->path)) g_stream = i;
        }
        p += len;
    }
    uint64_t sum = 0xcbf29ce484222325ull;
    for (int64_t i = 0; i < n; i++) sum = (sum ^ d[i]) * 0x100000001b3ull;
    free(d);
    plat_mutex_init(&g_rom_lock);
    rt_log("fs: RomFS image %#llx bytes, %u extents, tree %s", (unsigned long long)g_rom_size, g_next, cfg->romfs_root);
    pack_open(sum);
    g_rom_image = g_rom_size, g_rom_files = g_next;
    if (NX_ENGINE_UE) ue_cmdline_patch();
    mods_serve();                       // (before the buttons: a file of a mod stays as it is)
    buttons_serve();
    rc_init();
    return 1;
}

static int rom_present(void) {   // loads the index on first use
    static PlatMutex lock;
    static int state;            // 0 not looked yet, 1 loaded, 2 none
    plat_mutex_lock(&lock);
    if (!state) state = rom_load() ? 1 : 2;
    int s = state;
    plat_mutex_unlock(&lock);
    return s == 1;
}

// The files read last stay open, and no more of them: a RomFS may have thousands, and a program on the PS4 may only have
// about 250 files open at once (platform_linux.c allows the PC fewer). A file that is being read is not closed.
#define ROM_OPEN_MAX 32
static Extent *g_open;
static unsigned g_nopen;

static int rom_close_oldest(void) {   // holding g_rom_lock; 0: none is open that nobody reads
    Extent **oldest = NULL;
    for (Extent **p = &g_open; *p; p = &(*p)->next)
        if (!atomic_load(&(*p)->pins) && (!oldest || (*p)->used < (*oldest)->used)) oldest = p;
    if (!oldest) return 0;
    Extent *e = *oldest;
    *oldest = e->next;
    plat_close(e->f);
    e->f = NULL;
    g_nopen--;
    return 1;
}

static int64_t rom_pread(Extent *e, void *out, uint64_t n, uint64_t o) {
    static uint64_t clock;
    if (g_pack_total && !e->mod) return pack_pread(out, n, e->place + o);
    plat_wait_begins();
    plat_mutex_lock(&g_rom_lock);
    while (!e->f) {
        while (g_nopen >= ROM_OPEN_MAX && rom_close_oldest()) {}
        plat_mutex_unlock(&g_rom_lock);   // opening a file goes to the disk too: nobody else waits for that
        const uint64_t t0 = plat_now_ns();
        PlatFile *f = plat_open(e->mod ? e->mod : e->path, 0);
        const int error = errno;
        ahead_opened(plat_now_ns() - t0);
        plat_mutex_lock(&g_rom_lock);
        if (e->f) {   // (another thread was faster)
            plat_close(f);
            break;
        }
        if (!(e->f = f)) {   // (others may have taken what was left)
            if (rom_close_oldest()) continue;
            if ((error != EMFILE && error != ENFILE) || !g_open)
                rt_fatal("fs: cannot open RomFS file %s (error %d, %d files open)", e->mod ? e->mod : e->path, error, plat_open_files());
            plat_mutex_unlock(&g_rom_lock);   // all of them are being read: one is free soon
            plat_sleep_ns(1000000);
            plat_mutex_lock(&g_rom_lock);
            continue;
        }
        e->next = g_open;
        g_open = e;
        g_nopen++;
        if (rt_trace & RT_TRACE_FS) rt_log("fs: opened %s", e->path);
    }
    e->used = ++clock;
    atomic_fetch_add(&e->pins, 1);
    PlatFile *f = e->f;
    plat_mutex_unlock(&g_rom_lock);
    const int64_t r = plat_pread(f, out, n, o);
    atomic_fetch_sub(&e->pins, 1);
    return r;
}

// Read-ahead for small sequential reads: loader threads read archives in pieces of a few KiB, one after another, each
// a pread of its own. A small read (up to RA_SMALL) that continues where an earlier read of the same
// file ended reads RA_WINDOW bytes from there instead and keeps them; later small reads inside a kept window are copies.
// Random small reads stay single preads, large reads always are. The RomFS is read-only, so kept bytes never go stale.
#define RA_SMALL (64u << 10)
#define RA_WINDOW (512u << 10)
#define RA_SLOTS 8
#define RA_TRACK 16
static struct { const Extent *e; uint64_t off, len, used; uint8_t *buf; } g_ra[RA_SLOTS];
static struct { const Extent *e; uint64_t end; } g_ra_end[RA_TRACK];   // where recent reads ended, per file
static uint64_t g_ra_clock, g_ra_hits, g_ra_fills;
static unsigned g_ra_next_end;

// The RomFS cache: a game that streams from one big file in blocks of 256 KiB may keep none of them, and reads the same
// map, characters and effects again for every scene, strewn over gigabytes. On the console's hard disk 40 MiB of that
// are about 1 s, and the game thread waits for it. The blocks read last stay in RAM (romfs_cache_mib). The memory is
// the upper end of the direct memory, in segments that go back one at a time when it runs low (fs_cache_give: vk_backend.c tex_trim, the
// replay thread) and may return later (fs_cache_grow). Copies are made without the lock on pinned blocks: a copy can
// stop in a page fault that waits for the very memory fs_cache_give frees.
#define RC_BLOCK (256u << 10)
#define RC_SEG (32u << 20)
#define RC_PER_SEG (RC_SEG / RC_BLOCK)
#define RC_SEGS 8
typedef struct { const Extent *e; uint64_t block, used; int pins, ready; } RcSlot;
static struct { uint8_t *p; int pins, dying; RcSlot s[RC_PER_SEG]; } g_rc[RC_SEGS];
static PlatMutex g_rc_lock;
static int g_rc_want;   // segments wished for (romfs_cache_mib)
static uint64_t g_rc_new;   // blocks put in so far
static uint64_t g_above;   // the memory of the kept file (fs_keep.c), above all this
static uint64_t g_rc_clock, g_rc_hits, g_rc_misses, g_rc_bytes, g_rc_given;

static uint64_t rc_bytes(void) { return __atomic_load_n(&g_rc_bytes, __ATOMIC_RELAXED); }
static int rc_take(int i) {   // holding g_rc_lock
    uint8_t *p = plat_high_take(g_above + (uint64_t)(g_rc_want - 1 - i) * RC_SEG, RC_SEG);   // (segment 0 is the lowest: it goes first)
    if (!p) return 0;
    memset(g_rc[i].s, 0, sizeof g_rc[i].s);
    g_rc[i].pins = g_rc[i].dying = 0;
    g_rc[i].p = p;
    __atomic_fetch_add(&g_rc_bytes, RC_SEG, __ATOMIC_RELAXED);
    return 1;
}
static void rc_drop(int i) {   // holding g_rc_lock, nothing pinned
    plat_high_give(g_rc[i].p, g_above + (uint64_t)(g_rc_want - 1 - i) * RC_SEG, RC_SEG);
    g_rc[i].p = NULL;
    g_rc[i].dying = 0;
    g_rc_given++;
}

// ---- the read-ahead (fs_ahead.c), in place of all that when it has memory (romfs_ahead_mib)
static uint64_t ahead_size(uint32_t x) { return g_ext[x].kind ? g_ext[x].size : 0; }
static const char *ahead_name(uint32_t x) { return g_ext[x].path + strlen(rt_config()->romfs_root) + 1; }
static void ahead_all(uint32_t x, uint8_t *out, uint64_t o, uint64_t n) { extent_read_all(&g_ext[x], out, o, n); }
static int ahead_try(uint32_t x, uint8_t *out, uint64_t o, uint64_t n) {
    const uint64_t t0 = plat_now_ns();
    return disk_took(rom_pread(&g_ext[x], out, n, o), t0) == (int64_t)n;
}
static uint64_t ahead_place(uint32_t x) { return g_ext[x].place; }
static int ahead_pack(uint8_t *out, uint64_t place, uint64_t n) {
    const uint64_t t0 = plat_now_ns(), all = g_pack_total - place;
    return disk_took(pack_pread(out, n, place), t0) == (int64_t)(n < all ? n : all);
}
static int ahead_init(void) {
    static char shipped[1024], own[1024];
    const int mib = ff_cfg_int("romfs_ahead_mib", NX_ROMFS_AHEAD_MIB);
    if (mib < (int)(AHEAD_SEG >> 20)) return 0;
    const char *p = plat_getenv("FF_ROMFS_ORDER");
    snprintf(shipped, sizeof shipped, "%s/romfs_order.bin", rt_config()->romfs);
    if (p) snprintf(own, sizeof own, "%s", strcmp(p, "0") ? p : "");
    else snprintf(own, sizeof own, "%s/../romfs_order.bin", rt_config()->save);
    ahead_start(&(AheadFiles){.files = g_rom_files, .size = ahead_size, .name = ahead_name, .read = ahead_all,
                              .try_read = ahead_try, .place = g_pack_total ? ahead_place : NULL, .pack = ahead_pack,
                              .shipped = shipped, .own = own,
                              .image = g_rom_image, .above = g_above}, mib / (int)(AHEAD_SEG >> 20));
    return ahead_on();
}

// The shader pack in memory ([gfx] shaders_in_memory; gfx_shader.c reads it)
const char *gfxp_default_shader_pack(void) __attribute__((weak));
static int disk_busy(void);
static void shaders_keep(void) {
    const char *p = plat_getenv("FF_SHADER_PACK");
    if (!gfxp_default_shader_pack || !ff_cfg_on("gfx_shaders_in_memory", NX_GFX_SHADERS_IN_MEMORY)) return;
    if (!p) p = gfxp_default_shader_pack();
    if (p && *p && strcmp(p, "0")) g_above = keep_start(p, disk_busy);
}

static void rc_init(void) {
    plat_mutex_init(&g_rc_lock);
    shaders_keep();
    if (ahead_init()) return;
    g_rc_want = ff_cfg_int("romfs_cache_mib", NX_ROMFS_CACHE_MIB) / (int)(RC_SEG >> 20);
    if (g_rc_want > RC_SEGS) g_rc_want = RC_SEGS;
    for (int i = 0; i < g_rc_want; i++) rc_take(i);
    int ahead = ff_cfg_on("romfs_read_ahead", NX_ROMFS_READ_AHEAD) && rc_bytes();
    if (ahead) ahead = plat_thread_start(warm_thread, NULL, "romfs-ahead", 256u << 10) != NULL;
    rt_log("fs: RomFS cache: %llu MiB, the last session's blocks read ahead: %s", (unsigned long long)(rc_bytes() >> 20),
           ahead ? "yes" : "no");
}
uint64_t fs_cache_bytes(void) { return rc_bytes() + ahead_bytes() + keep_bytes(); }

static uint64_t rc_give(uint64_t want) {
    uint64_t got = 0;
    plat_mutex_lock(&g_rc_lock);
    for (int i = 0; i < g_rc_want && got < want; i++) {
        if (!g_rc[i].p || g_rc[i].dying) continue;
        __atomic_fetch_sub(&g_rc_bytes, RC_SEG, __ATOMIC_RELAXED);
        if (g_rc[i].pins) g_rc[i].dying = 1;   // (goes when the copy ends)
        else rc_drop(i), got += RC_SEG;
    }
    plat_mutex_unlock(&g_rc_lock);
    return got;
}
// At least `want` bytes less cache, as far as there is any: the bytes that are free now. The kept file goes last.
uint64_t fs_cache_give(uint64_t want) {
    const uint64_t got = ahead_on() ? ahead_give(want) : rc_bytes() ? rc_give(want) : 0;
    return got < want && !(rc_bytes() + ahead_bytes()) ? got + keep_give() : got;
}
// One segment back in its place, if that is still free.
int fs_cache_grow(void) {
    int ok = 0;
    if (ahead_on()) return ahead_grow();
    if (rc_bytes() >= (uint64_t)(g_rc_want > 0 ? g_rc_want : 0) * RC_SEG) return 0;
    plat_mutex_lock(&g_rc_lock);
    for (int i = g_rc_want - 1; i >= 0 && !ok; i--)
        if (!g_rc[i].p) ok = rc_take(i);
    plat_mutex_unlock(&g_rc_lock);
    return ok;
}
void fs_cache_text(char *buf, size_t n) {
    if (n) buf[0] = 0;
    if (ahead_on()) ahead_text(buf, n);
    if (!g_rc_want) return;
    plat_mutex_lock(&g_rc_lock);
    uint64_t hits = g_rc_hits, all = hits + g_rc_misses, given = g_rc_given;
    plat_mutex_unlock(&g_rc_lock);
    snprintf(buf, n, "RomFS cache %llu MiB, %llu of %llu blocks from it, %llu segments given back",
             (unsigned long long)(rc_bytes() >> 20), (unsigned long long)hits, (unsigned long long)all, (unsigned long long)given);
}

static void rc_unpin(int i, RcSlot *s) {   // a copy out of the block, or the one into it, ended
    plat_mutex_lock(&g_rc_lock);
    s->ready = 1;
    s->pins--;
    if (!--g_rc[i].pins && g_rc[i].dying) rc_drop(i);
    plat_mutex_unlock(&g_rc_lock);
}

// [o, o+n) of e, inside block b, from the cache: 1 when it was there.
static int rc_get(const Extent *e, uint64_t b, uint8_t *out, uint64_t o, uint64_t n, int count) {
    if (!rc_bytes()) return 0;
    plat_mutex_lock(&g_rc_lock);
    for (int i = 0; i < g_rc_want; i++) {
        if (!g_rc[i].p || g_rc[i].dying) continue;
        for (int k = 0; k < (int)RC_PER_SEG; k++) {
            RcSlot *s = &g_rc[i].s[k];
            if (s->block != b || s->e != e || !s->ready) continue;
            s->used = ++g_rc_clock;
            s->pins++, g_rc[i].pins++;
            g_rc_hits += count;
            plat_mutex_unlock(&g_rc_lock);
            memcpy(out, g_rc[i].p + (uint64_t)k * RC_BLOCK + (o - b * RC_BLOCK), n);
            rc_unpin(i, s);
            return 1;
        }
    }
    g_rc_misses += count;
    plat_mutex_unlock(&g_rc_lock);
    return 0;
}

// Block b of e, just read from the disk, in place of the block not used for the longest time.
static void rc_put(const Extent *e, uint64_t b, const uint8_t *data, uint64_t n) {
    if (!rc_bytes()) return;
    int vi = -1, vk = 0;
    plat_mutex_lock(&g_rc_lock);
    for (int i = 0; i < g_rc_want; i++) {
        if (!g_rc[i].p || g_rc[i].dying) continue;
        for (int k = 0; k < (int)RC_PER_SEG; k++) {
            RcSlot *s = &g_rc[i].s[k];
            if (s->block == b && s->e == e) {   // (two threads read it at once)
                plat_mutex_unlock(&g_rc_lock);
                return;
            }
            if (!s->pins && (vi < 0 || s->used < g_rc[vi].s[vk].used)) vi = i, vk = k;
        }
    }
    if (vi >= 0) {
        RcSlot *s = &g_rc[vi].s[vk];
        *s = (RcSlot){.e = e, .block = b, .used = ++g_rc_clock, .pins = 1};
        g_rc[vi].pins++;
        g_rc_new++;
    }
    plat_mutex_unlock(&g_rc_lock);
    if (vi < 0) return;
    memcpy(g_rc[vi].p + (uint64_t)vk * RC_BLOCK, data, n);
    rc_unpin(vi, &g_rc[vi].s[vk]);
}

static int64_t disk_took(int64_t bytes, uint64_t since) {   // counts a read of the disk
    __atomic_fetch_add(&g_disk_ns, plat_now_ns() - since, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_disk_reads, 1, __ATOMIC_RELAXED);
    if (bytes > 0) __atomic_fetch_add(&g_disk_bytes, (uint64_t)bytes, __ATOMIC_RELAXED);
    return bytes;
}

// A read of the RomFS file, retried when it comes back short: a host file system under load (WSL's /mnt drives with
// two game instances) has returned 0 bytes in the middle of a file. Fatal only when it stays short.
static void extent_read_all(Extent *e, uint8_t *out, uint64_t o, uint64_t n) {
    uint64_t done = 0;
    for (int tries = 0; done < n; tries++) {
        uint64_t t0 = plat_now_ns();
        int64_t r = disk_took(rom_pread(e, out + done, n - done, o + done), t0);
        if (r > 0) { done += (uint64_t)r; tries = -1; continue; }
        if (tries >= 8)
            rt_fatal("fs: short read of %s at %#llx (%llu of %llu bytes after %d tries)", e->path,
                     (unsigned long long)o, (unsigned long long)done, (unsigned long long)n, tries + 1);
        rt_log("fs: short read of %s at %#llx (%llu of %llu bytes): trying again", e->path,
               (unsigned long long)(o + done), (unsigned long long)done, (unsigned long long)n);
        plat_sleep_ns(20000000ull << (tries < 4 ? tries : 4));
    }
}

// ---- the cache's contents of the session before (romfs_cache.bin beside the save folder): the area where the player
// left off. As soon as the game has loaded that area again (WARM_MIN of the last WARM_WIN blocks
// it read are on the list; while the game starts up to 70 are) the rest is read ahead into the cache, one block at a
// time and only while the game reads nothing, so that the session's first scene finds its blocks as the later ones do.
// Once a session.
#define WARM_MAX 512u          // blocks on the list (128 MiB)
#define WARM_WIN 128u
#define WARM_MIN 96u
#define WARM_QUIET 300000000ull   // ns without a read of the game
#define WARM_SAVE_FIRST 240000000000ull   // the list is written from then on (not by a look at the title screen)
#define WARM_SAVE_EVERY 60000000000ull
typedef struct { uint32_t ext, block; } WarmId;
static WarmId g_warm[WARM_MAX];   // (under g_rc_lock, as the next two lines)
static uint32_t g_nwarm, g_warm_hits, g_warm_at;
static uint8_t g_warm_hit[WARM_WIN];               // the last blocks the game read: on the list?
static _Atomic uint64_t g_rom_last;                // when the game's last read ended
static _Atomic int g_rom_busy;                     // reads under way
// The game has read nothing for that long, or nothing from the disk while all that is read ahead for it is there
// (vk_backend.c ahead_step: a load that comes from memory leaves the disk to the pipelines it announces)
int fs_romfs_idle(uint64_t ns) {
    return (!atomic_load(&g_rom_busy) && (int64_t)(plat_now_ns() - atomic_load(&g_rom_last)) >= (int64_t)ns) || ahead_rests(ns);
}

static int disk_busy(void) { return ahead_on() ? ahead_busy() : atomic_load(&g_rom_busy); }

static void warm_note(const Extent *e, uint64_t b) {   // the game reads block b of e
    uint32_t x = (uint32_t)(e - g_ext);
    uint8_t hit = 0;
    plat_mutex_lock(&g_rc_lock);
    for (uint32_t i = 0; i < g_nwarm && !hit; i++) hit = g_warm[i].block == b && g_warm[i].ext == x;
    uint8_t *w = &g_warm_hit[g_warm_at++ % WARM_WIN];
    g_warm_hits += hit - *w, *w = hit;
    plat_mutex_unlock(&g_rc_lock);
}

static int rc_has(const Extent *e, uint64_t b) {
    int has = 0;
    plat_mutex_lock(&g_rc_lock);
    for (int i = 0; i < g_rc_want && !has; i++)
        for (int k = 0; g_rc[i].p && !g_rc[i].dying && k < (int)RC_PER_SEG && !has; k++)
            has = g_rc[i].s[k].block == b && g_rc[i].s[k].e == e;
    plat_mutex_unlock(&g_rc_lock);
    return has;
}

static int warm_cmp(const void *a, const void *b) {
    const WarmId *x = a, *y = b;
    return x->ext != y->ext ? (x->ext < y->ext ? -1 : 1) : x->block != y->block ? (x->block < y->block ? -1 : 1) : 0;
}
static uint64_t warm_sum(const WarmId *v, uint32_t n) {
    uint64_t h = 0xcbf29ce484222325ull ^ g_rom_size;
    for (uint32_t i = 0; i < n; i++) h = (h ^ ((uint64_t)v[i].ext << 32 | v[i].block)) * 0x100000001b3ull;
    return h;
}
typedef struct { char magic[4]; uint32_t n; uint64_t sum; } WarmHead;

static void warm_load(const char *path, WarmId *v) {
    PlatFile *f = plat_open(path, 0);
    if (!f) return;
    WarmHead h;
    int ok = plat_pread(f, &h, sizeof h, 0) == sizeof h && !memcmp(h.magic, "FFRC", 4) && h.n <= WARM_MAX &&
             plat_pread(f, v, h.n * sizeof *v, sizeof h) == (int64_t)(h.n * sizeof *v) && h.sum == warm_sum(v, h.n);
    for (uint32_t i = 0; ok && i < h.n; i++)
        ok = v[i].ext < g_next && g_ext[v[i].ext].kind && (uint64_t)v[i].block * RC_BLOCK < g_ext[v[i].ext].size;
    plat_close(f);
    if (!ok) {
        rt_log("fs: %s is not usable: ignored", path);
        return;
    }
    plat_mutex_lock(&g_rc_lock);
    memcpy(g_warm, v, h.n * sizeof *v);
    g_nwarm = h.n;
    plat_mutex_unlock(&g_rc_lock);
    rt_log("fs: %u RomFS blocks of the last session listed", h.n);
}

typedef struct { uint64_t used; WarmId id; } WarmUse;
static int warm_newer(const void *a, const void *b) {
    const WarmUse *x = a, *y = b;
    return x->used > y->used ? -1 : x->used < y->used;
}
static void warm_save(const char *path, WarmId *v) {   // the WARM_MAX blocks used last, in the order of the file
    static WarmUse u[RC_SEGS * RC_PER_SEG];
    uint32_t n = 0;
    plat_mutex_lock(&g_rc_lock);
    for (int i = 0; i < g_rc_want; i++)
        for (int k = 0; g_rc[i].p && k < (int)RC_PER_SEG; k++) {
            const RcSlot *s = &g_rc[i].s[k];
            if (s->ready) u[n++] = (WarmUse){s->used, {(uint32_t)(s->e - g_ext), (uint32_t)s->block}};
        }
    plat_mutex_unlock(&g_rc_lock);
    qsort(u, n, sizeof *u, warm_newer);
    if (n > WARM_MAX) n = WARM_MAX;
    for (uint32_t i = 0; i < n; i++) v[i] = u[i].id;
    qsort(v, n, sizeof *v, warm_cmp);
    PlatFile *f = n ? plat_open(path, 1) : NULL;
    if (!f) return;
    WarmHead h = {{'F', 'F', 'R', 'C'}, n, warm_sum(v, n)};
    if (plat_pwrite(f, v, n * sizeof *v, sizeof h) == (int64_t)(n * sizeof *v)) plat_pwrite(f, &h, sizeof h, 0);
    plat_close(f);
}

static void warm_thread(void *arg) {
    static char path[1024];
    static WarmId v[WARM_MAX];
    (void)arg;
    plat_thread_name("romfs-ahead");
    plat_thread_background();
    const char *p = plat_getenv("FF_ROMFS_LIST");
    if (p) snprintf(path, sizeof path, "%s", p);
    else snprintf(path, sizeof path, "%s/../romfs_cache.bin", rt_config()->save);
    warm_load(path, v);
    uint8_t *buf = NULL;
    uint32_t next = 0, done = 0;
    int warming = 0;
    // read ahead only while the cache has its full size (or room for the longest list), and no more than fits
    uint32_t room = (uint32_t)g_rc_want * RC_PER_SEG < WARM_MAX ? (uint32_t)g_rc_want * RC_PER_SEG : WARM_MAX;
    uint64_t saved_at = plat_now_ns() + WARM_SAVE_FIRST - WARM_SAVE_EVERY, saved_new = 0, t0 = 0;
    for (;;) {
        uint64_t now = plat_now_ns(), last = atomic_load(&g_rom_last);
        if (atomic_load(&g_rom_busy) || (int64_t)(now - last) < (int64_t)WARM_QUIET) {
            plat_sleep_ns(50000000ull);
            continue;
        }
        plat_mutex_lock(&g_rc_lock);
        if (!warming && g_nwarm && g_warm_hits >= WARM_MIN) warming = 1, next = done = 0, t0 = now;
        uint32_t end = g_nwarm < room ? g_nwarm : room;
        WarmId id = warming && next < end ? g_warm[next] : (WarmId){0, 0};
        int more = warming && next < end;
        uint64_t fresh = g_rc_new;
        plat_mutex_unlock(&g_rc_lock);
        if (more && rc_bytes() >= (uint64_t)room * RC_BLOCK && (buf || (buf = malloc(RC_BLOCK)))) {
            Extent *e = &g_ext[id.ext];
            next++;
            if (rc_has(e, id.block)) continue;
            uint64_t o = (uint64_t)id.block * RC_BLOCK, n = e->size - o < RC_BLOCK ? e->size - o : RC_BLOCK;
            if (rom_pread(e, buf, n, o) == (int64_t)n) rc_put(e, id.block, buf, n), done++;
            continue;
        }
        if (warming) {
            if (done) rt_log("fs: %u RomFS blocks of the last session read ahead in %.1f s", done, (now - t0) / 1e9);
            warming = 0;
            free(buf), buf = NULL;
            plat_mutex_lock(&g_rc_lock);
            g_nwarm = 0;   // once: from here on the cache holds what this session uses
            plat_mutex_unlock(&g_rc_lock);
        }
        if ((int64_t)(now - saved_at) >= (int64_t)WARM_SAVE_EVERY && fresh >= saved_new + 32) {
            warm_save(path, v);
            saved_at = now, saved_new = fresh;
        }
        plat_sleep_ns(100000000ull);
    }
}

// A read above RA_SMALL: what the cache has as copies, each run of missing blocks in one read as before.
static void extent_read_cached(Extent *e, uint8_t *out, uint64_t o, uint64_t n) {
    uint64_t end = o + n, from = o;   // [from, at) is still to be read
    for (uint64_t at = o, next; at < end; at = next) {
        uint64_t b = at / RC_BLOCK;
        next = (b + 1) * RC_BLOCK < end ? (b + 1) * RC_BLOCK : end;
        warm_note(e, b);
        int hit = rc_get(e, b, out + (at - o), at, next - at, 1);
        if (hit && from < at) extent_read_all(e, out + (from - o), from, at - from);
        if (!hit && next == end) extent_read_all(e, out + (from - o), from, end - from);
        if (!hit && next < end) continue;
        for (uint64_t k = from / RC_BLOCK; k * RC_BLOCK < (hit ? at : end); k++) {   // whole blocks (or the file's end)
            uint64_t a = k * RC_BLOCK, z = a + RC_BLOCK < e->size ? a + RC_BLOCK : e->size;
            if (a >= from && z <= end) rc_put(e, k, out + (a - o), z - a);
        }
        from = next;
    }
}

static void extent_pread(Extent *e, uint8_t *out, uint64_t o, uint64_t n) {
    if (ahead_on() && e < g_ext + g_rom_files) {
        ahead_read((uint32_t)(e - g_ext), out, o, n);
        return;
    }
    if (n > RA_SMALL && rc_bytes()) {
        extent_read_cached(e, out, o, n);
        return;
    }
    if (n <= RA_SMALL) {
        int seq = 0;
        if (n && o / RC_BLOCK == (o + n - 1) / RC_BLOCK && rc_get(e, o / RC_BLOCK, out, o, n, 0)) return;
        plat_mutex_lock_long(&g_rom_lock);
        for (int i = 0; i < RA_SLOTS; i++)
            if (g_ra[i].e == e && o >= g_ra[i].off && o + n <= g_ra[i].off + g_ra[i].len) {
                memcpy(out, g_ra[i].buf + (o - g_ra[i].off), n);
                g_ra[i].used = ++g_ra_clock;
                g_ra_hits++;
                plat_mutex_unlock(&g_rom_lock);
                return;
            }
        for (int i = 0; i < RA_SLOTS && !seq; i++)   // runs past the end of a kept window
            seq = g_ra[i].e == e && o >= g_ra[i].off && o - g_ra[i].off <= g_ra[i].len;
        for (int i = 0; i < RA_TRACK && !seq; i++)
            seq = g_ra_end[i].e == e && o >= g_ra_end[i].end && o - g_ra_end[i].end <= RA_SMALL;
        if (!seq) {
            g_ra_end[g_ra_next_end].e = e, g_ra_end[g_ra_next_end].end = o + n;
            g_ra_next_end = (g_ra_next_end + 1) % RA_TRACK;
        }
        plat_mutex_unlock(&g_rom_lock);
        uint64_t len = e->size - o < RA_WINDOW ? e->size - o : RA_WINDOW;
        uint8_t *w = seq && len > n ? malloc(len) : NULL;
        if (w) {
            extent_read_all(e, w, o, len);
            memcpy(out, w, n);
            plat_mutex_lock(&g_rom_lock);
            int v = 0;
            for (int i = 1; i < RA_SLOTS; i++)
                if (g_ra[i].used < g_ra[v].used) v = i;
            free(g_ra[v].buf);
            g_ra[v].e = e, g_ra[v].off = o, g_ra[v].len = len, g_ra[v].buf = w, g_ra[v].used = ++g_ra_clock;
            g_ra_fills++;
            plat_mutex_unlock(&g_rom_lock);
            return;
        }
    }
    extent_read_all(e, out, o, n);
}

static const char *extent_name(uint64_t off) {
    for (uint32_t i = 0; i < g_next; i++)
        if (off >= g_ext[i].off && off < g_ext[i].off + g_ext[i].size)
            return g_ext[i].path ? g_ext[i].path + strlen(rt_config()->romfs_root) + 1 : "(romfs tables)";
    return "(gap)";
}

// gfx/pipe_ahead.c (not in a build without graphics): what the game loads names the pipelines it needs soon, by the
// shader code in one container or by whole files
__attribute__((weak)) void ahead_rom_read(uint64_t off, uint64_t n);
__attribute__((weak)) void ahead_rom_file(const char *path);

static void rom_read(uint64_t off, uint8_t *out, uint64_t n) {
    uint64_t end = off + n, pos = off;   // bytes below pos are written; gaps between extents read as zero
    // binary search for the first extent ending after off
    uint32_t lo = 0, hi = g_next;
    while (lo < hi) {
        uint32_t m = (lo + hi) / 2;
        if (g_ext[m].off + g_ext[m].size <= off) lo = m + 1;
        else hi = m;
    }
    for (uint32_t i = lo; i < g_next && g_ext[i].off < end; i++) {
        Extent *e = &g_ext[i];
        uint64_t a = off > e->off ? off : e->off, b = end < e->off + e->size ? end : e->off + e->size;
        if (a >= b) continue;
        if (a > pos) memset(out + (pos - off), 0, a - pos);
        Extent *f = e->of ? e->of : e;   // the file, when e is a piece of what is served in its place
        if ((uint32_t)(f - g_ext) == g_stream && e->kind && ahead_rom_read) ahead_rom_read(a - e->off + e->from, b - a);
        if (f->kind && ahead_rom_file) {
            // (told again a minute later: the game loads it anew, and what it brought may be gone)
            const unsigned now = (unsigned)(plat_now_ns() / 1000000000ull) + 1, was = atomic_load_explicit(&f->told, memory_order_relaxed);
            if (!was || now - was > 60) {
                atomic_store_explicit(&f->told, now, memory_order_relaxed);
                ahead_rom_file(f->path + strlen(rt_config()->romfs_root) + 1);
            }
        }
        if (e->of && rom_is_other(f)) {
            const uint64_t at = a - f->moved, there = at < f->size ? f->size - at : 0;
            const uint64_t k = there < b - a ? there : b - a;
            if (k) extent_pread(f, out + (a - off), at, k);
            memset(out + (a - off) + k, 0, b - a - k);   // (what is served is not shorter: fs_rom_replace)
        } else if (e->kind == 0) memcpy(out + (a - off), e->bytes + (a - e->off), b - a);
        else extent_pread(f, out + (a - off), a - e->off + e->from, b - a);
        pos = b;
    }
    if (pos < end) memset(out + (pos - off), 0, end - pos);
}

// ---- Unreal Engine's command line (NX_ENGINE_UE). UE on the Switch reads it from the RomFS file /UECommandLine.txt
// (-project=...). The setting ue_args (free text) and render_mode=handheld (the project's handheld device profile,
// -DeviceProfile=) are appended: the file's entry in the RomFS file table (kept in memory, a "bytes" extent of the
// index) is pointed at a new extent past the end of the image that holds the longer text. A shipping build parses
// -DeviceProfile= (and -dp=) but has no -ini: / -dpcvars / -ExecCmds overrides, so single cvars cannot be set this way.
// Read once, at the first RomFS access: changes need a restart.
static void ue_cmdline_extra(char *out, size_t n) {
    out[0] = 0;
    const char *dp = ff_device_profile();
    if (dp) snprintf(out + strlen(out), n - strlen(out), " -DeviceProfile=%s", dp);
    const char *a = ff_cfg("ue_args", NULL);
    if (a && *a) snprintf(out + strlen(out), n - strlen(out), " %s", a);
}

static Extent *ext_bytes_at(uint64_t off, uint64_t n) {   // the in-memory extent holding [off, off+n)
    for (uint32_t i = 0; i < g_next; i++)
        if (g_ext[i].kind == 0 && off >= g_ext[i].off && off + n <= g_ext[i].off + g_ext[i].size) return &g_ext[i];
    return NULL;
}

static void ue_cmdline_patch(void) {
    char extra[1024];
    ue_cmdline_extra(extra, sizeof extra);
    if (!extra[0]) return;
    uint64_t h[10];   // RomFS header: size, dir hash, dir meta, file hash, file meta (offset, size each), data offset
    rom_read(0, (uint8_t *)h, sizeof h);
    if (h[0] != 0x50 || h[8] > 1u << 24) {
        rt_log("fs: UECommandLine.txt not patched: unexpected RomFS header");
        return;
    }
    uint8_t *meta = malloc(h[8]);
    rom_read(h[7], meta, h[8]);
    static const char name[] = "UECommandLine.txt";
    for (uint64_t p = 0; p + 0x20 <= h[8];) {
        uint32_t parent, nlen;
        uint64_t doff, dsize;
        memcpy(&parent, meta + p, 4);
        memcpy(&doff, meta + p + 8, 8);
        memcpy(&dsize, meta + p + 16, 8);
        memcpy(&nlen, meta + p + 28, 4);
        if (parent == 0 && nlen == sizeof name - 1 && p + 0x20 + nlen <= h[8] && !memcmp(meta + p + 0x20, name, nlen) &&
            dsize < 4096) {
            char *text = malloc(dsize + strlen(extra) + 1);
            rom_read(h[9] + doff, (uint8_t *)text, dsize);
            uint64_t len = dsize;
            while (len && (text[len - 1] == '\n' || text[len - 1] == '\r' || text[len - 1] == 0 || text[len - 1] == ' ')) len--;
            memcpy(text + len, extra, strlen(extra) + 1);
            len += strlen(extra);
            Extent *t = ext_bytes_at(h[7] + p, 0x20);
            uint64_t at = (g_rom_size + 15) & ~15ull;
            if (!t) {
                rt_log("fs: UECommandLine.txt not patched: its table entry is not in memory");
                free(text);
                break;
            }
            uint64_t nd = at - h[9];
            memcpy(t->bytes + (h[7] + p - t->off) + 8, &nd, 8);
            memcpy(t->bytes + (h[7] + p - t->off) + 16, &len, 8);
            Extent *add = &g_ext[g_next++];
            add->off = at, add->size = len, add->bytes = (uint8_t *)text;
            g_rom_size = at + len;
            rt_log("fs: UECommandLine.txt is now \"%.*s\" (%llu bytes)", (int)len, text, (unsigned long long)len);
            free(meta);
            return;
        }
        p += (0x20 + nlen + 3) & ~3ull;
    }
    free(meta);
    rt_log("fs: UECommandLine.txt not found in the RomFS file table: not patched");
}

static uint8_t *rom_entry(const Extent *file, uint64_t *data) {   // its entry in the file table as long as it is the file's own
    uint64_t h[10];
    rom_read(0, (uint8_t *)h, sizeof h);
    Extent *t = h[0] == 0x50 ? ext_bytes_at(h[7], h[8]) : NULL;
    *data = h[9];
    for (uint64_t p = 0; t && p + 0x20 <= h[8];) {
        uint8_t *e = t->bytes + (h[7] - t->off) + p;
        uint64_t where, bytes;
        uint32_t name;
        memcpy(&where, e + 8, 8);
        memcpy(&bytes, e + 16, 8);
        memcpy(&name, e + 28, 4);
        if (h[9] + where == file->off && bytes == file->size) return e;
        p += (0x20 + (uint64_t)name + 3) & ~3ull;
    }
    return NULL;
}

#include "fs_mods.inc"

// A file of the RomFS with other content (buttons.c): its entry in the file table (kept in memory, as above) is pointed
// behind the end of the image, where the pieces follow each other. path: in the RomFS; old, size: its bytes before and
// after, not fewer after; sum: FNV-1a of its first and its last ROM_SEEN bytes, compared when the game reads it; tied: it
// stays as it is unless the last file replaced without this is the right one too. Only while the RomFS is loaded.
// 0: there is no such file of that size, or no room for more.
int fs_rom_replace(const char *path, uint64_t old, uint64_t sum, const RomPiece *pieces, uint32_t n, uint64_t size, int tied) {
    static Extent *untied;
    const size_t root = strlen(rt_config()->romfs_root) + 1;
    uint32_t i = 0;
    while (i < g_next && !(g_ext[i].kind == 1 && !g_ext[i].of && !strcmp(g_ext[i].path + root, path))) i++;
    uint64_t data, at = (g_rom_size + 15) & ~15ull;
    Extent *file = &g_ext[i];
    uint8_t *entry = i < g_next && file->size == old ? rom_entry(file, &data) : NULL;
    if (!entry || size < old || n > g_ext_max - g_next) return 0;
    const uint64_t where = at - data;
    memcpy(entry + 8, &where, 8);
    memcpy(entry + 16, &size, 8);
    file->sum = sum, file->moved = at, file->with = tied ? untied : NULL;
    if (!tied) untied = file;
    for (uint32_t k = 0; k < n; at += pieces[k++].size)
        g_ext[g_next++] = (Extent){.off = at, .size = pieces[k].size, .kind = !pieces[k].bytes, .path = file->path,
                                   .bytes = (uint8_t *)pieces[k].bytes, .of = file, .from = pieces[k].from};
    g_rom_size = at;
    return 1;
}

static int rom_is_other(Extent *f) {   // f is not the file that the pieces in its place were made for
    static PlatMutex lock;
    int known = atomic_load(&f->known);
    if (known) return known == 2;
    const int alone = f->with && rom_is_other(f->with);   // (before the lock, which it takes too)
    plat_mutex_lock(&lock);
    if (!(known = atomic_load(&f->known))) {
        static uint8_t b[2 * ROM_SEEN];
        const uint64_t n = f->size < ROM_SEEN ? f->size : ROM_SEEN;
        uint64_t sum = 0xcbf29ce484222325ull;
        extent_pread(f, b, 0, n);
        extent_pread(f, b + n, f->size - n, n);
        for (uint64_t i = 0; i < 2 * n; i++) sum = (sum ^ b[i]) * 0x100000001b3ull;
        known = sum == f->sum ? 1 : 2;
        if (alone) known = 2;
        if (known == 2) rt_log("fs: %s is not the file that its changes were made from: it stays as it is", f->path);
        atomic_store(&f->known, known);
    }
    plat_mutex_unlock(&lock);
    return known == 2;
}

static void storage_romfs(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: {   // Read(s64 offset, s64 size, B buffer)
        uint64_t off = ipc_u64(rq, 0), size = ipc_u64(rq, 8);
        IpcBuffer b = ipc_out_buf(rq, 0);
        if (size > b.size) size = b.size;
        if (off > g_rom_size || size > g_rom_size - off) {
            rs->result = FS_OUT_OF_RANGE;
            return;
        }
        uint64_t t0 = plat_now_ns();
        atomic_fetch_add(&g_rom_busy, 1);
        rom_read(off, ipc_guest(b.addr, size), size);
        uint64_t t1 = plat_now_ns(), dt = t1 - t0;
        atomic_store(&g_rom_last, t1);
        atomic_fetch_sub(&g_rom_busy, 1);
        uint64_t ns = __atomic_add_fetch(&g_rom_ns, dt, __ATOMIC_RELAXED);
        uint64_t k = __atomic_add_fetch(&g_rom_reads, 1, __ATOMIC_RELAXED);
        uint64_t bytes = __atomic_add_fetch(&g_rom_bytes, size, __ATOMIC_RELAXED);
        if (k <= 40 || (rt_trace & RT_TRACE_FS) || (k & (k - 1)) == 0)
            rt_log("fs: RomFS read #%llu %#llx+%#llx %s in %.2f ms (so far %.1f MiB, %.2f s in reads; read-ahead %llu "
                   "windows, %llu reads from them; %d files open)", (unsigned long long)k, (unsigned long long)off, (unsigned long long)size,
                   extent_name(off), dt / 1e6, bytes / 1048576.0, ns / 1e9, (unsigned long long)g_ra_fills,
                   (unsigned long long)g_ra_hits, plat_open_files());
        return;
    }
    case 1: case 3: rs->result = FS_UNSUPPORTED; return;   // Write, SetSize: read-only
    case 2: return;                                          // Flush
    case 4: ipc_out_u64(rs, g_rom_size); return;            // GetSize
    case 5: {                                                // OperateRange(u32 op, s64 off, s64 size) -> RangeInfo
        uint8_t info[0x40] = {0};
        ipc_out(rs, info, sizeof info);
        return;
    }
    default: ipc_unimplemented(o, rq, rs);
    }
}

void fs_romfs_stats(FsStats *s) {
    s->reads = __atomic_load_n(&g_rom_reads, __ATOMIC_RELAXED), s->bytes = __atomic_load_n(&g_rom_bytes, __ATOMIC_RELAXED);
    s->ns = __atomic_load_n(&g_rom_ns, __ATOMIC_RELAXED);
    s->disk = __atomic_load_n(&g_disk_reads, __ATOMIC_RELAXED), s->disk_bytes = __atomic_load_n(&g_disk_bytes, __ATOMIC_RELAXED);
    s->disk_ns = __atomic_load_n(&g_disk_ns, __ATOMIC_RELAXED);
}
uint64_t fs_romfs_reads(void) { return __atomic_load_n(&g_rom_reads, __ATOMIC_RELAXED); }

// ---------------------------------------------------------------- host directory file systems (save data)
typedef struct { char root[768]; struct RtSaveSize *save; } HostFs;   // save: the size of the program's own save data
enum { MODE_READ = 1, MODE_WRITE = 2, MODE_APPEND = 4 };
typedef struct { PlatFile *f; uint32_t mode; char path[1024]; } HostFile;
typedef struct { uint8_t *entries; uint64_t n, pos; } HostDir;

// The guest path from the X buffer: "/a/b". Rejects "..". Writes root + path to out.
static int fs_path(const HostFs *fs, const IpcRequest *rq, char *out, size_t n, char *guest, size_t gn) {
    IpcBuffer b = ipc_in_buf(rq, 0);
    size_t len = 0;
    if (b.size) {
        const char *p = ipc_guest(b.addr, b.size);
        while (len < b.size && len < gn - 1 && p[len]) len++;
        memcpy(guest, p, len);
    }
    guest[len] = 0;
    if (strstr(guest, "..")) return 0;
    const char *g = guest;
    while (*g == '/') g++;
    snprintf(out, n, "%s/%s", fs->root, g);
    size_t l = strlen(out);
    while (l > 1 && out[l - 1] == '/') out[--l] = 0;
    return 1;
}

static void file_close(void *s) {
    HostFile *h = s;
    plat_wait_begins();
    plat_close(h->f);
    free(h);
}

static uint32_t disk_full(const char *path) {
    rt_log("fs: the disk is full: %s", path);
    return FS_NO_SPACE;
}

static void host_file(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    HostFile *h = o->state;
    switch (rq->cmd) {
    case 0: {   // Read(u32 option, pad, s64 offset, s64 size, B buffer) -> s64 bytes
        uint64_t off = ipc_u64(rq, 8), size = ipc_u64(rq, 16);
        IpcBuffer b = ipc_out_buf(rq, 0);
        if (size > b.size) size = b.size;
        if (size && !(h->mode & MODE_READ)) {
            rs->result = FS_NO_READ;
            return;
        }
        plat_wait_begins();
        int64_t r = size ? plat_pread(h->f, ipc_guest(b.addr, size), size, off) : 0;
        if (r < 0) rt_fatal("fs: read error on %s", h->path);
        if (rt_trace & RT_TRACE_FS) rt_log("fs: read %s %#llx+%#llx -> %lld", h->path, (unsigned long long)off,
                                           (unsigned long long)size, (long long)r);
        ipc_out_u64(rs, (uint64_t)r);
        return;
    }
    case 1: {   // Write(u32 option, pad, s64 offset, s64 size, A buffer)
        uint64_t off = ipc_u64(rq, 8), size = ipc_u64(rq, 16);
        IpcBuffer b = ipc_in_buf(rq, 0);
        if (size > b.size) size = b.size;
        if (!size) return;
        if (!(h->mode & MODE_WRITE)) rs->result = FS_NO_WRITE;
        else if (!(h->mode & MODE_APPEND) && off + size > (uint64_t)plat_file_size(h->f)) rs->result = FS_NO_APPEND;
        else {
            plat_wait_begins();
            int64_t r = plat_pwrite(h->f, ipc_guest(b.addr, size), size, off);
            if (r == PLAT_FULL) rs->result = disk_full(h->path);
            else if (r != (int64_t)size) rt_fatal("fs: write error on %s", h->path);
        }
        if (rt_trace & RT_TRACE_FS) rt_log("fs: write %s %#llx+%#llx -> %#x", h->path, (unsigned long long)off,
                                           (unsigned long long)size, rs->result);
        return;
    }
    case 2: return;   // Flush
    case 3: {         // SetSize
        if (!(h->mode & MODE_WRITE)) {
            rs->result = FS_NO_WRITE;
            return;
        }
        plat_wait_begins();
        int r = plat_truncate(h->f, ipc_u64(rq, 0));
        rs->result = r == PLAT_FULL ? disk_full(h->path) : r ? FS_UNSUPPORTED : 0;
        return;
    }
    case 4: ipc_out_u64(rs, (uint64_t)plat_file_size(h->f)); return;                        // GetSize
    case 5: {   // OperateRange
        uint8_t info[0x40] = {0};
        ipc_out(rs, info, sizeof info);
        return;
    }
    default: ipc_unimplemented(o, rq, rs);
    }
}

typedef struct { HostDir *d; uint32_t mode; } DirCtx;
static void dir_add(void *ctx, const char *name, int is_dir, uint64_t size) {
    DirCtx *c = ctx;
    if (!((is_dir && (c->mode & 1)) || (!is_dir && (c->mode & 2)))) return;
    c->d->entries = realloc(c->d->entries, (c->d->n + 1) * 0x310);
    uint8_t *e = c->d->entries + c->d->n++ * 0x310;
    memset(e, 0, 0x310);
    snprintf((char *)e, 0x301, "%s", name);
    e[0x304] = is_dir ? 0 : 1;
    memcpy(e + 0x308, &size, 8);
}

static void dir_close(void *s) {
    HostDir *d = s;
    free(d->entries);
    free(d);
}

static void host_dir(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    HostDir *d = o->state;
    switch (rq->cmd) {
    case 0: {   // Read(B buffer of DirectoryEntry) -> s64 count
        IpcBuffer b = ipc_out_buf(rq, 0);
        uint64_t k = b.size / 0x310, left = d->n - d->pos;
        if (k > left) k = left;
        if (k) memcpy(ipc_guest(b.addr, k * 0x310), d->entries + d->pos * 0x310, k * 0x310);
        d->pos += k;
        ipc_out_u64(rs, k);
        return;
    }
    case 1: ipc_out_u64(rs, d->n); return;   // GetEntryCount
    default: ipc_unimplemented(o, rq, rs);
    }
}

typedef struct { int empty; } EmptyCtx;
static void dir_any(void *ctx, const char *name, int is_dir, uint64_t size) {
    (void)name, (void)is_dir, (void)size;
    ((EmptyCtx *)ctx)->empty = 0;
}

static int remove_tree(const char *path, int keep_root);
typedef struct { const char *base; int fail; } TreeCtx;
static void tree_rm(void *ctx, const char *name, int is_dir, uint64_t size) {
    (void)size;
    TreeCtx *t = ctx;
    char p[1280];
    snprintf(p, sizeof p, "%s/%s", t->base, name);
    if (is_dir ? remove_tree(p, 0) : plat_remove(p)) t->fail = 1;
}
static int remove_tree(const char *path, int keep_root) {
    TreeCtx t = {path, 0};
    if (plat_dir_list(path, tree_rm, &t)) return -1;
    if (t.fail) return -1;
    return keep_root ? 0 : plat_remove(path);
}

typedef struct { const char *base; uint64_t bytes; } SizeCtx;
static void tree_bytes(void *ctx, const char *name, int is_dir, uint64_t size) {
    SizeCtx *c = ctx;
    if (!is_dir) {
        c->bytes += size;
        return;
    }
    char p[1280];
    snprintf(p, sizeof p, "%s/%s", c->base, name);
    SizeCtx sub = {p, 0};
    plat_dir_list(p, tree_bytes, &sub);
    c->bytes += sub.bytes;
}

// Free or total space. The size of the program's own save data is known; its files count with their bytes, a little
// less than the blocks they take on the console. Nothing here stops a file that is larger, and a wrong "no space" would
// stop a program that works: where the size is not known, or the files are over it, the answer is generous.
static uint64_t space(const HostFs *fs, int available) {
    SizeCtx used = {fs->root, 0};
    if (fs->save && fs->save->known && fs->save->size) {
        plat_dir_list(fs->root, tree_bytes, &used);
        if (used.bytes <= fs->save->size) return available ? fs->save->size - used.bytes : fs->save->size;
    }
    return available ? 0x40000000ull : 0x80000000ull;
}

static void host_fs(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    HostFs *fs = o->state;
    char path[1024], guest[0x301], path2[1024], guest2[0x301];
    plat_wait_begins();   // (each of these goes to the disk)
    switch (rq->cmd) {
    case 10: return;   // Commit: every write is final at once
    case 11: case 12: ipc_out_u64(rs, space(fs, rq->cmd == 11)); return;   // GetFreeSpaceSize, GetTotalSpaceSize
    }
    if (!fs_path(fs, rq, path, sizeof path, guest, sizeof guest)) {
        rs->result = FS_INVALID_PATH;
        return;
    }
    int ex = plat_exists(path);
    if (rt_trace & RT_TRACE_FS) rt_log("fs: %s cmd %u %s (exists %d)", o->name, rq->cmd, guest, ex);
    switch (rq->cmd) {
    case 0: {   // CreateFile(u32 option, pad, s64 size, X path)
        if (ex) {
            rs->result = FS_PATH_EXISTS;
            return;
        }
        PlatFile *f = plat_open(path, 1);
        if (!f) {
            rs->result = FS_PATH_NOT_FOUND;
            return;
        }
        int r = plat_truncate(f, ipc_u64(rq, 8));
        plat_close(f);
        if (r == PLAT_FULL) {
            plat_remove(path);
            rs->result = disk_full(path);
            return;
        }
        rt_log("fs: created %s:%s", o->name, guest);
        return;
    }
    case 1:   // DeleteFile
        rs->result = ex != 1 ? FS_PATH_NOT_FOUND : plat_remove(path) ? FS_UNSUPPORTED : 0;
        return;
    case 2:   // CreateDirectory
        rs->result = ex ? FS_PATH_EXISTS : plat_mkdir(path) ? FS_PATH_NOT_FOUND : 0;
        return;
    case 3: {   // DeleteDirectory
        if (ex != 2) {
            rs->result = FS_PATH_NOT_FOUND;
            return;
        }
        EmptyCtx e = {1};
        plat_dir_list(path, dir_any, &e);
        rs->result = !e.empty ? FS_NOT_EMPTY : plat_remove(path) ? FS_UNSUPPORTED : 0;
        return;
    }
    case 4: case 13:   // DeleteDirectoryRecursively, CleanDirectoryRecursively
        rs->result = ex != 2 ? FS_PATH_NOT_FOUND : remove_tree(path, rq->cmd == 13) ? FS_UNSUPPORTED : 0;
        return;
    case 5: case 6: {   // RenameFile, RenameDirectory (X0 old, X1 new)
        IpcRequest r2 = *rq;
        r2.x[0] = rq->x[1];
        r2.a[0] = rq->nx > 1 ? rq->x[1] : rq->a[0];
        r2.na = 0;
        if (!fs_path(fs, &r2, path2, sizeof path2, guest2, sizeof guest2)) {
            rs->result = FS_INVALID_PATH;
            return;
        }
        rs->result = !ex ? FS_PATH_NOT_FOUND : plat_exists(path2) ? FS_PATH_EXISTS : plat_rename(path, path2) ? FS_UNSUPPORTED : 0;
        return;
    }
    case 7:   // GetEntryType -> u32 (0 directory, 1 file)
        if (!ex) rs->result = FS_PATH_NOT_FOUND;
        else ipc_out_u32(rs, ex == 2 ? 0 : 1);
        return;
    case 8: {   // OpenFile(u32 mode, X path)
        uint32_t mode = ipc_u32(rq, 0);
        if (ex != 1) {
            rs->result = FS_PATH_NOT_FOUND;
            return;
        }
        HostFile *h = calloc(1, sizeof *h);
        h->f = plat_open(path, (mode & 6) != 0);
        h->mode = mode;
        snprintf(h->path, sizeof h->path, "%s:%s", o->name, guest);
        if (!h->f) rt_fatal("fs: cannot open %s", path);
        rt_log("fs: open %s mode %u", h->path, mode);
        ipc_out_object(rs, ipc_object_new("fs>IFile", host_file, h, file_close));
        return;
    }
    case 9: {   // OpenDirectory(u32 mode, X path)
        if (ex != 2) {
            rs->result = FS_PATH_NOT_FOUND;
            return;
        }
        HostDir *d = calloc(1, sizeof *d);
        DirCtx c = {d, ipc_u32(rq, 0)};
        plat_dir_list(path, dir_add, &c);
        ipc_out_object(rs, ipc_object_new("fs>IDirectory", host_dir, d, dir_close));
        return;
    }
    case 14: {   // GetFileTimeStampRaw -> created, accessed, modified, u8 valid
        uint64_t t[4] = {0, 0, 0, 0};
        if (!ex) {
            rs->result = FS_PATH_NOT_FOUND;
            return;
        }
        ipc_out(rs, t, sizeof t);
        return;
    }
    case 15: rs->result = FS_UNSUPPORTED; return;   // QueryEntry
    default: ipc_unimplemented(o, rq, rs);
    }
}

static IpcObject *host_fs_open(const char *name, const char *sub, struct RtSaveSize *save) {
    HostFs *fs = calloc(1, sizeof *fs);
    fs->save = save;
    snprintf(fs->root, sizeof fs->root, "%s/%s", rt_config()->save, sub);
    plat_mkdir_p(fs->root);
    rt_log("fs: %s on %s", name, fs->root);
    return ipc_object_new(name, host_fs, fs, free);
}

static void save_info_reader(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: ipc_out_u64(rs, 0); return;   // ReadSaveDataInfo -> count 0
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- fsp-srv
// The folder of a save: its type, then what of its attributes is not the running program's and its user's own.
// SaveDataAttribute: u64 program, u128 user, u64 system save id, u8 type, u8 rank, u16 index.
static void save_folder(const uint8_t *a, char *out, size_t n) {
    uint64_t program, user[2], id;
    uint16_t index;
    memcpy(&program, a, 8);
    memcpy(user, a + 8, 16);
    memcpy(&id, a + 0x18, 8);
    memcpy(&index, a + 0x22, 2);
    int k = snprintf(out, n, "save%u", a[0x20]);
    if (program && program != rt_npdm.program_id)
        k += snprintf(out + k, n - (size_t)k, "_%016llx", (unsigned long long)program);
    if ((user[0] || user[1]) && memcmp(user, rt_user_id, 16))
        k += snprintf(out + k, n - (size_t)k, "_u%016llx%016llx", (unsigned long long)user[1],
                      (unsigned long long)user[0]);
    if (id) k += snprintf(out + k, n - (size_t)k, "_s%016llx", (unsigned long long)id);
    if (a[0x21]) k += snprintf(out + k, n - (size_t)k, "_r%u", a[0x21]);
    if (index) snprintf(out + k, n - (size_t)k, "_i%u", index);
}

#define SAVE_TEMPORARY "save4"
static void drop_temporary(void *ctx, const char *name, int is_dir, uint64_t size) {
    (void)ctx, (void)size;
    size_t k = sizeof SAVE_TEMPORARY - 1;
    if (!is_dir || strncmp(name, SAVE_TEMPORARY, k) || (name[k] && name[k] != '_')) return;
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", rt_config()->save, name);
    if (remove_tree(path, 0)) rt_log("fs: cannot empty the temporary storage %s", path);
}

// ---- system data: what a program reads of the console's own files. They are Nintendo's and not here, so a program gets
// files of the right names and kinds with nothing in them. (0100000000000802: the parts of Mii faces. Without them a
// Mii has no face.)
#define SYSTEM_MII 0x0100000000000802ull
#define MII_FILE 0x40000u   // more than the tables at their start, 0x16000 and up: size 0 there means "no such part"
#define MII_IMAGE_MAX (0x1000u + 6 * MII_FILE)
static uint8_t *g_mii_image;
static uint64_t g_mii_size;

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

static void mii_image_make(void) {   // a RomFS: the header, the tables of folders and files, the files
    static const char *const names[6] = {"NXTextureLowLinear.dat", "NXTextureLowSRGB.dat", "NXTextureMidLinear.dat",
                                         "NXTextureMidSRGB.dat", "ShapeHigh.dat", "ShapeMid.dat"};
    enum { BUCKETS = 7, DIR_HASH = 0x50, DIRS = DIR_HASH + 4 * 3, FILE_HASH = DIRS + 0x18, FILES = FILE_HASH + 4 * BUCKETS,
           DATA = 0x1000 };
    uint8_t *d = calloc(1, MII_IMAGE_MAX);
    if (!d) rt_fatal("fs: no memory for the system data");
    memset(d + DIR_HASH, 0xFF, 12), memset(d + FILE_HASH, 0xFF, 4 * BUCKETS);
    put32(d + DIR_HASH + 4 * (123456789u % 3), 0);         // the root: its own parent, no name
    put32(d + DIRS + 4, ~0u), put32(d + DIRS + 8, ~0u), put32(d + DIRS + 12, 0), put32(d + DIRS + 16, ~0u);
    uint32_t at = 0;
    for (uint32_t i = 0; i < 6; i++) {
        uint32_t n = (uint32_t)strlen(names[i]), next = at + 0x20 + ((n + 3) & ~3u), h = 123456789u;
        for (uint32_t k = 0; k < n; k++) h = ((h >> 5) | (h << 27)) ^ (uint8_t)names[i][k];
        uint8_t *e = d + FILES + at, *bucket = d + FILE_HASH + 4 * (h % BUCKETS);
        put32(e, 0), put32(e + 4, i < 5 ? next : ~0u);
        put64(e + 8, (uint64_t)i * MII_FILE), put64(e + 16, MII_FILE);
        memcpy(e + 24, bucket, 4), put32(bucket, at);
        put32(e + 28, n), memcpy(e + 32, names[i], n);
        uint8_t *file = d + DATA + i * MII_FILE;
        memcpy(file, i < 4 ? "NFTR" : "NFSR", 4);
        // The head: a version, the file's size, the largest size of each kind of part (11 of textures, 12 of shapes)
        // and its alignment. Programs reserve memory by these, so they are not 0.
        uint32_t kinds = i < 4 ? 11 : 12;
        put32(file + 4, 1), put32(file + 8, MII_FILE);
        for (uint32_t k = 0; k < kinds; k++)
            put32(file + 0xC + 4 * k, 0x1000), put32(file + 0xC + 4 * (kinds + k), i < 4 ? 0x200 : 0x100);
        at = next;
    }
    uint64_t head[10] = {0x50, DIR_HASH, 12, DIRS, 0x18, FILE_HASH, 4 * BUCKETS, FILES, at, DATA};
    memcpy(d, head, sizeof head);
    g_mii_image = d, g_mii_size = MII_IMAGE_MAX;
}

static void storage_mii(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: {   // Read(s64 offset, s64 size, B buffer)
        uint64_t off = ipc_u64(rq, 0), size = ipc_u64(rq, 8);
        IpcBuffer b = ipc_out_buf(rq, 0);
        if (size > b.size) size = b.size;
        if (off > g_mii_size || size > g_mii_size - off) rs->result = FS_OUT_OF_RANGE;
        else memcpy(ipc_guest(b.addr, size), g_mii_image + off, size);
        return;
    }
    case 1: case 3: rs->result = FS_UNSUPPORTED; return;   // Write, SetSize: read-only
    case 2: return;                                          // Flush
    case 4: ipc_out_u64(rs, g_mii_size); return;            // GetSize
    case 5: {                                                // OperateRange
        uint8_t info[0x40] = {0};
        ipc_out(rs, info, sizeof info);
        return;
    }
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---- add-on content: what the user's own copy has of it, as RomFS images (nx2jaguar/romfs.py: add_ons)
static PlatFile *add_on_open(uint64_t id) {
    const char *dir = rt_config()->dlc;
    char path[1024];
    if (!dir) return NULL;
    snprintf(path, sizeof path, "%s/%016llx.romfs", dir, (unsigned long long)id);
    return plat_exists(path) == 1 ? plat_open(path, 0) : NULL;
}

typedef struct { PlatFile *f; int64_t size; } AddOn;

static void add_on_close(void *p) {
    AddOn *a = p;
    plat_close(a->f);
    free(a);
}

static void storage_add_on(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    AddOn *a = o->state;
    switch (rq->cmd) {
    case 0: {   // Read(s64 offset, s64 size, B buffer)
        uint64_t off = ipc_u64(rq, 0), size = ipc_u64(rq, 8);
        IpcBuffer b = ipc_out_buf(rq, 0);
        if (size > b.size) size = b.size;
        if (off > (uint64_t)a->size || size > (uint64_t)a->size - off) rs->result = FS_OUT_OF_RANGE;
        else if (size && plat_pread(a->f, ipc_guest(b.addr, size), size, off) != (int64_t)size)
            rt_fatal("fs: cannot read the add-on content");
        return;
    }
    case 1: case 3: rs->result = FS_UNSUPPORTED; return;   // Write, SetSize: read-only
    case 2: return;                                          // Flush
    case 4: ipc_out_u64(rs, (uint64_t)a->size); return;     // GetSize
    case 5: {                                                // OperateRange
        uint8_t info[0x40] = {0};
        ipc_out(rs, info, sizeof info);
        return;
    }
    default: ipc_unimplemented(o, rq, rs);
    }
}

// The indices of the add-on content that is there, at most max of them, in order; returns how many there are. (Looked for
// by name: a folder of the PS4's package need not be listed.)
int fs_add_ons(uint32_t *index, int max) {
    int n = 0;
    for (uint32_t i = 1; i < 256; i++) {
        PlatFile *f = add_on_open(rt_nacp.add_on_base + i);
        if (!f) continue;
        plat_close(f);
        if (n < max) index[n] = i;
        n++;
    }
    return n;
}

// Temporary storage does not outlive the program that wrote it: the last session's is removed at the start.
void fs_init(void) {
    plat_dir_list(rt_config()->save, drop_temporary, NULL);
    mii_image_make();
}

static void fsp_srv(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 1: return;   // SetCurrentProcess(pid)
    case 18: ipc_out_object(rs, host_fs_open("fs>sdcard", "sdcard", NULL)); return;   // OpenSdCardFileSystem
    case 22: case 23: return;   // CreateSaveDataFileSystem(BySystemSaveDataId)
    case 51: case 53: {         // Open(ReadOnly)SaveDataFileSystem(u8 space, SaveDataAttribute)
        const uint8_t *a = ipc_arg(rq, 8, 0x40);
        uint8_t type = a[0x20];   // SaveDataType: 0 system, 1 account, 2 bcat, 3 device, 4 temporary, 5 cache
        char sub[160];
        save_folder(a, sub, sizeof sub);
        rt_log("fs: OpenSaveDataFileSystem space %u type %u", ((const uint8_t *)ipc_arg(rq, 0, 1))[0], type);
        struct RtSaveSize *size = !strcmp(sub, "save1") ? &rt_nacp.save   // (the program's own: no more in the name)
                                : !strcmp(sub, "save3") ? &rt_nacp.device_save : NULL;
        ipc_out_object(rs, host_fs_open("fs>save", sub, size));
        return;
    }
    case 61: ipc_out_object(rs, ipc_object_new("fs>ISaveDataInfoReader", save_info_reader, NULL, NULL)); return;
    case 200: {   // OpenDataStorageByCurrentProcess
        if (!rom_present()) {
            rs->result = FS_NO_ROMFS;
            return;
        }
        ipc_out_object(rs, ipc_object_new("fs>IStorage(RomFS)", storage_romfs, NULL, NULL));
        rt_log("fs: OpenDataStorageByCurrentProcess");
        return;
    }
    case 202: {   // OpenDataStorageByDataId(u8 storage, u64 data ID)
        uint64_t id = ipc_u64(rq, 8);
        PlatFile *f = add_on_open(id);
        if (f) {
            AddOn *a = calloc(1, sizeof *a);
            if (!a) rt_fatal("fs: no memory for the add-on content");
            a->f = f, a->size = plat_file_size(f);
            rt_log("fs: OpenDataStorageByDataId %016llx: add-on content, %lld bytes", (unsigned long long)id,
                   (long long)a->size);
            ipc_out_object(rs, ipc_object_new("fs>IStorage(add-on)", storage_add_on, a, add_on_close));
            return;
        }
        rt_log("fs: OpenDataStorageByDataId %016llx: %s", (unsigned long long)id,
               id == SYSTEM_MII ? "files with nothing in them" : "not there");
        if (id != SYSTEM_MII) {
            rs->result = FS_NO_ROMFS;
            return;
        }
        ipc_out_object(rs, ipc_object_new("fs>IStorage(Mii)", storage_mii, NULL, NULL));
        return;
    }
    case 203: rs->result = FS_NO_ROMFS; return;   // OpenPatchDataStorageByCurrentProcess: no patch
    case 620: return;              // SetSdCardEncryptionSeed
    case 1003: case 1004: case 1006: return;   // DisableAutoSaveDataCreation, SetGlobalAccessLogMode, OutputAccessLog
    case 1005: ipc_out_u32(rs, 0); return;     // GetGlobalAccessLogMode (recorded 0)
    case 1011: {                               // GetProgramIndexForAccessLog -> index 0 of 1
        uint32_t v[2] = {0, 1};
        ipc_out(rs, v, 8);
        return;
    }
    default: ipc_unimplemented(o, rq, rs);
    }
}

IpcObject *fs_open_service(void) { return ipc_object_new("fsp-srv", fsp_srv, NULL, NULL); }
