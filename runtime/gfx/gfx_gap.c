// Gaps of the graphics layer, counted and logged (gfx_gap.h).
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../profile.h"
#include "gfx_gap.h"
#include "host.h"

#define SHOWN 3        // log lines of a kind
#define LOOKED 1000    // uses of a kind after which no more different ones are looked for

_Thread_local const GfxShader *gfx_gap_shaders[2];

static const char *const names[GAP_COUNT] = {
#define X(id, text) text,
    GFX_GAPS(X)
#undef X
};
static uint64_t counts[GAP_COUNT], logged_total;
static char shown[GAP_COUNT][SHOWN][200];
static PlatMutex lock = PLAT_MUTEX_INIT;

static int strict(void) {
    static int on = -1;
    int v = __atomic_load_n(&on, __ATOMIC_RELAXED);
    if (v < 0) {
        const char *e = env_set("FF_GFX_STRICT");
        v = e ? strcmp(e, "0") != 0 : NX_GFX_STRICT;
        __atomic_store_n(&on, v, __ATOMIC_RELAXED);
    }
    return v;
}

static const char *shader_text(char *o, size_t n) {
    *o = 0;
    size_t at = 0;
    for (int i = 0; i < 2; i++) {
        if (!gfx_gap_shaders[i]) continue;
        at += (size_t)snprintf(o + at, n - at, "%s", i && at ? " / " : ", shaders ");
        const uint8_t *k = gfx_shader_key(gfx_gap_shaders[i]);
        for (int j = 0; j < 8; j++) at += (size_t)snprintf(o + at, n - at, "%02x", k[j]);
    }
    return o;
}

void gfx_gap(enum GfxGap kind, const char *detail, ...) {
    uint64_t n = __atomic_add_fetch(&counts[kind], 1, __ATOMIC_RELAXED);
    if (n > LOOKED) return;
    char text[sizeof shown[0][0]], sh[64];
    va_list ap;
    va_start(ap, detail);
    vsnprintf(text, sizeof text, detail, ap);
    va_end(ap);
    plat_mutex_lock(&lock);
    int i = 0;
    while (i < SHOWN && shown[kind][i][0] && strcmp(shown[kind][i], text)) i++;
    int fresh = i < SHOWN && !shown[kind][i][0];
    if (fresh) memcpy(shown[kind][i], text, sizeof text);
    plat_mutex_unlock(&lock);
    if (strict()) rt_fatal("gfx: gap, %s: %s%s (NX2J_GFX_STRICT)", names[kind], text, shader_text(sh, sizeof sh));
    if (fresh) rt_log("gfx: gap, %s: %s%s", names[kind], text, shader_text(sh, sizeof sh));
}

void gfx_gap_count(enum GfxGap kind) { __atomic_add_fetch(&counts[kind], 1, __ATOMIC_RELAXED); }

void gfx_gap_totals(void) {
    char line[1024];
    size_t at = 0;
    uint64_t total = 0;
    for (int i = 0; i < GAP_COUNT; i++) {
        uint64_t n = __atomic_load_n(&counts[i], __ATOMIC_RELAXED);
        if (!n) continue;
        total += n;
        if (at < sizeof line)
            at += (size_t)snprintf(line + at, sizeof line - at, "%s%s %llu", at ? ", " : "", names[i], (unsigned long long)n);
    }
    if (total && __atomic_exchange_n(&logged_total, total, __ATOMIC_RELAXED) != total)
        rt_log("gfx: gaps so far (what the picture lacks): %s", line);
}
