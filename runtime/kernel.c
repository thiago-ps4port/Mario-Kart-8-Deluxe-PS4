// Threads and synchronization of the Horizon kernel. Adapted from TotK Recomp runtime/kernel.c (MIT; itself from
// MacNativeGames games/totk/runtime/threads.c @ b75be8c, d2r-mobile dm/host/thread.c @ 53e7c5b and LAS Recomp
// runtime/kernel.c @ da35b83, all MIT). Kept: one host thread per guest thread, one global lock G with a condition
// variable per thread, Horizon's wake order (priority, then first come), the lock/condvar/arbiter/event semantics.
// Dropped for this first live runtime: fibers, scheduler accounting. The console's cores can be kept ("cores" below);
// without them every guest thread runs whenever the host lets it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "profile.h"
#include "rt.h"
#include "settings.h"
#include "diag/diag.h"   // diag: thread registration, long waits, the thread report

#define R_OK 0u
#define R_TIMEOUT KERN_R_TIMEOUT
#define R_CANCELLED KERN_R_CANCELLED
#define R_BAD_HANDLE KERN_R_BAD_HANDLE
#define R_BAD_STATE KERN_R_BAD_STATE
#define R_INVALID_ENUM 0xF001u
#define R_INVALID_PRIORITY 0xE001u
#define R_INVALID_CORE 0xE201u
#define R_INVALID_COMBINATION 0xE801u
#define R_BUSY 0xF401u
#define R_NO_THREAD 0x10201u
#define CORE_ANY (-1)               // no ideal core
#define CORE_PROCESS (-2)           // the process's ideal core
#define CORE_KEEP (-3)              // the ideal core stays
#define WAITERS_BIT 0x40000000u
#define H_CUR_THREAD 0xFFFF8000u
#define H_CUR_PROCESS 0xFFFF8001u

#define MAX_H 8192
#define HOST_STACK (256ull << 20)   // every guest BL is a host call: deep recursion needs a deep host stack
#define PAUSE_PATIENCE 5000000000ull   // ns: how long SetThreadActivity waits for the thread's next system call
#define STACK_OVER 0x100000         // so far below its stack a thread is taken to have overrun it
#define TLR_SIZE 0x200
#define THREAD_OBJ_SIZE 0x400       // placeholder "current thread object" at TLR+0x1F8 until nn::os sets its own
#define TLS_SIZE 0x2000

enum { O_FREE, O_THREAD, O_EVENT_R, O_EVENT_W, O_SESSION = KERN_SESSION, O_TMEM = KERN_TMEM, O_SHMEM = KERN_SHMEM,
       O_PROCESS };
enum { W_NONE, W_LOCK, W_CONDVAR, W_ADDRESS, W_SYNC };
enum { C_AWAY, C_READY, C_ON = KERN_HAS_CORE, C_FREE };   // RtThread.st: it waits or sleeps; wants a core; has one; needs none

typedef struct Event { int signaled, refs; } Event;
typedef struct { int type; void *obj; } Waited;   // an object a thread waits for: it stays while the wait lasts

struct RtThread {
    union {                      // cores: C_*, and so many host functions it is in
        struct { int st, in_host; };
        KernTurn turn;           // (what rt.h kern_turn_in knows of it)
    };
    uint32_t handle;
    uint64_t id;
    Cpu *cpu;
    uint64_t entry, arg, stack_top, stack_low;   // stack_low: where the mapping that holds the stack begins
    int prio, core;
    uint64_t mask;
    int started, exited, closed, cancel, is_main;
    PlatCond cv;
    int wkind, woke;
    uint64_t waddr, wkey;
    uint32_t wtag, wres;
    uint64_t wseq;
    RtThread *next, *all;
    uint64_t wait_ns, born_ns;   // time blocked in waits and sleeps, creation time (gfx/perf_stats.c: busy share)
    uint64_t cpu_ns;             // the thread's CPU time when it last sampled it (kern_cpu_sample)
    uint64_t cpu_at;             // when an SVC sampled it last
    uint64_t spent[5];           // of wait_ns by W_* (W_NONE: for its core)
    uint64_t wait_t0;            // diag: when the current wait began (0: not waiting)
    uint64_t big_wait, big_lr[6];   // the longest wait since kern_long_waits_reset and its guest callers (the "gap:" line)
    int big_kind;
    int paused, in_svc;          // SetThreadActivity's (kern_svc_leave)
    const Waited *wobj;          // WaitSynchronization: the objects, how many, and the one that ended the wait
    int wn, widx;
    int held;                    // so many threads wait for its end
    int eff;                     // the priority it has now: its own, or that of a thread that waits for a lock it holds
    RtThread *wowner;            // who holds the lock it waits for (cores only)
    int on;                      // cores: the core it has (-1: none)
    int over, in_g;              // it was overtaken and runs on to its next system call; it holds G
    int64_t rseq;                // its place among the threads that want a core
    uint64_t rsince, ron;        // since when it wants a core, and has one
    RtThread *rnext;
    uint64_t svc_pc;             // of its last SVC; 0: none yet
    uint8_t *tlr, *tls;
    PlatJmp exit_jmp;
    PlatThread *host;
};

static PlatMutex G;
static struct { int type; void *obj; } g_h[MAX_H];
static _Thread_local RtThread *tcur;
static RtThread *g_all, *g_wait, *g_main;
static uint64_t g_next_id = 0x51, g_wseq, g_created;
static uint64_t g_main_stack, g_main_stack_size;
static int g_ready;

static void kinit(void) {
    if (!g_ready) {
        plat_mutex_init(&G);
        g_ready = 1;
    }
}
static void lock(void) {
    plat_mutex_lock(&G);
    if (tcur) tcur->in_g = 1;
}
static void unlock(void) {
    if (tcur) tcur->in_g = 0;
    plat_mutex_unlock(&G);
}

uint64_t kern_now_ns(void) { return plat_now_ns(); }

// ---- handles (holding G)
static uint32_t h_new(int type, void *obj) {
    for (int i = 1; i < MAX_H; i++)
        if (!g_h[i].type) {
            g_h[i].type = type;
            g_h[i].obj = obj;
            return 0x1000 + i;
        }
    rt_fatal("kernel: handle table full (%d handles)", MAX_H);
}

static void *h_peek(uint32_t h, int type) {
    if (h == H_CUR_THREAD && type == O_THREAD) return tcur;
    unsigned i = h - 0x1000;
    if (i == 0 || i >= MAX_H || g_h[i].type != type) return NULL;
    return g_h[i].obj;
}

static void *h_get(uint32_t h, int type) {
    void *o = h_peek(h, type);
    if (!o) rt_log("kernel: invalid handle %#x (want kind %d)", h, type);
    return o;
}

static RtThread *cur(uint32_t svc) {
    if (!tcur) rt_fatal("kernel: svc %#x on a host thread (no guest thread)", svc);
    return tcur;
}

// ---- wait primitives (holding G)
static void wait_unlink(RtThread *t) {
    for (RtThread **p = &g_wait; *p; p = &(*p)->next)
        if (*p == t) {
            *p = t->next;
            break;
        }
    t->next = NULL;
}

static RtThread *pick(int kind, uint64_t a) {
    RtThread *b = NULL;
    for (RtThread *t = g_wait; t; t = t->next) {
        if (t->wkind != kind || (kind == W_CONDVAR ? t->wkey : t->waddr) != a) continue;
        if (!b || t->eff < b->eff || (t->eff == b->eff && t->wseq < b->wseq)) b = t;
    }
    return b;
}

