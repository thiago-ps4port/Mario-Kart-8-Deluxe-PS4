// The runtime's side of the graphics layer: the proc registration before hostfn_seal, the entry boot.c's
// nvnBootstrapLoader hook calls (FF_NVN=vulkan or FF_NVN=nullgpu), what happens after a present, and the watch over it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfx.h"
#include "gfx_gap.h"
#include "perf_stats.h"
#include "host.h"
#include "nvn_api.h"

// ---- presents: the front end calls this after every nvnQueuePresentTexture
static uint64_t g_t0;
int gfx_force_null;   // FF_NVN=nullgpu: the null back end (gfx_null.c gfx_backend)
void rt_frame_presented(const tex_t *t, uint64_t n) {
    uint64_t total = __atomic_add_fetch(&gfx_counters.frames, 0, __ATOMIC_RELAXED);
    if (n <= 10 || (n & (n - 1)) == 0 || n % 600 == 0)
        rt_log("gfx: present #%llu of a %dx%d texture (format %d), %.2f s after the first NVN call, %llu frames shown",
               (unsigned long long)n, t ? (int)t->d.width : 0, t ? (int)t->d.height : 0, t ? t->d.format : 0,
               g_t0 ? (plat_now_ns() - g_t0) / 1e9 : 0.0, (unsigned long long)total);
    const char *stop = plat_getenv("FF_FRAMES");
    if (stop && n >= (uint64_t)atoll(stop)) {
        void rt_stats_line(const char *why);
        GfxStats s = gfx_stats();
        rt_log("gfx: %llu NVN calls (%llu distinct procs), %llu presents", (unsigned long long)s.nvn_calls,
               (unsigned long long)s.nvn_distinct, (unsigned long long)n);
        rt_stats_line("NX2J_FRAMES presents reached");
        gfx_backend()->finish();
        plat_exit(0);
    }
}

// ---- start-up: the proc table needs its synthetic addresses before hostfn_seal (boot.c seals in rt_boot)
__attribute__((constructor)) static void gfx_procs_register(void) { nvn_procs_register(); }

// Every 5 s: presents, NVN calls and the back end's counters; when no present came in that time, the last 8 procs
// called by each host thread (where the game's graphics stopped).
static void gfx_monitor(void *arg) {
    (void)arg;
    plat_thread_name("gfx-monitor");
    uint64_t last_frames = 0, last_calls = 0, stalled = 0;
    for (;;) {
        plat_sleep_ns(5000000000ull);
        GfxStats s = gfx_stats();
        int stall = s.frames == last_frames;
        rt_log("gfx: %llu presents, %llu NVN calls (%llu distinct, %llu to unimplemented procs)%s",
               (unsigned long long)s.frames, (unsigned long long)s.nvn_calls, (unsigned long long)s.nvn_distinct,
               (unsigned long long)s.unimplemented, stall ? "; no present for 5 s" : "");
        gfx_gap_totals();
        if (stall && (stalled++ < 2 || s.nvn_calls != last_calls)) {
            char line[2048];
            nvn_recent_text(line, sizeof line);
            rt_log("gfx: last procs of each thread (oldest first):%s", line);
            gfx_backend()->finish();   // the back end's counters
        }
        if (!stall) stalled = 0;
        last_frames = s.frames;
        last_calls = s.nvn_calls;
    }
}

// boot.c, FF_NVN=vulkan|nullgpu: nvnBootstrapLoader(name) returns the host proc for name (NULL for an unknown one).
uint64_t gfx_bootstrap(const char *name, const char *mode) {
    static int once;
    if (!__atomic_exchange_n(&once, 1, __ATOMIC_ACQ_REL)) {
        g_t0 = plat_now_ns();
        perf_note_game_thread();
        const char *tr = plat_getenv("FF_TRACE");
        if (tr && (strstr(tr, "gfx") || strstr(tr, "all"))) rt_trace |= RT_TRACE_GFX;
        if (mode && !strcmp(mode, "nullgpu")) gfx_force_null = 1;
        rt_log("gfx: host NVN front end, back end %s", gfx_backend()->name);
        plat_thread_start(gfx_monitor, NULL, "gfx-monitor", 1 << 20);
    }
    return nvn_proc_address(name);
}
