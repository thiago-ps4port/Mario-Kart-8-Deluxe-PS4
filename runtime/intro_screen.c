// The intro's screen (intro.h) where there is none: a clock of 60 refreshes a second, so that the intro takes the same
// time and course as on the console. FF_INTRO_DUMP=n writes every n-th picture as intro_<number>.ppm into
// FF_GFX_DUMP_DIR. Weak: the PS4 build with graphics has gfx/platform/intro_screen_ps4.c instead, and the one without
// leaves the intro out.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "intro.h"
#include "rt.h"

#define WEAK __attribute__((weak))

static uint64_t g_began;
__attribute__((constructor)) static void began(void) { g_began = plat_now_ns(); }
WEAK uint64_t intro_process_ns(void) { return plat_now_ns() - g_began; }

#ifdef FF_PS4
WEAK int intro_screen_open(IntroScreen *s) { (void)s; return 0; }
WEAK int intro_screen_flip(int buffer, int64_t n) { (void)buffer, (void)n; return 0; }
WEAK int64_t intro_screen_shown(uint64_t *when) { *when = 0; return 0; }
WEAK int intro_screen_close(void) { return 1; }
WEAK void *intro_memory(uint64_t *n) { (void)n; return NULL; }
WEAK void intro_memory_free(void *p, uint64_t n) { (void)p, (void)n; }
#else
#include <sys/mman.h>

enum { W = 1920, H = 1080 };
#define REFRESH_NS 16666667ull
static struct {
    uint32_t *px;
    uint64_t t0, refresh[8];         // of a flip: at which refresh it comes
    int64_t n;
    int every;
} D;

WEAK int intro_screen_open(IntroScreen *s) {
    const char *every = plat_getenv("FF_INTRO_DUMP");
    D.px = plat_alloc_pages((uint64_t)INTRO_BUFFERS * W * H * 4);
    D.every = every ? atoi(every) : 0;
    D.t0 = plat_now_ns();
    s->w = s->pitch = W, s->h = H;
    for (int i = 0; i < INTRO_BUFFERS; i++) s->px[i] = D.px + (uint64_t)i * W * H;
    return D.px != NULL;
}

WEAK int intro_screen_flip(int buffer, int64_t n) {
    const uint64_t next = (plat_now_ns() - D.t0) / REFRESH_NS + 1, after = n > 1 ? D.refresh[(n - 1) & 7] + 1 : 0;
    D.refresh[n & 7] = next > after ? next : after;
    D.n = n;
    const char *folder = plat_getenv("FF_GFX_DUMP_DIR");
    if (D.every > 0 && (n - 2) % D.every == 0) {   // (flip 1 is black, for the film to begin with)
        static uint8_t rgb[W * H * 3];
        const uint32_t *px = D.px + (uint64_t)buffer * W * H;
        for (int i = 0; i < 3 * W * H; i++) rgb[i] = (uint8_t)(px[i / 3] >> (16 - 8 * (i % 3)));
        char path[600];
        snprintf(path, sizeof path, "%s/intro_%04d.ppm", folder && *folder ? folder : ".", (int)n - 2);
        FILE *f = fopen(path, "wb");
        if (f) fprintf(f, "P6\n%d %d\n255\n", W, H), fwrite(rgb, 1, sizeof rgb, f), fclose(f);
    }
    return 1;
}

WEAK int64_t intro_screen_shown(uint64_t *when) {
    const uint64_t now = (plat_now_ns() - D.t0) / REFRESH_NS;
    int64_t n = D.n;
    while (n > 0 && n > D.n - 8 && D.refresh[n & 7] > now) n--;
    *when = D.t0 + D.refresh[n & 7] * REFRESH_NS;
    return n;
}

WEAK int intro_screen_close(void) {
    munmap(D.px, (uint64_t)INTRO_BUFFERS * W * H * 4);
    return 1;
}
WEAK void *intro_memory(uint64_t *n) { return plat_alloc_pages(*n); }
WEAK void intro_memory_free(void *p, uint64_t n) { munmap(p, n); }
#endif
