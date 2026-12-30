// Delay, reverb, limiter and compressor of the audio renderer (audio_effects.h).
//
// Adapted from TotK Recomp runtime/audio_effects.c (MIT; from MacNativeGames games/totk/runtime/audio_effects.c @
// b75be8c, MIT, Copyright (c) 2026 MacNativeGames contributors). Algorithms from Ryujinx.Audio (MIT, Copyright (c)
// Ryujinx Team and Contributors).
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "audio_effects.h"

#define Q14(x) ((float)(x) * (1.f / 16384.f))

struct AudioEffect {
    int type, rev, channels, frames_run;
    union { DelayParam delay; ReverbParam reverb; LimiterParam limiter; CompressorParam compressor; } p;
    Reverb3d *room;
    DelayLine line[10];     // delay, limiter: one per channel. Reverb: 4 of the network, 4 all-pass, input, centre
    float history[6];       // delay: low pass per channel. Reverb: low pass per line of the network
    // reverb
    float direct[4], previous[4], diffusion, early_gain[10];
    uint32_t early_time[10], pre_time;
    // limiter, compressor
    float detector[6], gain[6];
    float mean, gain_mean, last_target, last_alpha, out_gain;
    float peak[6], least[6], loudest;   // statistics
};

static int channels_ok(int n) { return n == 1 || n == 2 || n == 4 || n == 6; }
static uint32_t samples(uint32_t khz, float ms) { return (uint32_t)lrintf((float)khz * ms); }
static float gain10(float x) { return x >= 0 ? 1 : x <= -5.3f ? 0 : powf(10, x); }

int line_new(DelayLine *l, uint32_t size) {
    l->size = l->count = size ? size : 1;
    l->at = 0;
    l->data = calloc(l->size, sizeof *l->data);
    return l->data != NULL;
}
void line_delay(DelayLine *l, uint32_t count) {
    count = count < 1 ? 1 : count < l->size ? count : l->size;
    if (count == l->count) return;
    l->count = count;
    l->at = 0;
    memset(l->data, 0, count * sizeof *l->data);
}

// ---- delay: its channels feed back into themselves and, by `spread`, into their neighbours
static uint32_t delay_khz(const DelayParam *p) { return (p->sample_rate >> 14) / 1000; }
static int delay_ok(const DelayParam *p) {
    uint32_t khz = delay_khz(p);
    return channels_ok(p->channels) && p->channel_max >= p->channels && khz >= 8 && khz <= 96 &&
           p->delay_max <= 20000 && p->delay <= p->delay_max;
}

static void delay_run(AudioEffect *e, float *const in[6], float *const out[6], int frames) {
    const DelayParam *p = &e->p.delay;
    const int n = e->channels, wide = n >= 4;
    const float feedback = Q14(p->feedback), spread = Q14(p->spread), low = 0.95f * Q14(p->lowpass);
    const float own = feedback * 0.98f * (1 - spread), cross = feedback * 0.98f * spread / (wide ? 2 : 1);
    const float gain = Q14(p->in_gain), wet = Q14(p->out_gain), dry = Q14(p->dry_gain);
    static const uint8_t quad[4][2] = {{1, 2}, {0, 3}, {0, 3}, {1, 2}};
    static const uint8_t surround[6][2] = {{2, 4}, {2, 5}, {0, 1}, {3, 3}, {0, 5}, {1, 4}};
    const uint8_t (*side)[2] = n == 4 ? quad : surround;
    for (int k = 0; k < frames; k++) {
        float d[6];
        for (int c = 0; c < n; c++) d[c] = e->line[c].data[e->line[c].at];
        for (int c = 0; c < n; c++) {
            float x = in[c][k], back;
            if (n == 1 || (n == 6 && c == 3)) back = d[c] * feedback;
            else if (n == 2) back = d[c] * own + d[1 - c] * cross;
            else back = d[c] * own + (d[side[c][0]] + d[side[c][1]]) * cross;
            float z = low * e->history[c] + (x * gain + back) * (1 - low);
            e->history[c] = z;
            line_next(&e->line[c], z);
            out[c][k] = x * dry + d[c] * wet;
        }
    }
}

