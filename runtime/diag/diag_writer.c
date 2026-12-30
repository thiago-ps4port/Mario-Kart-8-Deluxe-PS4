#include "diag_writer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../rt.h"
#include "diag.h"
#include "diag_png.h"

#define OUT (4u << 20)          // written to the file in pieces of about this size
#define PIECE (1u << 20)        // LZ4 block
#define SYNC (16u << 20)        // bytes after which the disk has to have them: not all of it at the end (and never
                                // while the capture waits for memory: the game stands still then)
#define HEAP_MOST (32ull << 20) // data of waiting jobs in the C heap, and what they leave of it on the PS4
#define HEAP_LEFT (24ull << 20)

int fs_romfs_idle(uint64_t ns);   // fs.c: the game has read nothing for that long

enum { CHUNK, RAW, TEXT, PICTURE, OPEN, FOLDER, FINISH };
typedef struct { const uint8_t *p; uint64_t n; } Seg;
struct DwJob {
    DwJob *next;
    int what, lz4, kind;
    char tag[4], *path;
    Seg *seg;
    uint32_t nseg, capseg, nhold, caphold, w, h;
    uint32_t **hold;
    uint64_t bytes, stride, heap_n;
    uint64_t size;              // a chunk in parts: all of it
    int again, goes_on;         // it is a later part; there is another one
    const uint32_t *range;
    void *heap;
    void (*done)(void *, const DwResult *);
    void *arg;
};

static struct {
    PlatMutex lock;
    PlatCond more, less;        // a job came; one is done
    int up, wanted;             // wanted: someone waits for memory
    DwJob *first, *last;
    uint64_t left, heap;        // bytes of the jobs not done; of their heap memory
    // the writer's own
    PlatFile *f;
    uint64_t at;                // the file's bytes in front of `out`
    uint8_t *out, *in;
    uint32_t nout, nin, *ht;
    uint64_t stored, size_at;   // of the chunk being written: its bytes, and where the file says how many
    uint32_t unsynced;
    int broken;                 // the file has a hole: what follows it is of no use
    DwResult r;
    uint64_t t0, disk_ns, sync_ns, idle_ns;   // since when; in writes, in syncs and waiting for the game's reads (the log)
} W;

// ---- LZ4 block format: greedy, one probe a position, faster over data that does not compress
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint8_t *lz4_len(uint8_t *o, uint32_t n) {
    for (; n >= 255; n -= 255) *o++ = 255;
    *o++ = (uint8_t)n;
    return o;
}
#define LZ4_MOST(n) ((n) + (n) / 255 + 16)
static uint32_t lz4(uint32_t *ht, const uint8_t *src, uint32_t n, uint8_t *dst) {   // dst: LZ4_MOST(n) bytes
    memset(ht, 0, 4u << 14);
    uint8_t *o = dst;
    uint32_t anchor = 0, i = 0;
    if (n >= 13) {
        const uint32_t last = n - 12, lim = n - 5;
        for (uint32_t miss = 0; i < last;) {
            uint32_t seq = rd32(src + i), h = (seq * 2654435761u) >> 18, ref = ht[h];
            ht[h] = i + 1;
            if (!ref || i - (ref - 1) > 65535 || rd32(src + ref - 1) != seq) { i += 1 + (miss++ >> 6); continue; }
            miss = 0, ref--;
            uint32_t ml = 4;
            while (i + ml < lim && src[ref + ml] == src[i + ml]) ml++;
            uint32_t ll = i - anchor, m = ml - 4, off = i - ref;
            uint8_t *tok = o++;
            if (ll >= 15) o = lz4_len(o, ll - 15);
            memcpy(o, src + anchor, ll), o += ll;
            *o++ = (uint8_t)off, *o++ = (uint8_t)(off >> 8);
            if (m >= 15) o = lz4_len(o, m - 15);
            *tok = (uint8_t)((ll >= 15 ? 15 : ll) << 4 | (m >= 15 ? 15 : m));
            i += ml;
            anchor = i;
        }
    }
    uint32_t ll = n - anchor;
    uint8_t *tok = o++;
    if (ll >= 15) o = lz4_len(o, ll - 15);
    memcpy(o, src + anchor, ll), o += ll;
    *tok = (uint8_t)((ll >= 15 ? 15 : ll) << 4);
    return (uint32_t)(o - dst);
}

