// Entry point of the runtime: options, logging, fatal errors, the crash report and a progress monitor.
// Options: [--images DIR] [--exefs DIR] [--control DIR] [--romfs DIR] [--romfs-root DIR] [--save DIR] [--seconds S]
// Defaults come from the project (profile.h). Environment: FF_TRACE=svc,ipc,fs,thread,mem|all, FF_LOG=<file> (a copy
// of the log), FF_IPC_LENIENT=1 (unknown IPC commands succeed instead of stopping the run), FF_NVN=null|park|lifted
// (what nvnBootstrapLoader does; default: stop there).
// Exit code: 0 the program ended or --seconds are over, 1 a fatal error, 3 the graphics boundary (boot.c).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "intro.h"
#include "rt.h"

unsigned rt_trace;
#ifdef FF_PS4
// The PS4 eboot (ps4/): the game data uploaded once to its own folder, or in the package (/app0) as the small files always
// are, saves in the user folder. There is no command line: the options come from args.txt in the user folder (same
// syntax, whitespace separated), the environment from env.txt there (platform_ps4.c).
static RtConfig g_cfg = {
    .images = NX_GAME_DIR "/images", .exefs = "/app0/exefs", .romfs = "/app0/romfs",
    .romfs_root = NX_GAME_DIR "/romfs", .dlc = "/app0/dlc", .save = NX_USER_DIR "/save",
};

static int args_from_file(const char *path, char **argv, int max) {
    static char text[4096];
    int argc = 1;
    argv[0] = "eboot.bin";
    PlatFile *f = plat_open(path, 0);
    if (!f) return argc;
    int64_t n = plat_pread(f, text, sizeof text - 1, 0);
    plat_close(f);
    text[n > 0 ? n : 0] = 0;
    for (char *t = strtok(text, " \t\r\n"); t && argc < max; t = strtok(NULL, " \t\r\n")) argv[argc++] = t;
    return argc;
}
#else
static RtConfig g_cfg = {
    .images = NX_HOST_IMAGES, .exefs = NX_HOST_EXEFS, .romfs = NX_HOST_ROMFS_INDEX, .romfs_root = NX_HOST_ROMFS,
    .save = NX_HOST_USER_DIR "/save",
};
#endif
static uint64_t g_t0;
static const char *volatile g_start;   // nnMain, or the program at its entry

const RtConfig *rt_config(void) { return &g_cfg; }

// ---- logging: one write per line, so lines of different threads do not mix
void rt_vlogf(const char *fmt, va_list ap) {
    char buf[4096];
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    if (n < 0) return;
    if (n >= (int)sizeof buf) n = sizeof buf - 1;
    plat_log_write(buf, (size_t)n);
}

void rt_logf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    rt_vlogf(fmt, ap);
    va_end(ap);
}

void rt_log(const char *fmt, ...) {
    char buf[4096];
    uint64_t ms = (plat_now_ns() - g_t0) / 1000000;
    int k = snprintf(buf, sizeof buf, "[%5llu.%03llu t%u] ", (unsigned long long)(ms / 1000),
                     (unsigned long long)(ms % 1000), plat_thread_id());
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + k, sizeof buf - (size_t)k - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    n += k;
    if (n > (int)sizeof buf - 2) n = sizeof buf - 2;
    buf[n++] = '\n';
    plat_log_write(buf, (size_t)n);
}

void rt_log_raw(const char *p, size_t n) { plat_log_write(p, n); }

uint64_t ipc_requests(void);
uint64_t fs_romfs_reads(void);

void gfx_gap_totals(void) __attribute__((weak));

void rt_stats_line(const char *why) {
    if (gfx_gap_totals)
        gfx_gap_totals();
    char cores[200];
    if (kern_cores_text(cores, sizeof cores)) rt_log("cores: %s", cores);
    char sound[900];
    while (audio_text(sound, sizeof sound)) rt_log("sound: %s", sound);
    rt_log("stats: %s; %.2f s, %llu SVCs, %llu IPC requests, %llu threads created, %llu RomFS reads, %s", why,
           (plat_now_ns() - g_t0) / 1e9, (unsigned long long)rt_svc_count(), (unsigned long long)ipc_requests(),
           (unsigned long long)kern_threads_created(), (unsigned long long)fs_romfs_reads(),
           g_start ? g_start : "nnMain not reached");
}

void rt_note_start(const char *what) {
    static char entered[64];
    snprintf(entered, sizeof entered, "%s entered", what);
    g_start = entered;
    rt_log("boot: ENTER %s (%llu SVCs, %llu threads so far)", what, (unsigned long long)rt_svc_count(),
           (unsigned long long)kern_threads_created());
}

