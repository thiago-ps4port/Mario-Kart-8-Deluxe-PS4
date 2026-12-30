// audout:u (IAudioOut) and audren:u (IAudioRendererManager, IAudioRenderer, IAudioDevice).
//
// audout: each IAudioOut is a 48 kHz stream of interleaved PCM16 (2 or 6 channels) the game feeds buffer by buffer
// (AppendAudioOutBuffer); a host thread plays them in real time, 5 ms at a time, through the host audio sink
// (services_host.h: null, WAV or sceAudioOut), moves each finished buffer to the released list and signals the
// stream's buffer event. Replies follow a recorded startup:
// OpenAudioOut(0 Hz or 48000, 2 or 6 channels) -> {48000, channels, PCM16 = 2, stopped = 1}, name "DeviceOut".
//
// audren: RequestUpdate's sections and the lifetime of the voices (which buffers they have, whether they play), and the
// thread that makes a frame of sample_count samples per turn, signalling the renderer's event after each. Its sound is
// audio_mixer.c's work. Adapted from TotK Recomp runtime/audren.c and audren.h (MIT; from MacNativeGames
// games/totk/runtime @ b75be8c, MIT, Copyright (c) 2026 MacNativeGames contributors; its voice lifetime ported from
// Ryujinx.Audio VoiceInfo / DataSourceHelper, MIT, Copyright (c) Ryujinx Team and Contributors).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xmmintrin.h>

#include "audio_render.h"
#include "intro.h"
#include "ipc.h"
#include "profile.h"
#include "services_host.h"

#define AUDIO_NOT_FOUND RT_RESULT(153, 1)
#define AUDIO_INVALID_RATE RT_RESULT(153, 3)
#define AUDIO_BUFFER_COUNT RT_RESULT(153, 8)
#define AUDIO_INVALID_STATE RT_RESULT(153, 2)
#define AUDIO_RATE 48000u

static void put_name(const IpcBuffer *b, const char *name) {
    if (!b->size) return;
    char *d = ipc_guest(b->addr, b->size);
    memset(d, 0, b->size);
    size_t n = strlen(name);
    memcpy(d, name, n < b->size ? n : b->size - 1);
}

// ================================================================ audout:u
#define AO_MAX 32   // buffers a stream holds (appended + released, not yet collected)

typedef struct { uint64_t next, sample_buffer, capacity, data_size, data_offset; } AoBufferIn;   // 0x28, recorded

typedef struct {
    uint64_t tag, addr, frames;
} AoBuf;

typedef struct AudioOut {
    PlatMutex lock;
    uint32_t channels, state;   // state 0 started, 1 stopped
    float volume;
    AoBuf q[AO_MAX];
    int nq;                     // q[0] plays now
    uint64_t pos;               // frames of q[0] played
    uint64_t released[AO_MAX];
    int nrel;
    uint64_t played, underrun_frames, clock;
    uint32_t event;             // writable
    HostAudio *sink;
    PlatThread *thread;
    int running, id;
    int16_t mix[AUDIO_RATE / 50 * 6];   // 20 ms of 6 channels, scaled by the stream volume for the sink
} AudioOut;

static int g_ao_serial;

// One 5 ms period (or what the wall clock says has passed): play `frames` frames from the queue.
static void ao_play(AudioOut *a, uint64_t frames) {
    int16_t *mix = a->mix;
    int released = 0;
    while (frames) {
        if (!a->nq) {
            a->underrun_frames += frames;
            break;
        }
        AoBuf *b = &a->q[0];
        uint64_t left = b->frames - a->pos, n = frames < left ? frames : left;
        if (n > AUDIO_RATE / 50) n = AUDIO_RATE / 50;
        if (a->sink && n) {
            const int16_t *src = (const int16_t *)(uintptr_t)(b->addr + a->pos * a->channels * 2);
            uint64_t count = n * a->channels;
            if (intro_holds_sound(src, count)) break;   // (the stream stands for so long)
            if (a->volume == 1.0f) memcpy(mix, src, count * 2);
            else
                for (uint64_t i = 0; i < count; i++) {
                    float v = src[i] * a->volume;
                    mix[i] = (int16_t)(v > 32767.f ? 32767 : v < -32768.f ? -32768 : v);
                }
            host_audio_write(a->sink, mix, (uint32_t)n);
        }
        a->pos += n;
        a->played += n;
        frames -= n;
        if (a->pos >= b->frames) {
            if (a->nrel < AO_MAX) a->released[a->nrel++] = b->tag;
            memmove(&a->q[0], &a->q[1], (size_t)(a->nq - 1) * sizeof *a->q);
            a->nq--;
            a->pos = 0;
            released = 1;
        }
    }
    if (released) kern_event_signal(a->event);
}

static void ao_thread(void *p) {
    AudioOut *a = p;
    plat_thread_name("audout");
    const uint64_t period = 5000000ull;
    uint64_t start = plat_now_ns(), next = start + period;
    while (__atomic_load_n(&a->running, __ATOMIC_ACQUIRE)) {
        uint64_t now = plat_now_ns();
        if (next > now) {
            plat_sleep_ns(next - now);
            now = plat_now_ns();
        }
        next += period;
        if (now > next + 100000000ull) next = now + period;   // stalled: no catch-up burst
        plat_mutex_lock(&a->lock);
        // the stream clock: frames since start at exactly 48 kHz
        uint64_t due = (now - start) * AUDIO_RATE / 1000000000ull;
        if (due > a->clock) {
            uint64_t n = due - a->clock;
            if (n > AUDIO_RATE / 10) n = AUDIO_RATE / 10;   // at most 100 ms after a stall
            if (a->state == 0) ao_play(a, n);
        }
        a->clock = due;
        plat_mutex_unlock(&a->lock);
    }
}

static void ao_close(void *p) {
    AudioOut *a = p;
    __atomic_store_n(&a->running, 0, __ATOMIC_RELEASE);
    plat_thread_join(a->thread);
    host_audio_close(a->sink);
    kern_handle_close(a->event);
    rt_log("audout: stream %d closed after %.2f s played (%.2f s underrun)", a->id, a->played / (double)AUDIO_RATE,
           a->underrun_frames / (double)AUDIO_RATE);
    free(a);
}

static void ao_append(AudioOut *a, const IpcRequest *rq, IpcResponse *rs) {
    IpcBuffer b = ipc_in_buf(rq, 0);
    uint64_t tag = ipc_u64(rq, 0);
    if (b.size < sizeof(AoBufferIn)) rt_fatal("audout: AppendAudioOutBuffer with a %#llx-byte buffer",
                                              (unsigned long long)b.size);
    AoBufferIn in;
    memcpy(&in, ipc_guest(b.addr, sizeof in), sizeof in);
    uint64_t frame_bytes = 2ull * a->channels;
    // data_size bytes from sample_buffer + data_offset (recorded: offset 0, size = capacity = 0x2000)
    if (in.data_offset > in.capacity || in.data_size > in.capacity - in.data_offset) {
        rt_log("audout: buffer %#llx: offset %#llx size %#llx capacity %#llx", (unsigned long long)tag,
               (unsigned long long)in.data_offset, (unsigned long long)in.data_size, (unsigned long long)in.capacity);
        rs->result = AUDIO_INVALID_STATE;
        return;
    }
    uint64_t frames = in.data_size / frame_bytes;
    if (frames) ipc_guest(in.sample_buffer + in.data_offset, frames * frame_bytes);
    plat_mutex_lock(&a->lock);
    if (a->nq + a->nrel >= AO_MAX) {
        plat_mutex_unlock(&a->lock);
        rs->result = AUDIO_BUFFER_COUNT;
        return;
    }
    a->q[a->nq++] = (AoBuf){tag, in.sample_buffer + in.data_offset, frames};
    plat_mutex_unlock(&a->lock);
}

