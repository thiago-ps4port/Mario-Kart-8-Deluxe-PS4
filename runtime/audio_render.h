// The audio renderer (audren:u) between its IPC side (services_audio.c), the sound of one frame (audio_mixer.c), the
// voices' sample data (audio_source.c) and the effects (audio_effects.c, audio_reverb.c).
//
// Samples are floats in units of one 16-bit step (full scale is 32768) from the voices' sources to the sinks: what the
// client's aux buffers hold as int32 has the same scale.
//
// Wire structs and voice lifetime adapted from TotK Recomp runtime/audren.h (MIT; from MacNativeGames
// games/totk/runtime @ b75be8c, MIT, Copyright (c) 2026 MacNativeGames contributors; its voice lifetime ported from
// Ryujinx.Audio VoiceInfo / DataSourceHelper, MIT, Copyright (c) Ryujinx Team and Contributors). Wire layouts per the
// public libnx audren.h.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "platform.h"
#include "rt.h"
#include "services_host.h"

// ---- the wire: RequestUpdate's sections (services_audio.c names their order)
typedef struct {
    int32_t sample_rate, sample_count, mix_buffer_count, submix_count, voice_count, sink_count, effect_count,
        performance_frame_count;
    uint8_t voice_drop_enabled, unknown, rendering_device, execution_mode;
    int32_t splitter_count, splitter_destination_count;
    uint32_t external_context_size, revision;
} AudrenParameter;
_Static_assert(sizeof(AudrenParameter) == 0x34, "AudioRendererParameterInternal");

typedef struct {
    uint32_t revision, behavior, memory_pools, voices, voice_resources, effects, mixes, sinks, performance,
        splitters, render_info, reserved[4], total;
} AudrenHeader;
_Static_assert(sizeof(AudrenHeader) == 0x40, "UpdateDataHeader");

typedef struct { uint32_t revision, pad; uint64_t flags; } AudrenBehaviorIn;
typedef struct { uint32_t result, pad; uint64_t address; } AudrenError;

typedef struct { uint64_t address, size; uint32_t state, pad[3]; } AudrenPoolIn;
typedef struct { uint32_t state, pad[3]; } AudrenPoolOut;
enum { POOL_INVALID, POOL_NEW, POOL_REQUEST_DETACH, POOL_DETACHED, POOL_REQUEST_ATTACH, POOL_ATTACHED, POOL_RELEASED };

#define MIX_BUFFERS 24   // buffers one mix has at most
typedef struct { uint32_t id; float mix[MIX_BUFFERS]; uint8_t in_use, pad[11]; } AudrenChannelIn;
_Static_assert(sizeof(AudrenChannelIn) == 0x70, "voice channel resource");
typedef struct { uint8_t enable, pad; int16_t numerator[3], denominator[2]; } AudrenBiquad;
typedef struct { uint8_t enable, pad[3]; float numerator[3], denominator[2]; } AudrenBiquadFloat;

typedef struct {
    uint64_t address, size;
    int32_t start, end;
    uint8_t loop, end_of_stream, sent, pad;
    int32_t loop_count;                 // this and the loop points: from REV8 on, unset memory before
    uint64_t context_address, context_size;
    int32_t loop_start, loop_end;
} AudrenWaveBuffer;
_Static_assert(sizeof(AudrenWaveBuffer) == 0x38, "wave buffer");