// ---- cores ([boot] cores = "turns"). On the console a core runs one thread at a time: the most urgent one that can
// run, and of equal ones the first until it waits or yields. Programs count on it: threads of one core share data
// without a lock when none of them waits in between. Here every guest thread is a host thread, so a thread that can run
// but whose core is taken waits on its condition variable, with these limits:
//   - Nothing can stop a thread inside lifted code. A more urgent thread that wakes up takes the core at once, and the
//     one it overtakes runs on to its next system call and stops there.
//   - A thread also gives its core away while a host function makes it wait (plat_waits), and wants one again when that
//     function or the system call returns to the guest.
//   - A thread that kept its core for CORE_PATIENCE while another one waited for it runs on without it. So a wait of
//     the host's that plat_waits does not see costs a moment and not the program. That is for a thread inside a system
//     call or a host function: one that only computes may take longer, as it could on the console (loading, on a slower
//     host), and the others count on not running meanwhile.
// As on the console the holder of a lock is as urgent as the most urgent thread that waits for it.
#define CORES 4
#define CORE_PATIENCE 100000000ull   // ns
#define CORE_PATIENCE_GUEST 1000000000ull
#define CORE_WATCH 50000000ull       // ns between two looks at who waits too long

static RtThread *g_core[CORES], *g_ready_list;
static int64_t g_rseq;
static uint64_t g_overtaken, g_taken_away, g_core_wait_ns, g_core_wait_max;

int kern_cores(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = plat_getenv("FF_CORES");
        if (!e || !*e) e = settings_get("game_cores", "");      // (the quick menu's; read once, at the start)
        on = e && *e ? !strcmp(e, "turns") : NX_CORES;
    }
    return on;
}

static int core_home(const RtThread *t) {
    return t->core >= 0 && t->mask >> t->core & 1 ? t->core : t->mask & 15 ? __builtin_ctzll(t->mask & 15) : 0;
}

static void core_unqueue(RtThread *t) {
    for (RtThread **p = &g_ready_list; *p; p = &(*p)->rnext)
        if (*p == t) {
            *p = t->rnext;
            break;
        }
    t->rnext = NULL;
}

static void core_queue(RtThread *t, int front) {
    __atomic_store_n(&t->st, C_READY, __ATOMIC_RELAXED);
    t->rseq = front ? -++g_rseq : ++g_rseq;
    t->rsince = kern_now_ns();
    t->rnext = g_ready_list;
    g_ready_list = t;
}

static void core_give(int c, RtThread *t) {
    core_unqueue(t);
    if (!t->over) {
        uint64_t waited = kern_now_ns() - t->rsince;
        t->wait_ns += waited;
        t->spent[W_NONE] += waited;
        g_core_wait_ns += waited;
        if (waited > g_core_wait_max) g_core_wait_max = waited;
    }
    t->over = 0;
    t->on = c;
    t->ron = kern_now_ns();
    g_core[c] = t;
    __atomic_store_n(&t->st, C_ON, __ATOMIC_RELAXED);
    if (t != tcur) plat_cond_signal(&t->cv);
}

// The next thread for core c: of those at home there, else (a free core only) of those that may run there.
static RtThread *core_next(int c, int guests) {
    RtThread *b = NULL;
    for (int own = 1; own >= !guests && !b; own--)
        for (RtThread *t = g_ready_list; t; t = t->rnext) {
            if (own ? core_home(t) != c : !(t->mask >> c & 1)) continue;
            if (!b || t->eff < b->eff || (t->eff == b->eff && t->rseq < b->rseq)) b = t;
        }
    return b;
}

static void core_fill(int c) {
    RtThread *t = g_core[c] ? NULL : core_next(c, 1);
    if (t) core_give(c, t);
}

// Whoever is more urgent than the thread on its core overtakes it.
static void core_check(void) {
    for (int c = 0; c < CORES; c++) {
        core_fill(c);
        RtThread *v = g_core[c], *t = v ? core_next(c, 0) : NULL;
        if (!t || t->eff >= v->eff) continue;
        g_overtaken++;
        v->on = -1;
        v->over = 1;
        core_queue(v, 1);
        core_give(c, t);
        for (int other = 0; other < CORES; other++) core_fill(other);
        c = -1;   // v may be more urgent than the thread of a core looked at before (it ends: the cores' threads only get more urgent)
    }
}

static void core_want(RtThread *t) {
    if (t->st != C_AWAY) return;
    core_queue(t, 0);
    int home = core_home(t);
    core_fill(home);
    for (int c = 0; c < CORES && t->st != C_ON; c++) core_fill(c);
    if (t->st != C_ON) core_check();
}

static void core_leave(RtThread *t) {
    int c = t->on;
    if (t->st == C_READY) core_unqueue(t);
    if (t->st == C_READY || t->st == C_ON) __atomic_store_n(&t->st, C_AWAY, __ATOMIC_RELAXED);
    t->on = -1;
    t->over = 0;
    if (c < 0) return;
    g_core[c] = NULL;
    core_fill(c);
}

// The calling thread goes on with guest code: it waits until it has a core.
static void core_back(RtThread *t) {
    lock();
    if (t->st == C_READY) t->rsince = kern_now_ns();
    for (;;) {
        core_want(t);   // (each time: the core it got may have been taken from it again before it ran)
        if (t->st >= C_ON) break;
        t->over = 0;
        plat_cond_wait(&t->cv, &G);
    }
    unlock();
}
void kern_core_check(Cpu *c) {
    RtThread *t = c->thread;
    if (t && __atomic_load_n(&t->st, __ATOMIC_RELAXED) < C_ON) core_back(t);
}

void kern_core_call(Cpu *c, GuestFn f) {
    KernTurn *t = kern_turn_in(c);
    f(c);
    kern_turn_out(c, t);
}

// platform.h plat_waits: the calling thread is about to wait in a host function.
static void core_host_wait(void) {
    RtThread *t = tcur;
    int st = t ? __atomic_load_n(&t->st, __ATOMIC_RELAXED) : C_FREE;
    if (st == C_FREE || st == C_AWAY || t->in_g) return;   // (these two only the thread itself leaves)
    lock();
    core_leave(t);
    unlock();
}

void kern_core_free(void) {   // the calling guest thread belongs to the runtime: it needs no core
    RtThread *t = tcur;
    if (!t || !kern_cores()) return;
    lock();
    core_leave(t);
    __atomic_store_n(&t->st, C_FREE, __ATOMIC_RELAXED);
    unlock();
}

int kern_cores_text(char *buf, size_t n) {   // for the log, since the last call; 0: the cores are not kept
    if (!kern_cores() || !g_ready) return 0;
    lock();
    snprintf(buf, n, "%llu times overtaken, %.1f ms waited for a core (at most %.1f), %llu times taken from who kept it",
             (unsigned long long)g_overtaken, g_core_wait_ns / 1e6, g_core_wait_max / 1e6,
             (unsigned long long)g_taken_away);
    g_overtaken = g_core_wait_ns = g_core_wait_max = g_taken_away = 0;
    unlock();
    return 1;
}

