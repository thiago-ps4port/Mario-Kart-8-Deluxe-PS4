// The 3D (I3DL2) reverb of the audio renderer (audio_effects.h): twenty early reflections out of an input line, and a
// network of four delay lines with two all-passes each.
//
// Adapted from TotK Recomp runtime/audio_reverb.c (MIT; from MacNativeGames games/totk/runtime/audio_reverb.c @
// b75be8c, MIT, Copyright (c) 2026 MacNativeGames contributors), based on Ryujinx.Audio's Reverb3d (MIT, Copyright (c)
// Ryujinx Team and Contributors).
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "audio_effects.h"

struct Reverb3d {
    Reverb3dParam p;
    DelayLine network[4], pass1[4], pass2[4], input, centre;
    uint32_t early_time[20], late_time;       // steps back in the input line
    float input_low, input_keep, input_new;   // the input's low pass
    float early_gain, late_gain, diffusion;
    float direct[4], current[4], keep[4], history[4];
};

static const float network_min[4] = {5, 6, 13, 14}, network_max[4] = {45.704f, 82.782f, 149.94f, 271.58f};
static const float pass1_time[4] = {17, 13, 9, 7}, pass2_time[4] = {19, 11, 10, 6};
static const float early_times[20] = {
    .017136f, .059154f, .16173f, .39019f, .42526f, .45541f, .68974f, .74591f, .83384f, .8595f,
    0, .075024f, .16879f, .2999f, .33744f, .3719f, .59901f, .71674f, .81786f, .85166f};
static const float early_gains[20] = {
    .67096f, .61027f, 1, .35680f, .68361f, .65978f, .51939f, .24712f, .45945f, .45021f,
    .64196f, .54879f, .92925f, .38270f, .72867f, .69794f, .5464f, .24563f, .45214f, .44042f};

static uint32_t samples(uint32_t khz, float ms) { return (uint32_t)lrintf((float)khz * ms); }
static float gain10(float x) { return x >= 0 ? 1 : x <= -5.3f ? 0 : powf(10, x); }
static float radians(float x) { return x * (3.14159265f / 180); }

static int valid(const Reverb3dParam *p) {
    return (p->channels == 1 || p->channels == 2 || p->channels == 4 || p->channels == 6) && p->sample_rate >= 8000 &&
           p->sample_rate <= 96000 && p->decay_time > 0 && p->hf_decay_ratio > 0 && p->density >= 0 &&
           p->density <= 100 && p->reflection_delay >= 0 && p->reverb_delay >= 0 &&
           p->reflection_delay + p->reverb_delay <= .4f && isfinite(p->hf_reference) && isfinite(p->diffusion) &&
           isfinite(p->dry_gain);
}

int audio_reverb3d_set(Reverb3d *s, const Reverb3dParam *p) {
    if (!valid(p) || p->channels != s->p.channels || p->sample_rate != s->p.sample_rate) return 0;
    s->p = *p;
    const uint32_t khz = p->sample_rate / 1000;
    const float rate = (float)p->sample_rate;
    s->early_gain = gain10((p->room_gain + p->reflections_gain) / 2000);
    s->late_gain = gain10((p->room_gain + p->reverb_gain) / 2000);
    s->input_keep = 0;
    float hf = gain10(p->room_hf / 2000);
    if (hf < 1) {
        float a = 1 - hf, b = 2 - 2 * hf * cosf(radians(256 * p->hf_reference / rate));
        s->input_keep = (b - sqrtf(fmaxf(b * b - 4 * a * a, 0))) / (2 * a);
    }
    s->input_new = 1 - s->input_keep;
    // The lines are read before the frame's sample goes in: a delay of n is n + 1 steps back.
    s->late_time = samples(khz, 1000 * (p->reflection_delay + p->reverb_delay)) + 1;
    s->diffusion = .006f * p->diffusion;
    for (int i = 0; i < 4; i++) {
        uint32_t n = samples(khz, network_min[i] + p->density / 100 * (network_max[i] - network_min[i]));
        if (n != s->network[i].count) line_delay(&s->network[i], n);
        float length = (float)(s->network[i].count + s->pass1[i].count + s->pass2[i].count);
        float a = -60 * length / (p->decay_time * rate), b = a / p->hf_decay_ratio;
        float angle = radians(64 * p->hf_reference / rate), c = cosf(angle) / sinf(angle);
        float d = gain10((b - a) / 40), e = gain10((b + a) / 40) * .7071f;
        s->direct[i] = e * (d * c + 1) / (c + d);
        s->current[i] = e * (1 - d * c) / (c + d);
        s->keep[i] = (c - d) / (c + d);
    }
    for (int i = 0; i < 20; i++) {
        const float early = early_times[i] * (p->reverb_delay * .9998f + .02f);
        uint32_t n = samples(khz, 1000 * (p->reflection_delay + early)) + 1;
        s->early_time[i] = n < s->input.count ? n : s->input.count;
    }
    return 1;
}

