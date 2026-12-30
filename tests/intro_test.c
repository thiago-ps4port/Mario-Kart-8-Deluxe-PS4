// The intro (runtime/intro.c) with the PS4's screen and sound (gfx/platform/intro_screen_ps4.c, host_audio_ps4.c) on
// devices made here: a VideoOut of 59.94 refreshes a second that flips what waits, and an audio port that takes grains at
// 48 kHz. tests/test_intro.py builds it, makes the films and judges what it prints: when each picture came, and when each
// sound was heard.
//   intro_test <film> [key=value ...]
//     press=B@800+1200     a button of the controller, from and for how long (ms after the start)
//     by=n                 ... of controller n, 1 to 4
//     hid=ms               when the program's controller thread begins
//     program=ms           when the program has its first picture; its sound comes 100 ms before
//     fail=video|register|memory|audio|stuck     what does not work; stuck: the screen, from 0.7 s to 4 s
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "intro.h"
#include "rt.h"

enum { SLOTS = 16, W = 1920, H = 1080, GRAIN = 256 };
#define REFRESH_NS 16683333ull
static uint64_t g_t0;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER, g_log = PTHREAD_MUTEX_INITIALIZER;
static const char *g_fail = "";

static double since(uint64_t t) { return ((double)t - (double)g_t0) / 1e6; }
static int fails(const char *what) { return !strcmp(g_fail, what); }
static void say(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    pthread_mutex_lock(&g_log);
    vprintf(fmt, ap);
    putchar('\n');
    pthread_mutex_unlock(&g_log);
    va_end(ap);
}
void rt_log(const char *fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    say("log %.1f %s", since(plat_now_ns()), line);
}

// ---- libkernel
static int64_t g_direct;     // bytes taken
size_t sceKernelGetDirectMemorySize(void) { return 4608ull << 20; }
int sceKernelAllocateDirectMemory(off_t start, off_t end, size_t len, size_t align, int type, off_t *phys) {
    (void)type;
    if (fails("memory") || end - start < (off_t)len || start % (off_t)align || len % align) return -1;
    *phys = start;
    __atomic_fetch_add(&g_direct, (int64_t)len, __ATOMIC_RELAXED);
    return 0;
}
int sceKernelReleaseDirectMemory(off_t start, size_t len) {
    (void)start;
    __atomic_fetch_sub(&g_direct, (int64_t)len, __ATOMIC_RELAXED);
    return 0;
}
int sceKernelMapDirectMemory(void **addr, size_t len, int prot, int flags, off_t phys, size_t align) {
    (void)prot, (void)flags, (void)phys, (void)align;
    *addr = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memset(*addr, 0xEE, len);                          // (it is not cleared there either)
    return *addr == MAP_FAILED ? -1 : 0;
}
int sceKernelMunmap(void *addr, size_t len) { return munmap(addr, len); }
uint64_t sceKernelGetProcessTime(void) { return (plat_now_ns() - g_t0) / 1000; }
typedef struct pthread *ScePthread;
ScePthread scePthreadSelf(void) { return NULL; }
int32_t scePthreadSetprio(ScePthread thread, int prio) { (void)thread; return prio > 255 && prio < 700 ? 0 : -1; }

// ---- libSceVideoOut
typedef struct {
    uint64_t count, process_us, tsc;
    int64_t argument;
    uint64_t submit_tsc, reserved;
    int32_t gpu_pending, pending, buffer;
    uint32_t reserved1;
} FlipStatus;
static struct {
    uint32_t *px[SLOTS];
    int set[SLOTS], sets, waits, splash;
    struct { int buffer; int64_t argument; } wait[SLOTS];
    FlipStatus now;
} V = {.now = {.argument = -1, .buffer = -1}};

