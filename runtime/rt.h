// Interface of the runtime: the lifted program (every module of its ExeFS, lifted whole) runs on a host that answers
// SVCs and IPC like Horizon. Adapted from TotK Recomp runtime/host.h (MIT), cut down to the SVC/IPC boundary: no nn::
// overrides, graphics, audio or UI. What is particular to one program comes from its project (profile.h) and its own
// main.npdm and control.nacp (npdm.h).
//
// Guest addresses are host addresses (cpu.h). Fixed parts of the guest address map, all in [2^36, 2^39) so the PS4
// can reserve them too:
//   stack region   RT_STACK_BASE   thread stacks moved there by MapMemory (svc 0x04)
//   heap           RT_HEAP_BASE    SetHeapSize (svc 0x01)
//   alias region   RT_ALIAS_BASE   MapPhysicalMemory (svc 0x2C)
//   modules        layout.h MOD_<X>_BASE, from 0x70_0000_0000
//   kernel region  RT_KERNEL_BASE  TLR, TLS, host objects the guest reads (mem_kernel_alloc)
//   host functions RT_HOSTFN_BASE  synthetic addresses of host functions, never accessible
// The rest of the ASLR region is free: shared memory and other maps the SDK places go there (mem_map_dynamic).
#pragma once
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "dispatch.h"
#include "npdm.h"
#include "platform.h"
#include "profile.h"

// ---- logging
void rt_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));    // "[rt] <msg>\n"
void rt_logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   // raw
void rt_vlogf(const char *fmt, va_list ap);
void rt_log_raw(const char *p, size_t n);
enum { RT_TRACE_SVC = 1, RT_TRACE_IPC = 2, RT_TRACE_FS = 4, RT_TRACE_THREAD = 8, RT_TRACE_MEM = 16 };
extern unsigned rt_trace;   // FF_TRACE=svc,ipc,fs,thread,mem (or all)
__attribute__((noreturn, format(printf, 1, 2))) void rt_fatal(const char *fmt, ...);   // logs, backtrace, exit
#define RT_RESULT(module, desc) ((uint32_t)(module) | ((uint32_t)(desc) << 9))

// The folder the runtime writes to: saves, settings, diagnostics.
#ifdef FF_PS4
#define RT_USER_DIR NX_USER_DIR
#else
#define RT_USER_DIR NX_HOST_USER_DIR
#endif

// ---- guest address map
#define RT_ADDRESS_LIMIT (1ull << 39)
#define RT_ASLR_BASE 0x1000000000ull
#define RT_ASLR_END 0x7f00000000ull
#define RT_STACK_BASE 0x1000000000ull
#define RT_STACK_SIZE 0x80000000ull          // Horizon's stack region size for 39-bit processes
#define RT_HEAP_BASE 0x1100000000ull
#define RT_HEAP_SIZE 0x180000000ull          // heap region (6 GiB); the pool caps what SetHeapSize grants
#define RT_ALIAS_BASE 0x1400000000ull
#define RT_ALIAS_SIZE 0x1000000000ull        // 64 GiB
#define RT_KERNEL_BASE 0x7010000000ull
#define RT_KERNEL_SIZE 0x10000000ull
#define RT_HOSTFN_BASE 0x7020000000ull
#define RT_HOSTFN_SIZE 0x100000ull

// ---- AAPCS64 argument access for host functions
static inline uint64_t arg_x(const Cpu *c, int i) { return i < 8 ? c->x[i] : LD64(c->sp + 8 * (uint64_t)(i - 8)); }
static inline void ret_x(Cpu *c, uint64_t v) { c->x[0] = v; }

// ---- host functions (hostfn.c)
// A host function is a GuestFn at a synthetic address RT_HOSTFN_BASE + 16*i; it runs on the calling guest thread and
// returns to the guest BL site with a C return.
uint64_t hostfn_register(const char *name, GuestFn fn);
// For a function that the program calls thousands of times a frame. turn: fn between kern_turn_in and kern_turn_out, the
// one to run when the threads of a core take turns.
uint64_t hostfn_register_direct(const char *name, GuestFn fn, GuestFn turn);
const char *hostfn_name(uint64_t addr);
void hostfn_seal(void);                                     // builds the dispatch table; idempotent
uint64_t rt_call(Cpu *c, uint64_t fn, int n, ...);          // host -> guest, n <= 8 uint64_t arguments; returns x0
#define RT_RET_HOST 0x70200ff000ull