static void core_watch(void *arg) {
    (void)arg;
    int told = 0;
    for (;;) {
        plat_sleep_ns(CORE_WATCH);
        char what[200] = "", d[160];
        lock();
        uint64_t now = kern_now_ns();
        for (RtThread *t = g_ready_list; t; t = t->rnext) {
            int c = core_home(t);
            RtThread *v = g_core[c];
            if (t->over || !v) continue;
            const int host = __atomic_load_n(&v->in_svc, __ATOMIC_RELAXED) || __atomic_load_n(&v->in_host, __ATOMIC_RELAXED);
            const uint64_t patience = host ? CORE_PATIENCE : CORE_PATIENCE_GUEST;
            if (now - t->rsince < patience || now - v->ron < patience) continue;
            g_taken_away++;
            if (told < 20)
                told++, snprintf(what, sizeof what, "thread %#x (priority %d) waited %.0f ms for core %d, which %#x "
                                 "(priority %d) keeps %s; its last system call was at ", t->handle, t->eff,
                                 (now - t->rsince) / 1e6, c, v->handle, v->eff,
                                 host ? "inside a host function" : "computing"),
                          ldr_describe(v->svc_pc, d, sizeof d);
            v->on = -1;
            __atomic_store_n(&v->st, C_AWAY, __ATOMIC_RELAXED);
            g_core[c] = NULL;
            core_fill(c);
            break;   // the list changed; the next look takes the next one
        }
        unlock();
        if (what[0]) rt_log("cores: %s%s", what, d);
    }
}

// t's urgency from the threads that wait for its locks, and that of whoever holds the lock it waits for itself.
static void core_urgency(RtThread *t) {
    for (int n = 0; t && n < 16; n++) {
        int e = t->prio;
        for (RtThread *w = g_wait; w && kern_cores(); w = w->next)
            if (w->wkind == W_LOCK && w->wowner == t && w->eff < e) e = w->eff;
        if (e == t->eff) return;
        t->eff = e;
        t = t->wkind == W_LOCK ? t->wowner : NULL;
    }
}

static void wake(RtThread *t, uint32_t res) {
    wait_unlink(t);
    t->wkind = W_NONE;
    t->woke = 1;
    t->wres = res;
    t->wowner = NULL;
    if (kern_cores() && t->st != C_FREE) {   // (core_give signals when it is its turn)
        core_urgency(t);
        core_want(t);
    } else plat_cond_signal(&t->cv);
}

static int obj_signaled(const Waited *o);

// Ends the waits for an object that is signaled now. Which one it was is settled here: when the thread runs, the
// object may have been reset again.
static void wake_sync_waiters(void) {
    for (int again = 1; again;) {
        RtThread *b = NULL;
        int at = 0;
        for (RtThread *w = g_wait; w; w = w->next) {
            if (w->wkind != W_SYNC || (b && (w->eff > b->eff || (w->eff == b->eff && w->wseq > b->wseq)))) continue;
            for (int i = 0; i < w->wn; i++)
                if (obj_signaled(&w->wobj[i])) {
                    b = w, at = i;
                    break;
                }
        }
        again = b != NULL;
        if (b) b->widx = at, wake(b, R_OK);
    }
}

// A wait of 20 ms and more: kept with the guest's callers when it is the longest of the thread's since the last present.
static void note_wait(RtThread *t, int kind, uint64_t waited) {
    if (waited < 20000000ull || waited <= t->big_wait) return;
    t->big_wait = waited, t->big_kind = kind;
    memset(t->big_lr, 0, sizeof t->big_lr);
    t->big_lr[0] = t->cpu->x[30];
    uint64_t fp = t->cpu->x[29];
    for (int f = 1; f < 6 && fp && !(fp & 7) && mem_guest_readable(fp, 16); f++) {
        uint64_t next = LD64(fp);
        t->big_lr[f] = LD64(fp + 8);
        if (next <= fp || next - fp > (64u << 20)) break;
        fp = next;
    }
}

static uint32_t block(RtThread *t, int kind, int64_t ns) {
    t->wkind = kind;
    t->woke = 0;
    t->wseq = ++g_wseq;
    t->next = g_wait;
    g_wait = t;
    if (ns == 0) {
        wait_unlink(t);
        t->wkind = W_NONE;
        return R_TIMEOUT;
    }
    if (kern_cores()) {
        if (kind == W_LOCK) core_urgency(t->wowner);
        core_leave(t);
        core_check();
    }
    uint64_t now = kern_now_ns();
    int forever = ns < 0 || (uint64_t)ns > UINT64_MAX / 2 - now;
    uint64_t deadline = forever ? 0 : now + (uint64_t)ns;
    t->wait_t0 = now;   // diag: the thread report shows how long it waits
    while (!t->woke) {
        if (forever) {
            plat_cond_wait(&t->cv, &G);
            continue;
        }
        if (kern_now_ns() >= deadline) {
            wait_unlink(t);
            t->wkind = W_NONE;
            if (t->wowner) core_urgency(t->wowner), t->wowner = NULL, core_check();
            const uint64_t waited = kern_now_ns() - now;
            t->wait_ns += waited;
            t->spent[kind] += waited;
            t->wait_t0 = 0;
            note_wait(t, kind, waited);
            return R_TIMEOUT;
        }
        plat_cond_wait_until(&t->cv, &G, deadline);
    }
    uint64_t waited = kern_now_ns() - now;
    t->wait_ns += waited;
    t->spent[kind] += waited;
    t->wait_t0 = 0;
    note_wait(t, kind, waited);
    diag_wait_done(t->id, t->prio, kind, t->waddr, kind == W_CONDVAR ? t->wkey : 0, waited, t->cpu->x[30]);   // diag: long-wait log
    return t->wres;
}

