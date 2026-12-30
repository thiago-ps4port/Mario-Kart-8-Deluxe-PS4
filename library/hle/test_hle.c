// Differential test and micro-benchmark of the native routines (hle_native.c) against the program's own lifted routines,
// as compiled into the library (nx2j library host --check links this with every object of the library).
//
// The module images are mapped at their layout bases (the PLT stubs and thunks among the sites read their GOT words
// from them), their code out of reach (hle_file.h). Every site byte is cleared so FN_ENTER runs the lifts, and for each
// native site of the library's table (ff_hle_sites) the test runs random cases twice on the same starting bytes: the
// lifted function through a Cpu, then ff_hle_<kind>. It compares x0 and every byte of the test area. The area is
// followed by an inaccessible page and the strings end close to it, so a native read past what the guest reads faults.
// Then it times both on typical sizes.
// The routines of an engine's or a game's file bring their own cases (hle_file.h HLE_CASE); for them it also compares
// the callee-saved registers, and that a routine which leaves a case to the lift has changed nothing.
//
//   test_hle <images dir> [cases per site] [seed]
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cpu.h"
#include "hle_abi.h"
#include "hle_file.h"
#include "hle_kinds.h"
#include "layout.h"

// ---- what the lifted code imports from the runtime
volatile int g_fnprof;
void fnprof_hit(uint64_t addr, uint64_t lr, uint64_t x0) { (void)addr, (void)lr, (void)x0; }
#define X(lower, upper) extern const uint64_t lower##_fn_addrs[]; extern const GuestFn lower##_fn_ptrs[]; \
    extern const uint64_t lower##_fn_count;
MOD_LIST(X)
#undef X

static GuestFn lookup(uint64_t pc) {
#define X(lower, upper)                                                                                  \
    if (pc >= MOD_##upper##_BASE && pc < MOD_##upper##_BASE + MOD_##upper##_SIZE) {                       \
        uint64_t lo = 0, hi = lower##_fn_count;                                                          \
        while (lo < hi) {                                                                                \
            uint64_t mid = (lo + hi) / 2;                                                                \
            if (lower##_fn_addrs[mid] < pc) lo = mid + 1; else hi = mid;                                 \
        }                                                                                                \
        if (lo < lower##_fn_count && lower##_fn_addrs[lo] == pc) return lower##_fn_ptrs[lo];             \
    }
    MOD_LIST(X)
#undef X
    return NULL;
}
static HleCase g_case;
FfDispatch *ff_full_dispatch(void);
static int g_keep;          // rt_dispatch puts the functions it finds where the library's ff_dispatch looks first
static uint64_t g_dispatched;
void rt_dispatch(Cpu *c) {
    GuestFn f = g_case.callee && c->pc == (uint64_t)(uintptr_t)g_case.area ? g_case.callee : lookup(c->pc);
    if (!f) { fprintf(stderr, "rt_dispatch: no function at %#llx\n", (unsigned long long)c->pc); abort(); }
    g_dispatched++;
    FfDispatch *k = ff_full_dispatch();
    uint64_t i = (c->pc - k->lo) >> 2;
    if (g_keep && f != g_case.callee) k->kept[i % FF_DISPATCH_KEPT] = i << 32 | (uint32_t)((uintptr_t)f - k->anchor);
    __attribute__((musttail)) return f(c);
}
void rt_svc(Cpu *c, uint32_t imm, uint64_t pc) { (void)c; fprintf(stderr, "svc %#x at %#llx\n", imm, (unsigned long long)pc); abort(); }
void rt_brk(Cpu *c, uint32_t imm, uint64_t pc) { (void)c; fprintf(stderr, "brk %#x at %#llx\n", imm, (unsigned long long)pc); abort(); }
void rt_udf(Cpu *c, uint64_t pc) { (void)c; fprintf(stderr, "udf at %#llx\n", (unsigned long long)pc); abort(); }
void rt_spin_gate(Cpu *c, uint64_t head) { (void)c, (void)head; }
uint64_t rt_ticks(void) { return 0; }
void rt_fpcr_rmode(uint64_t fpcr, uint64_t lr) { (void)fpcr, (void)lr; }

// ---- the library's sites
extern const FfHleSite ff_hle_sites[];
extern const uint32_t ff_hle_site_count;
extern volatile uint8_t ff_hle_site_on[];
extern const char *const ff_hle_kind_names[];
#define DECL(k) void ff_hle_##k(Cpu *c);
FF_HLE_KINDS(DECL)
#undef DECL
enum {
#define K(k) K_##k,
    FF_HLE_KINDS(K)
#undef K
    K_COUNT
};
static GuestFn native_of[] = {
#define F(k) ff_hle_##k,
    FF_HLE_KINDS(F)
#undef F
};

// ---- host memory: fixed-address images, the test area between two inaccessible pages, a clock
static void *map_at(uint64_t addr, size_t size) {
    void *p = mmap((void *)(uintptr_t)addr, size, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | (addr ? MAP_FIXED_NOREPLACE : 0), -1, 0);
    return p == MAP_FAILED ? NULL : p;
}
static void no_access(void *p, size_t size) { mprotect(p, size, PROT_NONE); }
static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

static void map_image(const char *dir, const char *name, uint64_t base, uint64_t size) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    void *p = map_at(base, size);
    if (p != (void *)(uintptr_t)base) { fprintf(stderr, "cannot map %s at %#llx\n", name, (unsigned long long)base); exit(2); }
    size_t n = fread(p, 1, size, f);
    if (!n) { perror("read image"); exit(2); }
    fclose(f);
}
static void hide_code(const uint64_t *starts, uint64_t n) {   // the whole pages from a module's first function to its last
    uint64_t lo = n ? (starts[0] + 4095) & ~4095ull : 0, hi = n ? starts[n - 1] & ~4095ull : 0;
    if (lo < hi) no_access((void *)(uintptr_t)lo, hi - lo);
}

// ---- random cases
static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void) {
    rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
    return rng;
}
static size_t rsize(size_t max) {   // mostly small, sometimes large
    switch (rnd() % 8) {
    case 0: return rnd() % 17;
    case 1: case 2: return rnd() % 80;
    case 3: case 4: return rnd() % 300;
    case 5: return rnd() % 2048;
    default: return rnd() % (max + 1);
    }
}

