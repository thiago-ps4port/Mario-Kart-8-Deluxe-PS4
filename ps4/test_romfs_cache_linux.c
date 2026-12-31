// Test of fs.c's RomFS cache on Linux, without the game: replays the RomFS reads of a run (FF_TRACE=fs) with a disk
// like the console's, and hammers the cache from several threads while its memory is taken away and given back.
//   clang -O2 -g -std=gnu11 -march=x86-64-v2 [-fsanitize=address,undefined | -fsanitize=thread] -I runtime -I <build>/gen \
//     ps4/test_romfs_cache_linux.c runtime/fs_ahead.c runtime/fs_keep.c runtime/ff_cfg.c runtime/platform_linux.c -lpthread -lm -o test_romfs_cache
//   test_romfs_cache <folder of romfs_index.bin> <romfs tree> replay <reads>   lines "<seconds> <offset> <size> <phase>"
//   test_romfs_cache <folder of romfs_index.bin> <romfs tree> stress <seconds>
//   test_romfs_cache <folder of romfs_index.bin> <romfs tree> image <file>   all of it, as the program gets it
// FF_DISK as in runtime/disk_model.h (replay without it: 8,108), FF_TEST_PAUSE=<s>: the longest pause kept (default 1.5),
// FF_TEST_CHECK=1: every read is compared with the file. FF_ROMFS_CACHE_MIB, FF_ROMFS_READ_AHEAD, FF_ROMFS_LIST as in the
// game; with FF_ROMFS_AHEAD_MIB (here 0 if not set) fs_ahead.c takes the cache's place, as in the game. Every read is
// checked in the stress test. FF_ROMFS_PACK=<folder>: from the pack (nx2j pack). Exit 1 when bytes differ.
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <time.h>
#include "platform.h"
#include "fs.c"
#include "npdm.h"

RtNacp rt_nacp;   // (fs.c looks for add-on content by it: none here)

static RtConfig g_cfg;
unsigned rt_trace;
const RtConfig *rt_config(void) { return &g_cfg; }
void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    printf("  [%8.3f] ", plat_now_ns() / 1e9);
    vprintf(fmt, ap);
    puts("");
    va_end(ap);
}
void rt_fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    puts("");
    exit(2);
}
const void *ipc_arg(const IpcRequest *rq, uint32_t off, uint32_t n) { (void)rq, (void)off, (void)n; abort(); }
void *ipc_guest(uint64_t a, uint64_t n) { (void)a, (void)n; abort(); }
IpcBuffer ipc_in_buf(const IpcRequest *rq, int i) { (void)rq, (void)i; abort(); }
IpcBuffer ipc_out_buf(const IpcRequest *rq, int i) { (void)rq, (void)i; abort(); }
void ipc_out(IpcResponse *rs, const void *p, uint32_t n) { (void)rs, (void)p, (void)n; abort(); }
void ipc_out_object(IpcResponse *rs, IpcObject *o) { (void)rs, (void)o; abort(); }
void ipc_unimplemented(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) { (void)o, (void)rq, (void)rs; abort(); }
void buttons_serve(void) {}

__attribute__((noreturn)) IpcObject *ipc_object_new(const char *name, IpcHandler handler, void *state, void (*close)(void *state)) { abort(); }
static uint64_t g_bad, g_checked;
static void rom_check(uint64_t off, const uint8_t *got, uint64_t n) {   // against the file, past the cache and the disk model
    for (uint32_t i = 0; i < g_next; i++) {
        Extent *e = &g_ext[i];
        uint64_t a = off > e->off ? off : e->off, b = off + n < e->off + e->size ? off + n : e->off + e->size;
        if (a >= b || e->kind == 0) continue;
        uint8_t *d = malloc(b - a);
        FILE *f = fopen(e->path, "rb");
        if (!f || fseeko(f, (off_t)(a - e->off), SEEK_SET) || fread(d, 1, b - a, f) != b - a || memcmp(d, got + (a - off), b - a)) {
            printf("WRONG: %#llx+%#llx\n", (unsigned long long)off, (unsigned long long)n);
            __atomic_fetch_add(&g_bad, 1, __ATOMIC_RELAXED);
        }
        if (f) fclose(f);
        free(d);
        __atomic_fetch_add(&g_checked, 1, __ATOMIC_RELAXED);
    }
}
static void game_read(uint64_t off, uint8_t *out, uint64_t n) {   // as storage_romfs does
    atomic_fetch_add(&g_rom_busy, 1);
    rom_read(off, out, n);
    atomic_store(&g_rom_last, plat_now_ns());
    atomic_fetch_sub(&g_rom_busy, 1);
}

