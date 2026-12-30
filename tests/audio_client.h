// The audio renderer (runtime/services_audio.c, audio_*.c) without the rest of the runtime: a client that speaks its
// wire format, and a clock that stands until the test lets a frame pass. Used by audio_test.c, and by
// audio_ps4_test.c with the PC's own clock (OTHER_SINK).
#pragma once
#include <math.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "audio_effects.h"
#include "audio_render.h"
#include "intro.h"
#include "ipc.h"

// ---- what the runtime around it does
static struct {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    int frames, idle, real_clock;   // frames: yet to be let through
    uint64_t now, signals;
    int64_t pace[4];                // what the device says when asked, one after the other
    int paces, intro;               // intro: one plays
    char log[1 << 16];
    size_t log_size;
    uint64_t bad, bad_size;         // memory that is not there
    int expect_fatal;
    jmp_buf fatal;
    char fatal_text[256];
} g_host = {.lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER, .now = 1000000000};

unsigned rt_trace;

static void log_line(const char *fmt, va_list ap) {
    int n = vsnprintf(g_host.log + g_host.log_size, sizeof g_host.log - g_host.log_size - 1, fmt, ap);
    if (n > 0 && g_host.log_size + (size_t)n + 2 < sizeof g_host.log) g_host.log_size += (size_t)n;
    g_host.log[g_host.log_size++] = '\n';
    g_host.log[g_host.log_size] = 0;
}
void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    log_line(fmt, ap);
    va_end(ap);
}
void rt_fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_host.fatal_text, sizeof g_host.fatal_text, fmt, ap);
    va_end(ap);
    if (g_host.expect_fatal) longjmp(g_host.fatal, 1);
    printf("FAIL the runtime stopped: %s\n", g_host.fatal_text);
    exit(1);
}

uint64_t plat_now_ns(void) {
    if (g_host.real_clock) {
        struct timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
    }
    return __atomic_add_fetch(&g_host.now, 2000, __ATOMIC_RELAXED);   // each look at the clock takes 2 us
}
void plat_sleep_ns(uint64_t ns) {   // the render thread, before each frame
#ifdef OTHER_SINK
    const struct timespec t = {(time_t)(ns / 1000000000), (long)(ns % 1000000000)};
    nanosleep(&t, NULL);
    return;
#endif
    pthread_mutex_lock(&g_host.lock);
    g_host.idle = 1;
    pthread_cond_broadcast(&g_host.cond);
    while (!g_host.frames) pthread_cond_wait(&g_host.cond, &g_host.lock);
    g_host.frames--;
    g_host.idle = 0;
    g_host.now += ns;
    pthread_mutex_unlock(&g_host.lock);
}
__attribute__((unused)) static void let_pass(int frames) {   // returns when they are made
    pthread_mutex_lock(&g_host.lock);
    while (!g_host.idle) pthread_cond_wait(&g_host.cond, &g_host.lock);
    g_host.frames = frames;
    g_host.idle = 0;
    pthread_cond_broadcast(&g_host.cond);
    while (g_host.frames || !g_host.idle) pthread_cond_wait(&g_host.cond, &g_host.lock);
    pthread_mutex_unlock(&g_host.lock);
}

struct PlatThread { pthread_t id; void (*fn)(void *); void *arg; };
static void *thread_main(void *p) {
    PlatThread *t = p;
    t->fn(t->arg);
    return NULL;
}
PlatThread *plat_thread_start(void (*fn)(void *), void *arg, const char *name, uint64_t stack) {
    (void)name, (void)stack;
    PlatThread *t = malloc(sizeof *t);
    t->fn = fn, t->arg = arg;
    return pthread_create(&t->id, NULL, thread_main, t) ? NULL : t;
}
void plat_thread_join(PlatThread *t) {   // (the renderer's thread waits for its next frame: give it one)
    pthread_mutex_lock(&g_host.lock);
    g_host.frames = 1000;
    pthread_cond_broadcast(&g_host.cond);
    pthread_mutex_unlock(&g_host.lock);
    pthread_join(t->id, NULL);
    g_host.frames = g_host.idle = 0;
    free(t);
}
void plat_thread_name(const char *name) { (void)name; }
void plat_mutex_init(PlatMutex *m) { pthread_mutex_init((pthread_mutex_t *)m, NULL); }
void plat_mutex_lock(PlatMutex *m) { pthread_mutex_lock((pthread_mutex_t *)m); }
int plat_mutex_try(PlatMutex *m) { return !pthread_mutex_trylock((pthread_mutex_t *)m); }
void plat_mutex_unlock(PlatMutex *m) { pthread_mutex_unlock((pthread_mutex_t *)m); }

