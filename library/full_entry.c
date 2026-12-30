// Library side of game_full.so (nx2j library): every lifted module, linked into one shared object that
// ps4/elf_loader.c loads into direct memory.
//
// The generated tables (<mod>_table.c) are compiled with default visibility, so <mod>_fn_addrs, <mod>_fn_ptrs and
// <mod>_fn_count are exported. ff_full_modules hands the runtime the same data as RtModule records
// (runtime/dispatch.h), ready for rt_dispatch_init. Nothing here runs guest code.
#include "dispatch.h"
#include "layout.h"

#define EXPORT __attribute__((visibility("default")))
#define DECLARE(name, NAME)                \
    extern const uint64_t name##_fn_addrs[]; \
    extern const GuestFn name##_fn_ptrs[];   \
    extern const uint64_t name##_fn_count;
MOD_LIST(DECLARE)

// Version of this interface; a runtime refuses a library with another value.
EXPORT const uint32_t ff_full_abi = 1;
EXPORT const uint32_t ff_full_module_count = MOD_COUNT;
EXPORT const char nx_game_id[] = NX_GAME_ID;   // the project it was built for; the PS4 app refuses another one's
EXPORT const char nx_lift_id[] = NX_LIFT_ID;   // the lift it was made from (lift.json); nx2j package compares it

// Fills up to `max` records in layout order and returns the number of modules in the library. Field by field, so the
// library imports no memcpy for it.
EXPORT int ff_full_modules(RtModule *out, int max) {
    int n = 0;
#define ENTRY(m, M)                                                                                   \
    if (n < max) {                                                                                    \
        out[n].name = #m, out[n].base = MOD_##M##_BASE, out[n].size = MOD_##M##_SIZE;                 \
        out[n].addrs = m##_fn_addrs, out[n].fns = m##_fn_ptrs, out[n].count = m##_fn_count;           \
    }                                                                                                 \
    ++n;
    MOD_LIST(ENTRY)
    return n;
}
