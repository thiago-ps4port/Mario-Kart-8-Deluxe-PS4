// The repairs of one game's own code. A project names a C file in game.toml ([boot] fixes); the profile header carries it
// as NX_BOOT_FIXES and it is compiled here, so that the runtime itself names no game's function. The file defines
//
//     void fixes_install(void) { ... }
//
// which runs once, after the modules are loaded and before any of their code: settings, modules and lifted functions
// are there. fix_function below puts a function of the file in the place of one of the program's.
#include <stdio.h>
#include <string.h>

#include "cpu.h"
#include "dispatch.h"
#include "rt.h"
#include "settings.h"

#ifdef NX_BOOT_FIXES
// The program's function at this offset in the module becomes `fn`, wherever it is called through a pointer or from
// another module. Returns the program's own for `fn` to call; NULL, and nothing is changed, when the module does not have
// these instructions there: it is another version of the game.
static GuestFn fix_function(const char *module, uint64_t offset, const uint32_t *code, size_t bytes, GuestFn fn) {
    for (int i = 0; ldr_module(i); i++) {
        if (strcmp(ldr_module(i)->name, module)) continue;
        const uint64_t at = ldr_module(i)->base + offset;
        if (!mem_guest_readable(at, bytes) || memcmp((const void *)(uintptr_t)at, code, bytes)) return NULL;
        GuestFn own = rt_dispatch_lookup(at);
        return own && rt_dispatch_reroute(at, fn) ? own : NULL;
    }
    return NULL;
}

#include NX_BOOT_FIXES
#else
void fixes_install(void) {}
#endif
