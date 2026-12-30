// The boot driver. Adapted from TotK Recomp runtime/boot.c (MIT; itself from MacNativeGames games/totk/runtime/
// loader.c @ b75be8c and LAS Recomp runtime/main.c @ da35b83, MIT). Two ways to start the program (NX_BOOT_MODE):
//   nnsdk  the guest main thread runs the SDK's nn::init::Start with host callbacks (rtld's part on hardware), the
//          second of which runs DT_INIT of every module; Start then calls nnMain. Older SDKs take two callbacks, newer
//          ones a third for the finalizers
//   entry  DT_INIT of every module, then the first module at NX_BOOT_ENTRY_OFFSET as Horizon enters a process:
//          x0 = 0, x1 = the main thread's handle
//   auto   nnsdk when a module exports nn::init::Start, else entry
// Two functions are hooked by address through the dispatch table when a module exports them (indirect calls only,
// which is how both are reached: through the PLT):
//   nnMain              logged on entry
//   nvnBootstrapLoader  the graphics boundary: logs the name asked for; the run stops there with its statistics and
//                       exit code 3 (FF_NVN=null: returns NULL and goes on; FF_NVN=park: the caller waits for good
//                       while the other threads go on loading; FF_NVN=lifted: the SDK's own loader)
// longjmp and the SDK's switch to a fibre are hooked too, to stop with a message: docs/DESIGN.md, Limits.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rt.h"
#include "layout.h"

#define SYM_INIT_START3 "_ZN2nn4init5StartEmmPFvvES2_S2_"
#define SYM_INIT_START2 "_ZN2nn4init5StartEmmPFvvES2_"   // no module_finis

// ---- the lifted modules linked into this executable (<mod>_table.c of the generated code). A FF_FULL_LIBRARY build
// (the PS4 eboot) loads them as game_full.so instead: ps4/full_library.c defines rt_linked_modules.
#ifndef FF_FULL_LIBRARY
#define X(lower, upper) extern const uint64_t lower##_fn_addrs[]; extern const GuestFn lower##_fn_ptrs[]; \
    extern const uint64_t lower##_fn_count;
MOD_LIST(X)
#undef X

