// What the NVN front end (nvn_api_*.c, nvn_ext.c, nvn_tex.c, nvn_procs.c, gfx_null.c) uses of the runtime: ../rt.h, the
// register access of a host function's arguments and a few short names.
#pragma once
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../rt.h"

// ---- argument access (rt.h has arg_x and ret_x)
static inline void *arg_p(const Cpu *c, int i) { return (void *)(uintptr_t)arg_x(c, i); }
static inline float arg_s(const Cpu *c, int i) { uint32_t b = (uint32_t)c->v[i]; float f; memcpy(&f, &b, 4); return f; }
static inline void ret_s(Cpu *c, float f) { uint32_t b; memcpy(&b, &f, 4); c->v[0] = b; }

#define RT_TRACE_GFX 0x100u                                // rt_trace bit of FF_TRACE=gfx (gfx_compat.c)
uint64_t rt_ticks(void);                                   // 19.2 MHz ticks (GetSystemTick's base)
static inline const char *env_set(const char *name) { const char *v = plat_getenv(name); return v && *v ? v : NULL; }

// ---- platform.h has the rest
#define PLAT_MUTEX_INIT {{0}}                              // glibc: zeroed pthread_mutex_t is PTHREAD_MUTEX_INITIALIZER
static inline void plat_mutex_lock_shared(PlatMutex *m) { plat_mutex_lock(m); }
static inline void plat_mutex_unlock_shared(PlatMutex *m) { plat_mutex_unlock(m); }
static inline uint64_t plat_now_ms(void) { return plat_now_ns() / 1000000u; }
static inline void plat_sleep_ms(uint32_t ms) { plat_sleep_ns((uint64_t)ms * 1000000u); }
