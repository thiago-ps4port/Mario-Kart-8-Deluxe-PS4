// The audio renderer's effects that keep a state between frames: delay, reverb, 3D (I3DL2) reverb, limiter and
// compressor. audio_mixer.c has the others (buffer mixer, aux and capture rings, biquad) and gives each effect its mix
// buffers; samples are floats in 16-bit steps (audio_render.h).
//
// Wire layouts from TotK Recomp runtime/audio_effects.h, audio_reverb.h and audren.h (MIT; from MacNativeGames
// games/totk/runtime @ b75be8c, MIT, Copyright (c) 2026 MacNativeGames contributors; from Ryujinx.Audio, MIT,
// Copyright (c) Ryujinx Team and Contributors).
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { EFFECT_NONE, EFFECT_BUFFER_MIX, EFFECT_AUX, EFFECT_DELAY, EFFECT_REVERB, EFFECT_REVERB_3D, EFFECT_BIQUAD,
       EFFECT_LIMITER, EFFECT_CAPTURE, EFFECT_COMPRESSOR };
// `status` of an effect's parameters, as the client sends it once after a change: 0 the state begins anew, 1 new
// parameters for the running effect, 2 nothing new.
enum { EFFECT_BEGIN, EFFECT_CHANGED, EFFECT_SAME };

// Fixed point is Q14, times are milliseconds.
typedef struct {
    uint8_t input[6], output[6];
    uint16_t channel_max, channels;
    uint32_t delay_max, delay, sample_rate;   // sample_rate: Hz in Q14
    int32_t in_gain, feedback, out_gain, dry_gain, spread, lowpass;
    uint8_t status;
} DelayParam;
_Static_assert(offsetof(DelayParam, status) == 52, "delay");

typedef struct {
    uint8_t input[6], output[6];
    uint16_t channel_max, channels;
    int32_t sample_rate, early_mode, early_gain, pre_delay, late_mode, late_gain, decay, hf_decay, coloration,
        reverb_gain, out_gain, dry_gain;      // sample_rate: kHz in Q14; decay: seconds
    uint8_t status;
} ReverbParam;
_Static_assert(offsetof(ReverbParam, status) == 64, "reverb");

typedef struct {
    uint8_t input[6], output[6];
    uint16_t channel_max, channels;
    uint32_t reserved, sample_rate;           // Hz
    float room_hf, hf_reference, decay_time, hf_decay_ratio, room_gain, reflections_gain, reverb_gain, diffusion,
        reflection_delay, reverb_delay, density, dry_gain;   // gains in millibels, times in seconds
    uint8_t status;
} Reverb3dParam;
_Static_assert(offsetof(Reverb3dParam, status) == 72, "3D reverb");

typedef struct {
    uint8_t input[6], output[6];
    uint16_t channel_max, channels;
    int32_t sample_rate, lookahead_max, attack_time, release_time, lookahead;
    float attack, release, threshold, input_gain, output_gain;
    int32_t delay_min, delay_max;             // samples
    uint8_t status, statistics, reset_statistics, reserved;
} LimiterParam;
_Static_assert(sizeof(LimiterParam) == 68, "limiter");

typedef struct {
    uint8_t input[6], output[6];
    uint16_t channel_max, channels;
    int32_t sample_rate;
    float threshold, ratio;
    int32_t attack_time, release_time;
    float input_gain, attack, release, output_gain;
    uint8_t status, makeup, statistics, reset_statistics;
} CompressorParam;
_Static_assert(offsetof(CompressorParam, status) == 52, "compressor");

typedef struct AudioEffect AudioEffect;
// NULL: the DSP has no such effect (channel count, rate, times out of range).
AudioEffect *audio_effect_new(int type, const void *param, int rev);
void audio_effect_free(AudioEffect *e);
// 0: these parameters need audio_effect_new.
int audio_effect_set(AudioEffect *e, const void *param);
int audio_effect_channels(const AudioEffect *e);
void audio_effect_run(AudioEffect *e, float *const in[6], float *const out[6], int frames);   // in and out may be one
void audio_effect_results(AudioEffect *e, uint8_t *out, uint32_t bytes);   // limiter, compressor: their statistics

// audio_reverb.c
typedef struct Reverb3d Reverb3d;
Reverb3d *audio_reverb3d_new(const Reverb3dParam *p);
void audio_reverb3d_free(Reverb3d *s);
int audio_reverb3d_set(Reverb3d *s, const Reverb3dParam *p);
void audio_reverb3d_run(Reverb3d *s, float *const in[6], float *const out[6], int frames);

// A delay line: a ring as long as the delay.
typedef struct { float *data; uint32_t size, count, at; } DelayLine;   // size: allocated; at: the oldest sample
static inline float line_next(DelayLine *l, float v) {                 // v in, the sample of `count` steps ago out
    float old = l->data[l->at];
    l->data[l->at] = v;
    if (++l->at >= l->count) l->at = 0;
    return old;
}
// The sample written `steps` steps ago (1: the last one), steps <= count.
static inline float line_back(const DelayLine *l, uint32_t steps) {
    return l->data[l->at >= steps ? l->at - steps : l->at + l->count - steps];
}
int line_new(DelayLine *l, uint32_t size);     // 0: no memory
void line_delay(DelayLine *l, uint32_t count);