int rt_linked_modules(RtModule *out, int max) {
    int n = 0;
#define X(lower, upper) \
    if (n < max) out[n++] = (RtModule){#lower, MOD_##upper##_BASE, MOD_##upper##_SIZE, lower##_fn_addrs, \
                                       lower##_fn_ptrs, lower##_fn_count};
    MOD_LIST(X)
#undef X
    return n;
}
#endif

// ---- the callbacks of nn::init::Start
static void cb_loader_ready(Cpu *c) {
    (void)c;
    rt_log("boot: rtld callback: modules linked");
}

static void cb_module_inits(Cpu *c) {
    for (int k = 0; k < ldr_count(); k++) {
        const RtLoaded *m = ldr_module(k);
        if (!m->init) {
            rt_log("boot: %s has no DT_INIT", m->name);
            continue;
        }
        rt_log("boot: ENTER %s DT_INIT (%llu init_array entries)", m->name,
               (unsigned long long)(m->init_array_size / 8));
        uint64_t t0 = plat_now_ns();
        rt_call(c, m->init, 0);
        rt_log("boot: %s DT_INIT done in %.1f ms (%llu SVCs so far)", m->name, (plat_now_ns() - t0) / 1e6,
               (unsigned long long)rt_svc_count());
    }
}

static void cb_module_finis(Cpu *c) {
    char lr[160];
    rt_log("boot: the game asked for module finalizers (from %s): the guest is exiting",
           ldr_describe(c->x[30], lr, sizeof lr));
}

// ---- hooks
static GuestFn g_nnmain, g_nvn_loader;
static const char *g_start = "the start";   // what ran last of the program's own entry points, and when
static uint64_t g_start_ns;

void rt_stats_line(const char *why);
void services_init(void);

static void note_start(const char *what) {
    g_start = what;
    g_start_ns = plat_now_ns();
    rt_note_start(what);
}

static void hook_nnmain(Cpu *c) {
    note_start("nnMain");
    g_nnmain(c);
    rt_log("boot: nnMain returned (x0 %#llx)", (unsigned long long)c->x[0]);
}

static void hook_nvn_loader(Cpu *c) {
    char name[128] = {0}, at[160];
    const char *s = (const char *)(uintptr_t)c->x[0];
    if (s && mem_guest_readable(c->x[0], 1))
        for (int i = 0; i < 127 && s[i]; i++) name[i] = s[i];
    rt_log("boot: nvnBootstrapLoader(\"%s\") from %s, %.1f s after %s", name,
           ldr_describe(c->x[30], at, sizeof at), g_start_ns ? (plat_now_ns() - g_start_ns) / 1e9 : 0.0, g_start);
    const char *mode = plat_getenv("FF_NVN");
    if (mode && !strcmp(mode, "null")) {
        c->x[0] = 0;
        return;
    }
    if (mode && !strcmp(mode, "park")) {   // this thread waits here for good; the others (loading) go on
        rt_stats_line("graphics boundary reached; the caller is parked (NX2J_NVN=park)");
        for (;;) plat_sleep_ns(1000000000ull);
    }
    if (mode && !strcmp(mode, "lifted")) {   // the SDK's own loader (it opens nvdrv and the GPU)
        g_nvn_loader(c);
        return;
    }
#ifdef FF_GFX
    // nx2j host --gfx: the host NVN front end ported from TotK Recomp (gfx/), on the Vulkan back end
    // (FF_NVN=vulkan) or with no GPU (FF_NVN=nullgpu). Every name gets its host proc, NULL for an unknown one.
    if (mode && (!strcmp(mode, "vulkan") || !strcmp(mode, "nullgpu"))) {
        uint64_t gfx_bootstrap(const char *name, const char *mode);
        c->x[0] = gfx_bootstrap(name, mode);
        return;
    }
#endif
    rt_stats_line("graphics boundary reached (set NX2J_NVN=null to go on without NVN)");
    plat_exit(3);
}

static GuestFn hook(const char *sym, GuestFn fn) {
    uint64_t a = ldr_symbol(sym);
    if (!a) {
        rt_log("boot: no module exports %s: not hooked", sym);
        return NULL;
    }
    GuestFn orig = rt_dispatch_lookup(a);
    if (!orig) rt_fatal("boot: %s at %#llx is not a lifted function", sym, (unsigned long long)a);
    if (!rt_dispatch_reroute(a, fn)) rt_fatal("boot: cannot hook %s", sym);
    char d[160];
    rt_log("boot: hooked %s at %s", sym, ldr_describe(a, d, sizeof d));
    return orig;
}

// A return in lifted code is a return in C, to the caller on the host's stack. Code that goes on with another guest
// stack, or in a caller further up, leaves the host's stack as it is: it stops here instead of going wrong later.
static void no_stack_change(Cpu *c) {
    char fn[200];
    kern_backtrace(c);
    rt_fatal("%s: " RT_STACK_LIMIT, ldr_describe(c->pc, fn, sizeof fn));
}

static void hook_stack_changes(void) {
    static const char *const names[] = {"longjmp", "_longjmp", "siglongjmp",
                                        "_ZN2nn2os13SwitchToFiberEPNS0_9FiberTypeE"};
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++) {
        uint64_t a = ldr_symbol(names[i]);
        if (a) rt_dispatch_reroute(a, no_stack_change);
    }
}

// ---- start
static uint64_t cb_addr[3];