// ---- reverb: ten early reflections and a network of four delay lines with an all-pass each
static const float network_time[5][4] = {   // by late mode; the last row is what the lines hold
    {53.953247f, 79.192566f, 116.238770f, 130.615295f}, {53.953247f, 79.192566f, 116.238770f, 170.615295f},
    {5, 10, 5, 10}, {47.03f, 71, 103, 170}, {53.953247f, 79.192566f, 116.238770f, 170.615295f}};
static const float allpass_time[5][4] = {{7, 9, 13, 17}, {7, 9, 13, 17}, {1, 1, 1, 1}, {7, 7, 13, 9}, {7, 9, 13, 17}};
static const float early_time[5][10] = {    // by early mode
    {0, 3.5f, 2.8f, 3.9f, 2.7f, 13.4f, 7.9f, 8.4f, 9.9f, 12},
    {0, 11.8f, 5.5f, 11.2f, 10.4f, 38.1f, 22.2f, 29.6f, 21.2f, 24.8f},
    {0, 41.5f, 20.5f, 41.3f, 0, 29.5f, 33.8f, 45.2f, 46.8f, 0},
    {33.1f, 43.3f, 22.8f, 37.9f, 14.9f, 35.3f, 17.9f, 34.2f, 0, 43.3f},
    {0}};
static const float early_gain[5][10] = {
    {.70f, .68f, .70f, .68f, .70f, .68f, .70f, .68f, .68f, .68f},
    {.70f, .68f, .70f, .68f, .70f, .68f, .68f, .68f, .68f, .68f},
    {.50f, .70f, .70f, .68f, .50f, .68f, .68f, .70f, .68f, 0},
    {.93f, .92f, .87f, .86f, .94f, .81f, .80f, .77f, .76f, .65f},
    {0}};
static const float pre_time[5] = {12.5f, 40, 50, 50, 0};

static int reverb_ok(const ReverbParam *p) {
    return channels_ok(p->channels) && p->channel_max >= p->channels && p->sample_rate >= 8 << 14 &&
           p->sample_rate <= 96 << 14 && p->early_mode >= 0 && p->early_mode <= 4 && p->late_mode >= 0 &&
           p->late_mode <= 4 && p->decay > 0 && p->hf_decay > 0 && p->pre_delay >= 0;
}

static void reverb_set(AudioEffect *e) {
    const ReverbParam *p = &e->p.reverb;
    const uint32_t khz = (uint32_t)p->sample_rate >> 14;
    DelayLine *input = &e->line[8];
    for (int i = 0; i < 10; i++) {
        uint32_t n = samples(khz, early_time[p->early_mode][i] + Q14(p->pre_delay)) + 1;
        e->early_time[i] = n < input->count ? n : input->count;
        e->early_gain[i] = early_gain[p->early_mode][i] * Q14(p->early_gain);
    }
    if (p->channels == 2) e->early_gain[4] *= .5f, e->early_gain[5] *= .5f;
    uint32_t n = samples(khz, pre_time[p->early_mode] + Q14(p->pre_delay)) + 1;
    e->pre_time = n < input->count ? n : input->count;
    e->diffusion = .6f * (1 - Q14(p->coloration));
    const float decay = Q14(p->decay), hf = Q14(p->hf_decay), co = cosf(1280.f / (float)khz * (3.14159265f / 180));
    for (int i = 0; i < 4; i++) {
        uint32_t net = samples(khz, network_time[p->late_mode][i]), pass = samples(khz, allpass_time[p->late_mode][i]);
        if (net != e->line[i].count) line_delay(&e->line[i], net);
        if (pass != e->line[4 + i].count) line_delay(&e->line[4 + i], pass);
        float b = -3.f * (float)(e->line[i].count + e->line[4 + i].count) / (decay * (float)khz), c = 0;
        if (hf < .995f) {   // a one-pole low pass that makes the high end decay in hf times the decay time
            float f = 1 - gain10((1 / hf - 1) * 2 / 100 * (b / 10)), g = 2 - (1 - f) * 2 * co;
            if (f > 0) c = (g - sqrtf(fmaxf(g * g - f * f * 4, 0))) / (f * 2);
        }
        e->direct[i] = gain10(b / 1000) * (1 - c) * .7071f;
        e->previous[i] = c;
    }
}