static void ao_handler(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    AudioOut *a = o->state;
    switch (rq->cmd) {
    case 0: ipc_out_u32(rs, __atomic_load_n(&a->state, __ATOMIC_RELAXED)); return;   // GetAudioOutState
    case 1: case 2:   // Start, Stop (queued buffers stay; a stopped stream's clock does not consume them)
        plat_mutex_lock(&a->lock);
        a->state = rq->cmd == 1 ? 0 : 1;
        plat_mutex_unlock(&a->lock);
        if (rq->cmd == 2) kern_event_signal(a->event);
        if (rt_trace & RT_TRACE_IPC) rt_log("audout: stream %d %s", a->id, rq->cmd == 1 ? "started" : "stopped");
        return;
    case 3: case 7: ao_append(a, rq, rs); return;   // AppendAudioOutBuffer(Auto)(tag; A/X AudioOutBuffer)
    case 4: ipc_out_copy(rs, kern_event_readable(a->event)); return;   // RegisterBufferEvent
    case 5: case 8: {   // GetReleasedAudioOutBuffers(Auto) -> count; B/C u64 tags
        IpcBuffer b = ipc_out_buf(rq, 0);
        uint32_t n = 0;
        plat_mutex_lock(&a->lock);
        uint32_t max = (uint32_t)(b.size / 8);
        n = (uint32_t)a->nrel < max ? (uint32_t)a->nrel : max;
        if (n) {
            memcpy(ipc_guest(b.addr, n * 8ull), a->released, n * 8ull);
            memmove(a->released, a->released + n, (size_t)(a->nrel - n) * 8);
            a->nrel -= (int)n;
        }
        plat_mutex_unlock(&a->lock);
        ipc_out_u32(rs, n);
        return;
    }
    case 6: {   // ContainsAudioOutBuffer(tag) -> bool
        uint64_t tag = ipc_u64(rq, 0);
        uint32_t found = 0;
        plat_mutex_lock(&a->lock);
        for (int i = 0; i < a->nq; i++) found |= a->q[i].tag == tag;
        for (int i = 0; i < a->nrel; i++) found |= a->released[i] == tag;
        plat_mutex_unlock(&a->lock);
        ipc_out_u32(rs, found);
        return;
    }
    case 9: { plat_mutex_lock(&a->lock); uint32_t n = (uint32_t)a->nq; plat_mutex_unlock(&a->lock); ipc_out_u32(rs, n); return; }
    case 10: { plat_mutex_lock(&a->lock); uint64_t n = a->played; plat_mutex_unlock(&a->lock); ipc_out_u64(rs, n); return; }
    case 11: {   // FlushAudioOutBuffers -> bool: every queued buffer counts as played
        plat_mutex_lock(&a->lock);
        uint32_t any = a->nq > 0;
        for (int i = 0; i < a->nq && a->nrel < AO_MAX; i++) a->released[a->nrel++] = a->q[i].tag;
        a->nq = 0;
        a->pos = 0;
        plat_mutex_unlock(&a->lock);
        if (any) kern_event_signal(a->event);
        ipc_out_u32(rs, any);
        return;
    }
    case 12: {   // SetAudioOutVolume(f32)
        float v;
        memcpy(&v, ipc_arg(rq, 0, 4), 4);
        a->volume = isfinite(v) && v >= 0.f ? v : 1.f;
        return;
    }
    case 13: IPC_OUT(rs, a->volume); return;   // GetAudioOutVolume
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void audout_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: case 2: {   // ListAudioOuts(Auto) -> count; B/C names (0x100 each)
        IpcBuffer b = ipc_out_buf(rq, 0);
        uint32_t n = b.size >= 0x100 ? 1 : 0;
        if (n) put_name(&b, "DeviceOut");
        ipc_out_u32(rs, n);
        return;
    }
    case 1: case 3: {   // OpenAudioOut(Auto)(rate, u16 channels, u16 reserved, aruid; A/X name; pid, process)
        uint32_t rate = ipc_u32(rq, 0), ch = ipc_u32(rq, 4) & 0xffff;
        if (rate && rate != AUDIO_RATE) {
            rt_log("audout: OpenAudioOut at %u Hz refused", rate);
            rs->result = AUDIO_INVALID_RATE;
            return;
        }
        IpcBuffer name = ipc_in_buf(rq, 0);
        if (name.size) {
            char req[0x101] = {0};
            memcpy(req, ipc_guest(name.addr, name.size < 0x100 ? name.size : 0x100),
                   name.size < 0x100 ? name.size : 0x100);
            if (req[0] && strcmp(req, "DeviceOut")) {
                rt_log("audout: OpenAudioOut(\"%s\"): no such device", req);
                rs->result = AUDIO_NOT_FOUND;
                return;
            }
        }
        IpcBuffer out = ipc_out_buf(rq, 0);
        put_name(&out, "DeviceOut");
        AudioOut *a = calloc(1, sizeof *a);
        if (!a) rt_fatal("audout: allocation");
        plat_mutex_init(&a->lock);
        a->channels = ch > 2 ? 6 : 2;
        a->state = 1;
        a->volume = 1.0f;
        a->event = kern_event_new();
        a->id = __atomic_add_fetch(&g_ao_serial, 1, __ATOMIC_RELAXED);
        char who[32];
        snprintf(who, sizeof who, "audout%d", a->id);
        a->sink = host_audio_open(who, AUDIO_RATE, a->channels);
        a->running = 1;
        a->thread = plat_thread_start(ao_thread, a, "audout", 256 << 10);
        if (!a->thread) rt_fatal("audout: cannot start the stream thread");
        uint32_t r[4] = {AUDIO_RATE, a->channels, 2, 1};   // rate, channels, PcmFormat Int16, state stopped
        ipc_out(rs, r, sizeof r);
        ipc_out_object(rs, ipc_object_new("audout:u>IAudioOut", ao_handler, a, ao_close));
        rt_log("audout: stream %d open, %u channels (asked %u)", a->id, a->channels, ch);
        return;
    }
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ================================================================ audren:u
#define AUDREN_WORK_BUFFER_BYTES 0x10000u                     // the host keeps its state in host memory
#define AUDREN_BEHAVIOR_OUT 0xb0u
#define AUDREN_RENDER_INFO_OUT 0x10u
#define AUDREN_PERFORMANCE_OUT 0x10u

static uint64_t g_late_times;   // how often the picture was late since audio_text
static int g_ar_serial;
static AudioRenderer *g_ar;     // those that are open, for audio_text
static PlatMutex g_ar_lock;

static int revision_number(uint32_t rev) { return (int)(rev >> 24) - '0'; }

static void need(int ok, const char *what) {
    if (ok) return;
    ipc_backtrace();
    rt_fatal("audren: %s", what);
}

typedef struct { const uint8_t *p, *end; } Reader;
static const uint8_t *take(Reader *in, uint32_t n, const char *what) {
    if ((size_t)(in->end - in->p) < n) {
        rt_log("audren: input section %s (%u bytes) overruns the request", what, n);
        need(0, "update input section size");
    }
    const uint8_t *p = in->p;
    in->p += n;
    return p;
}

static void update_error(AudioRenderer *r, uint32_t result, uint64_t address) {
    if (r->nerrors < 10) r->errors[r->nerrors] = (AudrenError){result, 0, address};
    r->nerrors++;
}

static float finite_or(float v, float otherwise) { return fabsf(v) < 1e6f ? v : otherwise; }

static void voice_reset(ServerVoice *v) {
    memset(v, 0, sizeof *v);
    v->is_new = 1;
}

// Whether the samples of a buffer the program just sent lie within its bytes: the server's own rule, which it has for
// these two formats and which leaves the channels out of account.
static int buffer_fits(const ServerVoice *v, const AudrenWaveBuffer *b) {
    if (b->start < 0 || b->end < 0) return 0;
    const uint32_t last = (uint32_t)(b->start > b->end ? b->start : b->end), rest = last % 14;
    if (v->in.sample_format == FMT_PCM16) return b->size >= (uint64_t)last * 2;
    if (v->in.sample_format == FMT_ADPCM) return b->size >= (uint64_t)last / 14 * 8 + (rest ? 1 + (rest + 1) / 2 : 0);
    return 1;
}

// And whether its memory is there, looked at where it is read first and last.
static void check_buffer(AudioRenderer *r, const ServerVoice *v, const AudrenWaveBuffer *b) {
    if (audio_buffer_empty(b)) return;
    if (!mem_guest_readable(b->address, 1) || !mem_guest_readable(b->address + b->size - 1, 1))
        update_error(r, AUDREN_INVALID_ADDRESS, b->address);
    else if (v->in.sample_format == FMT_ADPCM && !mem_guest_readable(v->in.extra_address, 32))
        update_error(r, AUDREN_INVALID_ADDRESS, v->in.extra_address);
}

static void update_voice(AudioRenderer *r, int slot, const AudrenVoiceIn *in, const AudrenBiquadFloat filters[2]) {
    if (!in->in_use) {   // the rest of the record is left over from the slot's last voice
        ServerVoice *v = &r->voices[slot];
        audio_voice_cut(r, v);
        if (v->in.in_use) voice_reset(v);
        return;
    }
    need(in->id < (uint32_t)r->param.voice_count, "voice id out of range");
    need(in->wave_buffer_index < 4, "wave buffer index");
    need(in->channel_count >= 1 && in->channel_count <= VOICE_CHANNELS, "voice channel count");
    for (uint32_t c = 0; c < in->channel_count; c++)
        need(in->channel_ids[c] >= 0 && in->channel_ids[c] < r->param.voice_count, "voice channel id");
    ServerVoice *v = &r->voices[in->id];
    if (in->is_new) {
        audio_voice_cut(r, v);
        voice_reset(v);
    }
    v->in = *in;
    v->in.volume = finite_or(in->volume, 0);
    for (int f = 0; f < 2; f++) {
        v->filters[f] = filters[f];
        for (int c = 0; c < 3; c++) v->filters[f].numerator[c] = finite_or(filters[f].numerator[c], 0);
        for (int c = 0; c < 2; c++) v->filters[f].denominator[c] = finite_or(filters[f].denominator[c], 0);
    }
    // Ryujinx VoiceInfo.UpdatePlayState: Stop on a playing voice is Stopping until the next render frame.
    if (in->play_state == PLAY_STARTED) v->state = SV_STARTED;
    else if (in->play_state == PLAY_PAUSED) v->state = SV_PAUSED;
    else if (v->state != SV_STOPPED) v->state = SV_STOPPING;
    for (unsigned i = 0; i < 4; i++) {
        if (in->wave_buffers[i].sent) continue;
        if (!buffer_fits(v, &in->wave_buffers[i])) {   // not taken: the slot stays as it was
            update_error(r, AUDREN_INVALID_UPDATE, in->wave_buffers[i].address);
            audio_odd(r, ODD_BUFFER, in->wave_buffers[i].address);
            continue;
        }
        AudrenWaveBuffer *b = &v->buffers[i];
        *b = in->wave_buffers[i];
        if (r->rev < 8) {   // the client leaves these unset: a loop is endless and the whole buffer
            b->loop_count = -1;
            b->loop_start = b->loop_end = 0;
        }
        v->pending[i] = 1;
        check_buffer(r, v, b);
    }
    v->flush += in->flush_wave_buffer_count;
    v->flush_from = in->wave_buffer_index;
    if (in->clear_voice_drop) v->drops = 0;
}

static void drop_buffer(ServerVoice *v, unsigned i) {
    v->valid[i] = 0;
    v->consumed++;
    v->index = (v->index + 1) & 3;
    v->offset = 0;
    v->loops_done = 0;
}

// Each render frame, before the voices sound (Ryujinx VoiceInfo.UpdateParametersForCommandGeneration).
static void voices_prepare(AudioRenderer *r) {
    for (int k = 0; k < r->param.voice_count; k++) {
        ServerVoice *v = &r->voices[k];
        if (!v->in.in_use) continue;
        for (unsigned i = v->flush_from & 3; v->flush; v->flush--, i = (i + 1) & 3) {
            if (v->valid[i] || v->pending[i]) drop_buffer(v, i);   // played or not: the client counts them all
            v->pending[i] = 0;
        }
        if (v->state == SV_STOPPING) {
            for (unsigned i = 0; i < 4; i++) {
                v->pending[i] = 0;
                if (v->valid[i]) drop_buffer(v, i);
            }
            // from its start again, should it play again: nothing of what it played stays in its state
            v->offset = v->fraction = 0;
            v->loops_done = 0;
            v->played = 0;
            v->adpcm[0] = v->adpcm[1] = 0;
            for (int c = 0; c < VOICE_CHANNELS; c++) memset(v->ch[c].history, 0, sizeof v->ch[c].history);
            v->state = SV_STOPPED;
        } else if (v->state == SV_STARTED)
            for (unsigned i = 0; i < 4; i++)
                if (v->pending[i]) {
                    v->pending[i] = 0;
                    v->valid[i] = 1;
                    if (i == v->index) {
                        v->offset = 0;
                        v->loops_done = 0;
                    }
                }
    }
}

static void update_voices(AudioRenderer *r, const uint8_t *in) {
    const size_t stride = r->rev >= 15 ? sizeof(AudrenVoiceInV2) : sizeof(AudrenVoiceIn);
    for (int i = 0; i < r->param.voice_count; i++, in += stride) {
        AudrenVoiceIn v;
        AudrenBiquadFloat f[2] = {0};
        if (r->rev >= 15) {   // REV15 voice: float filters; the fields after them move by 24 bytes
            AudrenVoiceInV2 v2;
            memcpy(&v2, in, sizeof v2);
            memset(&v, 0, sizeof v);
            memcpy(&v, v2.prefix, sizeof v2.prefix);
            memcpy((uint8_t *)&v + 0x3c, v2.tail, sizeof v2.tail);
            memcpy(f, v2.biquads, sizeof f);
        } else {
            memcpy(&v, in, sizeof v);
            for (int k = 0; k < 2; k++) {
                f[k].enable = v.biquads[k].enable;
                for (int c = 0; c < 3; c++) f[k].numerator[c] = v.biquads[k].numerator[c] / 16384.f;
                for (int c = 0; c < 2; c++) f[k].denominator[c] = v.biquads[k].denominator[c] / 16384.f;
            }
        }
        update_voice(r, i, &v, f);
    }
}

// Volumes of the voices' channels into the buffers of their mix, one record per channel resource.
static void update_channels(AudioRenderer *r, const uint8_t *in, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        AudrenChannelIn c;
        memcpy(&c, in + i * sizeof c, sizeof c);
        if (!c.in_use) continue;
        for (int b = 0; b < MIX_BUFFERS; b++) r->channels[i].mix[b] = finite_or(c.mix[b], 0);
    }
}

// ---- performance frames: how long each voice, mix and sink of the last frames took, in microseconds
#define PERF_MAGIC 0x46524550u   // "PERF"

static void perf_begin(AudioRenderer *r) {
    r->perf_start_ns = plat_now_ns();
    if (!r->perf) return;
    PerfFrame *f = &r->perf[r->perf_write];
    f->index = (uint32_t)r->elapsed_frames;
    f->drops = 0;
    f->entries = 0;
    f->start_tick = r->perf_start_ns * 12 / 625;   // the console's 19.2 MHz
}

static void perf_end(AudioRenderer *r) {
    const uint64_t ns = plat_now_ns() - r->perf_start_ns;
    r->mix_ns += ns;
    if (ns > r->mix_ns_max) r->mix_ns_max = ns;
    r->stats.frames++;
    r->stats.mix += ns;
    if (ns > r->stats.mix_max) r->stats.mix_max = ns;
    if (!r->perf) return;
    const int frames = r->param.performance_frame_count + 1;
    r->perf_write = (r->perf_write + 1) % frames;
    if (r->perf_write == r->perf_read) r->perf_read = (r->perf_read + 1) % frames;   // the oldest one goes
}

// The frames since the last update, oldest first: a header, its entries, then the next one; a blank header ends them.
static uint32_t perf_copy(AudioRenderer *r, uint8_t *out, uint64_t size) {
    if (!r->perf || !out) return 0;
    const int v2 = r->rev >= 5;
    const uint32_t head = v2 ? 0x30 : 0x18, entry = v2 ? 0x18 : 0x10;
    const int frames = r->param.performance_frame_count + 1;
    uint32_t at = 0;
    while (r->perf_read != r->perf_write) {
        const PerfFrame *f = &r->perf[r->perf_read];
        const PerfEntry *e = &r->perf_entries[r->perf_read * r->perf_max];
        if (size - at < (uint64_t)head * 2 + (uint64_t)f->entries * entry) break;
        uint8_t *h = out + at;
        uint32_t n = 0, total = 0, next = head;
        for (int i = 0; i < f->entries; i++) {
            if (!e[i].start && !e[i].time) continue;
            const uint32_t w[3] = {e[i].node_id, (uint32_t)e[i].start, (uint32_t)e[i].time};
            memset(h + next, 0, entry);
            memcpy(h + next, w, sizeof w);
            h[next + 12] = e[i].kind;
            next += entry;
            total += (uint32_t)e[i].time;
            n++;
        }
        memset(h, 0, head);
        const uint32_t w[6] = {PERF_MAGIC, n, 0, next, total, v2 ? f->drops : f->index};
        memcpy(h, w, sizeof w);
        if (v2) {
            memcpy(h + 24, &f->start_tick, 8);
            memcpy(h + 32, &f->index, 4);
        }
        at += next;
        r->perf_read = (r->perf_read + 1) % frames;
    }
    if (at && size - at > head) memset(out + at, 0, head);
    return at;
}

// What the frames had to leave out, said once each: by the client's thread, never by the one that mixes.
static void say_oddities(AudioRenderer *r) {
    static const char *const text[ODD_COUNT] = {
        [ODD_MEMORY] = "sound data in memory that is not there (address %#llx): silent",
        [ODD_BUFFER] = "a wave buffer (address %#llx) is too small for its samples: refused",
        [ODD_FORMAT] = "voices in sample format %llu are not implemented: silent",
        [ODD_EFFECT] = "effect type %llu with parameters or mix buffers it cannot have: left out",
        [ODD_EFFECT_TYPE] = "effect type %llu is not implemented: left out",
        [ODD_MIX_CYCLE] = "%llu submixes send to each other in a circle: silent",
        [ODD_SINK] = "a sink with parameters it cannot have (%#llx): silent",
        [ODD_UNSTABLE] = "a filter ran away (voice or effect type %llu) and was reset",
    };
    for (int i = 0; i < ODD_COUNT; i++) {
        if (!r->odd[i].count || r->odd[i].said) continue;
        char line[160];
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
        snprintf(line, sizeof line, text[i], (unsigned long long)r->odd[i].first);
#pragma GCC diagnostic pop
        rt_log("audren: WARNING: %s", line);
        r->odd[i].said = 1;
    }
}

// ---- for the log
// Which thread feeds the renderer, and how long it stayed away between two updates.
#define FEEDER_AFTER 200   // updates by one thread: a second; the one that only sets the renderer up is not it
static void note_update(AudioRenderer *r) {
    const uint64_t now = plat_now_ns(), id = kern_thread_id();
    KernSpent s;
    kern_spent(&s);
    if (id != r->client) r->client = id, r->fed = 0;
    else {
        const uint64_t core = s.wait[0] - r->spent.wait[0];
        r->stats.core += core;
        if (core > r->stats.core_max) r->stats.core_max = core;
        if (now - r->updated > r->stats.late) {
            r->stats.late = now - r->updated;
            for (int i = 0; i < 5; i++) r->stats.spent.wait[i] = s.wait[i] - r->spent.wait[i];
            r->stats.spent.cpu = s.cpu - r->spent.cpu;
        }
        if (++r->fed == FEEDER_AFTER) host_audio_feeder();
    }
    r->updated = now;
    r->spent = s;
}

// (Also asked for after a crash, whose thread may hold a lock.)
static int try_lock(PlatMutex *m) {
    for (int i = 0; !plat_mutex_try(m); i++) {
        if (i == 100) return 0;
        plat_sleep_ns(100000);
    }
    return 1;
}

#define TEXT_EVERY_NS 9500000000ull
int audio_text(char *buf, size_t n) {
    if (!try_lock(&g_ar_lock)) return 0;
    int done = 0;
    for (AudioRenderer *r = g_ar; r && !done; r = r->next) {
        const uint64_t now = plat_now_ns();
        if (now - r->stats.since < TEXT_EVERY_NS || !try_lock(&r->lock)) continue;
        const AudioStats s = r->stats;
        HostAudioStats h;
        const int device = audio_mixer_stats(r, &h);
        r->stats = (AudioStats){.since = now};
        plat_mutex_unlock(&r->lock);
        if (!s.sounding) continue;
        done = 1;
        const double frame = 1e3 * r->param.sample_count / r->param.sample_rate, per = (double)s.frames;
        char queue[200] = "";
        if (device)
            snprintf(queue, sizeof queue, "device: %.0f of %.0f ms queued at the lowest, %u holes (%.0f ms, longest "
                     "%.0f), %.0f ms dropped; ", h.low == ~0u ? 0 : h.low / 48., h.queue / 48., h.holes, h.silent / 48.,
                     h.longest / 48., h.dropped / 48.);
        const uint64_t *w = s.spent.wait;
        snprintf(buf, n, "%llu frames of %.0f ms in %.1f s, %.1f voices, mixed in %.2f ms (at most %.2f); picture late "
                 "%llu times, sound slowed for %.0f ms, voices paused for %.0f; %sits own effects: waited for %llu "
                 "times (at most %.1f ms), given up %llu times; voices without data: %llu ADPCM (at most %.0f ms), "
                 "%llu others (%.0f); updates at most %.1f ms apart (%.1f for its core, %.1f lock, %.1f condition, "
                 "%.1f address, %.1f event, %.1f CPU); its thread waited %.1f ms for its core (at most %.1f)",
                 (unsigned long long)s.frames, frame, (now - s.since) / 1e9, (double)s.sounding / per,
                 s.mix / 1e6 / per, s.mix_max / 1e6,
                 (unsigned long long)__atomic_exchange_n(&g_late_times, 0, __ATOMIC_RELAXED), s.slowed * frame,
                 s.paused * frame, queue, (unsigned long long)s.waits, s.wait_max / 1e6, (unsigned long long)s.lost,
                 (unsigned long long)s.dry[0], s.dry_max[0] * frame, (unsigned long long)s.dry[1],
                 s.dry_max[1] * frame, s.late / 1e6, w[0] / 1e6, w[1] / 1e6, w[2] / 1e6, w[3] / 1e6, w[4] / 1e6,
                 s.spent.cpu / 1e6, s.core / 1e6, s.core_max / 1e6);
    }
    plat_mutex_unlock(&g_ar_lock);
    return done;
}

static uint32_t effect_out_bytes(int rev) { return rev >= 9 ? 0x90u : 0x10u; }

static void request_update(AudioRenderer *r, const uint8_t *input, uint64_t in_size, uint8_t *output,
                           uint64_t out_size, uint8_t *perf, uint64_t perf_size) {
    need(in_size >= sizeof(AudrenHeader), "update input too small");
    AudrenHeader h;
    memcpy(&h, input, sizeof h);
    need(h.total >= sizeof h && h.total <= in_size, "update total size");
    Reader in = {input + sizeof h, input + h.total};
    plat_mutex_lock(&r->lock);
    const int rev = r->rev = revision_number(h.revision);
    r->updates++;
    note_update(r);
    const int vc = r->param.voice_count, ec = r->param.effect_count, sc = r->param.sink_count;
    const uint32_t npools = r->npools;
    if (!r->logged) {
        r->logged = 1;
        rt_log("audren: first update REV%d: behavior=%u pools=%u voices=%u channels=%u effects=%u mixes=%u sinks=%u "
               "perf=%u splitters=%u render=%u total=%u out=%llu", rev, h.behavior, h.memory_pools, h.voices,
               h.voice_resources, h.effects, h.mixes, h.sinks, h.performance, h.splitters, h.render_info, h.total,
               (unsigned long long)out_size);
    }
    r->nerrors = 0;
    const uint8_t *behavior = take(&in, h.behavior, "behavior");
    if (h.behavior >= sizeof(AudrenBehaviorIn)) {
        AudrenBehaviorIn b;
        memcpy(&b, behavior, sizeof b);
        r->behavior_flags = b.flags;
    }
    need(h.memory_pools == npools * sizeof(AudrenPoolIn), "memory pool section size");
    const uint8_t *pools = take(&in, h.memory_pools, "memory pools");
    const uint32_t nchannels = h.voice_resources / (uint32_t)sizeof(AudrenChannelIn);
    need(h.voice_resources == nchannels * sizeof(AudrenChannelIn) && nchannels <= (uint32_t)vc,
         "voice channel section size");
    const uint8_t *channels = take(&in, h.voice_resources, "voice channels");
    const size_t stride = rev >= 15 ? sizeof(AudrenVoiceInV2) : sizeof(AudrenVoiceIn);
    need(h.voices == (uint32_t)vc * stride, "voice section size");
    const uint8_t *voices = take(&in, h.voices, "voices");
    need(h.effects == (uint32_t)ec * sizeof(AudrenEffectIn), "effect section size");
    const uint8_t *effects = take(&in, h.effects, "effects");
    const uint8_t *splitters = take(&in, h.splitters, "splitters");
    const uint8_t *mixes = take(&in, h.mixes, "mixes");
    need(h.sinks == (uint32_t)sc * sizeof(AudrenSinkIn), "sink section size");
    const uint8_t *sinks = take(&in, h.sinks, "sinks");
    const uint8_t *performance = take(&in, h.performance, "performance");
    take(&in, h.render_info, "render info");
    need(in.p == in.end, "unconsumed update input");

    update_channels(r, channels, nchannels);
    update_voices(r, voices);
    const char *wrong = audio_mixer_splitters(r, splitters, h.splitters);
    need(!wrong, wrong);
    wrong = audio_mixer_mixes(r, mixes, h.mixes);
    need(!wrong, wrong);
    audio_mixer_effects(r, (const AudrenEffectIn *)(const void *)effects);
    memcpy(r->sinks, sinks, h.sinks);
    audio_mixer_sinks(r);
    uint32_t detail = 0;
    static int detail_said;
    if (h.performance >= 4) memcpy(&detail, performance, 4);
    if (detail && !__atomic_exchange_n(&detail_said, 1, __ATOMIC_RELAXED))
        rt_log("audren: WARNING: performance details (of node %#x) are not measured: the frames have none", detail);

    AudrenHeader o = {0};
    const uint32_t eo = effect_out_bytes(rev);
    o.revision = AUDREN_REV(rev >= 1 ? rev : 1);
    o.memory_pools = npools * sizeof(AudrenPoolOut);
    o.voices = (uint32_t)vc * sizeof(AudrenVoiceOut);
    o.effects = (uint32_t)ec * eo;
    o.sinks = (uint32_t)sc * sizeof(AudrenSinkOut);
    o.performance = AUDREN_PERFORMANCE_OUT;
    o.behavior = AUDREN_BEHAVIOR_OUT;
    o.render_info = rev >= 5 ? AUDREN_RENDER_INFO_OUT : 0;
    o.total = (uint32_t)sizeof o + o.memory_pools + o.voices + o.effects + o.sinks + o.performance + o.behavior +
              o.render_info;
    if (o.total > out_size) {
        rt_log("audren: output needs %u bytes, the client gave %llu", o.total, (unsigned long long)out_size);
        need(0, "update output size");
    }
    memset(output, 0, out_size);
    uint8_t *w = output;
    memcpy(w, &o, sizeof o);
    w += sizeof o;
    for (uint32_t i = 0; i < npools; i++) {   // attach / detach requests complete at once
        AudrenPoolIn pool;
        memcpy(&pool, pools + i * sizeof pool, sizeof pool);
        uint32_t s = pool.state;
        if (s == POOL_REQUEST_ATTACH) s = POOL_ATTACHED;
        else if (s == POOL_REQUEST_DETACH) s = POOL_DETACHED;
        r->pool_state[i] = s;
        AudrenPoolOut po = {s, {0}};
        memcpy(w, &po, sizeof po);
        w += sizeof po;
    }
    for (int i = 0; i < vc; i++) {
        AudrenVoiceOut vo = {r->voices[i].played, r->voices[i].consumed, r->voices[i].drops};
        memcpy(w, &vo, sizeof vo);
        w += sizeof vo;
    }
    for (int i = 0; i < ec; i++, w += eo) audio_mixer_effect_out(r, i, w, eo);
    for (int i = 0; i < sc; i++) {
        AudrenSinkOut so = {audio_mixer_sink_written(r, i), 0, {0}};
        memcpy(w, &so, sizeof so);
        w += sizeof so;
    }
    const uint32_t written = perf_copy(r, perf, perf_size);
    memcpy(w, &written, 4);
    w += AUDREN_PERFORMANCE_OUT;
    const uint32_t errors = r->nerrors < 10 ? r->nerrors : 10;
    memcpy(w, r->errors, errors * sizeof *r->errors);
    memcpy(w + 0xa0, &errors, 4);
    w += AUDREN_BEHAVIOR_OUT;
    if (o.render_info) memcpy(w, &r->elapsed_frames, 8);
    say_oddities(r);
    plat_mutex_unlock(&r->lock);
}

static float g_device_volume = 1.0f;

// ---- a picture that is late
// A cutscene's music goes on while its picture stands or loses frames. A program may compare the two and hold its sound
// in a pause until the picture is there, which on the console never happens and here would tear holes into the music.
// The profile names the function that does it ([sound] late_pause: called through a pointer with an object, whether to
// pause, and the reason); then the sound goes on slower instead, at its own pitch, and the picture catches up.
// FF_LATE_PAUSE=1 leaves the program its pause.
static uint64_t g_late, g_late_why;     // since when; the reason's address
static GuestFn g_late_pause;

static float late_by(void) {   // how much longer a frame lasts
    const uint64_t since = __atomic_load_n(&g_late, __ATOMIC_RELAXED);
    const uint64_t ms = since ? (plat_now_ns() - since) / 1000000 : 0;
    // (a pause that a program forgot to end must not slow the sound for ever)
    return !since || ms > 120000 ? 0 : ms < 1000 ? 0.25f : 0.5f;
}

static void late_pause(Cpu *c) {
    if (c->x[2] != g_late_why) {
        g_late_pause(c);
        return;
    }
    if (!(c->x[1] & 1)) {
        __atomic_store_n(&g_late, 0, __ATOMIC_RELAXED);
    } else if (late_by() == 0) {
        __atomic_store_n(&g_late, plat_now_ns(), __ATOMIC_RELAXED);
        __atomic_fetch_add(&g_late_times, 1, __ATOMIC_RELAXED);
    }
}

void audio_install(void) {   // boot.c, when the dispatch table exists
    static const uint64_t at[] = {NX_SOUND_LATE_PAUSE};   // the function's offset in the module, and the reason's
    const char *own = plat_getenv("FF_LATE_PAUSE");
    if (!at[0]) return;
    const RtLoaded *m = NULL;
    for (int i = 0; i < ldr_count(); i++)
        if (!strcmp(ldr_module(i)->name, NX_SOUND_LATE_PAUSE_MODULE)) m = ldr_module(i);
    g_late_pause = m ? rt_dispatch_lookup(m->base + at[0]) : NULL;
    g_late_why = m ? m->base + at[1] : 0;
    const int done = g_late_pause && !(own && atoi(own)) && rt_dispatch_reroute(m->base + at[0], late_pause);
    rt_log("audio: while the picture is late, the sound %s", done ? "slows down" : "pauses, as the program wants it");
}

// Before a frame: a client that is late with its own effects gets time for them (audio_mixer_ahead). While the device
// has sound left nothing is heard of that, then a short silence, where 25 ms of sound would be lost and others
// repeated. 1: it took some.
// The program may be waiting too: a scene that ends has taken the effect from the thread that works on it, and waits for
// the sound thread to tell the renderer, which it does at the next event. So the event comes meanwhile as it always does.
#define CLIENT_LATE_NS 100000000ull   // it stands: a pause, or a program that stopped its effects without a word
static int client_catches_up(AudioRenderer *r, uint64_t frame_ns) {
    const uint64_t from = plat_now_ns();
    for (uint64_t took = 0, told = 0;; took = plat_now_ns() - from) {
        const int last = took >= CLIENT_LATE_NS;
        plat_mutex_lock(&r->lock);
        const int late = r->state == 0 && audio_mixer_ahead(r, last);
        if (took && (last || !late)) {
            r->stats.waits++;
            if (took > r->stats.wait_max) r->stats.wait_max = took;
            r->stats.lost += (uint64_t)late;
        }
        plat_mutex_unlock(&r->lock);
        if (last || !late) return took != 0;
        if (took - told >= frame_ns) told = took, kern_event_signal(r->event);
        plat_sleep_ns(500000);
    }
}

// One frame per turn. The host's audio device sets the pace where it has a clock to give (host_audio_pace); else, and
// while nothing plays, a timer does.
static void render_thread(void *p) {
    AudioRenderer *r = p;
    plat_thread_name("audren");
    host_audio_thread();
    _mm_setcsr(_mm_getcsr() | 0x8040);   // decaying filters: denormals are 0
    const uint64_t frame_ns = (uint64_t)r->param.sample_count * 1000000000ull / (uint64_t)r->param.sample_rate;
    uint64_t next = plat_now_ns() + frame_ns;
    while (__atomic_load_n(&r->running, __ATOMIC_ACQUIRE)) {
        const int64_t wait = __atomic_load_n(&r->state, __ATOMIC_RELAXED) ? -1 : audio_mixer_pace(r);
        uint64_t now = plat_now_ns();
        if (wait > 0) {
            plat_sleep_ns((uint64_t)wait);
            continue;
        }
        if (wait == 0) next = now + frame_ns;
        else {
            if (next > now) plat_sleep_ns(next - now);
            else if (now - next > 100000000ull) next = now;
            next += frame_ns;
        }
        if (audio_mixer_rest(r)) continue;
        if (client_catches_up(r, frame_ns)) next = plat_now_ns() + frame_ns;
        plat_mutex_lock(&r->lock);
        const int plays = r->state == 0;
        const float slower = late_by();
        if (plays) {
            perf_begin(r);
            voices_prepare(r);
            audio_mixer_render(r);
            perf_end(r);
            r->elapsed_frames++;
            r->stats.slowed += slower > 0;
        }
        plat_mutex_unlock(&r->lock);
        if (plays) audio_mixer_output(r, g_device_volume, slower);
        kern_event_signal(r->event);
    }
}

static void renderer_handler(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    AudioRenderer *r = o->state;
    switch (rq->cmd) {
    case 0: ipc_out_u32(rs, (uint32_t)r->param.sample_rate); return;
    case 1: ipc_out_u32(rs, (uint32_t)r->param.sample_count); return;
    case 2: ipc_out_u32(rs, (uint32_t)r->param.mix_buffer_count); return;
    case 3: ipc_out_u32(rs, r->state); return;
    case 4: case 10: {   // RequestUpdate(Auto): in(input); out(output), out(performance)
        IpcBuffer in = ipc_in_buf(rq, 0), out = ipc_out_buf(rq, 0), perf = ipc_out_buf(rq, 1);
        need(in.size && out.size, "RequestUpdate buffers");
        request_update(r, ipc_guest(in.addr, in.size), in.size, ipc_guest(out.addr, out.size), out.size,
                       perf.size ? ipc_guest(perf.addr, perf.size) : NULL, perf.size);
        return;
    }
    case 5: case 6:   // Start, Stop
        plat_mutex_lock(&r->lock);
        __atomic_store_n(&r->state, rq->cmd == 5 ? 0 : 1, __ATOMIC_RELAXED);
        plat_mutex_unlock(&r->lock);
        rt_log("audren: renderer %d %s", r->id, rq->cmd == 5 ? "started" : "stopped");
        return;
    case 7: ipc_out_copy(rs, kern_event_readable(r->event)); return;   // QuerySystemEvent
    case 8: r->time_limit = ipc_u32(rq, 0); return;                    // SetRenderingTimeLimit
    case 9: ipc_out_u32(rs, r->time_limit ? r->time_limit : 100); return;
    case 12: memcpy(&r->voice_drop, ipc_arg(rq, 0, 4), 4); return;    // SetVoiceDropParameter
    case 13: IPC_OUT(rs, r->voice_drop); return;                       // GetVoiceDropParameter
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void renderer_close(void *p) {
    AudioRenderer *r = p;
    plat_mutex_lock(&g_ar_lock);
    for (AudioRenderer **at = &g_ar; *at; at = &(*at)->next)
        if (*at == r) {
            *at = r->next;
            break;
        }
    plat_mutex_unlock(&g_ar_lock);
    __atomic_store_n(&r->running, 0, __ATOMIC_RELEASE);
    plat_thread_join(r->thread);
    const double frames = r->elapsed_frames ? (double)r->elapsed_frames : 1;
    rt_log("audren: renderer %d closed after %llu frames (%.3f ms each, %.3f at most), %llu updates", r->id,
           (unsigned long long)r->elapsed_frames, (double)r->mix_ns / frames / 1e6, (double)r->mix_ns_max / 1e6,
           (unsigned long long)r->updates);
    for (int i = 0; i < ODD_COUNT; i++)
        if (r->odd[i].count) rt_log("audren: renderer %d: oddity %d counted %llu times", r->id, i,
                                    (unsigned long long)r->odd[i].count);
    audio_mixer_close(r);
    kern_handle_close(r->event);
    free(r->voices);
    free(r->channels);
    free(r->mixes);
    free(r->effects);
    free(r->sinks);
    free(r->pool_state);
    free(r->perf);
    free(r->perf_entries);
    free(r);
}

static AudioRenderer *renderer_open(const AudrenParameter *p) {
    AudioRenderer *r = calloc(1, sizeof *r);
    need(r != NULL, "renderer allocation");
    r->param = *p;
    r->rev = revision_number(p->revision);
    r->npools = (uint32_t)p->effect_count + 4u * (uint32_t)p->voice_count;
    r->voices = calloc((size_t)p->voice_count, sizeof *r->voices);
    r->channels = calloc((size_t)p->voice_count, sizeof *r->channels);
    r->mixes = calloc((size_t)p->submix_count + 1, sizeof *r->mixes);
    r->effects = calloc((size_t)p->effect_count + 1, sizeof *r->effects);
    r->sinks = calloc((size_t)p->sink_count, sizeof *r->sinks);
    r->pool_state = calloc(r->npools, sizeof *r->pool_state);
    need(r->voices && r->channels && r->mixes && r->effects && r->sinks && r->pool_state, "renderer tables");
    for (int i = 0; i < p->voice_count; i++) voice_reset(&r->voices[i]);
    if (p->performance_frame_count > 0) {
        const size_t frames = (size_t)p->performance_frame_count + 1;
        r->perf_max = p->voice_count + p->submix_count + p->sink_count + 1;
        r->perf = calloc(frames, sizeof *r->perf);
        r->perf_entries = calloc(frames * (size_t)r->perf_max, sizeof *r->perf_entries);
        need(r->perf && r->perf_entries, "performance frames");
    }
    plat_mutex_init(&r->lock);
    audio_source_init();
    audio_mixer_open(r);
    r->event = kern_event_new();
    r->state = 1;
    r->running = 1;
    r->id = __atomic_add_fetch(&g_ar_serial, 1, __ATOMIC_RELAXED);
    r->thread = plat_thread_start(render_thread, r, "audren", 256 << 10);
    if (!r->thread) rt_fatal("audren: cannot start the render thread");
    plat_mutex_lock(&g_ar_lock);
    r->next = g_ar;
    r->stats.since = plat_now_ns();
    g_ar = r;
    plat_mutex_unlock(&g_ar_lock);
    rt_log("audren: renderer %d open %d Hz x%d, mix buffers %d, voices %d, effects %d, submixes %d, sinks %d, "
           "splitters %d/%d, performance frames %d, REV%d", r->id, p->sample_rate, p->sample_count, p->mix_buffer_count,
           p->voice_count, p->effect_count, p->submix_count, p->sink_count, p->splitter_count,
           p->splitter_destination_count, p->performance_frame_count, r->rev);
    return r;
}

// ---- IAudioDevice
static const char *const DEVICE_NAMES[] = {"AudioTvOutput", "AudioStereoJackOutput", "AudioBuiltInSpeakerOutput"};
static uint32_t g_ev_device[3];   // system (device change), input, output events; never signalled
static PlatMutex g_dev_lock;
static int g_dev_ready;

static uint32_t device_event(int i) {
    if (!__atomic_load_n(&g_dev_ready, __ATOMIC_ACQUIRE)) rt_fatal("audren: device events before init");
    plat_mutex_lock(&g_dev_lock);
    if (!g_ev_device[i]) g_ev_device[i] = kern_event_new();
    uint32_t e = g_ev_device[i];
    plat_mutex_unlock(&g_dev_lock);
    return e;
}

static void device_handler(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: case 6: case 14: {   // ListAudioDeviceName(Auto), ListAudioOutputDeviceName -> count; names 0x100 each
        IpcBuffer b = ipc_out_buf(rq, 0);
        uint32_t n = 0;
        for (; n < 3 && (n + 1) * 0x100ull <= b.size; n++) {
            IpcBuffer e = {b.addr + n * 0x100ull, 0x100, 0};
            put_name(&e, DEVICE_NAMES[n]);
        }
        ipc_out_u32(rs, n);
        return;
    }
    case 1: case 7: {   // SetAudioDeviceOutputVolume(Auto)(f32; name)
        float v;
        memcpy(&v, ipc_arg(rq, 0, 4), 4);
        g_device_volume = isfinite(v) ? v : 1.0f;
        return;
    }
    case 2: case 8: IPC_OUT(rs, g_device_volume); return;   // GetAudioDeviceOutputVolume(Auto)
    case 3: case 10: case 13: {   // GetActiveAudioDeviceName(Auto), GetActiveAudioOutputDeviceName: docked -> TV
        IpcBuffer b = ipc_out_buf(rq, 0);
        put_name(&b, DEVICE_NAMES[0]);
        return;
    }
    case 4: ipc_out_copy(rs, kern_event_readable(device_event(0))); return;    // QueryAudioDeviceSystemEvent
    case 5: ipc_out_u32(rs, 2); return;                                        // GetActiveChannelCount
    case 11: ipc_out_copy(rs, kern_event_readable(device_event(1))); return;   // QueryAudioDeviceInputEvent
    case 12: ipc_out_copy(rs, kern_event_readable(device_event(2))); return;   // QueryAudioDeviceOutputEvent
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void audren_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: {   // OpenAudioRenderer(param, pad, work size, aruid; copy tmem, process; pid)
        AudrenParameter p;
        memcpy(&p, ipc_arg(rq, 0, sizeof p), sizeof p);
        uint64_t work = ipc_u64(rq, 0x38);
        need(p.sample_rate == 48000 || p.sample_rate == 32000, "unsupported output rate");
        need(p.sample_count > 0 && p.sample_count <= MAX_FRAME, "sample count");
        need(p.voice_count > 0 && p.voice_count <= 1024 && p.sink_count > 0 && p.sink_count <= 256 &&
                 p.effect_count >= 0 && p.effect_count <= 4096 && p.submix_count >= 0 && p.submix_count < 256 &&
                 p.mix_buffer_count >= 0 && p.mix_buffer_count <= 256 * MIX_BUFFERS && p.splitter_count >= 0 &&
                 p.splitter_count <= 4096 && p.splitter_destination_count >= 0 &&
                 p.splitter_destination_count <= 65536 && p.performance_frame_count >= 0 &&
                 p.performance_frame_count <= 256,
             "renderer counts");
        if (rq->ncopy >= 1) {
            IpcTransferMemory *tm = kern_handle_get(rq->copy[0], KERN_TMEM);
            if (!tm || tm->size < work)
                rt_log("audren: work buffer %#llx bytes, transfer memory %#llx", (unsigned long long)work,
                       (unsigned long long)(tm ? tm->size : 0));
        }
        ipc_out_object(rs, ipc_object_new("audren:u>IAudioRenderer", renderer_handler, renderer_open(&p),
                                          renderer_close));
        return;
    }
    case 1: {   // GetWorkBufferSize(param) -> u64
        AudrenParameter p;
        memcpy(&p, ipc_arg(rq, 0, sizeof p), sizeof p);
        need(p.sample_rate == 48000 || p.sample_rate == 32000, "GetWorkBufferSize: unsupported output rate");
        ipc_out_u64(rs, AUDREN_WORK_BUFFER_BYTES);
        return;
    }
    case 2: case 4:   // GetAudioDeviceService(aruid), GetAudioDeviceServiceWithRevisionInfo(revision, aruid)
        ipc_out_object(rs, ipc_object_new("audren:u>IAudioDevice", device_handler, NULL, NULL));
        return;
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ================================================================ mm:u
// The multimedia clock manager (nn::mmnv, used by the video decoder's NvMMLite in subsdk0): requests a clock range
// per module (Ram, Cpu, Nvdec, ...) and reads it back. Nothing to set on a host; each module reports the top of the
// last range it asked for. Command ids per switchbrew "MM services".
static struct { PlatMutex lock; uint32_t next_id; uint32_t module[64], rate[64]; } g_mm;

static void mm_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    plat_mutex_lock(&g_mm.lock);
    switch (rq->cmd) {
    case 0: case 1: break;   // InitializeOld(module, priority, clear mode), FinalizeOld(module)
    case 2: g_mm.rate[ipc_u32(rq, 0) & 63] = ipc_u32(rq, 8); break;   // SetAndWaitOld(module, min, max)
    case 3: ipc_out_u32(rs, g_mm.rate[ipc_u32(rq, 0) & 63]); break;   // GetOld(module) -> rate
    case 4: {   // Initialize(module, priority, clear mode) -> request id
        uint32_t id = ++g_mm.next_id;
        g_mm.module[id & 63] = ipc_u32(rq, 0) & 63;
        ipc_out_u32(rs, id);
        break;
    }
    case 5: break;   // Finalize(request id)
    case 6: g_mm.rate[g_mm.module[ipc_u32(rq, 0) & 63]] = ipc_u32(rq, 8); break;   // SetAndWait(id, min, max)
    case 7: ipc_out_u32(rs, g_mm.rate[g_mm.module[ipc_u32(rq, 0) & 63]]); break;   // Get(id) -> rate
    default: plat_mutex_unlock(&g_mm.lock); ipc_unimplemented(o, rq, rs); return;
    }
    plat_mutex_unlock(&g_mm.lock);
    if (rt_trace & RT_TRACE_IPC) rt_log("mm:u: command %u", rq->cmd);
}

IpcObject *audio_open(const char *name) {
    if (!strcmp(name, "audout:u") || !strcmp(name, "audout:a")) return ipc_object_new(name, audout_service, NULL, NULL);
    if (!strcmp(name, "audren:u") || !strcmp(name, "audren:a")) return ipc_object_new(name, audren_service, NULL, NULL);
    if (!strcmp(name, "mm:u")) return ipc_object_new(name, mm_service, NULL, NULL);
    return NULL;
}

void audio_init(void) {   // services_init, before any guest thread
    plat_mutex_init(&g_dev_lock);
    plat_mutex_init(&g_ar_lock);
    plat_mutex_init(&g_mm.lock);
    __atomic_store_n(&g_dev_ready, 1, __ATOMIC_RELEASE);
}
