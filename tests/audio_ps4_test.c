// The audio renderer with the PS4's sink (runtime/host_audio_ps4.c) on a device made here, whose clock is not the PC's:
// the renderer must follow it, with no sample missing and none doubled. tests/test_audio.py builds and runs it.
#define OTHER_SINK 1
#include "audio_client.h"

#define GRAIN 256
static double g_rate;                 // what the device plays per second
static int16_t *g_heard;
static uint64_t g_grains, g_most = 3000, g_next;   // g_next: when the next grain is due

typedef struct pthread *ScePthread;
int32_t sceAudioOutInit(void) { return 0; }
int32_t sceAudioOutOpen(int32_t user, int32_t type, int32_t index, uint32_t len, uint32_t rate, uint32_t param) {
    (void)user, (void)type, (void)index, (void)param;
    g_next = plat_now_ns();
    return len == GRAIN && rate == 48000 ? 1 : -1;
}
int32_t sceAudioOutOutput(int32_t port, const void *p) {   // returns when the grain before begins to play
    (void)port;
    if (!p) return 0;
    const uint64_t now = plat_now_ns();
    if (g_next > now) plat_sleep_ns(g_next - now);
    g_next += (uint64_t)(GRAIN / g_rate * 1e9);
    if (g_grains < g_most) memcpy(g_heard + 2 * GRAIN * g_grains++, p, GRAIN * 4);
    return 0;
}
int32_t sceAudioOutClose(int32_t port) { return port ? 0 : -1; }
ScePthread scePthreadSelf(void) { return NULL; }
int32_t scePthreadSetprio(ScePthread thread, int prio) { (void)thread; return prio > 255 && prio < 700 ? 0 : -1; }
const char *plat_getenv(const char *name) { (void)name; return NULL; }

int main(void) {
    static int16_t count[30000];      // samples that say which they are
    static Client c = {.rev = 7, .voices = 1, .sinks = 1};
    int failed = 0;
    for (int i = 0; i < 30000; i++) count[i] = (int16_t)(i + 1);
    g_heard = malloc(g_most * GRAIN * 4);
    g_host.real_clock = 1;
    audio_init();
    for (int fast = 0; fast < 2; fast++) {
        memset(&c.voice, 0, sizeof c.voice);
        g_rate = fast ? 50400 : 45600, g_grains = 0, g_host.log_size = 0;
        client_open(&c, 48000, 2);
        client_output(&c, 2, 2);
        client_buffer(client_voice(&c, 0, FMT_PCM16, 48000, 1, 0), 0, count, sizeof count, 30000)->loop = 1;
        c.channel[0].mix[0] = c.channel[0].mix[1] = 1;
        client_update(&c);
        const uint64_t start = plat_now_ns();
        plat_sleep_ns(1500000000);
        client_update(&c);
        const double seconds = (double)(plat_now_ns() - start) / 1e9;
        client_close(&c);
        // What was heard is every sample in its order. A PC that is too busy may leave holes, out of which and into
        // which the sound fades: 64 samples are others there, and some follow it.
        const char *closed = strstr(g_host.log, " closed: ");   // (the line of its opening speaks of grains as well)
        const uint64_t holes = closed && (closed = strstr(closed, " grains, ")) ? strtoull(closed + 9, NULL, 10) : ~0ull, faded = 64;
        uint64_t samples = 0, wrong = 0;
        for (uint64_t i = 0; i < g_grains * GRAIN; i++) {
            const uint64_t v = (uint64_t)g_heard[2 * i] - 1, ahead = (v + 30000 - samples % 30000) % 30000;
            const int next = g_heard[2 * i] > 0 && ahead <= faded &&
                             (!ahead || g_heard[2 * i] == g_heard[2 * i - 2] + 1);
            if (next) samples += ahead + 1;
            else wrong += g_heard[2 * i] != 0;
            wrong += g_heard[2 * i + 1] != g_heard[2 * i];
        }
        const double made = (double)c.elapsed * 240, want = g_rate * seconds + 1024;   // 1024 wait in the ring
        const int ok = wrong <= faded + holes * 512 && holes < 5 && samples > 60000 &&
                       fabs(made - want) < 1000 + 256 * (double)holes && strstr(g_host.log, " 0 frames dropped");
        printf("%s a device at %.0f Hz: %.0f samples made (%.0f expected), %llu heard, %llu of them wrong\n",
               ok ? "ok" : "FAIL", g_rate, made, want, (unsigned long long)samples, (unsigned long long)wrong);
        if (!ok) printf("%s", g_host.log);
        failed |= !ok;
    }
    // The writer stays away for 50 ms: one hole, faded, after which more is kept queued.
    static int16_t loud[2 * 240];
    for (int i = 0; i < 480; i++) loud[i] = 20000;
    g_rate = 48000, g_grains = 0;
    HostAudio *a = host_audio_open("test", 48000, 2);
    HostAudioStats s[2];
    for (int k = 0; k < 2; k++) {
        const uint64_t until = plat_now_ns() + 300000000;
        while (plat_now_ns() < until) {
            const int64_t wait = host_audio_pace(a, 240);
            if (wait > 0) plat_sleep_ns((uint64_t)wait);
            else host_audio_write(a, loud, 240);
        }
        host_audio_stats(a, &s[k]);
        if (!k) plat_sleep_ns(70000000);
    }
    host_audio_close(a);
    int step = 0;
    for (uint64_t i = 1; i < g_grains * GRAIN; i++) {
        const int d = abs(g_heard[2 * i] - g_heard[2 * i - 2]);
        if (d > step) step = d;
    }
    const int ok = s[1].holes > s[0].holes || s[1].holes == 1;
    const int grown = s[1].queue == s[0].queue + 256 * s[1].holes;
    const int right = ok && grown && s[1].silent > 1000 && step < 1000;
    printf("%s a late writer: %u holes, %.0f ms, %u then %u queued, steps of %d\n", right ? "ok" : "FAIL", s[1].holes,
           (double)s[1].silent / 48, s[0].queue, s[1].queue, step);
    return failed || !right;
}