int mem_guest_readable(uint64_t a, uint64_t n) {
    return a >= 0x10000 && !(g_host.bad && a < g_host.bad + g_host.bad_size && g_host.bad < a + n);
}
uint32_t kern_event_new(void) { return 7; }
uint32_t kern_event_readable(uint32_t e) { return e + 1; }
void kern_event_signal(uint32_t e) { __atomic_add_fetch(&g_host.signals, e == 7, __ATOMIC_RELAXED); }
void kern_event_clear(uint32_t e) { (void)e; }
void *kern_handle_get(uint32_t h, int kind) { (void)h, (void)kind; return NULL; }
uint32_t kern_handle_close(uint32_t h) { return h != 7; }
uint64_t kern_thread_id(void) { return 1; }
void kern_spent(KernSpent *s) { *s = (KernSpent){0}; }

// the program: one module, of which one function can be called through a pointer
static struct { int calls; GuestFn now; } g_program;
static void program_pause(Cpu *c) { (void)c; g_program.calls++; }
static const RtLoaded g_module = {.name = "main", .base = 0x7100000000};
int ldr_count(void) { return 1; }
const RtLoaded *ldr_module(int i) { return i ? NULL : &g_module; }
GuestFn rt_dispatch_lookup(uint64_t pc) { return pc == g_module.base + 0x1000 ? program_pause : NULL; }
int rt_dispatch_reroute(uint64_t pc, GuestFn fn) { return rt_dispatch_lookup(pc) && (g_program.now = fn); }

int intro_holds_sound(const int16_t *pcm, uint64_t samples) {
    int sound = 0;
    for (uint64_t i = 0; i < samples; i++) sound |= pcm[i];
    return sound && __atomic_load_n(&g_host.intro, __ATOMIC_ACQUIRE);
}

// what is played: the last stream opened
struct HostAudio { uint32_t rate, channels; };
#ifndef OTHER_SINK
static struct { HostAudio stream; int open; int16_t *pcm; uint64_t frames, room; } g_out;
HostAudio *host_audio_open(const char *who, uint32_t rate, uint32_t channels) {
    (void)who;
    g_out.stream = (HostAudio){rate, channels};
    g_out.open++;
    g_out.frames = 0;
    return &g_out.stream;
}
void host_audio_write(HostAudio *a, const int16_t *pcm, uint32_t frames) {
    if (g_host.real_clock) return;
    if ((g_out.frames + frames) * a->channels > g_out.room) {
        g_out.room = (g_out.frames + frames) * a->channels * 2;
        g_out.pcm = realloc(g_out.pcm, g_out.room * 2);
    }
    memcpy(g_out.pcm + g_out.frames * a->channels, pcm, (size_t)frames * a->channels * 2);
    g_out.frames += frames;
}
void host_audio_close(HostAudio *a) { g_out.open -= a != NULL; }
int64_t host_audio_pace(HostAudio *a, uint32_t frames) {
    (void)a, (void)frames;
    if (!g_host.paces) return -1;
    const int64_t p = g_host.pace[0];
    memmove(g_host.pace, g_host.pace + 1, sizeof g_host.pace - sizeof *g_host.pace);
    g_host.paces--;
    return p;
}
void host_audio_thread(void) {}
void host_audio_feeder(void) {}
int host_audio_stats(HostAudio *a, HostAudioStats *s) { *s = (HostAudioStats){0}; return a != NULL; }
const char *plat_getenv(const char *name) { (void)name; return NULL; }
#endif