typedef struct {
    uint32_t id, node_id;
    uint8_t is_new, in_use, play_state, sample_format;
    uint32_t sample_rate;
    int32_t priority, sort_order;
    uint32_t channel_count;
    float pitch, volume;
    AudrenBiquad biquads[2];
    uint32_t wave_buffer_count;
    uint16_t wave_buffer_index, pad0;
    uint32_t pad1;
    uint64_t extra_address, extra_size; // DSP-ADPCM: its 16 coefficients
    int32_t mix_id;
    uint32_t splitter_id;
    AudrenWaveBuffer wave_buffers[4];
    int32_t channel_ids[6];
    uint8_t clear_voice_drop, flush_wave_buffer_count, pad2[2], flags, pad3, src_quality, pad4[17];
} AudrenVoiceIn;
_Static_assert(sizeof(AudrenVoiceIn) == 0x170, "voice in parameter");
// REV15 widens only the two filter records (Q14 -> float); the fields after them move by 24 bytes.
typedef struct { uint8_t prefix[0x24]; AudrenBiquadFloat biquads[2]; uint8_t tail[0x134]; } AudrenVoiceInV2;
_Static_assert(sizeof(AudrenVoiceInV2) == 0x188, "REV15 voice in parameter");
typedef struct { uint64_t played_samples; uint32_t wave_buffers_consumed, voice_drops; } AudrenVoiceOut;
enum { PLAY_STARTED, PLAY_STOPPED, PLAY_PAUSED };
enum { FMT_INVALID, FMT_PCM8, FMT_PCM16, FMT_PCM24, FMT_PCM32, FMT_PCMF32, FMT_ADPCM };
enum { VOICE_RESET_PLAYED_AT_LOOP = 1, VOICE_SKIP_PITCH_AND_SRC = 2 };   // AudrenVoiceIn.flags, from REV5 on

#define MIX_NONE 0x7fffffff   // a voice or mix without a mix as its destination: its splitter's, if it has one
#define MIX_FINAL 0
typedef struct {
    float volume;
    uint32_t sample_rate;
    int32_t buffer_count;
    uint8_t in_use, dirty, pad0[2];
    int32_t mix_id;
    uint32_t effect_count, node_id, pad1[2];
    float mix[MIX_BUFFERS][MIX_BUFFERS];
    int32_t dest_mix_id;
    uint32_t dest_splitter_id, pad2;
} AudrenMixIn;
_Static_assert(sizeof(AudrenMixIn) == 0x930, "mix in parameter");
// From REV7 on the section may be this header with only the mixes that changed after it.
typedef struct { uint32_t magic; int32_t count; uint8_t pad[0x18]; } AudrenDirtyMixes;
_Static_assert(sizeof(AudrenDirtyMixes) == 0x20, "dirty mix header");

typedef struct {
    uint8_t type, in_use, pad0[2];
    uint32_t node_id;
    uint64_t pad1[3];
    char name[0x100];                   // a circular buffer sink has its parameters here
    uint32_t input_count;
    int8_t inputs[6];
    uint8_t pad2, downmix_enabled;
    float downmix[4];                   // front, centre, low frequency, back
} AudrenSinkIn;
_Static_assert(sizeof(AudrenSinkIn) == 0x140, "sink in parameter");
typedef struct {
    uint64_t address;
    uint32_t size, channels, samples, last_read;
    uint8_t format, reserved[3], input[6], pad[2];
} AudrenCircularSink;
_Static_assert(offsetof(AudrenCircularSink, input) == 28, "circular buffer sink");
typedef struct { uint32_t last_written_offset, pad0; uint64_t pad1[3]; } AudrenSinkOut;
enum { SINK_INVALID, SINK_DEVICE, SINK_CIRCULAR };

typedef struct {
    uint8_t type, is_new, enabled, pad0;
    int32_t mix_id;
    uint64_t buffer_address, buffer_size;
    int32_t order;
    uint32_t pad1;
    uint8_t specific[0xa0];             // by type: audio_effects.h
} AudrenEffectIn;
_Static_assert(sizeof(AudrenEffectIn) == 0xc0, "effect in parameter");

typedef struct { uint32_t magic, infos, destinations, pad[5]; } AudrenSplitterHeader;
typedef struct { uint32_t magic, id, sample_rate, count; int32_t ids[]; } AudrenSplitterInfo;   // then 12 bytes unset
typedef struct {
    uint32_t magic, id;
    float mix[MIX_BUFFERS];
    int32_t mix_id;
    uint8_t in_use, pad[3];
} AudrenSplitterDestination;
_Static_assert(sizeof(AudrenSplitterDestination) == 0x70, "splitter destination");