// ---- locks: tag word = owner handle | WAITERS_BIT
static inline uint32_t ld32(uint64_t a) { return __atomic_load_n((uint32_t *)(uintptr_t)a, __ATOMIC_SEQ_CST); }
static inline void st32(uint64_t a, uint32_t v) { __atomic_store_n((uint32_t *)(uintptr_t)a, v, __ATOMIC_SEQ_CST); }
static inline int cas32(uint64_t a, uint32_t *exp, uint32_t v) {
    return __atomic_compare_exchange_n((uint32_t *)(uintptr_t)a, exp, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

static void lock_handoff(uint64_t addr) {
    RtThread *w = pick(W_LOCK, addr);
    if (!w) {
        st32(addr, 0);
        return;
    }
    int more = 0;
    for (RtThread *t = g_wait; t && !more; t = t->next) more = t != w && t->wkind == W_LOCK && t->waddr == addr;
    st32(addr, w->wtag | (more ? WAITERS_BIT : 0));
    if (kern_cores())
        for (RtThread *t = g_wait; t; t = t->next)
            if (t->wkind == W_LOCK && t->waddr == addr) t->wowner = w;
    wake(w, 0);
    if (kern_cores() && tcur) {
        core_urgency(tcur);
        core_check();
    }
}

static void lock_acquire_for(RtThread *t, uint64_t addr, uint32_t tag) {
    uint32_t v = ld32(addr);
    for (;;) {
        if (v == 0) {
            if (cas32(addr, &v, tag)) {
                wake(t, 0);
                return;
            }
            continue;
        }
        if (cas32(addr, &v, v | WAITERS_BIT)) break;
    }
    t->wkind = W_LOCK;
    t->waddr = addr;
    t->wtag = tag;
    t->wseq = ++g_wseq;
    if (kern_cores()) {
        t->wowner = h_peek(v & ~WAITERS_BIT, O_THREAD);
        core_urgency(t->wowner);
        core_check();
    }
}

// ---- threads
// The cores and priorities main.npdm gives the program; without one only what the console has at all is checked.
static int core_allowed(int core) {
    return core >= 0 && core <= 3 && (!rt_npdm.limits || rt_npdm.core_mask >> core & 1);
}
static int prio_allowed(int prio) {
    return prio >= 0 && prio <= 63 && (!rt_npdm.limits || rt_npdm.prio_mask >> prio & 1);
}

static RtThread *thr_new(int prio, int core, uint64_t mask) {
    RtThread *t = calloc(1, sizeof *t);
    Cpu *c = aligned_alloc(64, sizeof(Cpu));
    if (!t || !c) rt_fatal("kernel: thread allocation");
    memset(c, 0, sizeof *c);
    rt_fpcr_threshold(c);
    plat_cond_init(&t->cv);
    t->prio = t->eff = prio;
    t->core = core;
    t->mask = mask;
    t->on = -1;
    t->st = kern_cores() ? C_AWAY : C_FREE;
    t->born_ns = plat_now_ns();
    t->tlr = mem_kernel_alloc(TLR_SIZE + THREAD_OBJ_SIZE, TLR_SIZE);
    *(uint64_t *)(t->tlr + 0x1F8) = (uint64_t)(uintptr_t)(t->tlr + TLR_SIZE);
    t->tls = mem_kernel_alloc(TLS_SIZE, 16);
    c->tpidrro = (uint64_t)(uintptr_t)t->tlr;
    c->tpidr = (uint64_t)(uintptr_t)t->tls;
    c->excl_addr = ~0ull;
    c->thread = t;
    t->cpu = c;
    return t;
}

static void thr_link(RtThread *t) {
    t->handle = h_new(O_THREAD, t);
    t->id = g_next_id++;
    t->all = g_all;
    g_all = t;
    g_created++;
}

static void thr_free(RtThread *t) {
    for (RtThread **p = &g_all; *p; p = &(*p)->all)
        if (*p == t) {
            *p = t->all;
            break;
        }
    for (RtThread *w = g_wait; w; w = w->next)
        if (w->wowner == t) w->wowner = NULL;
    mem_kernel_free(t->tlr, TLR_SIZE + THREAD_OBJ_SIZE);
    mem_kernel_free(t->tls, TLS_SIZE);
    free(t->cpu);
    free(t);
}

static void thread_finish(RtThread *t) {
    diag_thread_end();
    tcur = NULL;
    lock();
    t->exited = 1;
    core_leave(t);
    wake_sync_waiters();
    if (rt_trace & RT_TRACE_THREAD) rt_log("thread %#x exited", t->handle);
    if (t->closed && !t->held) thr_free(t);
    unlock();
}

static void thread_main(void *p) {
    RtThread *t = p;
    tcur = t;
    lock();
    __atomic_store_n(&t->in_svc, 1, __ATOMIC_SEQ_CST);   // it can be paused here, before its first instruction, too
    for (;;) {
        if (!t->started || t->paused) core_leave(t);
        else if (core_want(t), t->st >= C_ON) break;
        t->over = 0;
        plat_cond_wait(&t->cv, &G);
    }
    __atomic_store_n(&t->in_svc, 0, __ATOMIC_SEQ_CST);
    unlock();
    diag_thread_begin();   // diag: the profiler samples it, the thread report lists its last SVC
    Cpu *c = t->cpu;
    c->sp = t->stack_top & ~15ull;
    if (!plat_jmp_save(&t->exit_jmp)) {
        rt_call(c, t->entry, 1, t->arg);
        char d[160];
        rt_fatal("guest thread %#x: entry %s returned (Horizon threads end with ExitThread)", t->handle,
                 ldr_describe(t->entry, d, sizeof d));
    }
    thread_finish(tcur);
}

uint64_t kern_threads_created(void) {
    lock();
    uint64_t n = g_created;
    unlock();
    return n;
}

Cpu *kern_cpu(void) { return tcur ? tcur->cpu : NULL; }

// A thread's CPU time can only be read by the thread itself here (the PS4 has no clock id for another thread), so
// each guest thread samples it at every SVC (rt_svc) and where the back end notes it; perf_stats.c takes differences.
// PS4: the kernel's clock_gettime with FreeBSD's CLOCK_THREAD_CPUTIME_ID (14), a system call of about 0.8 us.
#ifdef FF_PS4
int32_t ff_k_clock_gettime(int32_t id, struct timespec *ts) __asm__("sceKernelClockGettime");
#define THREAD_CPU_CLOCK(ts) ff_k_clock_gettime(14, ts)
#else
#define THREAD_CPU_CLOCK(ts) clock_gettime(CLOCK_THREAD_CPUTIME_ID, ts)
#endif
static int g_cpu_clock;   // 1 works, -1 failed
int kern_cpu_clock(void) { return __atomic_load_n(&g_cpu_clock, __ATOMIC_RELAXED); }
void kern_cpu_sample(void) {
    RtThread *t = tcur;
    if (!t || g_cpu_clock < 0) return;
    struct timespec ts;
    if (THREAD_CPU_CLOCK(&ts) != 0) {
        if (!__atomic_exchange_n(&g_cpu_clock, -1, __ATOMIC_RELAXED)) rt_log("kernel: no thread CPU clock; busy is wall time minus waits");
        return;
    }
    if (!g_cpu_clock) __atomic_store_n(&g_cpu_clock, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&t->cpu_ns, (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec, __ATOMIC_RELAXED);
}
// At an SVC: a thread that spins on YieldThread makes hundreds a frame, and half a millisecond is exact enough for a
// report of many frames.
void kern_cpu_sample_svc(void) {
    RtThread *t = tcur;
    if (!t) return;
    uint64_t now = plat_now_ns();
    if (now - t->cpu_at < 500000) return;
    t->cpu_at = now;
    kern_cpu_sample();
}

// For gfx/perf_stats.c: the calling guest thread's id (0 on host threads), and every live thread's blocked time.
uint64_t kern_thread_id(void) { return tcur ? tcur->id : 0; }
void kern_spent(KernSpent *s) {   // (what the thread itself writes, but for the waits for its core, which are over)
    *s = (KernSpent){0};
    if (!tcur) return;
    memcpy(s->wait, tcur->spent, sizeof s->wait);
    s->cpu = tcur->cpu_ns;
}
// The longest wait of thread `id` since the last reset, as text ("0.52 s on a condition variable, callers ..."); 0: none.
uint64_t kern_long_wait(uint64_t id, char *buf, size_t size) {
    static const char *const wk[] = {"?", "lock", "condition variable", "address", "WaitSynchronization"};
    uint64_t ns = 0, lr[6];
    int kind = 0;
    if (size) buf[0] = 0;
    lock();
    for (RtThread *t = g_all; t; t = t->all)
        if (t->id == id) {
            uint64_t t0 = t->wkind != W_NONE ? t->wait_t0 : 0;   // still waiting: that wait counts as well
            if (t0) note_wait(t, t->wkind, kern_now_ns() - t0);
            ns = t->big_wait, kind = t->big_kind;
            memcpy(lr, t->big_lr, sizeof lr);
        }
    unlock();
    if (!ns) return 0;
    int n = snprintf(buf, size, "%.0f ms on a %s, callers", ns / 1e6, wk[kind >= 0 && kind <= 4 ? kind : 0]);
    for (int i = 0; i < 6 && lr[i] && n > 0 && (size_t)n < size; i++) {
        char d[200];
        ldr_describe(lr[i], d, sizeof d);
        char *sp = strchr(d, ' ');   // main+0x1234 without the symbol
        if (sp) *sp = 0;
        n += snprintf(buf + n, size - (size_t)n, " %s", d);
    }
    return ns;
}
void kern_long_waits_reset(void) {
    lock();
    for (RtThread *t = g_all; t; t = t->all) t->big_wait = 0;
    unlock();
}
int kern_thread_times(KernThreadTime *out, int max) {
    int n = 0;
    lock();
    for (RtThread *t = g_all; t && n < max; t = t->all) {
        if (!t->started || t->exited) continue;
        out[n++] = (KernThreadTime){t->id, __atomic_load_n(&t->wait_ns, __ATOMIC_RELAXED), t->born_ns,
                                    __atomic_load_n(&t->cpu_ns, __ATOMIC_RELAXED), t->prio, t->core, t->is_main};
    }
    unlock();
    return n;
}

uint32_t kern_main_thread(Cpu **cpu) {
    kinit();
    if (tcur) {
        *cpu = tcur->cpu;
        return tcur->handle;
    }
    if (g_main) rt_fatal("kern_main_thread: the main thread already runs on another host thread");
    uint64_t stack;
    mem_main_stack(rt_npdm.main_stack, &stack);
    RtThread *t = thr_new(rt_npdm.main_prio, rt_npdm.main_core, 1ull << rt_npdm.main_core);
    t->started = 1;
    t->is_main = 1;
    t->stack_top = stack + rt_npdm.main_stack;
    t->stack_low = stack;
    t->cpu->sp = t->stack_top;
    lock();
    thr_link(t);
    g_main = t;
    g_main_stack = stack;
    g_main_stack_size = rt_npdm.main_stack;
    if (kern_cores()) core_want(t);
    unlock();
    tcur = t;
    if (kern_cores()) {
        plat_waits = core_host_wait;
        if (!plat_thread_start(core_watch, NULL, "cores", 256u << 10)) rt_fatal("kernel: cannot start the core watch");
        rt_log("kernel: the threads of a core take turns, the most urgent first ([boot] cores)");
    }
    *cpu = t->cpu;
    return t->handle;
}

void kern_main_stack(uint64_t *base, uint64_t *size) {
    *base = g_main_stack;
    *size = g_main_stack_size;
}

static void guest_main(void *p) {
    void (*fn)(Cpu *) = (void (*)(Cpu *))p;
    Cpu *c;
    kern_main_thread(&c);
    plat_thread_name("guest main");
    if (!plat_jmp_save(&tcur->exit_jmp)) fn(c);
    thread_finish(tcur);
}

void kern_run_on_guest_main(void (*fn)(Cpu *c)) {
    kinit();
    PlatThread *h = plat_thread_start(guest_main, (void *)fn, "guest main", HOST_STACK);
    if (!h) rt_fatal("kernel: cannot start the guest main thread");
    plat_thread_join(h);
}

// ---- synchronization objects
static int obj_signaled(const Waited *o) {   // holding G
    return o->type == O_THREAD ? ((RtThread *)o->obj)->exited : ((Event *)o->obj)->signaled;
}

// The objects of a wait, kept until objs_drop: 0 when a handle is none of a thread or a readable event.
static int objs_hold(const uint32_t *h, int n, Waited *o) {
    for (int i = 0; i < n; i++) {
        o[i].type = h_peek(h[i], O_THREAD) ? O_THREAD : O_EVENT_R;
        if (!(o[i].obj = h_peek(h[i], o[i].type))) return 0;
    }
    for (int i = 0; i < n; i++)
        if (o[i].type == O_THREAD) ((RtThread *)o[i].obj)->held++;
        else ((Event *)o[i].obj)->refs++;
    return 1;
}
static void event_drop(Event *e) {
    if (--e->refs == 0) free(e);
}
static void objs_drop(const Waited *o, int n) {
    for (int i = 0; i < n; i++) {
        RtThread *t = o[i].obj;
        if (o[i].type != O_THREAD) event_drop(o[i].obj);
        else if (--t->held == 0 && t->closed && t->exited) thr_free(t);
    }
}

uint32_t kern_handle_close(uint32_t h) {
    unsigned i = h - 0x1000;
    int ok = 0, kind = 0;
    void *ipc = NULL;
    lock();
    if (i > 0 && i < MAX_H) {
        int type = g_h[i].type;
        void *o = g_h[i].obj;
        if (type == O_EVENT_R || type == O_EVENT_W) {
            event_drop(o);
            ok = 1;
        } else if (type == O_SESSION || type == O_TMEM) {
            kind = type;
            ipc = o;
            ok = 1;
        } else if (type == O_SHMEM) {
            ok = 1;   // the service keeps the object
        } else if (type == O_THREAD) {
            RtThread *t = o;
            t->closed = 1;
            if (t->exited && !t->held) thr_free(t);
            ok = 1;
        }
        if (ok) {
            g_h[i].type = O_FREE;
            g_h[i].obj = NULL;
        }
    }
    unlock();
    if (ipc) ipc_handle_closed(kind, ipc);
    if (!ok) rt_log("kernel: CloseHandle(%#x): bad handle", h);
    return ok ? R_OK : R_BAD_HANDLE;
}

void kern_backtrace(const Cpu *c) {
    char d[200];
    rt_logf("  lr %s\n", ldr_describe(c->x[30], d, sizeof d));
    uint64_t fp = c->x[29];
    for (int n = 0; n < 32 && fp && !(fp & 7) && mem_guest_readable(fp, 16); n++) {
        uint64_t next = LD64(fp), lr = LD64(fp + 8);
        rt_logf("  guest frame %2d: %s\n", n, ldr_describe(lr, d, sizeof d));
        if (next <= fp || next - fp > (64u << 20)) break;
        fp = next;
    }
}

// For the lines under a fatal error or a crash. A little below its stack, the thread went over the end of it; anywhere
// else it is on another one, as fibres are.
void kern_stack_note(const Cpu *c) {
    if (!tcur || tcur->cpu != c || (c->sp >= tcur->stack_low && c->sp <= tcur->stack_top)) return;
    int over = c->sp < tcur->stack_low && tcur->stack_low - c->sp <= STACK_OVER;
    rt_logf("  sp %#llx is outside this thread's stack (%#llx to %#llx): %s\n", (unsigned long long)c->sp,
            (unsigned long long)tcur->stack_low, (unsigned long long)tcur->stack_top,
            over ? "the stack is too small, or a call never ends" : RT_STACK_LIMIT);
}

// diag (diag.c thread_report, hang.log): one line per guest thread with its state, and its guest frame chain while it
// waits (the Cpu registers are current inside an SVC). Read without the kernel lock: the report must not hang on a
// thread that holds it (a thread may exit while this runs; the report is a best effort).
int kern_threads_report(void (*line)(void *ctx, const char *s), void *ctx) {
    static const char *const wk[] = {"running", "lock", "condition variable", "address", "WaitSynchronization"};
    char b[600], d[200];
    int n = 0;
    uint64_t now = kern_now_ns();
    for (RtThread *t = g_all; t && n < 512; t = t->all, n++) {
        int k = t->wkind >= 0 && t->wkind <= 4 ? t->wkind : 0;
        uint64_t w0 = t->wait_t0;
        int len = snprintf(b, sizeof b, "thread #%llx handle %#x prio %d core %d%s%s: %s", (unsigned long long)t->id,
                           t->handle, t->prio, t->core, t->is_main ? " (main)" : "",
                           !t->started ? " not started" : t->exited ? " exited" : "",
                           !k && t->st == C_READY && !t->over ? "waiting for its core" : wk[k]);
        if (k) len += snprintf(b + len, sizeof b - (size_t)len, " at %#llx%s for %.2f s", (unsigned long long)t->waddr,
                               k == W_CONDVAR ? " (key set)" : "", w0 && now > w0 ? (now - w0) / 1e9 : 0.0);
        if (t->cpu && t->started && !t->exited)
            len += snprintf(b + len, sizeof b - (size_t)len, "; lr %s", ldr_describe(t->cpu->x[30], d, sizeof d));
        line(ctx, b);
        if (!k || !t->cpu) continue;
        uint64_t fp = t->cpu->x[29];
        for (int f = 0; f < 12 && fp && !(fp & 7) && mem_guest_readable(fp, 16); f++) {
            uint64_t next = LD64(fp), lr = LD64(fp + 8);
            snprintf(b, sizeof b, "    guest frame %2d: %s", f, ldr_describe(lr, d, sizeof d));
            line(ctx, b);
            if (next <= fp || next - fp > (64u << 20)) break;
            fp = next;
        }
    }
    return n;
}

// ---- SetThreadActivity and GetThreadContext3. A host thread cannot be held from outside, so a paused thread stops
// itself, at the end of the system call it is in or makes next; its registers are in the Cpu there. The two flags are
// written and read in opposite orders by the two threads, so one of them always sees the other's.
void kern_svc_enter(uint64_t pc) {
    RtThread *t = tcur;
    if (!t) return;
    t->svc_pc = pc;
    __atomic_store_n(&t->in_svc, 1, __ATOMIC_SEQ_CST);
    kern_core_check(t->cpu);
}

void kern_svc_leave(void) {
    RtThread *t = tcur;
    while (t) {
        kern_core_check(t->cpu);
        __atomic_store_n(&t->in_svc, 0, __ATOMIC_SEQ_CST);
        if (!__atomic_load_n(&t->paused, __ATOMIC_SEQ_CST)) return;
        __atomic_store_n(&t->in_svc, 1, __ATOMIC_SEQ_CST);
        lock();
        core_leave(t);
        while (t->paused) plat_cond_wait(&t->cv, &G);
        unlock();
    }
}

static uint32_t set_activity(uint32_t h, uint32_t pause) {
    if (pause > 1) return R_INVALID_ENUM;
    lock();
    RtThread *t = h_get(h, O_THREAD);
    uint32_t r = !t ? R_BAD_HANDLE : t == tcur ? R_BUSY : R_OK;
    if (r == R_OK && (!t->started || t->exited || t->paused == (int)pause)) r = R_BAD_STATE;
    if (r == R_OK) {
        __atomic_store_n(&t->paused, (int)pause, __ATOMIC_SEQ_CST);
        if (!pause) plat_cond_signal(&t->cv);
    }
    unlock();
    if (r != R_OK || !pause) return r;
    // On the console it stands still when the call returns.
    for (uint64_t t0 = kern_now_ns();; plat_sleep_ns(20000)) {
        lock();
        t = h_peek(h, O_THREAD);
        int still = !t || t->exited || __atomic_load_n(&t->in_svc, __ATOMIC_SEQ_CST);
        unlock();
        if (still) return R_OK;
        if (kern_now_ns() - t0 > PAUSE_PATIENCE)
            rt_fatal("kernel: SetThreadActivity: thread %#x made no system call for %llu s, and it can only be paused "
                     "at one (docs/DESIGN.md, Limits)", h, PAUSE_PATIENCE / 1000000000ull);
    }
}

// The context of a paused thread: x0-x28, fp, lr, sp, pc, pstate, v0-v31, fpcr, fpsr, tpidr. The pc is that of the
// instruction after the system call it stands at, or the entry of a thread that has not run yet; the condition flags
// are the last ones the lifted code put into the Cpu, which can be older.
static uint32_t get_context(uint8_t *out, uint32_t h) {
    lock();
    RtThread *t = h_get(h, O_THREAD);
    uint32_t r = !t ? R_BAD_HANDLE : t == tcur ? R_BUSY : t->exited || !t->paused ? R_BAD_STATE : R_OK;
    if (r == R_OK) {
        const Cpu *c = t->cpu;
        int runs = t->svc_pc != 0;
        uint64_t sp = runs ? c->sp : t->stack_top, pc = runs ? t->svc_pc + 4 : t->entry;
        uint32_t pstate = (uint32_t)c->nzcv & 0xF0000000u, fpcr = (uint32_t)c->fpcr, fpsr = (uint32_t)c->fpsr;
        memset(out, 0, 0x320);
        memcpy(out, c->x, 31 * 8);
        if (!runs) memcpy(out, &t->arg, 8);
        memcpy(out + 0xF8, &sp, 8);
        memcpy(out + 0x100, &pc, 8);
        memcpy(out + 0x108, &pstate, 4);
        memcpy(out + 0x110, c->v, 0x200);
        memcpy(out + 0x310, &fpcr, 4);
        memcpy(out + 0x314, &fpsr, 4);
        memcpy(out + 0x318, &c->tpidr, 8);
    }
    unlock();
    return r;
}

// SleepThread's yields: to the threads that are as urgent, and with `any` to all others too.
static void core_yield(RtThread *t, int any) {
    lock();
    if (t->st == C_ON) {
        int c = t->on;
        RtThread *n = core_next(c, 0);
        if (n && (any || n->eff <= t->eff)) core_leave(t);   // (it wants a core again when the system call ends)
    }
    unlock();
}

int kern_svc(Cpu *c, uint32_t imm) {
    uint64_t *x = c->x;
    switch (imm) {
    case 0x08: {   // CreateThread(-> w1 handle; x1 entry, x2 arg, x3 stack top, w4 priority, w5 core)
        int prio = (int)x[4], core = (int)x[5];
        if (core != CORE_PROCESS && !core_allowed(core)) {
            x[0] = R_INVALID_CORE;
            return 1;
        }
        if (!prio_allowed(prio)) {
            x[0] = R_INVALID_PRIORITY;
            return 1;
        }
        if (!x[1] || !x[3]) {
            x[0] = R_BAD_STATE;
            return 1;
        }
        const int on = core == CORE_PROCESS ? rt_npdm.main_core : core;
        RtThread *t = thr_new(prio, on, 1ull << on);
        t->entry = x[1];
        t->arg = x[2];
        t->stack_top = x[3] & ~15ull;
        RtMemoryInfo mi;
        mem_query(t->stack_top - 1, &mi);
        t->stack_low = mi.base;
        lock();
        thr_link(t);
        unlock();
        t->host = plat_thread_start(thread_main, t, "guest", HOST_STACK);
        if (!t->host) rt_fatal("kernel: cannot start a guest thread");
        char d[160];
        rt_log("CreateThread %#x entry %s arg %#llx stack %#llx prio %d core %d", t->handle,
               ldr_describe(t->entry, d, sizeof d), (unsigned long long)t->arg, (unsigned long long)t->stack_top, prio,
               core);
        x[0] = R_OK;
        x[1] = t->handle;
        return 1;
    }
    case 0x09: {   // StartThread(w0)
        lock();
        RtThread *t = h_get((uint32_t)x[0], O_THREAD);
        uint32_t r = !t ? R_BAD_HANDLE : t->started ? R_BAD_STATE : R_OK;
        if (r == R_OK) {
            t->started = 1;
            if (!t->paused) core_want(t);
            plat_cond_signal(&t->cv);
        }
        unlock();
        if (r == R_OK && (rt_trace & RT_TRACE_THREAD)) rt_log("StartThread %#x", (uint32_t)x[0]);
        x[0] = r;
        return 1;
    }
    case 0x0A:   // ExitThread
        plat_jmp_go(&cur(imm)->exit_jmp);
    case 0x0B: {   // SleepThread(x0 ns); 0, -1, -2 yield
        int64_t ns = (int64_t)x[0];
        RtThread *t = cur(imm);
        if (ns > 0) {
            uint64_t t0 = plat_now_ns();
            plat_sleep_ns((uint64_t)ns);
            __atomic_fetch_add(&t->wait_ns, plat_now_ns() - t0, __ATOMIC_RELAXED);
        } else {
            if (kern_cores()) core_yield(t, ns == -2);
            plat_yield();
        }
        return 1;
    }
    case 0x0C: {   // GetThreadPriority(w1 handle -> w1)
        lock();
        RtThread *t = h_get((uint32_t)x[1], O_THREAD);
        x[0] = t ? R_OK : R_BAD_HANDLE;
        if (t) x[1] = (uint64_t)t->prio;
        unlock();
        return 1;
    }
    case 0x0D: {   // SetThreadPriority(w0 handle, w1 priority)
        if (!prio_allowed((int)x[1])) {
            x[0] = R_INVALID_PRIORITY;
            return 1;
        }
        lock();
        RtThread *t = h_get((uint32_t)x[0], O_THREAD);
        if (t) {
            t->prio = (int)x[1];
            core_urgency(t);
            if (kern_cores()) core_check();
        }
        x[0] = t ? R_OK : R_BAD_HANDLE;
        unlock();
        if (t && (rt_trace & RT_TRACE_THREAD)) rt_log("SetThreadPriority %#x %d", t->handle, (int)x[1]);
        return 1;
    }
    case 0x0E: {   // GetThreadCoreMask(w2 handle -> w1 core, x2 mask)
        lock();
        RtThread *t = h_get((uint32_t)x[2], O_THREAD);
        x[0] = t ? R_OK : R_BAD_HANDLE;
        if (t) {
            x[1] = (uint64_t)(uint32_t)t->core;
            x[2] = t->mask;
        }
        unlock();
        return 1;
    }
    case 0x0F: {   // SetThreadCoreMask(w0 handle, w1 ideal core, x2 mask); GetThreadCoreMask gives CORE_ANY back too
        int core = (int)x[1];
        uint64_t mask = x[2], cores = rt_npdm.limits ? rt_npdm.core_mask : 15;
        uint32_t r = R_OK;
        if (core == CORE_PROCESS) core = rt_npdm.main_core, mask = 1ull << core;
        else if (mask & ~cores) r = R_INVALID_CORE;
        else if (!mask) r = R_INVALID_COMBINATION;
        else if (core >= 0 && core <= 3) r = mask >> core & 1 ? R_OK : R_INVALID_COMBINATION;
        else if (core != CORE_ANY && core != CORE_KEEP) r = R_INVALID_CORE;
        lock();
        RtThread *t = r ? NULL : h_get((uint32_t)x[0], O_THREAD);
        if (!r && !t) r = R_BAD_HANDLE;
        if (!r && core == CORE_KEEP && (t->core < 0 || !(mask >> t->core & 1))) r = R_INVALID_COMBINATION;
        if (!r) {
            if (core != CORE_KEEP) t->core = core;
            t->mask = mask;
            if (t->on >= 0 && !(mask >> t->on & 1)) core_leave(t);   // it goes on where it may, from its next system call
            if (kern_cores()) core_check();
        }
        uint32_t h = t ? t->handle : (uint32_t)x[0];
        unlock();
        rt_log("SetThreadCoreMask %#x ideal %d mask %#llx%s", h, (int)x[1], (unsigned long long)x[2],
               r ? ": refused" : "");
        x[0] = r;
        return 1;
    }
    case 0x10: {   // GetCurrentProcessorNumber: its core, else the ideal one, or one it may run on
        RtThread *t = cur(imm);
        int core = t->on >= 0 ? t->on : t->core;
        if (core < 0) core = t->mask >> rt_npdm.main_core & 1 ? rt_npdm.main_core : __builtin_ctzll(t->mask);
        x[0] = (uint64_t)(uint32_t)core;
        return 1;
    }
    case 0x32:   // SetThreadActivity(w0 handle, w1 activity: 0 runs, 1 paused)
        x[0] = set_activity((uint32_t)x[0], (uint32_t)x[1]);
        return 1;
    case 0x33: {   // GetThreadContext3(x0 ThreadContext *, w1 handle)
        if (!mem_guest_readable(x[0], 0x320)) {
            x[0] = 0xE601u;   // InvalidPointer
            return 1;
        }
        x[0] = get_context((uint8_t *)(uintptr_t)x[0], (uint32_t)x[1]);
        return 1;
    }
    case 0x2F:   // GetLastThreadInfo(x0 LastThreadContext *): of the thread that ran on this core before an exception's
        x[0] = R_NO_THREAD;   // handler. No exception ever reaches the program here.
        return 1;
    case 0x36: {   // SynchronizePreemptionState: clear the interrupt flag at TLR+0x102
        RtThread *t = cur(imm);
        *(volatile uint16_t *)(t->tlr + 0x102) = 0;
        x[0] = R_OK;
        return 1;
    }
    case 0x25: {   // GetThreadId(w1 handle -> x1)
        lock();
        RtThread *t = h_get((uint32_t)x[1], O_THREAD);
        x[0] = t ? R_OK : R_BAD_HANDLE;
        if (t) x[1] = t->id;
        unlock();
        return 1;
    }
    case 0x24:   // GetProcessId(w1 handle -> x1)
        x[0] = R_OK;
        x[1] = 0x51;
        return 1;
    case 0x1A: {   // ArbitrateLock(w0 owner handle, x1 address, w2 tag)
        RtThread *t = cur(imm);
        uint64_t addr = x[1];
        uint32_t r = R_OK;
        if (addr & 3) {
            x[0] = KERN_R_INVALID_ADDRESS;
            return 1;
        }
        lock();
        if (ld32(addr) == ((uint32_t)x[0] | WAITERS_BIT)) {
            t->waddr = addr;
            t->wtag = (uint32_t)x[2];
            t->wowner = kern_cores() ? h_peek((uint32_t)x[0], O_THREAD) : NULL;
            r = block(t, W_LOCK, -1);
        }
        unlock();
        x[0] = r;
        return 1;
    }
    case 0x1B:   // ArbitrateUnlock(x0 address)
        if (x[0] & 3) {
            x[0] = KERN_R_INVALID_ADDRESS;
            return 1;
        }
        lock();
        lock_handoff(x[0]);
        unlock();
        x[0] = R_OK;
        return 1;
    case 0x1C: {   // WaitProcessWideKeyAtomic(x0 lock, x1 key, w2 tag, x3 timeout); the key is set before the lock
                   // is released (TotK kernel.c, MNG threads.c 439-446)
        RtThread *t = cur(imm);
        uint64_t addr = x[0], key = x[1];
        if (addr & 3) {
            x[0] = KERN_R_INVALID_ADDRESS;
            return 1;
        }
        (void)ld32(key);   // its page may have no memory yet: that wait must not happen while others wait for G
        lock();
        st32(key, 1);
        t->wkey = key;
        t->waddr = addr;
        t->wtag = (uint32_t)x[2];
        lock_handoff(addr);
        uint32_t r = block(t, W_CONDVAR, (int64_t)x[3]);
        unlock();
        x[0] = r;
        return 1;
    }
    case 0x1D: {   // SignalProcessWideKey(x0 key, w1 count; <= 0 all)
        uint64_t key = x[0];
        int cnt = (int)x[1], n = 0;
        lock();
        for (RtThread *w; (cnt <= 0 || n < cnt) && (w = pick(W_CONDVAR, key)); n++) lock_acquire_for(w, w->waddr, w->wtag);
        int left = 0;
        for (RtThread *w = g_wait; w && !left; w = w->next) left = w->wkind == W_CONDVAR && w->wkey == key;
        if (!left) st32(key, 0);
        unlock();
        x[0] = R_OK;
        return 1;
    }
    case 0x34: {   // WaitForAddress(x0 address, w1 type, w2 value, x3 timeout)
        RtThread *t = cur(imm);
        uint64_t addr = x[0];
        int type = (int)x[1];
        int32_t val = (int32_t)x[2];
        if ((addr & 3) || type < 0 || type > 2) {
            x[0] = addr & 3 ? KERN_R_INVALID_ADDRESS : R_INVALID_ENUM;
            return 1;
        }
        lock();
        uint32_t r, v = ld32(addr);
        int ok = type == 2 ? (int32_t)v == val : (int32_t)v < val;
        if (ok && type == 1)
            while (!cas32(addr, &v, v - 1))
                if (!((int32_t)v < val)) {
                    ok = 0;
                    break;
                }
        if (!ok) r = R_BAD_STATE;
        else {
            t->waddr = addr;
            r = block(t, W_ADDRESS, (int64_t)x[3]);
        }
        unlock();
        x[0] = r;
        return 1;
    }
    case 0x35: {   // SignalToAddress(x0 address, w1 type, w2 value, w3 count)
        uint64_t addr = x[0];
        int type = (int)x[1], cnt = (int)x[3];
        int32_t val = (int32_t)x[2];
        if ((addr & 3) || type < 0 || type > 2) {
            x[0] = addr & 3 ? KERN_R_INVALID_ADDRESS : R_INVALID_ENUM;
            return 1;
        }
        lock();
        int nw = 0;
        for (RtThread *w = g_wait; w; w = w->next) nw += w->wkind == W_ADDRESS && w->waddr == addr;
        uint32_t r = R_OK;
        if (type != 0) {
            int32_t nv = val + 1;
            if (type == 2) {
                if (cnt <= 0) nv = nw > 0 ? val - 2 : val + 1;
                else nv = nw == 0 ? val + 1 : nw <= cnt ? val - 1 : val;
            }
            uint32_t e = (uint32_t)val;
            if (!cas32(addr, &e, (uint32_t)nv)) r = R_BAD_STATE;
        }
        if (!r)
            for (int n = 0; cnt <= 0 || n < cnt; n++) {
                RtThread *w = pick(W_ADDRESS, addr);
                if (!w) break;
                wake(w, 0);
            }
        unlock();
        x[0] = r;
        return 1;
    }
    case 0x45: {   // CreateEvent(-> w1 writable, w2 readable)
        Event *e = calloc(1, sizeof *e);
        if (!e) rt_fatal("kernel: event allocation");
        e->refs = 2;
        lock();
        uint32_t hw = h_new(O_EVENT_W, e), hr = h_new(O_EVENT_R, e);
        unlock();
        x[0] = R_OK;
        x[1] = hw;
        x[2] = hr;
        return 1;
    }
    case 0x11: case 0x12: case 0x17: {   // SignalEvent(writable), ClearEvent(either end), ResetSignal(readable)
        uint32_t h = (uint32_t)x[0];
        uint32_t r = R_OK;
        lock();
        Event *e = imm == 0x11 ? h_peek(h, O_EVENT_W) : imm == 0x17 ? h_peek(h, O_EVENT_R)
                 : h_peek(h, O_EVENT_W) ? h_peek(h, O_EVENT_W) : h_peek(h, O_EVENT_R);
        if (!e) {
            r = imm == 0x17 && h_peek(h, O_THREAD) ? R_BAD_STATE : R_BAD_HANDLE;
            if (r == R_BAD_HANDLE) rt_log("kernel: event svc %#x: invalid handle %#x", imm, h);
        } else if (imm == 0x11) {
            e->signaled = 1;
            wake_sync_waiters();
        } else if (imm == 0x17 && !e->signaled) {
            r = R_BAD_STATE;
        } else {
            e->signaled = 0;
        }
        unlock();
        x[0] = r;
        return 1;
    }
    case 0x18: {   // WaitSynchronization(-> w1 index; x1 handles, w2 count, x3 timeout)
        RtThread *t = cur(imm);
        const uint32_t *hs = (const uint32_t *)(uintptr_t)x[1];
        int n = (int)x[2];
        int64_t ns = (int64_t)x[3];
        if (n < 0 || n > 64 || (!hs && n)) {
            x[0] = 0xEE01u;   // OutOfRange
            return 1;
        }
        uint64_t start = kern_now_ns();
        uint32_t r, woke = 0;
        int idx = -1;
        Waited objs[64];
        lock();
        if (!objs_hold(hs, n, objs)) {
            unlock();
            x[0] = R_BAD_HANDLE;
            x[1] = 0;
            return 1;
        }
        for (;;) {
            if (woke == R_CANCELLED) {
                t->cancel = 0;
                r = R_CANCELLED;
                break;
            }
            for (int i = 0; i < n && idx < 0; i++)
                if (obj_signaled(&objs[i])) idx = i;
            if (idx >= 0) {
                r = R_OK;
                break;
            }
            if (ns == 0) {
                r = R_TIMEOUT;
                break;
            }
            if (t->cancel) {
                t->cancel = 0;
                r = R_CANCELLED;
                break;
            }
            int64_t left = ns;
            if (ns > 0) {
                uint64_t spent = kern_now_ns() - start;
                if (spent >= (uint64_t)ns) {
                    r = R_TIMEOUT;
                    break;
                }
                left = ns - (int64_t)spent;
            }
            t->wobj = objs, t->wn = n;
            woke = block(t, W_SYNC, left);
            if (woke == R_TIMEOUT || woke == R_OK) {
                r = woke;
                if (r == R_OK) idx = t->widx;
                break;
            }
        }
        objs_drop(objs, n);
        unlock();
        x[0] = r;
        x[1] = idx >= 0 ? (uint64_t)idx : 0;
        return 1;
    }
    case 0x19: {   // CancelSynchronization(w0 thread)
        lock();
        RtThread *t = h_get((uint32_t)x[0], O_THREAD);
        if (t) {
            t->cancel = 1;
            if (t->wkind == W_SYNC) wake(t, R_CANCELLED);
        }
        unlock();
        x[0] = t ? R_OK : R_BAD_HANDLE;
        return 1;
    }
    case 0x16:   // CloseHandle(w0)
        x[0] = kern_handle_close((uint32_t)x[0]);
        return 1;
    }
    return 0;
}

// ---- handles and events for host services
uint32_t kern_handle_new(int kind, void *obj) {
    if (kind != KERN_SESSION && kind != KERN_TMEM && kind != KERN_SHMEM) rt_fatal("kern_handle_new: kind %d", kind);
    kinit();
    lock();
    uint32_t h = h_new(kind, obj);
    unlock();
    return h;
}

void *kern_handle_get(uint32_t h, int kind) {
    lock();
    void *o = h_peek(h, kind);
    unlock();
    return o;
}

uint32_t kern_shmem_new(RtShmem *s) { return kern_handle_new(KERN_SHMEM, s); }

uint32_t kern_event_new(void) {
    Event *e = calloc(1, sizeof *e);
    if (!e) rt_fatal("kernel: event allocation");
    e->refs = 1;
    kinit();
    lock();
    uint32_t hw = h_new(O_EVENT_W, e);
    unlock();
    return hw;
}

uint32_t kern_event_readable(uint32_t hw) {
    lock();
    Event *e = h_peek(hw, O_EVENT_W);
    if (!e) rt_fatal("kern_event_readable: %#x is not a writable event handle", hw);
    e->refs++;
    uint32_t hr = h_new(O_EVENT_R, e);
    unlock();
    return hr;
}

void kern_event_signal(uint32_t hw) {
    lock();
    Event *e = h_peek(hw, O_EVENT_W);
    if (!e) rt_fatal("kern_event_signal: %#x is not a writable event handle", hw);
    e->signaled = 1;
    wake_sync_waiters();
    unlock();
}

void kern_event_clear(uint32_t hw) {
    lock();
    Event *e = h_peek(hw, O_EVENT_W);
    if (e) e->signaled = 0;
    unlock();
}