// ---- IPC, as far as the services use it
IpcObject *ipc_object_new(const char *name, IpcHandler handler, void *state, void (*close)(void *state)) {
    IpcObject *o = calloc(1, sizeof *o);
    snprintf(o->name, sizeof o->name, "%s", name);
    o->handler = handler, o->state = state, o->close = close;
    return o;
}
static IpcObject *g_made;
void ipc_out_object(IpcResponse *rs, IpcObject *o) { (void)rs; g_made = o; }
void ipc_out_copy(IpcResponse *rs, uint32_t h) { rs->copy[rs->ncopy++] = h; }
void ipc_out_move(IpcResponse *rs, uint32_t h) { rs->move[rs->nmove++] = h; }
void ipc_out(IpcResponse *rs, const void *p, uint32_t n) {
    rs->data_size = (rs->data_size + (n - 1)) & ~(n - 1);
    memcpy(rs->data + rs->data_size, p, n);
    rs->data_size += n;
}
const void *ipc_arg(const IpcRequest *rq, uint32_t off, uint32_t n) {
    if (off + n > rq->data_size) rt_fatal("argument at %u", off);
    return rq->data + off;
}
void *ipc_guest(uint64_t addr, uint64_t size) { (void)size; return (void *)(uintptr_t)addr; }
IpcBuffer ipc_in_buf(const IpcRequest *rq, int i) { return rq->a[i]; }
IpcBuffer ipc_out_buf(const IpcRequest *rq, int i) { return rq->b[i]; }
void ipc_unimplemented(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    (void)rs;
    rt_fatal("%s: command %u is not implemented", o->name, rq->cmd);
}
void ipc_backtrace(void) {}
IpcObject *audio_open(const char *name);
void audio_init(void);
void audio_install(void);

// ---- the client
#define VOICES 80
#define MIXES 8
#define EFFECTS 8
#define SINKS 2
typedef struct {
    int rev, voices, submixes, effects, sinks, splitters, destinations, perf_frames;
    IpcObject *renderer;
    AudrenParameter param;
    AudrenVoiceIn voice[VOICES];
    AudrenChannelIn channel[VOICES];
    AudrenMixIn mix[MIXES + 1];
    AudrenEffectIn effect[EFFECTS];
    AudrenSinkIn sink[SINKS];
    uint8_t splitter[8192];
    uint32_t splitter_size;
    int dirty_mixes;                // send only this many, from the first one on
    uint32_t perf_detail;
    // what came back
    AudrenVoiceOut voice_out[VOICES];
    AudrenSinkOut sink_out[SINKS];
    uint8_t effect_out[EFFECTS][0x90];
    uint32_t errors, perf_written, out_total;
    uint64_t elapsed;
    AudrenError error[10];
    uint8_t perf[16384];
    uint32_t perf_size;
} Client;

static uint32_t request(IpcObject *o, uint32_t cmd, const void *args, uint32_t n, IpcResponse *rs) {
    IpcRequest rq = {.cmd = cmd, .data = args, .data_size = n};
    memset(rs, 0, sizeof *rs);
    o->handler(o, &rq, rs);
    return rs->result;
}

static void client_open(Client *c, int rate, int mix_buffers) {
    IpcResponse rs;
    IpcObject *service = audio_open("audren:u");
    c->param = (AudrenParameter){
        .sample_rate = rate, .sample_count = rate / 200, .mix_buffer_count = mix_buffers, .submix_count = c->submixes,
        .voice_count = c->voices, .sink_count = c->sinks, .effect_count = c->effects,
        .performance_frame_count = c->perf_frames, .splitter_count = c->splitters,
        .splitter_destination_count = c->destinations, .revision = AUDREN_REV(c->rev)};
    uint8_t args[0x48] = {0};
    memcpy(args, &c->param, sizeof c->param);
    request(service, 0, args, sizeof args, &rs);
    c->renderer = g_made;
    free(service);
    for (int i = 0; i < c->voices; i++) {
        c->voice[i].id = 0xdeadbeef;       // records of unused voices keep whatever was in them
        c->voice[i].wave_buffer_index = 77;
    }
    for (int i = 0; i <= c->submixes; i++) c->mix[i] = (AudrenMixIn){.mix_id = i, .dest_mix_id = MIX_NONE,
                                                                    .dest_splitter_id = 0xffffffff, .volume = 1};
    request(c->renderer, 5, NULL, 0, &rs);
}

