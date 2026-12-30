// For a C file with native versions of an engine's functions (engines/<engine>/native.c) or of one game's ([lift]
// native in game.toml), linked into game_full.so beside hle_native.c. Each routine carries its signature:
//
//   HLE_NATIVE(kind, "hash", words) { ... return 1; }      gets Cpu *c, as the guest function finds it
//
// tools/hle/hle_scan.py reads these lines and makes every function with that code a site; its --signature prints the
// hash and the number of words of a function. A routine leaves in memory, x0 or v0 and the callee-saved registers what
// the function leaves there, bit for bit. It may return 0 instead: the lifted function runs then, on what the routine
// left, so before it has changed anything, or with a part of the work done and the arguments moved on.
// HLE_NATIVE_AT is for a routine that uses addresses of the program's data: that hash (--signature prints it too) covers
// the code as it is and where it lies.
// HLE_FP_PLAIN(c) is what floating-point code needs to give ARM's results with plain SSE operations, as long as none
// of them is a NaN; a routine leaves every other case to the lift.
//
//   HLE_CASE(kind) { ... }      gets HleCase *t: makes a random case in t->area and the registers t->c
//
// Every kind has one. nx2j library host --check runs the lifted function and the routine on the same cases and compares
// the whole area, the registers above and what t->result says the function returns. As hle_native.c, these files are
// built freestanding: no libc, and no loop that the compiler turns into a call of it.
//
// A routine may read the program's data, but not its code: the PS4 app leaves that in the file (runtime/loader.c), and
// the first look at a part of it takes a trip to the disk. What a routine must know about a function it is given, the
// scanner finds out. test_hle.c has the code out of reach.
#pragma once
#include <smmintrin.h>

#include "cpu.h"

#define HLE_FP_PLAIN(c) (!((c)->fpcr & 0x07C00000))      // no AHP, DN, FZ and rounding to nearest

// The program's comparison functions that only subtract a u16 of their second object from the same one of the first:
// address and offset, the last address 0.
extern const uint64_t ff_hle_by_u16[][2];

enum { HLE_NOTHING, HLE_X0, HLE_V0 };
typedef struct HleCase {
    uint8_t *area;           // `size` bytes, 16-byte aligned, that end at an inaccessible page
    size_t size;
    Cpu *c;
    uint64_t (*rnd)(void);
    int result;              // HLE_*: what the function returns
    GuestFn callee;          // stands in for the guest function at `area`, when the case passes its address to be called
} HleCase;
typedef struct HleCaseEntry {
    const char *kind;
    void (*make)(HleCase *t);
    int (*native)(Cpu *c);
} HleCaseEntry;

static inline uint32_t hle_bits(float v) {
    uint32_t bits;
    __builtin_memcpy(&bits, &v, 4);
    return bits;
}
static inline float hle_s(const Cpu *c, int n) {               // Sn
    float v;
    __builtin_memcpy(&v, &c->v[n], 4);
    return v;
}
static inline void hle_set_s(Cpu *c, int n, float v) {
    c->v[n] = hle_bits(v);
}

#ifdef HLE_TEST               // the cases alone; the routines are the library's
#define HLE_NATIVE(kind, hash, words) static __attribute__((unused)) int native_##kind(Cpu *c)
#define HLE_CASE(kind)                                                                                           \
    int ff_hle_##kind(Cpu *c);                                                                                   \
    static void case_##kind(HleCase *t);                                                                         \
    static const HleCaseEntry entry_##kind __attribute__((used, section("hle_cases"))) =                          \
        {#kind, case_##kind, ff_hle_##kind};                                                                     \
    static void case_##kind(HleCase *t)
#else
#define HLE_NATIVE(kind, hash, words)                                                                            \
    __attribute__((visibility("hidden"))) int ff_hle_##kind(Cpu *c);                                             \
    int ff_hle_##kind(Cpu *c)
#define HLE_CASE(kind) static inline __attribute__((unused)) void case_##kind(HleCase *t)
#endif
#define HLE_NATIVE_AT HLE_NATIVE
