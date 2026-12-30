// The files of a frame capture (runtime/diag/diag_png.c, diag_writer.c), written into the folder named on the command
// line; tests/test_capture.py builds and runs this and reads them back.
//   *.rgbx + *.png      the pixels a picture was made from (its rows one after the other) and the picture
//   a folder/chunks.ffcap  a header and chunks of every kind; chunks.txt: tag, bytes and seed of each
//   capture_test DIR bench  what a picture costs
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "diag/diag_png.h"
#include "diag/diag_writer.h"
#include "platform.h"

static int g_logged, g_ended;
static uint64_t g_least = ~0ull;   // that was still to be written
void rt_log(const char *fmt, ...) { (void)fmt, __atomic_add_fetch(&g_logged, 1, __ATOMIC_RELAXED); }
void rt_fatal(const char *fmt, ...) { puts(fmt), exit(1); }
int fs_romfs_idle(uint64_t ns) { return ns > 0; }
void diag_capture_left(uint64_t bytes) { if (bytes < g_least) g_least = bytes; }

static uint32_t g_seed = 1;
static uint32_t rnd(void) { return g_seed = g_seed * 1664525u + 1013904223u, g_seed >> 8; }

static void file(const char *dir, const char *name, const char *end, const void *p, uint64_t n) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s%s", dir, name, end);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(p, 1, n, f) != n || fclose(f)) puts("FAIL: cannot write a file"), exit(1);
}

// ---- pictures
enum { FLAT, NOISE, SLOPE, SCENE };
static uint8_t *picture(int kind, uint32_t w, uint32_t h, uint64_t stride) {
    uint8_t *p = malloc(stride * h);
    memset(p, 0xaa, stride * h);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint8_t *q = p + y * stride + 4ull * x;
            for (int c = 0; c < 4; c++)
                q[c] = (uint8_t)(kind == FLAT ? 40 * c : kind == NOISE ? rnd() : kind == SLOPE ? x * (uint32_t)(c + 1) + y * 3
                                 : (x / 97 + y / 31) % 3 ? x / 5 + y / 7 * (uint32_t)c + rnd() % 3 : 200 - 50 * c);
        }
    return p;
}
static void pictures(const char *dir) {
    static const struct { const char *name; int kind; uint32_t w, h, more; } T[] = {
        {"one", NOISE, 1, 1, 0}, {"row", NOISE, 700, 1, 0}, {"column", SLOPE, 1, 700, 12}, {"flat", FLAT, 1920, 1080, 0},
        {"noise", NOISE, 333, 257, 0}, {"slope", SLOPE, 640, 360, 0}, {"scene", SCENE, 1280, 720, 0}, {"crop", SCENE, 1280, 720, 1280}};
    for (size_t i = 0; i < sizeof T / sizeof *T; i++) {
        uint64_t stride = 4ull * T[i].w + T[i].more, n;
        uint8_t *px = picture(T[i].kind, T[i].w, T[i].h, stride), *png = png_make(px, T[i].w, T[i].h, stride, &n);
        file(dir, T[i].name, ".png", png, n);
        for (uint32_t y = 0; y < T[i].h; y++) memmove(px + 4ull * T[i].w * y, px + stride * y, 4ull * T[i].w);
        file(dir, T[i].name, ".rgbx", px, 4ull * T[i].w * T[i].h);
        free(px), free(png);
    }
}