// ---- guest memory (memory.c)
typedef struct { uint64_t base, size; } RtRange;
typedef struct { uint64_t base, size; uint32_t state, attr, perm, ipc, device, pad; } RtMemoryInfo;   // Horizon layout
enum { ST_FREE = 0, ST_IO = 1, ST_STATIC = 2, ST_CODE = 3, ST_CODEDATA = 4, ST_NORMAL = 5, ST_SHARED = 6,
       ST_ALIAS = 7, ST_STACK = 0xB, ST_THREADLOCAL = 0xC, ST_TRANSFERED = 0xD, ST_INACCESSIBLE = 0x10 };
enum { PERM_NONE = 0, PERM_R = 1, PERM_RW = 3, PERM_RX = 5 };
void mem_init(void);
uint32_t mem_set_heap_size(uint64_t size, uint64_t *addr);                      // 0x01
uint32_t mem_set_permission(uint64_t a, uint64_t n, uint32_t perm);             // 0x02
uint32_t mem_set_attribute(uint64_t a, uint64_t n, uint32_t mask, uint32_t at); // 0x03
void mem_transfer_lock(uint64_t a, uint64_t n, uint32_t perm, int on);          // 0x15: what QueryMemory shows of it
uint32_t mem_map(uint64_t dst, uint64_t src, uint64_t n);                       // 0x04
uint32_t mem_unmap(uint64_t dst, uint64_t src, uint64_t n);                     // 0x05
uint32_t mem_query(uint64_t a, RtMemoryInfo *out);                              // 0x06
uint32_t mem_map_physical(uint64_t a, uint64_t n);                              // 0x2C
uint32_t mem_unmap_physical(uint64_t a, uint64_t n);                            // 0x2D
// Maps of objects the SDK places in the free part of the ASLR region (shared memory, transfer memory): committed RW,
// zeroed, reported with state/perm by QueryMemory. 0 or a Horizon result.
uint32_t mem_map_dynamic(uint64_t a, uint64_t n, uint32_t state, uint32_t perm);
uint32_t mem_unmap_dynamic(uint64_t a, uint64_t n);
int mem_info(uint32_t id, uint64_t *out);                   // GetInfo memory ids; 0 if not a memory id
void *mem_kernel_alloc(uint64_t size, uint64_t align);      // zeroed, guest-visible, in the kernel region
void mem_kernel_free(void *p, uint64_t size);
int mem_guest_readable(uint64_t a, uint64_t n);
// Guest memory handed to another mapping at the same address and back (vk_backend.c placed pools; platform.h
// plat_guest_rebind): rebind calls map(ctx) to map over [a, a+n) (a, n multiples of the platform page) and gives the
// runtime's own backing back, 1 on success; unbind calls unmap(ctx) and backs the range again with its bytes kept.
#define RT_HAVE_MEM_GUEST_REBIND 1
int mem_guest_rebind(uint64_t a, uint64_t n, int (*map)(void *), void *ctx);
void mem_guest_unbind(uint64_t a, uint64_t n, void (*unmap)(void *), void *ctx);
void mem_main_stack(uint64_t size, uint64_t *base);          // commits the main thread stack (top of the stack region)

// ---- modules (loader.c)
typedef struct {
    const char *name;
    uint64_t base, size, text_end, data_off;                 // text_end, data_off: offsets from base
    uint64_t init, init_array, init_array_size;              // absolute guest addresses; size in bytes
    uint64_t dynsym, dynstr, nsyms;                          // absolute guest addresses of the dynamic symbol table
} RtLoaded;
void ldr_load(const char *image_dir, const char *exefs_dir);
int ldr_count(void);
const RtLoaded *ldr_module(int i);                          // in layout order: main, subsdk0..9, sdk
uint64_t ldr_symbol(const char *name);                      // exported definition, 0 if none
const char *ldr_describe(uint64_t a, char *buf, int n);     // "main+0x1234 (sym+0x10)", "host <name>", or the address