#define AREA (256u << 10)
static uint8_t *area, *ref_area, *nat_area;   // area: in use; the others: copies to compare
static uint8_t *stack_top;

// Fills the area: random bytes over a small alphabet (so strings repeat and compare equal for a while), with zero
// bytes sprinkled at a rate that gives strings of a few to a few hundred bytes.
static void fill(int zero_rate) {
    for (size_t i = 0; i < AREA; i++) {
        uint8_t v = (uint8_t)(rnd() % 4 == 0 ? rnd() : 'a' + rnd() % 3);
        if (zero_rate && rnd() % (unsigned)zero_rate == 0) v = 0;
        area[i] = v;
    }
}

static uint64_t run(GuestFn f, const uint64_t *args, int nargs) {
    Cpu c;
    memset(&c, 0, sizeof c);
    rt_fpcr_threshold(&c);
    for (int i = 0; i < nargs; i++) c.x[i] = args[i];
    c.sp = (uint64_t)(uintptr_t)stack_top;
    c.x[30] = 0xdead0000ull;
    f(&c);
    return c.x[0];
}

// Site bytes for a run: 0 all off (every lift as lifted); 1 as the runtime sets them (runtime/hle_ctl.c): native
// sites on, PLT sites on where the dispatch table sends the target to the lift the site calls.
static int g_mode;
static uint8_t *g_mode_bytes;
static void set_sites(int mode) {
    static int cur = -1;
    if (mode == cur) return;
    cur = mode;
    if (!g_mode_bytes) {
        g_mode_bytes = calloc(ff_hle_site_count ? ff_hle_site_count : 1, 1);
        for (uint32_t i = 0; i < ff_hle_site_count; i++) {
            const FfHleSite *s = &ff_hle_sites[i];
            g_mode_bytes[i] = s->type == FF_HLE_NATIVE || (const void *)lookup(s->target) == s->lifted;
        }
    }
    for (uint32_t i = 0; i < ff_hle_site_count; i++) ff_hle_site_on[i] = mode ? g_mode_bytes[i] : 0;
}