static int replay(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return 2;
    const char *p = getenv("FF_TEST_PAUSE");
    double t, last = -1, pause = p ? atof(p) : 1.5;
    unsigned long long off, n;
    char phase[32], cur[32] = "";
    uint8_t *buf = malloc(64 << 20);
    int check = getenv("FF_TEST_CHECK") != NULL;
    uint64_t reads = 0, bytes = 0, ns = 0, worst = 0;
    FsStats a = {0}, b;
    for (int more = 1; more;) {
        more = fscanf(f, "%lf %llx %llx %31s", &t, &off, &n, phase) == 4;
        if (!more || strcmp(phase, cur)) {
            fs_romfs_stats(&b);
            if (cur[0]) printf("%-10s %5llu reads %6.1f MiB: %6.0f ms, slowest %4.0f ms; %4llu from the disk\n", cur, (unsigned long long)reads,
                               bytes / 1048576.0, ns / 1e6, worst / 1e6, (unsigned long long)(b.disk - a.disk));
            fflush(stdout);
            a = b, reads = bytes = ns = worst = 0;
            snprintf(cur, sizeof cur, "%s", phase);
        }
        if (!more) break;
        if (last >= 0 && t - last > 0.02) plat_sleep_ns((uint64_t)((t - last < pause ? t - last : pause) * 1e9));
        last = t;
        uint64_t t0 = plat_now_ns();
        game_read(off, buf, n);
        uint64_t dt = plat_now_ns() - t0;
        reads++, bytes += n, ns += dt;
        if (dt > worst) worst = dt;
        if (check) rom_check(off, buf, n);
    }
    char text[200];
    fs_cache_text(text, sizeof text);
    puts(text);
    return 0;
}

static _Atomic int g_stop;
static uint64_t rnd(uint64_t *s) { return *s ^= *s << 13, *s ^= *s >> 7, *s ^= *s << 17; }
static void *reader(void *arg) {
    uint64_t s = 88172645463325252ull * (2 * (uint64_t)(uintptr_t)arg + 1);
    uint8_t *buf = malloc(4 << 20);
    uint32_t big = 0;
    for (uint32_t i = 0; i < g_next; i++)
        if (g_ext[i].kind && g_ext[i].size > g_ext[big].size) big = i;
    while (!atomic_load(&g_stop)) {
        uint32_t x = rnd(&s) % 8 ? big : (uint32_t)(rnd(&s) % g_next);
        const Extent *e = &g_ext[x];
        if (!e->size) continue;
        uint64_t n = rnd(&s) % 4 == 0 ? 1 + rnd(&s) % 65536 : rnd(&s) % 4 ? 262144 : 1 + rnd(&s) % (3u << 20);
        uint64_t o = rnd(&s) % 900 * RC_BLOCK + (rnd(&s) % 3 ? 0 : rnd(&s) % RC_BLOCK);   // 900 blocks: more than it holds
        if (rnd(&s) % 16 == 0) o = e->size - (rnd(&s) % (e->size < 600000 ? e->size : 600000));   // the file's end
        if (o >= e->size) o %= e->size ? e->size : 1;
        if (n > e->size - o) n = e->size - o;
        if (!n) continue;
        game_read(e->off + o, buf, n);
        rom_check(e->off + o, buf, n);
    }
    free(buf);
    return NULL;
}
static int stress(double secs) {
    pthread_t th[6];
    for (long i = 0; i < 6; i++) pthread_create(&th[i], NULL, reader, (void *)i);
    uint64_t t0 = plat_now_ns(), s = 42, gives = 0, grows = 0;
    while ((plat_now_ns() - t0) / 1e9 < secs) {
        plat_sleep_ns(rnd(&s) % 20000000);
        if (rnd(&s) % 3) grows += (uint64_t)fs_cache_grow();
        else gives += fs_cache_give(rnd(&s) % 4 ? 1 : ~0ull) > 0;
    }
    atomic_store(&g_stop, 1);
    for (int i = 0; i < 6; i++) pthread_join(th[i], NULL);
    char text[200];
    fs_cache_text(text, sizeof text);
    printf("%s; given %llu times, grown %llu times; %llu parts compared, %llu wrong\n", text, (unsigned long long)gives,
           (unsigned long long)grows, (unsigned long long)g_checked, (unsigned long long)g_bad);
    for (int i = 0; i < g_rc_want; i++)
        if (g_rc[i].pins) printf("segment %d is still pinned\n", i), g_bad++;
    return 0;
}

static int image(const char *path) {   // in reads of 3 MB, which begin and end anywhere
    static uint8_t b[3000000];
    FILE *f = fopen(path, "wb");
    if (!f) return 2;
    for (uint64_t at = 0; at < g_rom_size; at += sizeof b) {
        const uint64_t n = g_rom_size - at < sizeof b ? g_rom_size - at : sizeof b;
        game_read(at, b, n);
        if (fwrite(b, 1, n, f) != n) return 2;
    }
    return fclose(f) ? 2 : 0;
}

int main(int argc, char **argv) {
    if (argc < 5) return puts("usage: see the top of test_romfs_cache_linux.c"), 2;
    setenv("FF_ROMFS_AHEAD_MIB", "0", 0);
    if (!strcmp(argv[3], "replay")) setenv("FF_DISK", "8,108", 0);
    g_cfg.romfs = argv[1], g_cfg.romfs_root = argv[2], g_cfg.save = "/nonexistent/save";
    rom_load();
    int r = !strcmp(argv[3], "stress") ? stress(atof(argv[4])) : !strcmp(argv[3], "image") ? image(argv[4]) : replay(argv[4]);
    if (g_checked) printf("%llu parts compared with the files, %llu wrong\n", (unsigned long long)g_checked, (unsigned long long)g_bad);
    return r ? r : g_bad != 0;
}