// ---- kernel (kernel.c)
typedef struct RtThread RtThread;
Cpu *kern_cpu(void);                                        // the calling guest thread's Cpu, NULL on host threads
void kern_run_on_guest_main(void (*fn)(Cpu *c));            // starts the guest main thread, runs fn there, joins
uint32_t kern_main_thread(Cpu **cpu);                       // on the guest main thread: its handle and Cpu
void kern_main_stack(uint64_t *base, uint64_t *size);
int kern_svc(Cpu *c, uint32_t imm);                         // thread/sync SVCs; 1 if handled
void kern_svc_enter(uint64_t pc);                           // around every SVC: where a paused thread stops
void kern_svc_leave(void);
int kern_cores(void);                                       // 1: the threads of a guest core take turns ([boot] cores)
void kern_core_check(Cpu *c);                               // before guest code goes on after a host function
void kern_core_call(Cpu *c, GuestFn f);                     // runs a host function for the guest: the two below
typedef struct KernTurn { int st, in_host; } KernTurn;      // the start of c->thread (kernel.c RtThread)
#define KERN_HAS_CORE 2                                     // st from here on: it may run guest code
static inline KernTurn *kern_turn_in(const Cpu *c) {
    KernTurn *t = (KernTurn *)c->thread;
    if (t) __atomic_store_n(&t->in_host, t->in_host + 1, __ATOMIC_RELAXED);
    return t;
}
static inline void kern_turn_out(Cpu *c, KernTurn *t) {     // it may have waited, which gave the core away
    if (!t) return;
    __atomic_store_n(&t->in_host, t->in_host - 1, __ATOMIC_RELAXED);
    if (__builtin_expect(__atomic_load_n(&t->st, __ATOMIC_RELAXED) < KERN_HAS_CORE, 0)) kern_core_check(c);
}
void kern_core_free(void);                                  // the calling guest thread needs no core from now on
int kern_cores_text(char *buf, size_t n);                   // for the log: what the cores did since the last call
uint64_t kern_now_ns(void);
uint64_t kern_threads_created(void);
// The RomFS (fs.c): the game's reads (their time as the game's threads see it), and the disk's.
typedef struct { uint64_t reads, bytes, ns, disk, disk_bytes, disk_ns; } FsStats;
void fs_romfs_stats(FsStats *s);
int fs_add_ons(uint32_t *index, int max);                  // the add-on content that is there (fs.c)
// Another content for a file of the RomFS, in pieces: `size` bytes in memory that stays, or of the old file from `from`
typedef struct { const uint8_t *bytes; uint64_t from, size; } RomPiece;
int fs_rom_replace(const char *path, uint64_t old, uint64_t sum, const RomPiece *pieces, uint32_t n, uint64_t size, int tied);
// The game's button pictures (buttons.c): fs.c calls the first while it loads the RomFS.
void buttons_serve(void);
int buttons_there(void);                                    // the package has PS4 buttons for this game
// fs.c's RomFS cache: its size, giving memory back (the bytes free now) and taking a part again when there is room.
uint64_t fs_cache_bytes(void);
uint64_t fs_cache_give(uint64_t want);
int fs_cache_grow(void);
void fs_cache_text(char *buf, size_t n);
typedef struct { uint64_t id, wait_ns, born_ns, cpu_ns; int prio, core, is_main; } KernThreadTime;
uint64_t kern_thread_id(void);                              // the calling guest thread's id, 0 on host threads
// What the calling guest thread spent its time on so far, in ns: waits for its core, for locks, on condition variables,
// addresses and objects, and the CPU's (0 without a clock for that).
typedef struct { uint64_t wait[5], cpu; } KernSpent;
void kern_spent(KernSpent *s);
int kern_thread_times(KernThreadTime *out, int max);        // live guest threads: time blocked, CPU time (last sample)
void kern_cpu_sample(void);                                 // the calling guest thread samples its CPU time (each SVC)
void kern_cpu_sample_svc(void);                             // the same at an SVC, at most every half a millisecond
uint64_t kern_long_wait(uint64_t id, char *buf, size_t size);   // its longest wait since kern_long_waits_reset (ns), as text
void kern_long_waits_reset(void);
int kern_cpu_clock(void);                                   // 1 when thread CPU times are read, -1 not available, 0 not yet
void kern_backtrace(const Cpu *c);
void kern_stack_note(const Cpu *c);                         // one log line when the thread is not on its own stack
#define RT_STACK_LIMIT "longjmp and fibres do not work in lifted code (docs/DESIGN.md, Limits)"
// Kernel objects for services (ipc.c, services): sessions, transfer memory, events, shared memory.
enum { KERN_SESSION = 4, KERN_TMEM = 5, KERN_SHMEM = 6 };
uint32_t kern_handle_new(int kind, void *obj);
void *kern_handle_get(uint32_t h, int kind);
uint32_t kern_handle_close(uint32_t h);                    // CloseHandle: 0 or a result
uint32_t kern_event_new(void);                              // writable end
uint32_t kern_event_readable(uint32_t writable);            // a new handle to the readable end
void kern_event_signal(uint32_t writable);
void kern_event_clear(uint32_t writable);
#define KERN_R_TIMEOUT 0xEA01u
#define KERN_R_CANCELLED 0xEC01u
#define KERN_R_BAD_HANDLE 0xE401u
#define KERN_R_INVALID_STATE_MEM 0xD401u
#define KERN_R_OUT_OF_RESOURCE 0xCE01u
#define KERN_R_INVALID_ADDRESS 0xCC01u
#define KERN_R_INVALID_SIZE 0xCA01u
#define KERN_R_INVALID_REGION 0xDC01u
#define KERN_R_LIMIT_REACHED 0x10801u
#define KERN_R_BAD_STATE 0xFA01u
#define KERN_R_INVALID_NEW_PERM 0xD801u
// Shared memory owned by a host service (time, hid): contents live in `staging` until the guest maps it; after the
// map the host writes the guest copy (kern_shmem_ptr).
// lock (may be NULL): held while the contents move between the two, for a host thread that writes them all the time.
// Such a writer takes kern_shmem_ptr with the lock held.
// fill (may be NULL): writes the contents into the map instead, for memory that never changes; there is no staging then.
typedef struct RtShmem {
    uint64_t size;
    uint8_t *staging;
    uint64_t mapped;
    const char *name;
    PlatMutex *lock;
    void (*fill)(uint8_t *to);
} RtShmem;
uint32_t kern_shmem_new(RtShmem *s);                        // a handle to it (copy-handle transfer)
static inline uint8_t *kern_shmem_ptr(RtShmem *s) {
    uint64_t m = __atomic_load_n(&s->mapped, __ATOMIC_ACQUIRE);
    return m ? (uint8_t *)(uintptr_t)m : s->staging;
}

