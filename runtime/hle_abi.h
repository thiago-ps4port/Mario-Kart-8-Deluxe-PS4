// Interface between the game library's native sites (library/hle, tools/hle/hle_scan.py) and the runtime that
// switches them (hle_ctl.c). Plain C, no runtime types, so the eboot and game_full.so agree on it
// without sharing headers beyond this one.
//
// A site is a guest function start that the library can leave early (library/full_prelude.h FN_ENTER):
//   FF_HLE_NATIVE  the function's kind (hle_kinds.h) runs as native x86-64 code (hle_native.c) instead of its lift
//   FF_HLE_PLT     a PLT stub calls its target's lift directly instead of loading the GOT and going through rt_dispatch
// Each site has one byte in `on` (the library's ff_hle_site_on[]): 0 runs the lift as before. The library starts with
// the native sites on and the PLT sites off; the runtime turns a PLT site on only when the dispatch table still sends
// its target to the lifted function the site would call (a target the runtime reroutes, such as a boot.c hook, keeps
// its stub on rt_dispatch). The bytes may change at any time (the quick menu): a site reads its byte on every entry.
#pragma once
#include <stdint.h>

#define FF_HLE_ABI 1
enum { FF_HLE_NATIVE = 0, FF_HLE_PLT = 1 };

typedef struct FfHleSite {
    uint64_t addr;          // guest address of the function (site)
    uint64_t got;           // FF_HLE_PLT: the GOT slot the stub reads; 0 otherwise
    uint64_t target;        // FF_HLE_PLT: the guest function the GOT slot holds; 0 otherwise
    const void *lifted;     // FF_HLE_PLT: host address of the target's lift; FF_HLE_NATIVE: the site's own lift
    uint8_t type;           // FF_HLE_NATIVE or FF_HLE_PLT
    uint8_t kind;           // FF_HLE_NATIVE: index in FF_HLE_KINDS (hle_kinds.h)
    uint8_t pad[6];
} FfHleSite;

// Exported by game_full.so (default visibility): the sites, their count and the switch bytes; NULL when the library
// has none. `abi` receives FF_HLE_ABI.
typedef const FfHleSite *(*FfHleSitesFn)(uint32_t *count, volatile uint8_t **on, uint32_t *abi);
#define FF_HLE_SITES_SYMBOL "ff_full_hle_sites"
// Name of kind k (hle_kinds.h), for the log.
typedef const char *(*FfHleKindNameFn)(uint32_t kind);
#define FF_HLE_KIND_NAME_SYMBOL "ff_full_hle_kind_name"

// The functions indirect branches went to. Every indirect branch of the lifted code (blr, br, ret through the dispatch
// table) goes to the library's ff_dispatch (hle_native.c), which finds the function in `kept` or calls the runtime's
// rt_dispatch; that puts it there. One word a function, read and written whole: above, its number, (pc - lo) >> 2 (as a
// rotate, so that a misaligned pc matches none); below, its host address - anchor. Its place is the number modulo
// FF_DISPATCH_KEPT. lo lies before the first function, so that no number is 0 and cleared memory matches none.
#define FF_DISPATCH_KEPT 4096
typedef struct FfDispatch {
    uint64_t lo;
    uintptr_t anchor;
    uint64_t kept[FF_DISPATCH_KEPT];
} FfDispatch;
// Exported by game_full.so: where the runtime writes it (dispatch.c rt_dispatch_keep).
typedef FfDispatch *(*FfDispatchFn)(void);
#define FF_DISPATCH_SYMBOL "ff_full_dispatch"