static void client_close(Client *c) {
    c->renderer->close(c->renderer->state);
    free(c->renderer);
    c->renderer = NULL;
}

// One RequestUpdate with everything the client holds; afterwards what was new is sent.
static void client_update(Client *c) {
    static uint8_t in[1 << 19], out[1 << 16];
    AudrenHeader h = {.revision = AUDREN_REV(c->rev), .behavior = sizeof(AudrenBehaviorIn)};
    uint8_t *p = in + sizeof h;
    const uint32_t pools = (uint32_t)(c->effects + 4 * c->voices), effect_out = c->rev >= 9 ? 0x90 : 0x10;
    memset(in, 0, sizeof in);
#define SECTION(field, data, bytes) (h.field = (uint32_t)(bytes), memcpy(p, data, h.field), p += h.field)
    p += h.behavior;
    h.memory_pools = pools * (uint32_t)sizeof(AudrenPoolIn);
    p += h.memory_pools;
    SECTION(voice_resources, c->channel, (size_t)c->voices * sizeof *c->channel);
    if (c->rev < 15) SECTION(voices, c->voice, (size_t)c->voices * sizeof *c->voice);
    else
        for (int i = 0; i < c->voices; i++, p += sizeof(AudrenVoiceInV2), h.voices += sizeof(AudrenVoiceInV2)) {
            AudrenVoiceInV2 v = {0};
            const AudrenVoiceIn *from = &c->voice[i];
            memcpy(v.prefix, from, sizeof v.prefix);
            memcpy(v.tail, (const uint8_t *)from + 0x3c, sizeof v.tail);
            for (int f = 0; f < 2; f++) {
                v.biquads[f].enable = from->biquads[f].enable;
                for (int k = 0; k < 3; k++) v.biquads[f].numerator[k] = from->biquads[f].numerator[k] / 16384.f;
                for (int k = 0; k < 2; k++) v.biquads[f].denominator[k] = from->biquads[f].denominator[k] / 16384.f;
            }
            memcpy(p, &v, sizeof v);
        }
    SECTION(effects, c->effect, (size_t)c->effects * sizeof *c->effect);
    SECTION(splitters, c->splitter, c->splitter_size);
    if (c->dirty_mixes) {
        AudrenDirtyMixes d = {0xCAFEBABE, c->dirty_mixes, {0}};
        h.mixes = (uint32_t)(sizeof d + (size_t)c->dirty_mixes * sizeof *c->mix);
        memcpy(p, &d, sizeof d);
        memcpy(p + sizeof d, c->mix, h.mixes - sizeof d);
        p += h.mixes;
    } else
        SECTION(mixes, c->mix, (size_t)(c->submixes + 1) * sizeof *c->mix);
    SECTION(sinks, c->sink, (size_t)c->sinks * sizeof *c->sink);
    uint32_t performance[4] = {c->perf_detail};
    SECTION(performance, performance, sizeof performance);
    h.total = (uint32_t)(p - in);
    memcpy(in, &h, sizeof h);

    IpcRequest rq = {.cmd = 4};
    IpcResponse rs = {0};
    rq.a[0] = (IpcBuffer){(uintptr_t)in, h.total, 0};
    rq.b[0] = (IpcBuffer){(uintptr_t)out, sizeof out, 0};
    rq.b[1] = (IpcBuffer){(uintptr_t)c->perf, c->perf_size, 0};
    c->renderer->handler(c->renderer, &rq, &rs);

    AudrenHeader o;
    memcpy(&o, out, sizeof o);
    const uint8_t *q = out + sizeof o + o.memory_pools;
    memcpy(c->voice_out, q, o.voices);
    q += o.voices;
    for (int i = 0; i < c->effects; i++, q += effect_out) memcpy(c->effect_out[i], q, effect_out);
    memcpy(c->sink_out, q, o.sinks);
    q += o.sinks;
    memcpy(&c->perf_written, q, 4);
    q += o.performance;
    memcpy(c->error, q, sizeof c->error);
    memcpy(&c->errors, q + 0xa0, 4);
    q += o.behavior;
    if (o.render_info) memcpy(&c->elapsed, q, 8);
    c->out_total = o.total;

    for (int i = 0; i < c->voices; i++) {
        c->voice[i].is_new = 0;
        c->voice[i].flush_wave_buffer_count = 0;
        for (int b = 0; b < 4; b++) c->voice[i].wave_buffers[b].sent = 1;
    }
    for (int i = 0; i < c->effects; i++) {
        AudrenEffectIn *e = &c->effect[i];
        e->is_new = 0;
        if (e->type == EFFECT_DELAY) e->specific[offsetof(DelayParam, status)] = EFFECT_SAME;
        if (e->type == EFFECT_REVERB) e->specific[offsetof(ReverbParam, status)] = EFFECT_SAME;
        if (e->type == EFFECT_REVERB_3D) e->specific[offsetof(Reverb3dParam, status)] = EFFECT_SAME;
        if (e->type == EFFECT_LIMITER) e->specific[offsetof(LimiterParam, status)] = EFFECT_SAME;
        if (e->type == EFFECT_COMPRESSOR) e->specific[offsetof(CompressorParam, status)] = EFFECT_SAME;
        if (e->type == EFFECT_BIQUAD) e->specific[23] = EFFECT_SAME;
    }
}