void rt_fatal(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    rt_log("FATAL: %s", buf);
    Cpu *c = kern_cpu();
    if (c && (c->pc || c->x[30])) {   // (neither: no guest code ran on this thread yet)
        char d[200];
        rt_logf("  last function called through a pointer: %s\n", ldr_describe(c->pc, d, sizeof d));
        rt_logf("  lr %s\n", ldr_describe(c->x[30], d, sizeof d));   // (often nearer to the place that failed)
        kern_stack_note(c);
    }
    rt_stats_line("stopped by a fatal error");
    plat_exit(1);
}

static void crash(uint64_t addr, uint64_t host_pc, int sig) {
    char d[200];
    rt_logf("FATAL: signal %d, fault address %#llx, host pc %#llx\n", sig, (unsigned long long)addr,
            (unsigned long long)host_pc);
    if (addr < RT_ADDRESS_LIMIT)
        rt_logf("  fault address is %s\n", ldr_describe(addr, d, sizeof d));
    Cpu *c = kern_cpu();
    if (c) {
        rt_logf("  last function called through a pointer: %s, sp %#llx\n", ldr_describe(c->pc, d, sizeof d),
                (unsigned long long)c->sp);
        kern_stack_note(c);
        for (int i = 0; i < 31; i += 4)
            rt_logf("  x%-2d %016llx x%-2d %016llx x%-2d %016llx x%-2d %016llx\n", i, (unsigned long long)c->x[i],
                    i + 1, (unsigned long long)c->x[i + 1], i + 2, (unsigned long long)c->x[i + 2], i + 3,
                    (unsigned long long)(i + 3 < 32 ? c->x[i + 3] : 0));
        kern_backtrace(c);
    }
    rt_stats_line("stopped by a crash");
}

static void monitor(void *arg) {
    (void)arg;
    uint64_t last_svcs = ~0ull;
    for (uint64_t k = 1;; k++) {
        plat_sleep_ns(1000000000ull);
        if (g_cfg.seconds && (plat_now_ns() - g_t0) / 1e9 >= g_cfg.seconds) {
            rt_stats_line("--seconds elapsed");
            plat_exit(0);
        }
        uint64_t s = rt_svc_count();
        if (k % 5 == 0 || (s == last_svcs && k % 2 == 0)) rt_stats_line(s == last_svcs ? "progress (no SVC in 1 s)" : "progress");
        last_svcs = s;
    }
}

static void parse_trace(const char *t) {
    if (!t) return;
    static const struct { const char *n; unsigned f; } names[] = {
        {"svc", RT_TRACE_SVC}, {"ipc", RT_TRACE_IPC}, {"fs", RT_TRACE_FS}, {"thread", RT_TRACE_THREAD},
        {"mem", RT_TRACE_MEM}, {"all", ~0u}};
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++)
        if (strstr(t, names[i].n)) rt_trace |= names[i].f;
}

int main(int argc, char **argv) {
    g_t0 = plat_now_ns();
#ifdef FF_PS4
    static char *file_argv[64];
    if (argc <= 1) {
        argc = args_from_file(NX_USER_DIR "/args.txt", file_argv, 64);
        argv = file_argv;
    }
#endif
    for (int i = 1; i < argc; i += 2) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!v) rt_fatal("option %s needs a value", a);
        if (!strcmp(a, "--images")) g_cfg.images = v;
        else if (!strcmp(a, "--exefs")) g_cfg.exefs = v;
        else if (!strcmp(a, "--control")) g_cfg.control = v;
        else if (!strcmp(a, "--romfs")) g_cfg.romfs = v;
        else if (!strcmp(a, "--romfs-root")) g_cfg.romfs_root = v;
        else if (!strcmp(a, "--dlc")) g_cfg.dlc = v;
        else if (!strcmp(a, "--save")) g_cfg.save = v;
        else if (!strcmp(a, "--seconds")) g_cfg.seconds = atof(v);
        else rt_fatal("unknown option %s", a);
    }
    parse_trace(plat_getenv("FF_TRACE"));
    plat_install_crash_handler(crash);
    plat_mkdir_p(g_cfg.save);
    rt_log("NX2Jaguar runtime: loading %s (%s %s): images %s, exefs %s, romfs %s (tree %s), save %s, %u host CPUs",
           NX_NAME, NX_ID, NX_VERSION, g_cfg.images, g_cfg.exefs, g_cfg.romfs, g_cfg.romfs_root, g_cfg.save,
           plat_cpu_count());
    if (!plat_thread_start(monitor, NULL, "monitor", 1 << 20)) rt_fatal("cannot start the monitor thread");
    int diag_replay_requested(void), diag_replay_main(void);
    if (diag_replay_requested()) plat_exit(diag_replay_main());   // diag: FF_DIAG_REPLAY=<capture dir> (Linux)
#ifndef FF_PS4
    int vk_compile_main(void) __attribute__((weak));   // (absent without the Vulkan back end)
    if (plat_getenv("FF_PIPELINE_COMPILE") && vk_compile_main) plat_exit(vk_compile_main());
#endif
    intro_start();
    rt_boot();
    plat_exit(0);
}