// One case of kind k on the area's current bytes: the lift at site address a vs the native routine.
static int check(int k, uint64_t a, GuestFn lifted) {
    uint64_t args[3] = {0};
    uint64_t base = (uint64_t)(uintptr_t)area;
    int nargs = 3;
    size_t n;
    switch (k) {
    case K_memmove:
        n = rsize(AREA / 2);
        args[0] = base + rnd() % (AREA - n + 1);
        args[1] = rnd() % 3 ? base + rnd() % (AREA - n + 1)                      // anywhere (overlapping or not)
                            : args[0] + (rnd() % 129) - 64;                       // close by: heavy overlap
        if (args[1] < base || args[1] + n > base + AREA) args[1] = base;
        args[2] = n;
        break;
    case K_memset:
        n = rsize(AREA / 2);
        args[0] = base + rnd() % (AREA - n + 1), args[1] = rnd(), args[2] = n;
        break;
    case K_memcmp:
    case K_strncmp:
        n = rsize(4096);
        args[0] = base + AREA - n - rnd() % 64, args[1] = base + rnd() % (AREA - n + 1);
        if (args[0] < base) args[0] = base;
        if (rnd() % 2) {   // equal prefix of random length, then maybe a difference
            size_t same = rnd() % (n + 1);
            memmove((void *)(uintptr_t)args[1], (void *)(uintptr_t)args[0], same);
        }
        args[2] = k == K_strncmp && rnd() % 8 == 0 ? (uint64_t)-1 >> (rnd() % 2) : n;
        // strncmp's arguments are strings: they start inside the area and end at its last byte at the latest
        // (n = 0 above may put one at the end, where a large n would read the guard page)
        if (k == K_strncmp && args[0] > base + AREA - 1) args[0] = base + AREA - 1;
        if (k == K_strncmp && args[1] > base + AREA - 1) args[1] = base + AREA - 1;
        if (k == K_strncmp) area[AREA - 1] = 0;
        break;
    case K_strcmp:
        args[0] = base + AREA - 1 - rnd() % 600, args[1] = base + rnd() % (AREA - 600);
        if (rnd() % 2) memmove((void *)(uintptr_t)args[1], (void *)(uintptr_t)args[0], rnd() % (base + AREA - args[0]));
        area[AREA - 1] = 0;
        nargs = 2;
        break;
    case K_strlen:
    case K_wcslen:
        args[0] = base + AREA - 8 - rnd() % 700;   // wcslen: 4-byte units in any phase meet the 8 zero bytes
        if (k == K_wcslen && rnd() % 4) args[0] &= ~3ull;
        area[AREA - 1] = 0;
        if (k == K_wcslen) memset(area + AREA - 8, 0, 8);
        nargs = 1;
        break;
    case K_memchr:
        n = rsize(2048);
        args[0] = base + AREA - n - rnd() % 32, args[1] = rnd() % 2 ? 'a' + rnd() % 3 : rnd(), args[2] = n;
        if (args[0] < base) args[0] = base;
        break;
    case K_strchr:
    case K_strchrnul:
        args[0] = base + AREA - 1 - rnd() % 700, args[1] = rnd() % 4 ? 'a' + rnd() % 4 : rnd() % 3 ? rnd() : 0;
        area[AREA - 1] = 0;
        nargs = 2;
        break;
    default:
        return 0;
    }
    memcpy(ref_area, area, AREA);
    set_sites(0);   // the reference: every lift runs as lifted
    uint64_t r_lift = run(lifted, args, nargs);
    memcpy(nat_area, area, AREA);
    memcpy(area, ref_area, AREA);
    // the candidate: the native routine itself, or (g_mode 1) the guest function with every site on, so its
    // FN_ENTER, a thunk's PLT stub or the stub's target leaves for the native routine as in the game
    set_sites(g_mode);
    uint64_t r_nat = run(g_mode ? lifted : native_of[k], args, nargs);
    set_sites(0);
    int bad = r_lift != r_nat || memcmp(area, nat_area, AREA);
    if (bad) {
        size_t first = 0;
        while (first < AREA && area[first] == nat_area[first]) first++;
        fprintf(stderr, "MISMATCH %s at %#llx: args %#llx %#llx %#llx: x0 lift %#llx native %#llx; first differing byte "
                "%s %zu\n", ff_hle_kind_names[k], (unsigned long long)a, (unsigned long long)(args[0] - base),
                (unsigned long long)args[1], (unsigned long long)args[2], (unsigned long long)r_lift,
                (unsigned long long)r_nat, first < AREA ? "at" : "none", first);
    }
    memcpy(area, ref_area, AREA);   // the next case starts from these bytes
    return bad;
}