// ---- the writer's thread
// The game's own reads come first: a write waits up to 0.1 s for a pause in them, unless the capture waits for memory.
static void let_game_read(void) {
    uint64_t t = plat_now_ns();
    for (int i = 0; i < 10 && !fs_romfs_idle(20000000ull) && !__atomic_load_n(&W.wanted, __ATOMIC_RELAXED); i++)
        plat_sleep_ns(10000000ull);
    W.idle_ns += plat_now_ns() - t;
}
static void sync_file(void) {
    uint64_t t = plat_now_ns();
    if (plat_sync(W.f) && !W.r.failed++) rt_log("diag: capture: the disk did not take capture.ffcap");
    W.sync_ns += plat_now_ns() - t;
    W.unsynced = 0;
}
static void write_all(PlatFile *f, const uint8_t *p, uint64_t n, uint64_t at) {
    for (uint64_t k; n && f; n -= k, p += k, at += k) {
        k = n < PIECE ? n : PIECE;
        let_game_read();
        uint64_t t = plat_now_ns();
        int64_t done = plat_pwrite(f, p, k, at);
        W.disk_ns += plat_now_ns() - t;
        if (done == (int64_t)k) {
            if (f == W.f && (W.unsynced += (uint32_t)k) >= SYNC && !__atomic_load_n(&W.wanted, __ATOMIC_RELAXED)) sync_file();
            continue;
        }
        if (!W.r.failed++) rt_log("diag: capture: a write failed at %llu bytes (disk full?)", (unsigned long long)at);
        W.broken |= f == W.f;
        return;
    }
}
static void flush(void) {
    write_all(W.f, W.out, W.nout, W.at);
    W.at += W.nout, W.nout = 0;
}
static void out(const void *p, uint64_t n) {
    for (uint64_t k; n; n -= k, p = (const uint8_t *)p + k) {
        if (W.nout == OUT) flush();
        k = n < OUT - W.nout ? n : OUT - W.nout;
        memcpy(W.out + W.nout, p, k);
        W.nout += (uint32_t)k;
    }
}
static void packed(const uint8_t *p, uint32_t k) {   // one LZ4 block {raw, stored, bytes}
    if (W.nout + 8 + LZ4_MOST(k) > OUT) flush();
    uint8_t *b = W.out + W.nout;
    uint32_t c = lz4(W.ht, p, k, b + 8);
    if (c >= k) memcpy(b + 8, p, c = k);   // (as it is)
    memcpy(b, &k, 4), memcpy(b + 4, &c, 4);
    W.nout += 8 + c;
    W.stored += 8 + c;
}
static void chunk(const DwJob *j) {
    if (!j->again) {
        uint8_t h[24];
        uint32_t flags = (uint32_t)j->lz4;
        uint64_t n = j->size ? j->size : j->bytes;
        memcpy(h, j->tag, 4), memcpy(h + 4, &flags, 4), memcpy(h + 8, &n, 8), memcpy(h + 16, &n, 8);
        if (W.nout + 24 > OUT) flush();   // (the header in one piece: its last field is known at the end)
        W.size_at = W.at + W.nout + 16;
        W.stored = 0, W.nin = 0;
        out(h, 24);
    }
    W.r.raw += j->bytes;
    if (!j->lz4) {
        for (uint32_t i = 0; i < j->nseg; i++) out(j->seg[i].p, j->seg[i].n);
        return;
    }
    for (uint32_t i = 0; i < j->nseg; i++)   // small parts are put together, large ones read where they are
        for (uint64_t o = 0, n = j->seg[i].n, k; o < n; o += k) {
            k = n - o < PIECE - W.nin ? n - o : PIECE - W.nin;
            if (k == PIECE) { packed(j->seg[i].p + o, PIECE); continue; }
            memcpy(W.in + W.nin, j->seg[i].p + o, k), W.nin += (uint32_t)k;
            if (W.nin == PIECE) packed(W.in, PIECE), W.nin = 0;
        }
    if (j->goes_on) return;
    if (W.nin) packed(W.in, W.nin);
    if (W.size_at >= W.at) memcpy(W.out + (W.size_at - W.at), &W.stored, 8);
    else write_all(W.f, (const uint8_t *)&W.stored, 8, W.size_at);
}
static void whole_file(const char *path, const void *p, uint64_t n) {
    PlatFile *f = plat_open(path, 1);
    if (!f && !W.r.failed++) rt_log("diag: capture: cannot write %s", path);
    write_all(f, p, n, 0);
    if (f) plat_close(f);
}
static void picture(DwJob *j) {
    uint8_t *rgb = NULL, *px = (uint8_t *)(uintptr_t)j->seg[0].p;
    if (j->kind == DW_DEPTH) {   // grey over the range; 0 (cleared, far with a reversed depth) dark blue, 1 dark red
        float lo, hi;
        memcpy(&lo, &j->range[0], 4), memcpy(&hi, &j->range[1], 4);
        if (!(hi > lo)) lo = 0, hi = 1;
        if (!(rgb = malloc(4ull * j->w * j->h))) return;
        for (uint64_t i = 0; i < (uint64_t)j->w * j->h; i++) {
            float d;
            memcpy(&d, px + 4 * i, 4);
            float t = (d - lo) / (hi - lo);
            uint8_t g = (uint8_t)(!(t > 0) ? 0 : t > 1 ? 255 : t * 255.0f), *q = rgb + 4 * i;
            q[0] = q[1] = q[2] = g;
            if (d <= 0) q[0] = q[1] = 0, q[2] = 64;
            else if (d >= 1) q[0] = 64, q[1] = q[2] = 0;
        }
        px = rgb;
    }
    uint64_t n;
    uint8_t *f = png_make(px, j->w, j->h, j->stride, &n);
    if (f) whole_file(j->path, f, n);
    free(f), free(rgb);
}
static void buffers(int have) {
    if (have) {
        if (!W.out) W.out = malloc(OUT), W.in = malloc(PIECE), W.ht = malloc(4u << 14);
        if (W.out && W.in && W.ht) return;
        rt_log("diag: capture: no memory to write it");
        W.r.failed++;
    }
    free(W.out), free(W.in), free(W.ht);
    W.out = W.in = NULL, W.ht = NULL;
}