#define AUDREN_REV(n) (0x30564552u + ((uint32_t)(n) << 24))   // "REVn"
#define AUDREN_INVALID_UPDATE 0x5299u                         // the server's results: data it cannot use,
#define AUDREN_INVALID_ADDRESS 0x5499u                        // memory it cannot reach

// ---- the renderer's side
#define VOICE_CHANNELS 6
#define MAX_FRAME 480                   // samples a frame has at most (a frame is 5 ms: 240 at 48 kHz, 160 at 32 kHz)
#define MAX_SOURCE 4096                 // source samples of one channel read in one go

typedef struct {
    float history[4];                   // the last four source samples (the resampler's taps)
    float filter[2][2];                 // two biquads, transposed direct form II
    float last;                         // the last sample it sent to its mixes: what a cut leaves to fade out
} VoiceChannel;

// Server-side voice: the DSP's view of one client voice.
typedef struct {
    AudrenVoiceIn in;
    AudrenBiquadFloat filters[2];
    AudrenWaveBuffer buffers[4];
    uint8_t valid[4], pending[4];       // pending: sent while the voice was not playing, valid once it plays
    uint8_t state;                      // SV_*
    uint8_t is_new;                     // nothing of it was rendered yet: its volume starts without a ramp
    uint8_t sounding;                   // rendered in the last frame
    uint8_t filtered;                   // bit per biquad: on in the last frame
    uint32_t flush, flush_from;
    unsigned index;
    uint32_t offset;                    // in samples from the start of buffers[index]
    uint32_t fraction;                  // Q15, of a source sample
    int32_t loops_done;
    uint64_t played;
    uint32_t consumed, drops;
    uint32_t dry;                       // frames since it ran out of data in the middle of its sound
    uint8_t ended;                      // the last buffer it finished was the end of its sound
    float volume;                       // at the end of the last frame
    int16_t adpcm[2];                   // the last two decoded samples, newest first
    VoiceChannel ch[VOICE_CHANNELS];
} ServerVoice;
enum { SV_STOPPED, SV_STARTED, SV_PAUSED, SV_STOPPING };

typedef struct {
    float mix[MIX_BUFFERS], previous[MIX_BUFFERS];   // previous: at the end of the last frame
} ChannelResource;

typedef struct { uint32_t node_id; int32_t start, time; uint8_t kind; } PerfEntry;   // microseconds
enum { PERF_VOICE = 1, PERF_SUBMIX, PERF_FINAL_MIX, PERF_SINK };
typedef struct { uint32_t index, drops; int32_t entries; uint64_t start_tick; } PerfFrame;

// What the frames could not do, counted by the mixer and said in the log by the update after them (once each).
enum {
    ODD_MEMORY, ODD_BUFFER, ODD_FORMAT, ODD_EFFECT, ODD_EFFECT_TYPE, ODD_MIX_CYCLE, ODD_SINK, ODD_UNSTABLE, ODD_COUNT
};
typedef struct { uint64_t count, first; int said; } Oddity;

// For the log (audio_text), since its last line. Times in ns.
typedef struct {
    uint64_t since, frames, sounding, mix, mix_max;
    uint64_t waits, wait_max, lost;     // the mixer waited for the client's effects; times it went on without them
    uint64_t dry[2], dry_max[2];        // voices whose data came late, and frames of 5 ms they had none: ADPCM, others
    uint64_t late;                      // the longest time from one update to the next, and what the thread did in it
    KernSpent spent;
    uint64_t core, core_max;            // its waits for its core: all of them, and the most between two updates
    uint64_t paused, slowed;            // frames in which the client held voices in a pause, and slowed ones
} AudioStats;