// The program at the first module's entry. The word there is often just a branch over the module header, which is not
// a function of its own in the lifted code: its target is.
static void run_entry(Cpu *c, uint32_t handle) {
    uint64_t entry = ldr_module(0)->base + NX_BOOT_ENTRY_OFFSET;
    uint32_t op = LD32(entry);
    if (!rt_dispatch_lookup(entry) && op >> 26 == 5) entry += (int64_t)(int32_t)(op << 6) >> 4;   // B imm26
    char d[160];
    ldr_describe(entry, d, sizeof d);
    if (!rt_dispatch_lookup(entry)) rt_fatal("boot: the entry point %s is not a lifted function ([boot] entry)", d);
    cb_module_inits(c);
    rt_log("boot: entry point %s, main thread %#x", d, handle);
    note_start("the program");
    rt_call(c, entry, 2, (uint64_t)0, (uint64_t)handle);
    rt_log("boot: the program returned (x0 %#llx)", (unsigned long long)c->x[0]);
}

static void guest_main(Cpu *c) {
    uint32_t handle = kern_main_thread(&c);
    uint64_t start = ldr_symbol(SYM_INIT_START3);
    int callbacks = start ? 3 : 2;
    if (!start) start = ldr_symbol(SYM_INIT_START2);
    if (!start && (NX_BOOT_MODE == NX_BOOT_NNSDK || (NX_BOOT_MODE == NX_BOOT_AUTO && g_nnmain)))
        rt_fatal("boot: %s, but no module exports nn::init::Start: neither %s nor %s%s",
                 NX_BOOT_MODE == NX_BOOT_NNSDK ? "[boot] mode is nnsdk" : "the program has nnMain", SYM_INIT_START3,
                 SYM_INIT_START2, NX_BOOT_MODE == NX_BOOT_NNSDK ? "" : " ([boot] mode = \"entry\" starts it without)");
    if (NX_BOOT_MODE == NX_BOOT_ENTRY || !start) {
        run_entry(c, handle);
        return;
    }
    char d[160];
    rt_log("boot: ENTER nn::init::Start at %s, main thread %#x", ldr_describe(start, d, sizeof d), handle);
    // nn::init::Start(main thread handle, arguments region, loader_ready, module_inits[, module_finis])
    rt_call(c, start, 2 + callbacks, (uint64_t)handle, (uint64_t)0, cb_addr[0], cb_addr[1], cb_addr[2]);
    rt_log("boot: nn::init::Start returned");
}

void rt_boot(void) {
    const RtConfig *cfg = rt_config();
    void settings_load(void);
    settings_load();   // settings.c: the player's settings (settings.ini, FF_<KEY> overrides) before anything reads one
    void diag_init(void);
    diag_init();       // diag/diag.c: freeze watchdog, capture shortcut, profiler (reads diag_* settings)
    npdm_load();
    mem_init();
    ldr_load(cfg->images, cfg->exefs);
    services_init();
    cb_addr[0] = hostfn_register("<rtld loader_ready>", cb_loader_ready);
    cb_addr[1] = hostfn_register("<rtld module_inits>", cb_module_inits);
    cb_addr[2] = hostfn_register("<rtld module_finis>", cb_module_finis);
    void movie_register(void);
    movie_register();   // movie.c: its event thread's entry
    hostfn_seal();
    RtDispatchStats s = rt_dispatch_stats();
    rt_log("boot: dispatch table %llu functions over %#llx-%#llx (%llu MiB)", (unsigned long long)s.functions,
           (unsigned long long)s.lo, (unsigned long long)s.hi, (unsigned long long)(s.table_bytes >> 20));
    g_nnmain = hook("nnMain", hook_nnmain);
    g_nvn_loader = hook("nvnBootstrapLoader", hook_nvn_loader);
    void movie_install(void);
    movie_install();   // movie.c: the SDK's movie::Decoder on the host (H.264, VP8 and VP9 with libavcodec)
    void audio_install(void);
    audio_install();   // services_audio.c: the pause the program gives its sound while the picture is late
    hook_stack_changes();
    void fixes_install(void);
    fixes_install();   // boot_fixes.c: the project's repairs of the program's own code ([boot] fixes)
    void rt_hle_apply(void);
    rt_hle_apply();    // hle_ctl.c: native libc routines and direct PLT calls, after every reroute above
    kern_run_on_guest_main(guest_main);
    rt_stats_line("the guest main thread ended");
}