int ps4kit_video_handle(void) { return fails("video") ? -1 : 7; }
void sceVideoOutSetBufferAttribute(void *a, uint32_t format, uint32_t tiling, uint32_t aspect, uint32_t w, uint32_t h,
                                   uint32_t pitch) {
    if (format != 0x80000000u || tiling != 1 || aspect || w != W || h != H || pitch != W) say("bad attribute");
    memset(a, 1, 40);
}
int sceVideoOutRegisterBuffers(int video, int start, void *const *addresses, int count, const void *attribute) {
    (void)attribute;
    if (fails("register") || video != 7) return -1;
    pthread_mutex_lock(&g_lock);
    V.sets++;
    for (int i = 0; i < count; i++) {
        if (V.set[start + i]) say("bad slot %d is taken", start + i);
        V.px[start + i] = addresses[i], V.set[start + i] = V.sets;
    }
    pthread_mutex_unlock(&g_lock);
    return V.sets;
}
int sceVideoOutUnregisterBuffers(int video, int set) {
    int busy = 0;
    (void)video;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < V.waits; i++) busy |= V.set[V.wait[i].buffer] == set;
    busy |= V.now.buffer >= 0 && V.set[V.now.buffer] == set;
    for (int i = 0; i < SLOTS && !busy; i++) if (V.set[i] == set) V.set[i] = 0;
    pthread_mutex_unlock(&g_lock);
    if (!busy) say("given back %.1f", since(plat_now_ns()));
    return busy ? -1 : 0;
}
int sceVideoOutSubmitFlip(int video, int buffer, unsigned mode, int64_t argument) {
    int r = -1;
    pthread_mutex_lock(&g_lock);
    if (video == 7 && mode == 1 && V.set[buffer] && V.waits < SLOTS)
        V.wait[V.waits].buffer = buffer, V.wait[V.waits++].argument = argument, r = 0;
    V.now.pending = V.waits;
    pthread_mutex_unlock(&g_lock);
    return r;
}
int sceVideoOutGetFlipStatus(int video, FlipStatus *status) {
    (void)video;
    pthread_mutex_lock(&g_lock);
    *status = V.now;
    pthread_mutex_unlock(&g_lock);
    return 0;
}
int sceSystemServiceHideSplashScreen(void) { V.splash++; return 0; }

// What stands on the screen, once when it comes and once before the next: it must not change meanwhile.
static uint32_t glance(const uint32_t *px) {
    return px[H / 2 * W + W / 2] ^ px[(H / 2 + 8) * W + W / 2 - 24] << 1 ^ px[0] << 2;
}
static void *display(void *arg) {
    (void)arg;
    uint32_t came = 0;
    for (uint64_t k = 1;; k++) {
        const uint64_t at = g_t0 + k * REFRESH_NS;
        while (plat_now_ns() < at) plat_sleep_ns(at - plat_now_ns());
        if (fails("stuck") && k > 40 && k < 240) continue;
        pthread_mutex_lock(&g_lock);
        if (V.now.buffer >= 0 && V.set[V.now.buffer] && glance(V.px[V.now.buffer]) != came)
            say("bad a buffer on the screen was written");
        if (V.waits) {
            V.now.buffer = V.wait[0].buffer, V.now.argument = V.wait[0].argument;
            V.now.process_us = (at - g_t0) / 1000, V.now.count++;
            memmove(V.wait, V.wait + 1, sizeof *V.wait * (size_t)--V.waits);
            const uint32_t *px = V.px[V.now.buffer];
            came = glance(px);
            say("shown %.2f %d %06x %06x", since(at), V.now.buffer, px[H / 2 * W + W / 2] & 0xffffff, px[0] & 0xffffff);
        }
        pthread_mutex_unlock(&g_lock);
    }
}

// ---- libSceAudioOut
static struct { uint64_t next; int open; } A[3];
int32_t sceAudioOutInit(void) { return 0; }
int32_t sceAudioOutOpen(int32_t user, int32_t type, int32_t index, uint32_t len, uint32_t rate, uint32_t param) {
    (void)user, (void)type, (void)index;
    if (fails("audio") || len != GRAIN || rate != 48000 || param != 1) return -1;
    A[1].next = plat_now_ns(), A[1].open++;
    return 1;
}
// Returns when the grain begins to play. A thread that this PC wakes late does not disturb the device's clock.
int32_t sceAudioOutOutput(int32_t port, const void *p) {
    static int loud;
    if (!p) return 0;
    const uint64_t now = plat_now_ns(), at = A[port].next + 50000000 > now ? A[port].next : now;
    if (at > now) plat_sleep_ns(at - now);
    A[port].next = at + GRAIN * 1000000000ull / 48000;
    const int16_t *s = p;
    for (int i = 0; i < GRAIN; i++) {
        const int on = abs(s[2 * i]) > 6000;
        if (on && !loud) say("heard %.2f", since(at + (uint64_t)i * 1000000000 / 48000));
        loud = on ? 480 : loud ? loud - 1 : 0;
    }
    return 0;
}
int32_t sceAudioOutClose(int32_t port) { return A[port].open-- ? 0 : -1; }