typedef struct AudioMixer AudioMixer;
typedef struct AudioRenderer {
    AudrenParameter param;
    PlatMutex lock;
    PlatThread *thread;
    int running, logged, id, rev;
    uint32_t state, time_limit, event;  // state 0 started, 1 stopped; event: writable handle
    float voice_drop;
    uint64_t behavior_flags, elapsed_frames, updates;
    ServerVoice *voices;
    ChannelResource *channels;          // as many as voices
    AudrenMixIn *mixes;                 // the final mix, then the submixes
    AudrenEffectIn *effects;
    AudrenSinkIn *sinks;
    uint32_t *pool_state;
    uint32_t npools;
    AudrenError errors[10];             // of the update being read
    uint32_t nerrors;
    AudioMixer *mixer;
    Oddity odd[ODD_COUNT];
    // performance frames for the client: a ring of param.performance_frame_count + 1, the last one being written
    PerfFrame *perf;
    PerfEntry *perf_entries;
    int perf_max, perf_read, perf_write;
    uint64_t perf_start_ns, mix_ns, mix_ns_max;
    AudioStats stats;
    uint64_t updated, client, fed;      // the last update: when, by which thread, for how many now; its times then
    KernSpent spent;
    struct AudioRenderer *next;
} AudioRenderer;

static inline void audio_odd(AudioRenderer *r, int what, uint64_t value) {
    if (!r->odd[what].count++) r->odd[what].first = value;
}

// ---- audio_stretch.c
#define STRETCH_LEAST 480               // frames of sound that are put in at once
#define STRETCH_MOST 1440
#define PAST (STRETCH_MOST + 480)
typedef struct {
    int channels, past, last;           // frames: how much of `sound` is filled, and how many came last
    float owed;                         // yet to be put in
    int at, left;                       // of `rest`
    int16_t sound[(PAST + 480) * 6], rest[STRETCH_MOST * 6];
} AudioStretch;
// A frame of n on its way out, which is to last (1 + extra) times as long, taken over time. It may leave a rest, which
// goes out before the next frame does.
void audio_stretch(AudioStretch *s, int16_t *pcm, int n, int channels, float extra);
int audio_stretch_rest(AudioStretch *s, const int16_t **pcm, int most);   // up to `most` frames of it; 0: none is left

// ---- audio_mixer.c. Every call but audio_mixer_output, _rest and _pace runs with r->lock held.
void audio_mixer_open(AudioRenderer *r);
void audio_mixer_close(AudioRenderer *r);
const char *audio_mixer_splitters(AudioRenderer *r, const uint8_t *p, uint32_t bytes);   // NULL, or what is wrong
const char *audio_mixer_mixes(AudioRenderer *r, const uint8_t *p, uint32_t bytes);
void audio_mixer_effects(AudioRenderer *r, const AudrenEffectIn *in);
void audio_mixer_effect_out(AudioRenderer *r, int id, uint8_t *out, uint32_t bytes);     // EffectStatus and its results
void audio_mixer_sinks(AudioRenderer *r);                       // after r->sinks changed
uint32_t audio_mixer_sink_written(AudioRenderer *r, int id);
void audio_voice_cut(AudioRenderer *r, ServerVoice *v);         // the voice stops here: its last sample fades out
// Whether the client is so late with its own effects (aux) that the next frame would run over their rings. give_up:
// they go on without it until it works on them again.
int audio_mixer_ahead(AudioRenderer *r, int give_up);
int audio_mixer_stats(AudioRenderer *r, HostAudioStats *s);     // host_audio_stats of the device sink's stream
void audio_mixer_render(AudioRenderer *r);                      // one frame
void audio_mixer_output(AudioRenderer *r, float volume, float extra);   // the frame's sound to the host (audio_stretch)
int audio_mixer_rest(AudioRenderer *r);                         // or a frame of what stretching left; 0: there is none
int64_t audio_mixer_pace(AudioRenderer *r);                     // host_audio_pace of the device sink's stream

// ---- audio_source.c
void audio_source_init(void);
// Reads `count` source samples of each channel to out[c], zeros where there are none, and moves the voice on.
void audio_source_read(AudioRenderer *r, ServerVoice *v, uint32_t count, float *const out[VOICE_CHANNELS]);
// in: 4 samples of history, then the new ones. Output sample k lies at (fraction + k * ratio) / 32768 of them.
void audio_resample(float *out, const float *in, uint32_t ratio, uint32_t fraction, int count);
int audio_buffer_empty(const AudrenWaveBuffer *b);