// ---- sound (services_audio.c)
int audio_text(char *buf, size_t n);                        // for the log, since the last call; 0: nothing played

// ---- IPC (ipc.c)
int ipc_svc(Cpu *c, uint32_t imm);                          // 0x1F, 0x21, 0x22, 0x23, 0x15; 1 if handled
void ipc_handle_closed(int kind, void *obj);
typedef struct { uint64_t addr, size; uint32_t perm; } IpcTransferMemory;

// ---- boot (boot.c, main.c)
typedef struct {
    const char *images;     // directory with the relocated module images
    const char *exefs;      // ExeFS directory (main.npdm and the NSO headers)
    const char *control;    // directory of control.nacp; NULL: looked for beside and in the ExeFS (npdm.c)
    const char *romfs;      // RomFS index directory (romfs_index.bin); "" or no index there: the program has no RomFS
    const char *romfs_root; // the extracted RomFS tree the index points into
    const char *dlc;        // directory of the add-on content, <content ID>.romfs for each; NULL or not there: none
    const char *save;       // save data directory
    double seconds;         // stop after this long (0: run until the game exits or a fatal error)
} RtConfig;
const RtConfig *rt_config(void);
void rt_boot(void);
void rt_note_start(const char *what);                       // the program's own code starts: nnMain, or its entry
uint64_t rt_svc_count(void);