static void run(DwJob *j) {
    switch (j->what) {
    case OPEN:
        memset(&W.r, 0, sizeof W.r);
        W.at = 0, W.nout = 0, W.broken = 0, W.unsynced = 0;
        W.t0 = plat_now_ns(), W.disk_ns = W.sync_ns = W.idle_ns = 0;
        buffers(j->path != NULL);
        if (j->path) {
            char *name = strrchr(j->path, '/');
            *name = 0, plat_mkdir_p(j->path), *name = '/';
        }
        if (W.out && !(W.f = plat_open(j->path, 1)) && !W.r.failed++) rt_log("diag: capture: cannot write %s", j->path);
        break;
    case RAW: case CHUNK:
        if (!W.f || W.broken) break;
        if (j->what == CHUNK) chunk(j);
        else for (uint32_t i = 0; i < j->nseg; i++) out(j->seg[i].p, j->seg[i].n);
        break;
    case TEXT: whole_file(j->path, j->heap, j->bytes); break;
    case PICTURE: picture(j); break;
    case FOLDER: plat_mkdir_p(j->path); break;
    case FINISH:
        diag_capture_left(0);
        if (W.f) {
            flush();
            sync_file();
            plat_close(W.f);
            W.f = NULL;
        }
        buffers(0);
        W.r.bytes = W.at;
        rt_log("diag: capture: written in %.1f s, the disk's part %.1f and %.1f, %.1f of waiting while the game read",
               (plat_now_ns() - W.t0) / 1e9, W.disk_ns / 1e9, W.sync_ns / 1e9, W.idle_ns / 1e9);
        j->done(j->arg, &W.r);
        break;
    }
}

static void writer(void *arg) {
    (void)arg;
    plat_thread_name("diag writer");
    plat_thread_background();
    plat_mutex_lock(&W.lock);
    for (;;) {
        DwJob *j = W.first;
        if (!j) { plat_cond_wait(&W.more, &W.lock); continue; }
        plat_mutex_unlock(&W.lock);
        run(j);
        uint64_t left = dw_left() - j->bytes;
        if (left) diag_capture_left(left);
        free(j->heap), free(j->path), free(j->seg);
        plat_mutex_lock(&W.lock);
        for (uint32_t i = 0; i < j->nhold; i++) __atomic_sub_fetch(j->hold[i], 1, __ATOMIC_RELEASE);
        W.left -= j->bytes, W.heap -= j->heap_n;
        if (!(W.first = j->next)) W.last = NULL;
        free(j->hold), free(j);
        plat_cond_broadcast(&W.less);
    }
}