// ---- the controller, and the program
static uint64_t g_button, g_from, g_to, g_hid = ~0ull, g_first = 300;
static int g_by = 1;
static int g_readers;
void host_input_pad(int index, HostPad *pad) {
    if (__atomic_fetch_add(&g_readers, 1, __ATOMIC_ACQ_REL)) say("bad two threads read the controller");
    const double t = since(plat_now_ns());
    *pad = (HostPad){.connected = 1, .lx = index ? 0 : 1234};
    if (index == g_by - 1 && t >= (double)g_from && t < (double)g_to) pad->buttons = g_button;
    __atomic_fetch_sub(&g_readers, 1, __ATOMIC_ACQ_REL);
}
void host_input_script(int index, HostPad *pad) { (void)index, (void)pad; }

static void *controller(void *arg) {
    plat_sleep_ns(g_hid * 1000000);
    intro_pads();
    for (uint64_t last = ~0ull, stick = ~0ull;; plat_sleep_ns(5000000)) {
        HostPad pad;
        for (int i = 3; i >= 0; i--) host_input_pad(i, &pad), intro_pad(i, &pad);   // (the first's stays)
        if (pad.buttons != last || (uint64_t)pad.lx != stick)
            say("pad %.1f %llx %d", since(plat_now_ns()), (unsigned long long)pad.buttons, pad.lx);
        last = pad.buttons, stick = (uint64_t)pad.lx;
    }
    return arg;
}

static void *noise(void *arg) {
    static const int16_t silence[512], loud[512] = {[300] = 5};
    plat_sleep_ns((g_first - 100) * 1000000);
    if (intro_holds_sound(silence, 512)) say("bad silence has to wait");
    while (intro_holds_sound(loud, 512)) plat_sleep_ns(1000000);
    say("program sound %.1f", since(plat_now_ns()));
    return arg;
}

int main(int argc, char **argv) {
    static const struct { const char *name; uint64_t bit; } buttons[] = {{"A", PAD_A}, {"B", PAD_B}, {"X", PAD_X},
                                                                         {"PLUS", PAD_PLUS}};
    char name[16];
    unsigned long long from, length;
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 2) return 2;
    setenv("NX2J_INTRO", argv[1], 1);
    for (int i = 2; i < argc; i++) {
        if (sscanf(argv[i], "press=%15[A-Z]@%llu+%llu", name, &from, &length) == 3) {
            for (size_t k = 0; k < sizeof buttons / sizeof *buttons; k++)
                if (!strcmp(name, buttons[k].name)) g_button = buttons[k].bit;
            g_from = from, g_to = from + length;
        } else if (!strncmp(argv[i], "by=", 3)) g_by = atoi(argv[i] + 3);
        else if (!strncmp(argv[i], "hid=", 4)) g_hid = strtoull(argv[i] + 4, NULL, 10);
        else if (!strncmp(argv[i], "program=", 8)) g_first = strtoull(argv[i] + 8, NULL, 10);
        else if (!strncmp(argv[i], "fail=", 5)) g_fail = argv[i] + 5;
        else if (!strcmp(argv[i], "zeros")) V.now.argument = V.now.buffer = 0;   // the status before the first flip
        else return 2;
    }
    g_t0 = plat_now_ns();
    pthread_t t;
    pthread_create(&t, NULL, display, NULL);
    pthread_create(&t, NULL, noise, NULL);
    if (g_hid != ~0ull) pthread_create(&t, NULL, controller, NULL);
    intro_start();
    say("started %.1f", since(plat_now_ns()));
    // The program: its swapchain is made while the intro plays, and its first picture comes when it may.
    static uint32_t *swap;
    swap = mmap(NULL, 3ull * W * H * 4, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    for (int i = 0; i < 3 * W * H; i++) swap[i] = 0x112233;
    plat_sleep_ns(g_first * 1000000);
    void *images[3] = {swap, swap + W * H, swap + 2 * W * H};
    const char *was = g_fail;
    g_fail = "";
    sceVideoOutRegisterBuffers(7, 0, images, 3, NULL);
    g_fail = was;
    say("program ready %.1f", since(plat_now_ns()));
    intro_hold_picture();
    say("program picture %.1f", since(plat_now_ns()));
    for (int64_t n = 1; n <= 30; n++) sceVideoOutSubmitFlip(7, (int)(n % 3), 1, n), plat_sleep_ns(REFRESH_NS);
    plat_sleep_ns(200000000);
    say("end memory %lld splash %d ports %d slots %d", (long long)g_direct, V.splash, A[1].open, V.set[12]);
    if (g_hid != ~0ull) while (since(plat_now_ns()) < (double)g_to + 100) plat_sleep_ns(10000000);
    fflush(stdout);
    _exit(0);
}