// A voice in slot i (as long as the test keeps it), its channels in channel resources i, i + 1, ...
static AudrenVoiceIn *client_voice(Client *c, int i, int format, int rate, int channels, int mix) {
    AudrenVoiceIn *v = &c->voice[i];
    memset(v, 0, sizeof *v);
    v->id = (uint32_t)i;
    v->node_id = 0x10000000u + (uint32_t)i;
    v->is_new = v->in_use = 1;
    v->play_state = PLAY_STARTED;
    v->sample_format = (uint8_t)format;
    v->sample_rate = (uint32_t)rate;
    v->channel_count = (uint32_t)channels;
    v->pitch = v->volume = 1;
    v->mix_id = mix;
    v->splitter_id = 0xffffffff;
    for (int k = 0; k < 4; k++) v->wave_buffers[k].sent = 1;
    for (int k = 0; k < channels; k++) {
        v->channel_ids[k] = i + k;
        c->channel[i + k] = (AudrenChannelIn){.id = (uint32_t)(i + k), .in_use = 1};
    }
    return v;
}
static AudrenWaveBuffer *client_buffer(AudrenVoiceIn *v, int k, const void *data, size_t bytes, int samples) {
    AudrenWaveBuffer *b = &v->wave_buffers[k];
    *b = (AudrenWaveBuffer){.address = (uintptr_t)data, .size = bytes, .end = samples};
    return b;
}
// The final mix has its buffers, and a device sink plays the first `outputs` of them.
static void client_output(Client *c, int buffers, int outputs) {
    c->mix[0].in_use = 1;
    c->mix[0].buffer_count = buffers;
    c->sink[0] =
        (AudrenSinkIn){.type = SINK_DEVICE, .in_use = 1, .input_count = (uint32_t)outputs, .name = "MainAudioOut"};
    for (int k = 0; k < outputs; k++) c->sink[0].inputs[k] = (int8_t)k;
}
__attribute__((unused)) static void client_submix(Client *c, int i, int buffers, int to) {
    c->mix[i].in_use = 1;
    c->mix[i].buffer_count = buffers;
    c->mix[i].dest_mix_id = to;
}
__attribute__((unused)) static AudrenEffectIn *client_effect(Client *c, int i, int type, int mix, int order) {
    AudrenEffectIn *e = &c->effect[i];
    *e = (AudrenEffectIn){.type = (uint8_t)type, .is_new = 1, .enabled = 1, .mix_id = mix, .order = order};
    return e;
}
#ifndef OTHER_SINK
static int16_t played(uint64_t frame, int channel) {
    return frame < g_out.frames ? g_out.pcm[frame * g_out.stream.channels + (uint64_t)channel] : 0;
}
#endif