// ns per call of f with fixed arguments
static double bench(GuestFn f, const uint64_t *args, int nargs, int iters) {
    Cpu c;
    memset(&c, 0, sizeof c);
    rt_fpcr_threshold(&c);
    double best = 1e30;
    for (int rep = 0; rep < 5; rep++) {
        double t0 = now();
        for (int i = 0; i < iters; i++) {
            for (int r = 0; r < nargs; r++) c.x[r] = args[r];
            c.sp = (uint64_t)(uintptr_t)stack_top;
            f(&c);
            __asm__ volatile("" ::: "memory");
        }
        double t = (now() - t0) / iters * 1e9;
        if (t < best) best = t;
    }
    return best;
}

// ---- the library's own dispatch (hle_abi.h FfDispatch)
static void keep(int on) {
    FfDispatch *k = ff_full_dispatch();
    uint64_t lo = UINT64_MAX;
    uintptr_t fmin = UINTPTR_MAX, fmax = 0;
#define EACH_OF(m, body) \
    for (uint64_t k = 0; k < m##_fn_count; k++) { uint64_t a = m##_fn_addrs[k]; uintptr_t f = (uintptr_t)m##_fn_ptrs[k]; body }
#define X(lower, upper) EACH_OF(lower, if (a < lo) lo = a; if (f < fmin) fmin = f; if (f > fmax) fmax = f;)
    MOD_LIST(X)
#undef X
    if (fmax - fmin > UINT32_MAX) { fprintf(stderr, "code spread over 4 GiB\n"); exit(2); }
    k->lo = lo - 4, k->anchor = fmin;
    memset(k->kept, 0, sizeof k->kept);
    g_keep = on;
}

// A lift by the calling convention (lifter/abi.py): x19 to x28, x30 and d8 to d15 are their callers' own locals and not
// kept in the Cpu, and a result no caller reads stays where it was computed. Whether a routine's result is read shows
// over all of its cases: then the lift has changed the register in one of them.
#ifdef HLE_BY_CONVENTION
enum { CONVENTION = 1 };
#else
enum { CONVENTION = 0 };
#endif
static int g_result_set, g_result_unlike;

// One case of a routine from an engine's or a game's file, on a cleared area. Adds to *left when the routine left it
// to the lift, else to ns what the lifted function and the routine took.
static int check_own(const HleCaseEntry *own, uint64_t a, GuestFn lifted, int *left, double ns[2]) {
    Cpu start, l, n;
    memset(area, 0, AREA);
    memset(&start, 0, sizeof start);
    for (int i = 0; i < 31; i++) start.x[i] = rnd();
    for (int i = 0; i < 32; i++) start.v[i] = (__uint128_t)rnd() << 64 | rnd();
    start.sp = (uint64_t)(uintptr_t)stack_top;
    g_case = (HleCase){.area = area, .size = AREA, .c = &start, .rnd = rnd};
    own->make(&g_case);
    memcpy(ref_area, area, AREA);
    l = n = start;
    rt_fpcr_sync(&l), rt_fpcr_sync(&n);
    set_sites(0);
    double t0 = now();
    lifted(&l);
    double t1 = now();
    memcpy(nat_area, area, AREA);
    memcpy(area, ref_area, AREA);
    int done = 1;
    if (g_mode) {
        set_sites(1);
        lifted(&n);
        set_sites(0);
    } else {
        double t2 = now();
        done = own->native(&n);
        double t3 = now();
        if (!done) lifted(&n), ++*left;
        else ns[0] += (t1 - t0) * 1e9, ns[1] += (t3 - t2) * 1e9;
    }
    int bad = memcmp(area, nat_area, AREA) != 0 || l.x[29] != n.x[29] || l.sp != n.sp || l.fpcr != n.fpcr, unlike = 0;
    if (!CONVENTION) {
        bad |= memcmp(&l.x[19], &n.x[19], 12 * 8) != 0;
        for (int i = 8; i < 16; i++) bad |= (uint64_t)l.v[i] != (uint64_t)n.v[i];
    }
    if (g_case.result == HLE_X0) unlike = l.x[0] != n.x[0], g_result_set |= l.x[0] != start.x[0];
    if (g_case.result == HLE_V0) unlike = l.v[0] != n.v[0], g_result_set |= l.v[0] != start.v[0];
    if (CONVENTION) g_result_unlike += unlike && !bad;
    else bad |= unlike;
    if (bad)
        fprintf(stderr, "MISMATCH %s at %#llx%s: x0 lift %#llx native %#llx, v0 lift %#llx native %#llx, memory %s\n", own->kind,
                (unsigned long long)a, done ? "" : ", left to the lift", (unsigned long long)l.x[0], (unsigned long long)n.x[0],
                (unsigned long long)l.v[0], (unsigned long long)n.v[0], memcmp(area, nat_area, AREA) ? "differs" : "equal");
    g_case.callee = NULL;
    rt_fpcr_sync(&(Cpu){0});
    return bad;
}

extern const HleCaseEntry __start_hle_cases[] __attribute__((weak)), __stop_hle_cases[] __attribute__((weak));
static const HleCaseEntry *own_case(const char *kind) {
    for (const HleCaseEntry *e = __start_hle_cases; e < __stop_hle_cases; e++)
        if (!strcmp(e->kind, kind)) return e;
    fprintf(stderr, "%s has no HLE_CASE\n", kind);
    exit(2);
}

static int differential(int cases) {
    int fails = 0, tested = 0;
    for (uint32_t i = 0; i < ff_hle_site_count; i++) {
        const FfHleSite *s = &ff_hle_sites[i];
        if (s->type != FF_HLE_NATIVE) continue;
        GuestFn lifted = lookup(s->addr);
        if (!lifted) { fprintf(stderr, "site %#llx: no lifted function\n", (unsigned long long)s->addr); fails++; continue; }
        int k = s->kind, bad = 0, left = 0;
        double ns[2] = {0};
        const HleCaseEntry *own = k < K_COUNT ? NULL : own_case(ff_hle_kind_names[k]);
        g_result_set = g_result_unlike = 0;
        for (int t = 0; t < cases; t++) {
            if (!own && t % 64 == 0) fill(k == K_memmove || k == K_memset ? 0 : (int)(16 + rnd() % 400));
            bad += own ? check_own(own, s->addr, lifted, &left, ns) : check(k, s->addr, lifted);
            if (bad > 5) break;
        }
        if (own && !g_mode)
            printf("\n  %-22s left %5d cases to the lift; the others took %7.0f ns, lifted %7.0f", own->kind, left,
                   ns[1] / (cases - left + 1), ns[0] / (cases - left + 1));
        if (g_result_unlike && g_result_set) {
            fprintf(stderr, "MISMATCH %s at %#llx: %d of %d results\n", own->kind, (unsigned long long)s->addr, g_result_unlike, cases);
            bad += g_result_unlike;
        } else if (g_result_unlike && !g_mode) printf("  (no caller reads its result)");
        if (bad) printf("%-10s %#llx: %d cases, FAIL\n", ff_hle_kind_names[k], (unsigned long long)s->addr, cases);
        fails += bad != 0;
        tested++;
    }
    printf("%s%s: %d native sites, %d cases each, %d failing\n", g_mode ? "" : "\n", fails ? "FAIL" : "PASS", tested, cases, fails);
    return fails;
}

// ns per call, per kind and size: the guest functions of the kind's sites as lifted (fastest: the routine itself;
// slowest: a thunk or PLT stub on the way to it, with its dispatch), the same with the sites on (what the game runs
// with HLE), and the native routine called directly.
static void timing(const char *mode) {
    static const size_t sizes[] = {8, 24, 64, 200, 1024, 16384};
    enum { NZ = sizeof sizes / sizeof *sizes };
    printf("\n%s\n%-10s %6s %9s %9s %9s %9s %9s %8s\n", mode, "kind", "bytes", "lift", "lift/thk", "hle",
           "hle/thk", "native", "speedup");
    for (int k = 0; k < K_COUNT; k++) {
        double lo[2][NZ], hi[2][NZ], nat[NZ];
        int sites = 0;
        for (int on = 0; on < 2; on++)
            for (unsigned z = 0; z < NZ; z++) lo[on][z] = 1e30, hi[on][z] = 0;
        for (uint32_t i = 0; i < ff_hle_site_count; i++) {
            const FfHleSite *s = &ff_hle_sites[i];
            if (s->type != FF_HLE_NATIVE || s->kind != k) continue;
            GuestFn lifted = lookup(s->addr);
            sites++;
            for (unsigned z = 0; z < NZ; z++) {
                size_t n = sizes[z];
                uint64_t base = (uint64_t)(uintptr_t)area, args[3] = {base + 4096 + 3, base + 65536 + 11, n};
                memset(area, 'a', AREA);
                if (k == K_strlen || k == K_strchr || k == K_strchrnul) area[4096 + 3 + n] = 0, args[1] = 'z';
                if (k == K_strcmp) area[4096 + 3 + n] = area[65536 + 11 + n] = 0;
                if (k == K_wcslen) args[0] = base + 4096, memset(area + 4096 + 4 * n, 0, 4);
                if (k == K_memchr) args[1] = 'z';
                int it = n > 4096 ? 4000 : 40000;
                for (int on = 0; on < 2; on++) {
                    set_sites(on);
                    double t = bench(lifted, args, 3, it);
                    if (t < lo[on][z]) lo[on][z] = t;
                    if (t > hi[on][z]) hi[on][z] = t;
                }
                set_sites(0);
                if (sites == 1) nat[z] = bench(native_of[k], args, 3, it);
            }
        }
        if (!sites) continue;
        for (unsigned z = 0; z < NZ; z++)
            printf("%-10s %6zu %9.1f %9.1f %9.1f %9.1f %9.1f %7.1fx\n", ff_hle_kind_names[k], sizes[z], lo[0][z], hi[0][z],
                   lo[1][z], hi[1][z], nat[z], hi[0][z] / hi[1][z]);
    }
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <images dir> [cases per site] [seed]\n", argv[0]); return 2; }
    int cases = argc > 2 ? atoi(argv[2]) : 20000;
    if (argc > 3) rng ^= strtoull(argv[3], 0, 0) * 0x2545F4914F6CDD1Dull;
#define X(lower, upper) map_image(argv[1], #lower, MOD_##upper##_BASE, MOD_##upper##_SIZE), \
                        hide_code(lower##_fn_addrs, lower##_fn_count);
    MOD_LIST(X)
#undef X
    // the area ends at an inaccessible page; the copies live elsewhere
    uint8_t *m = map_at(0, AREA + 2 * 4096);
    no_access(m, 4096);
    no_access(m + 4096 + AREA, 4096);
    area = m + 4096;
    ref_area = malloc(AREA), nat_area = malloc(AREA);
    uint8_t *stk = map_at(0, 1 << 20);
    stack_top = stk + (1 << 20) - 256;
    for (uint32_t i = 0; i < ff_hle_site_count; i++) ff_hle_site_on[i] = 0;   // FN_ENTER runs every lift

    // lift vs native routine, with both ways an indirect branch of the lift can go (rt_dispatch, the library's lookup);
    // then lift vs the same guest function with the sites on (the prelude's FN_ENTER paths), with the library's lookup
    keep(0);
    printf("native routine, indirect branches through rt_dispatch:");
    int fails = differential(cases);
    uint64_t every = g_dispatched;
    keep(1);
    printf("native routine, indirect branches found by the library:");
    fails += differential(cases);
    g_mode = 1;
    printf("sites on (FN_ENTER), indirect branches found by the library: ");
    fails += differential(cases / 4 + 1);
    printf("indirect branches that reached rt_dispatch: %llu, then %llu with the library's lookup\n",
           (unsigned long long)every, (unsigned long long)(g_dispatched - every));
    g_mode = 0;
    int quick = getenv("FF_HLE_TEST_QUICK") != NULL;
    set_sites(0);
    if (!quick) {
        keep(0);
        timing("lift through rt_dispatch (ns per call)");
        keep(1);
        timing("lift with the library's lookup (ns per call)");
    }
    return fails != 0;
}