static void reverb_run(AudioEffect *e, float *const in[6], float *const out[6], int frames) {
    const ReverbParam *p = &e->p.reverb;
    const int n = e->channels;
    // the channel an early reflection sounds in; of 6, the low frequency channel gets a fifth of all
    static const uint8_t mono[10] = {0}, stereo[10] = {0, 0, 1, 1, 0, 1, 0, 0, 1, 1},
                         quad[10] = {0, 0, 1, 1, 0, 1, 2, 2, 3, 3}, surround[10] = {0, 0, 1, 1, 4, 4, 2, 2, 3, 3};
    const uint8_t *early = n == 1 ? mono : n == 2 ? stereo : n == 4 ? quad : surround;
    const float gain = Q14(p->reverb_gain), late_gain = Q14(p->late_gain), wet = Q14(p->out_gain),
                dry = Q14(p->dry_gain), g = e->diffusion;
    DelayLine *input = &e->line[8];
    for (int k = 0; k < frames; k++) {
        float y[6] = {0}, x[6], v[4], sum = 0;
        for (int i = 0; i < 10; i++) {
            float tap = line_back(input, e->early_time[i]) * e->early_gain[i];
            y[early[i]] += tap;
            if (n == 6) y[5] += tap * .2f;
        }
        for (int c = 0; c < n; c++) sum += x[c] = in[c][k];
        line_next(input, sum * gain);
        float late = line_back(input, e->pre_time) * late_gain;
        for (int i = 0; i < 4; i++) {
            v[i] = e->line[i].data[e->line[i].at] * e->direct[i] + e->history[i] * e->previous[i];
            e->history[i] = v[i];
        }
        const float back[4] = {v[2] + v[1], -v[0] - v[3], v[0] - v[3], v[1] - v[2]};
        for (int i = 0; i < 4; i++) {
            DelayLine *pass = &e->line[4 + i];
            float d = pass->data[pass->at], z = back[i] + late - g * d;
            line_next(pass, z);
            v[i] = d + z * g;
            line_next(&e->line[i], v[i]);
        }
        if (n == 1) y[0] += v[0] + v[1] + v[2] + v[3];
        else if (n == 2) y[0] += v[2] + v[0], y[1] += v[3] + v[1];
        else {
            for (int i = 0; i < 4; i++) y[i] += v[i];
            if (n == 6) y[5] += v[3], y[4] += line_next(&e->line[9], (v[2] - v[3]) * .5f);
        }
        for (int c = 0; c < n; c++) out[c][k] = y[c] * wet + x[c] * dry;
    }
}

// ---- limiter: each channel on its own, its sound delayed so that the gain is down before the peak
static int limiter_ok(const LimiterParam *p) {
    return p->channels >= 1 && p->channels <= 6 && p->delay_max >= 1 && p->delay_max <= 192000 && p->delay_min >= 1 &&
           p->delay_min <= p->delay_max && p->attack >= 0 && p->attack <= 1 && p->release >= 0 && p->release <= 1 &&
           p->threshold > 0;
}

static void limiter_run(AudioEffect *e, float *const in[6], float *const out[6], int frames) {
    const LimiterParam *p = &e->p.limiter;
    const float scale = p->input_gain / 32767.f, back = 32767.f * p->output_gain;
    for (int c = 0; c < e->channels; c++)
        for (int k = 0; k < frames; k++) {
            float x = in[c][k] * scale, level = fabsf(x);
            e->detector[c] += (level > e->detector[c] ? p->attack : p->release) * (level - e->detector[c]);
            float want = e->detector[c] > p->threshold ? p->threshold / e->detector[c] : 1;
            e->gain[c] += (e->gain[c] > want ? p->attack : p->release) * (want - e->gain[c]);
            out[c][k] = line_next(&e->line[c], x) * e->gain[c] * back;
            if (p->statistics) {
                e->peak[c] = fmaxf(e->peak[c], level);
                e->least[c] = fminf(e->least[c], e->gain[c]);
            }
        }
}