// ---- jobs
static DwJob *job(int what, const char *path) {
    DwJob *j = calloc(1, sizeof *j);
    if (!j || (path && !(j->path = strdup(path)))) rt_fatal("diag: capture: out of memory");
    j->what = what;
    return j;
}
int dw_open(const char *path) {
    if (!W.up) {
        plat_cond_init(&W.more), plat_cond_init(&W.less);
        if (!(W.up = plat_thread_start(writer, NULL, "diag writer", 256u << 10) != NULL)) return 0;
    }
    dw_put(job(OPEN, path));
    return 1;
}
void dw_folder(const char *path) { dw_put(job(FOLDER, path)); }
DwJob *dw_chunk(const char tag[4], int lz4_) {
    DwJob *j = job(CHUNK, NULL);
    memcpy(j->tag, tag, 4), j->lz4 = lz4_;
    return j;
}
DwJob *dw_raw(void) { return job(RAW, NULL); }
DwJob *dw_text(const char *path, char *heap, uint64_t n) {
    DwJob *j = job(TEXT, path);
    j->bytes = n;
    dw_owns(j, heap, n);
    return j;
}
DwJob *dw_picture(const char *path, const void *px, uint32_t w, uint32_t h, uint64_t stride, int kind) {
    DwJob *j = job(PICTURE, path);
    dw_add(j, px, stride * h);
    j->w = w, j->h = h, j->stride = stride, j->kind = kind;
    return j;
}
void dw_range(DwJob *j, const uint32_t *range) { j->range = range; }
void dw_add(DwJob *j, const void *p, uint64_t n) {
    if (!n) return;
    j->bytes += n;
    if (j->nseg && j->seg[j->nseg - 1].p + j->seg[j->nseg - 1].n == p) { j->seg[j->nseg - 1].n += n; return; }
    if (j->nseg == j->capseg && !(j->seg = realloc(j->seg, sizeof *j->seg * (j->capseg = j->capseg ? j->capseg * 4 : 4))))
        rt_fatal("diag: capture: out of memory");
    j->seg[j->nseg++] = (Seg){p, n};
}
void dw_size(DwJob *j, uint64_t bytes) { j->size = bytes; }
DwJob *dw_rest(DwJob *j) {
    DwJob *r = dw_chunk(j->tag, j->lz4);
    j->goes_on = 1, r->again = 1;
    return r;
}
void dw_holds(DwJob *j, uint32_t *count) {
    if (j->nhold && j->hold[j->nhold - 1] == count) return;
    if (j->nhold == j->caphold && !(j->hold = realloc(j->hold, sizeof *j->hold * (j->caphold = j->caphold ? j->caphold * 4 : 2))))
        rt_fatal("diag: capture: out of memory");
    j->hold[j->nhold++] = count;
    __atomic_add_fetch(count, 1, __ATOMIC_RELAXED);
}
void dw_owns(DwJob *j, void *heap, uint64_t n) { j->heap = heap, j->heap_n = n; }
void dw_put(DwJob *j) {
    j->next = NULL;
    plat_mutex_lock(&W.lock);
    if (W.last) W.last->next = j;
    else W.first = j;
    W.last = j;
    W.left += j->bytes, W.heap += j->heap_n;
    plat_cond_signal(&W.more);
    plat_mutex_unlock(&W.lock);
}
void dw_finish(void (*done)(void *, const DwResult *), void *arg) {
    DwJob *j = job(FINISH, NULL);
    j->done = done, j->arg = arg;
    dw_put(j);
}

void dw_wait(const uint32_t *count) {
    plat_mutex_lock(&W.lock);
    __atomic_add_fetch(&W.wanted, 1, __ATOMIC_RELAXED);
    while (__atomic_load_n(count, __ATOMIC_ACQUIRE)) plat_cond_wait(&W.less, &W.lock);
    __atomic_sub_fetch(&W.wanted, 1, __ATOMIC_RELAXED);
    plat_mutex_unlock(&W.lock);
}
void dw_heap_room(uint64_t n) {
    plat_mutex_lock(&W.lock);
    __atomic_add_fetch(&W.wanted, 1, __ATOMIC_RELAXED);
    while (W.heap && (W.heap + n > HEAP_MOST || plat_heap_free() < n + HEAP_LEFT)) plat_cond_wait(&W.less, &W.lock);
    __atomic_sub_fetch(&W.wanted, 1, __ATOMIC_RELAXED);
    plat_mutex_unlock(&W.lock);
}
uint64_t dw_left(void) {
    plat_mutex_lock(&W.lock);
    uint64_t n = W.left;
    plat_mutex_unlock(&W.lock);
    return n;
}
