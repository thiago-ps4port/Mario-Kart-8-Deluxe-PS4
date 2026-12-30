// The intro's screen (runtime/intro.h) on the PS4: pictures of its own on VideoOut, written by the CPU, seconds before
// the GPU's driver is up. The kit's window system opens VideoOut once and shares the handle; its swapchains have the
// buffers 0 to 11, and 12 to 15 are the application's. So the program's swapchain is made while the intro plays, and its
// first flip takes the screen over from one refresh to the next: until then the intro's last picture stays, and only
// then its buffers are taken back.
// Its flips have arguments far below zero: the kit counts its own from 1 and waits for "at least".
#if defined(__PS4__) || defined(__ORBIS__)
#include <string.h>
#include <sys/types.h>

#include "intro.h"
#include "rt.h"

int ps4kit_video_handle(void);   // ps4-kit gpu/ps4_vk_wsi.cpp
// libSceVideoOut, libSceSystemService, libkernel
void sceVideoOutSetBufferAttribute(void *attribute, uint32_t format, uint32_t tiling, uint32_t aspect, uint32_t w,
                                   uint32_t h, uint32_t pitch);
int sceVideoOutRegisterBuffers(int video, int start, void *const *addresses, int count, const void *attribute);
int sceVideoOutUnregisterBuffers(int video, int set);
int sceVideoOutSubmitFlip(int video, int buffer, unsigned mode, int64_t argument);
typedef struct {
    uint64_t count, process_us, tsc;
    int64_t argument;
    uint64_t submit_tsc, reserved;
    int32_t gpu_pending, pending, buffer;
    uint32_t reserved1;
} FlipStatus;
int sceVideoOutGetFlipStatus(int video, FlipStatus *status);
int sceSystemServiceHideSplashScreen(void);
int sceKernelAllocateDirectMemory(off_t start, off_t end, size_t len, size_t align, int type, off_t *phys);
int sceKernelReleaseDirectMemory(off_t start, size_t len);
int sceKernelMapDirectMemory(void **addr, size_t len, int prot, int flags, off_t phys, size_t align);
int sceKernelMunmap(void *addr, size_t len);
size_t sceKernelGetDirectMemorySize(void);
uint64_t sceKernelGetProcessTime(void);

enum { W = 1920, H = 1080, FIRST = 12, CACHED = 0, COMBINED = 3, CPU = 3, CPU_AND_GPU = 0x33 };
#define ALIGN (2ull << 20)               // of VideoOut's buffers
#define FRAME ((W * H * 4 + ALIGN - 1) & ~(ALIGN - 1))
#define ARGUMENT (-0x4c000000ll)

static struct { int video, set; void *px; off_t px_at, memory_at; } S = {.video = -1, .set = -1};

// Below the quarter in which the RomFS's cache has fixed places (platform.h plat_high_take), and far from the lower end,
// which the program and the driver fill: what is given back again leaves no hole between theirs.
static void *take(uint64_t n, int type, int prot, off_t *at) {
    const off_t all = (off_t)sceKernelGetDirectMemorySize(), end = (off_t)((uint64_t)all / 4 * 3 & ~(ALIGN - 1));
    void *p = NULL;
    if (sceKernelAllocateDirectMemory(end - (256 << 20), end, n, ALIGN, type, at) &&
        sceKernelAllocateDirectMemory(0, all, n, ALIGN, type, at)) return NULL;
    if (!sceKernelMapDirectMemory(&p, n, prot, 0, *at, ALIGN)) return p;
    sceKernelReleaseDirectMemory(*at, n);
    return NULL;
}

static void give(void *p, uint64_t n, off_t at) {
    sceKernelMunmap(p, n);
    sceKernelReleaseDirectMemory(at, n);
}

void *intro_memory(uint64_t *n) {
    *n = (*n + ALIGN - 1) & ~(ALIGN - 1);
    return take(*n, CACHED, CPU, &S.memory_at);
}
void intro_memory_free(void *p, uint64_t n) { give(p, n, S.memory_at); }

uint64_t intro_process_ns(void) { return sceKernelGetProcessTime() * 1000; }

int intro_screen_open(IntroScreen *s) {
    if ((S.video = ps4kit_video_handle()) < 0) {
        rt_log("intro: VideoOut: %#x", (unsigned)S.video);
        return 0;
    }
    if (!(S.px = take(INTRO_BUFFERS * FRAME, COMBINED, CPU_AND_GPU, &S.px_at))) {
        rt_log("intro: no memory for its buffers");
        return 0;
    }
    memset(S.px, 0, INTRO_BUFFERS * FRAME);
    void *addresses[INTRO_BUFFERS];
    for (int i = 0; i < INTRO_BUFFERS; i++) addresses[i] = s->px[i] = (uint32_t *)((uint8_t *)S.px + (uint64_t)i * FRAME);
    _Alignas(16) uint8_t attribute[64] = {0};
    sceVideoOutSetBufferAttribute(attribute, 0x80000000u /* B8G8R8A8 */, 1 /* linear */, 0, W, H, W);
    S.set = sceVideoOutRegisterBuffers(S.video, FIRST, addresses, INTRO_BUFFERS, attribute);
    if (S.set < 0) {
        rt_log("intro: sceVideoOutRegisterBuffers: %#x", (unsigned)S.set);
        give(S.px, INTRO_BUFFERS * FRAME, S.px_at);
        return 0;
    }
    s->w = s->pitch = W, s->h = H;
    return 1;
}

int intro_screen_flip(int buffer, int64_t n) {
    const int r = sceVideoOutSubmitFlip(S.video, FIRST + buffer, 1 /* at the refresh */, ARGUMENT + n);
    if (r < 0) rt_log("intro: sceVideoOutSubmitFlip: %#x", (unsigned)r);
    // The system keeps the application's start picture over everything until it is told that there is another.
    else if (n == 1) sceSystemServiceHideSplashScreen();
    return r >= 0;
}

int64_t intro_screen_shown(uint64_t *when) {
    FlipStatus f = {0};
    *when = plat_now_ns();
    if (sceVideoOutGetFlipStatus(S.video, &f) < 0) return 0;
    const uint64_t ago = (sceKernelGetProcessTime() - f.process_us) * 1000;
    if (ago < 1000000000) *when -= ago;
    // Before the first flip a status of zeros would look like the program's buffer 0; the kit counts its flips from 1.
    if (f.buffer >= 0 && f.buffer < FIRST) return f.argument > 0 ? -1 : 0;
    return f.buffer >= FIRST && f.argument > ARGUMENT && f.argument < 0 ? f.argument - ARGUMENT : 0;
}

int intro_screen_close(void) {
    uint64_t when;
    if (intro_screen_shown(&when) >= 0 || sceVideoOutUnregisterBuffers(S.video, S.set) < 0) return 0;
    give(S.px, INTRO_BUFFERS * FRAME, S.px_at);
    return 1;
}
#endif