// ---- compressor: one gain for all channels from their mean power
static int compressor_ok(const CompressorParam *p) {
    return channels_ok(p->channels) && p->channel_max >= p->channels && isfinite(p->threshold) && p->ratio > 0 &&
           isfinite(p->ratio) && p->input_gain >= 0 && p->input_gain <= 1 && p->attack >= 0 && p->attack <= 1 &&
           p->release >= 0 && p->release <= 1 && isfinite(p->output_gain);
}

static void compressor_set(AudioEffect *e) {
    const CompressorParam *p = &e->p.compressor;
    float makeup = p->makeup ? p->threshold * .5f * (1 / p->ratio - 1) - 3 : 0;
    e->last_alpha = p->attack;
    e->out_gain = powf(10, (p->output_gain + makeup) / 20);
}

static void compressor_run(AudioEffect *e, float *const in[6], float *const out[6], int frames) {
    const CompressorParam *p = &e->p.compressor;
    const int n = e->channels;
    const float slope = 1 / p->ratio - 1;
    for (int k = 0; k < frames; k++) {
        float x[6], mean = 0;
        for (int c = 0; c < n; c++) x[c] = in[c][k], mean += x[c] * x[c];
        mean /= (float)n * 32768.f * 32768.f;
        e->mean += p->input_gain * (mean - e->mean);
        float over = 10 * log10f(fmaxf(e->mean, 1e-10f)) - p->threshold, want = 1;
        if (over >= 1.5f) want = powf(10, slope * over / 20);   // 3 dB of knee around the threshold
        else if (over >= -1.5f) want = powf(10, (over + 1.5f) * (over + 1.5f) * slope / 6 / 20);
        float alpha, target = want, change = e->last_target - want;
        if (change > .08f) alpha = p->attack;
        else if (change < -.08f) alpha = p->release;
        else {
            if (fabsf(e->gain_mean - want) >= .001f) target = e->last_target;
            alpha = e->last_alpha;
        }
        e->gain_mean += alpha * (want - e->gain_mean);
        e->last_target = target;
        e->last_alpha = alpha;
        float gain = e->gain_mean * e->out_gain;
        for (int c = 0; c < n; c++) {
            out[c][k] = x[c] * gain;
            e->peak[c] = fabsf(x[c]) / 32768.f;
        }
        e->least[0] = fminf(e->least[0], gain);
        e->loudest = fmaxf(e->loudest, mean);
    }
}

// ----
static int fits(const AudioEffect *e, const void *param) {   // the running state can take these parameters
    switch (e->type) {
    case EFFECT_DELAY: {
        const DelayParam *p = param, *o = &e->p.delay;
        return delay_ok(p) && p->channels == e->channels && p->sample_rate == o->sample_rate &&
               p->delay_max == o->delay_max && p->delay == o->delay;
    }
    case EFFECT_REVERB: {
        const ReverbParam *p = param;
        return reverb_ok(p) && p->channels == e->channels && p->sample_rate == e->p.reverb.sample_rate;
    }
    case EFFECT_LIMITER: {
        const LimiterParam *p = param, *o = &e->p.limiter;
        return limiter_ok(p) && p->channels == e->channels && p->delay_max == o->delay_max &&
               p->delay_min == o->delay_min;
    }
    case EFFECT_COMPRESSOR: {
        const CompressorParam *p = param;
        return compressor_ok(p) && p->channels == e->channels;
    }
    default: return 0;
    }
}

static void statistics_reset(AudioEffect *e) {
    memset(e->peak, 0, sizeof e->peak);
    for (int c = 0; c < 6; c++) e->least[c] = 1;
    e->loudest = 0;
}

int audio_effect_set(AudioEffect *e, const void *param) {
    if (e->type == EFFECT_REVERB_3D) return audio_reverb3d_set(e->room, param);
    if (!fits(e, param)) return 0;
    switch (e->type) {
    case EFFECT_DELAY: memcpy(&e->p.delay, param, sizeof e->p.delay); break;
    case EFFECT_REVERB:
        memcpy(&e->p.reverb, param, sizeof e->p.reverb);
        reverb_set(e);
        break;
    case EFFECT_LIMITER:
        memcpy(&e->p.limiter, param, sizeof e->p.limiter);
        if (e->p.limiter.reset_statistics) statistics_reset(e);
        break;
    default:
        memcpy(&e->p.compressor, param, sizeof e->p.compressor);
        compressor_set(e);
        if (e->p.compressor.reset_statistics) statistics_reset(e);
    }
    return 1;
}

