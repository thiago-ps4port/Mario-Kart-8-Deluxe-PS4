// A file of the package in memory. Tens of thousands of small entries that are wanted one at a time, each a seek of the
// console's hard disk (15 to 20 ms), are read once from beginning to end: 3 s for 290 MiB. That happens in the
// background from the start on and gives way to reads somebody waits for. What is not here yet is read from the file.
#include "fs_keep.h"

#include <stdatomic.h>
#include <string.h>

#include "platform.h"
#include "rt.h"

#define PART (2u << 20)
#define WAIT_MS 1000   // at most, before a part is read all the same: its 35 ms on the disk are missed at the start

static PlatMutex g_lock;   // (zeroed it is a valid one: some ask before keep_start)
static uint8_t *g_p;
static uint64_t g_size, g_taken;
static _Atomic uint64_t g_have;   // bytes read so far, from the beginning
static int g_pins, g_dying;       // under g_lock: copies out of it under way, and the thread; it goes when they end
static int (*g_busy)(void);
static atomic_int g_failed, g_hurry;

static void drop(void) {   // holding g_lock
    plat_high_give(g_p, 0, g_taken);
    g_p = NULL;
}
static void unpin(void) {
    plat_mutex_lock(&g_lock);
    if (!--g_pins && g_dying) drop();
    plat_mutex_unlock(&g_lock);
}

static void keep_thread(void *arg) {
    const uint64_t t0 = plat_now_ns();
    uint64_t at = 0, waited = 0;
    plat_thread_name("keeps a file");
    while (!g_failed && at < g_size && keep_bytes()) {
        for (int i = 0; i < WAIT_MS / 2 && !g_hurry && g_busy(); i++) plat_sleep_ns(2000000), waited++;
        const uint64_t n = g_size - at < PART ? g_size - at : PART;
        if (plat_pread(arg, g_p + at, n, at) != (int64_t)n) g_failed = 1;
        else atomic_store_explicit(&g_have, at += n, memory_order_release);
    }
    plat_close(arg);
    rt_log("fs: %.1f of the kept file's %.1f MiB are in memory after %.1f s, %.1f s of them giving way%s", at / 1048576.0,
           g_size / 1048576.0, (plat_now_ns() - t0) / 1e9, waited * 2e-3, g_failed ? ": it cannot be read further" : "");
    unpin();
}

uint64_t keep_start(const char *path, int (*busy)(void)) {
    PlatFile *f = plat_open(path, 0);
    const int64_t size = f ? plat_file_size(f) : 0;
    if (size > 0) {
        g_size = (uint64_t)size, g_taken = (g_size + (2u << 20) - 1) & ~((2ull << 20) - 1), g_busy = busy;
        g_p = plat_high_take(0, g_taken);
    }
    if (!g_p) {
        rt_log("fs: %s is not kept in memory: %s", path, size > 0 ? "no room" : "it cannot be read");
        if (f) plat_close(f);
        return 0;
    }
    g_pins = 1;
    if (!plat_thread_start(keep_thread, f, "keeps a file", 256u << 10)) g_dying = 1, plat_close(f), unpin();
    return keep_bytes();
}

int keep_read(uint8_t *out, uint64_t off, uint64_t n) {
    if (off + n > atomic_load_explicit(&g_have, memory_order_acquire)) return 0;
    plat_mutex_lock(&g_lock);
    const int here = g_p && !g_dying;
    g_pins += here;
    plat_mutex_unlock(&g_lock);
    if (!here) return 0;
    memcpy(out, g_p + off, n);   // (without the lock: it can stop in a page fault that waits for this very memory)
    unpin();
    return 1;
}

int keep_coming(void) { return keep_bytes() && atomic_load_explicit(&g_have, memory_order_relaxed) < g_size && !g_failed; }
int keep_hurry(int on) { return g_hurry = on, keep_coming(); }
uint64_t keep_bytes(void) {
    plat_mutex_lock(&g_lock);
    const uint64_t n = g_p && !g_dying ? g_taken : 0;
    plat_mutex_unlock(&g_lock);
    return n;
}
uint64_t keep_give(void) {
    uint64_t got = 0;
    plat_mutex_lock(&g_lock);
    if (g_p && !g_dying) {
        if (g_pins) g_dying = 1;
        else drop(), got = g_taken;
    }
    plat_mutex_unlock(&g_lock);
    return got;
}