// ---- chunks
static char g_list[8192];
static size_t g_nlist;
static void fill(uint8_t *p, uint64_t n, uint32_t seed) {   // (test_capture.py makes the same bytes): runs and noise by turns
    for (uint64_t i = 0; i < n; i++) p[i] = (uint8_t)(i >> 14 & 1 ? (seed + i) * 2654435761u >> 24 : i >> 9);
}
static void done(void *arg, const DwResult *r) { *(DwResult *)arg = *r, __atomic_store_n(&g_ended, 1, __ATOMIC_RELEASE); }
static DwResult finish(void) {
    DwResult r;
    g_ended = 0;
    dw_finish(done, &r);
    while (!__atomic_load_n(&g_ended, __ATOMIC_ACQUIRE)) plat_sleep_ns(1000000);
    return r;
}
static void put(const char *tag, uint32_t seed, uint64_t n, int lz4, uint32_t piece, int cut) {   // in pieces, cut into jobs
    static uint32_t held;
    uint8_t *p = malloc(n + 1);
    fill(p, n, seed);
    DwJob *j = dw_chunk(tag, lz4);
    if (cut) dw_size(j, n);
    for (uint64_t o = 0, k; o < n; o += k) {
        k = n - o < piece ? n - o : piece;
        if (cut && o && o / piece % (uint32_t)cut == 0) {
            DwJob *rest = dw_rest(j);
            dw_put(j), j = rest;
        }
        dw_add(j, p + o, k);
        if (o % 3 == 1) dw_add(j, NULL, 0);
        dw_holds(j, &held);
    }
    dw_put(j);
    dw_wait(&held);   // (as the capture does before it uses memory again)
    free(p);
    g_nlist += (size_t)snprintf(g_list + g_nlist, sizeof g_list - g_nlist, "%s %llu %u %d\n", tag, (unsigned long long)n, seed, lz4);
}
static void chunks(const char *dir) {
    char path[512], sub[512];
    snprintf(path, sizeof path, "%s/a folder/chunks.ffcap", dir);
    if (!dw_open(path)) puts("FAIL: no thread"), exit(1);
    uint8_t *head = calloc(1, 152);
    uint32_t hsize = 152, version = 1;
    memcpy(head, "FFCAP001", 8), memcpy(head + 8, &hsize, 4), memcpy(head + 12, &version, 4);
    DwJob *j = dw_raw();
    dw_add(j, head, 152), dw_owns(j, head, 152);
    dw_put(j);
    put("TINY", 1, 5, 1, 5, 0), put("SOME", 2, 100000, 1, 12, 0), put("NONE", 3, 0, 1, 1, 0);
    put("LARG", 4, (5u << 20) + 17, 1, 3u << 20, 0), put("PLAI", 5, (5u << 20) + 3, 0, 1u << 20, 0);
    put("PART", 6, (9u << 20) + 1, 1, 777777, 3), put("RAWP", 7, 5u << 20, 0, 100000, 9), put("LAST", 8, 0, 0, 1, 0);
    snprintf(sub, sizeof sub, "%s/made/here", dir);
    dw_folder(sub);
    snprintf(sub, sizeof sub, "%s/made/here/text.txt", dir);
    dw_put(dw_text(sub, strdup("a text\n"), 7));
    DwResult r = finish();
    if (r.failed || g_logged != 1 || dw_left() || g_least > 1000) puts("FAIL: the chunks were not written"), exit(1);
    FILE *f = fopen(path, "rb");
    fseek(f, 0, SEEK_END);
    if ((uint64_t)ftell(f) != r.bytes) puts("FAIL: the size of the file"), exit(1);
    fclose(f);
    file(dir, "chunks", ".txt", g_list, g_nlist);
}
static void no_disk(const char *dir) {   // said once (and the time it took), and everything still comes to its end
    char path[512];
    for (int full = 0; full < 2; full++) {
        snprintf(path, sizeof path, "%s/chunks.txt/no folder/capture.ffcap", dir);
        g_logged = 0;
        dw_open(full ? "/dev/full" : path);
        put("LOST", 9, 12u << 20, 1, 1u << 20, 2);
        dw_put(dw_text(path, strdup("lost"), 4));
        DwResult r = finish();
        if (!r.failed || g_logged != 2 || dw_left()) printf("FAIL: a disk that does not take it (%d, %d)\n", r.failed, g_logged), exit(1);
    }
}

int main(int argc, char **argv) {
    if (argc > 2) {
        uint8_t *px = picture(SCENE, 1280, 720, 5120);
        uint64_t n = 0, t = plat_now_ns();
        for (int i = 0; i < 20; i++) free(png_make(px, 1280, 720, 5120, &n));
        printf("1280x720: %.1f ms, %.2f MiB\n", (plat_now_ns() - t) / 20e6, n / 1048576.0);
        return free(px), 0;
    }
    pictures(argv[1]);
    chunks(argv[1]);
    no_disk(argv[1]);
    puts("ok");
    return 0;
}