AudioEffect *audio_effect_new(int type, const void *param, int rev) {
    AudioEffect *e = calloc(1, sizeof *e);
    if (!e) return NULL;
    e->type = type;
    e->rev = rev;
    e->gain_mean = e->last_target = 1;
    for (int c = 0; c < 6; c++) e->gain[c] = 1;
    statistics_reset(e);
    int ok = 0;
    if (type == EFFECT_DELAY) {
        const DelayParam *p = param;
        if ((ok = delay_ok(p))) {
            e->p.delay = *p;
            e->channels = p->channels;
            for (int c = 0; ok && c < e->channels; c++) {
                ok = line_new(&e->line[c], delay_khz(p) * p->delay_max);
                if (ok) line_delay(&e->line[c], delay_khz(p) * p->delay);
            }
        }
    } else if (type == EFFECT_REVERB) {
        const ReverbParam *p = param;
        if ((ok = reverb_ok(p))) {
            const uint32_t khz = (uint32_t)p->sample_rate >> 14;
            e->p.reverb = *p;
            e->channels = p->channels;
            for (int i = 0; ok && i < 4; i++)
                ok = line_new(&e->line[i], samples(khz, network_time[4][i])) &&
                     line_new(&e->line[4 + i], samples(khz, allpass_time[4][i]));
            // from REV3 on the input line is long enough for a pre-delay of 300 ms
            ok = ok && line_new(&e->line[8], samples(khz, rev >= 3 ? 350 : 150)) &&
                 line_new(&e->line[9], samples(khz, 5));
        }
    } else if (type == EFFECT_REVERB_3D) {
        const Reverb3dParam *p = param;
        e->room = audio_reverb3d_new(p);
        ok = e->room != NULL;
        e->channels = p->channels;
    } else if (type == EFFECT_LIMITER) {
        const LimiterParam *p = param;
        if ((ok = limiter_ok(p))) {
            e->p.limiter = *p;
            e->channels = p->channels;
            for (int c = 0; ok && c < e->channels; c++) {
                ok = line_new(&e->line[c], (uint32_t)p->delay_max);
                if (ok) line_delay(&e->line[c], (uint32_t)p->delay_min);
            }
        }
    } else if (type == EFFECT_COMPRESSOR) {
        const CompressorParam *p = param;
        ok = compressor_ok(p);
        e->channels = p->channels;
    }
    if (!ok || !audio_effect_set(e, param)) {
        audio_effect_free(e);
        return NULL;
    }
    return e;
}

void audio_effect_free(AudioEffect *e) {
    if (!e) return;
    for (int i = 0; i < 10; i++) free(e->line[i].data);
    audio_reverb3d_free(e->room);
    free(e);
}

int audio_effect_channels(const AudioEffect *e) { return e->channels; }

void audio_effect_run(AudioEffect *e, float *const in[6], float *const out[6], int frames) {
    switch (e->type) {
    case EFFECT_DELAY: delay_run(e, in, out, frames); return;
    case EFFECT_REVERB: reverb_run(e, in, out, frames); return;
    case EFFECT_REVERB_3D: audio_reverb3d_run(e->room, in, out, frames); return;
    case EFFECT_LIMITER: limiter_run(e, in, out, frames); return;
    default: compressor_run(e, in, out, frames);
    }
}

void audio_effect_results(AudioEffect *e, uint8_t *out, uint32_t bytes) {
    if (e->type == EFFECT_LIMITER && bytes >= 48) {
        memcpy(out, e->peak, 24);
        memcpy(out + 24, e->least, 24);
    } else if (e->type == EFFECT_COMPRESSOR && bytes >= 32) {
        memcpy(out, &e->loudest, 4);
        memcpy(out + 4, e->least, 4);
        memcpy(out + 8, e->peak, 24);
    }
}