Reverb3d *audio_reverb3d_new(const Reverb3dParam *p) {
    if (!valid(p)) return NULL;
    Reverb3d *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    const uint32_t khz = p->sample_rate / 1000;
    int ok = line_new(&s->input, samples(khz, 400) + 1) && line_new(&s->centre, samples(khz, 5));
    for (int i = 0; ok && i < 4; i++)
        ok = line_new(&s->network[i], samples(khz, network_max[i])) &&
             line_new(&s->pass1[i], samples(khz, pass1_time[i])) && line_new(&s->pass2[i], samples(khz, pass2_time[i]));
    s->p = *p;
    if (ok && audio_reverb3d_set(s, p)) return s;
    audio_reverb3d_free(s);
    return NULL;
}

void audio_reverb3d_free(Reverb3d *s) {
    if (!s) return;
    for (int i = 0; i < 4; i++) {
        free(s->network[i].data);
        free(s->pass1[i].data);
        free(s->pass2[i].data);
    }
    free(s->input.data);
    free(s->centre.data);
    free(s);
}

static inline float all_pass(DelayLine *l, float x, float gain) {
    float v = x - gain * l->data[l->at];
    return line_next(l, v) + gain * v;
}

void audio_reverb3d_run(Reverb3d *s, float *const in[6], float *const out[6], int frames) {
    static const uint8_t mono[20] = {0}, stereo[20] = {0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1},
                         quad[20] = {0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 0, 0, 0, 0, 3, 3, 3},
                         surround[20] = {4, 5, 0, 5, 0, 5, 1, 5, 1, 5, 1, 5, 1, 5, 2, 5, 2, 5, 2, 5};
    const int n = s->p.channels;
    const uint8_t *to = n == 1 ? mono : n == 2 ? stereo : n == 4 ? quad : surround;
    const float dry = s->p.dry_gain, g = s->diffusion;
    for (int k = 0; k < frames; k++) {
        float x[6], early[6] = {0}, y[4], v[4], sum = 0, late = line_back(&s->input, s->late_time) * s->late_gain;
        for (int i = 0; i < 20; i++) early[to[i]] += line_back(&s->input, s->early_time[i]) * early_gains[i];
        for (int c = 0; c < n; c++) sum += x[c] = in[c][k];
        s->input_low = sum * s->input_new + s->input_low * s->input_keep;
        line_next(&s->input, s->input_low);
        for (int i = 0; i < 4; i++) {
            float old = s->network[i].data[s->network[i].at];
            y[i] = old * s->direct[i] + s->history[i];
            s->history[i] = old * s->current[i] + y[i] * s->keep[i];
        }
        const float back[4] = {y[2] + y[1], -y[0] - y[3], y[0] - y[3], y[1] - y[2]};
        for (int i = 0; i < 4; i++) {
            v[i] = all_pass(&s->pass2[i], all_pass(&s->pass1[i], late + back[i], g), -.9f * g);
            line_next(&s->network[i], v[i]);
        }
        const float early_gain = n == 6 ? s->early_gain * 2 : s->early_gain;
        const float wet[6] = {n == 1 ? v[0] + v[1] : v[0], v[1], v[2], v[3],
                              n == 6 ? line_next(&s->centre, (v[2] - v[3]) * .5f) : 0, v[3]};
        for (int c = 0; c < n; c++) out[c][k] = early[c] * early_gain + wet[c] + x[c] * dry;
    }
}
