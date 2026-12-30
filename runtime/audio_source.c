// The sample data of the audio renderer's voices: PCM in five formats and DSP-ADPCM out of the client's wave buffers,
// with their loops, and the resampler to the renderer's rate.
//
// How a voice walks its wave buffers is adapted from TotK Recomp runtime/audio_mixer.c (MIT; from MacNativeGames
// games/totk/runtime @ b75be8c, MIT, Copyright (c) 2026 MacNativeGames contributors; ported from Ryujinx.Audio
// DataSourceHelper, MIT, Copyright (c) Ryujinx Team and Contributors).
#include <math.h>
#include <smmintrin.h>
#include <string.h>

#include "audio_render.h"
#include "rt.h"

// ---- the resampler: four taps, 256 phases, one table per range of ratios
#define PHASES 256
static float g_taps[3][PHASES][4] __attribute__((aligned(64)));

// The piecewise cubic of Mitchell and Netravali with its two parameters; it sums to 1 at every phase.
static double cubic(double x, double b, double c) {
    x = fabs(x);
    if (x < 1) return ((12 - 9 * b - 6 * c) * x * x * x + (-18 + 12 * b + 6 * c) * x * x + (6 - 2 * b)) / 6;
    if (x < 2)
        return ((-b - 6 * c) * x * x * x + (6 * b + 30 * c) * x * x + (-12 * b - 48 * c) * x + 8 * b + 24 * c) / 6;
    return 0;
}

void audio_source_init(void) {
    // Up to the source's own rate the interpolating cubic (Catmull-Rom); above it smoother ones, about 10 and 20 dB
    // down at half the source's rate, against what would fold back.
    static const double shape[3][2] = {{0, 0.5}, {0.6, 0.2}, {1.2, -0.1}};
    for (int t = 0; t < 3; t++)
        for (int p = 0; p < PHASES; p++)
            for (int k = 0; k < 4; k++)
                g_taps[t][p][k] = (float)cubic(k - 1 - p / (double)PHASES, shape[t][0], shape[t][1]);
}

void audio_resample(float *out, const float *in, uint32_t ratio, uint32_t fraction, int count) {
    if (ratio == 0x8000 && !fraction) {   // the interpolating cubic at phase 0
        memcpy(out, in + 1, (size_t)count * sizeof *out);
        return;
    }
    const float (*taps)[4] = g_taps[ratio <= 0x8000 ? 0 : ratio < 0xAAAB ? 1 : 2];
    uint64_t at = fraction;
    int k = 0;
    for (; k + 4 <= count; k += 4) {
        __m128 v[4];
        for (int i = 0; i < 4; i++, at += ratio)
            v[i] = _mm_mul_ps(_mm_load_ps(taps[(at >> 7) & 255]), _mm_loadu_ps(in + (at >> 15)));
        _mm_storeu_ps(out + k, _mm_hadd_ps(_mm_hadd_ps(v[0], v[1]), _mm_hadd_ps(v[2], v[3])));
    }
    for (; k < count; k++, at += ratio) {
        const float *t = taps[(at >> 7) & 255], *s = in + (at >> 15);
        out[k] = t[0] * s[0] + t[1] * s[1] + t[2] * s[2] + t[3] * s[3];
    }
}

// ---- formats
static void from_s16(float *out, const int16_t *in, uint32_t count) {
    uint32_t i = 0;
    for (; i + 8 <= count; i += 8) {
        __m128i v = _mm_loadu_si128((const __m128i *)(in + i));
        _mm_storeu_ps(out + i, _mm_cvtepi32_ps(_mm_cvtepi16_epi32(v)));
        _mm_storeu_ps(out + i + 4, _mm_cvtepi32_ps(_mm_cvtepi16_epi32(_mm_srli_si128(v, 8))));
    }
    for (; i < count; i++) out[i] = in[i];
}

static uint32_t sample_bytes(int format) {
    static const uint8_t bytes[] = {0, 1, 2, 3, 4, 4};
    return format < FMT_ADPCM ? bytes[format] : 0;
}

// `count` samples of one channel; step: samples from one to the channel's next.
static void read_pcm(float *out, const uint8_t *p, int format, uint32_t step, uint32_t count) {
    int16_t s16;
    int32_t s32;
    float f32;
    switch (format) {
    case FMT_PCM8: for (uint32_t i = 0; i < count; i++, p += step) out[i] = (int8_t)*p * 256.f; return;
    case FMT_PCM16:
        if (step == 1) {
            from_s16(out, (const int16_t *)(const void *)p, count);
            return;
        }
        for (uint32_t i = 0; i < count; i++, p += 2 * step) {
            memcpy(&s16, p, 2);
            out[i] = s16;
        }
        return;
    case FMT_PCM24:
        for (uint32_t i = 0; i < count; i++, p += 3 * step)
            out[i] = (float)(int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) / 65536.f;
        return;
    case FMT_PCM32:
        for (uint32_t i = 0; i < count; i++, p += 4 * step) {
            memcpy(&s32, p, 4);
            out[i] = (float)s32 / 65536.f;
        }
        return;
    default:
        for (uint32_t i = 0; i < count; i++, p += 4 * step) {
            memcpy(&f32, p, 4);
            out[i] = fabsf(f32) < 65536.f ? f32 * 32768.f : 0;   // (no NaN either)
        }
    }
}

// DSP-ADPCM: frames of 8 bytes, a header (predictor << 4 | scale) and 14 samples of 4 bits, high half first. A sample
// is its nibble << scale plus the predictor's two coefficients (Q11) times the two samples before it.
#define ADPCM_FRAME 14
static inline int32_t adpcm_next(int32_t nibble, uint32_t scale, int32_t c0, int32_t c1, int32_t h0, int32_t h1) {
    uint32_t sum = ((uint32_t)nibble << (scale + 11)) + 1024u + (uint32_t)(c0 * h0) + (uint32_t)(c1 * h1);
    int32_t s = (int32_t)sum >> 11;
    return s > 32767 ? 32767 : s < -32768 ? -32768 : s;
}

static void read_adpcm(float *out, const uint8_t *data, const int16_t coef[16], int16_t history[2], uint32_t at,
                       uint32_t count) {
    const uint8_t *f = data + (uint64_t)(at / ADPCM_FRAME) * 8;
    uint32_t k = at % ADPCM_FRAME;
    int32_t h0 = history[0], h1 = history[1];
    int16_t block[ADPCM_FRAME + 2];
    while (count) {
        const int32_t c0 = coef[(f[0] >> 4 & 7) * 2], c1 = coef[(f[0] >> 4 & 7) * 2 + 1];
        const uint32_t scale = f[0] & 15;
        if (!k && count >= ADPCM_FRAME) {
            for (int i = 0; i < ADPCM_FRAME; i += 2) {
                const uint8_t b = f[1 + i / 2];
                h1 = adpcm_next((int8_t)b >> 4, scale, c0, c1, h0, h1);
                h0 = adpcm_next((int8_t)(b << 4) >> 4, scale, c0, c1, h1, h0);
                block[i] = (int16_t)h1;
                block[i + 1] = (int16_t)h0;
            }
            from_s16(out, block, ADPCM_FRAME);
            out += ADPCM_FRAME;
            count -= ADPCM_FRAME;
        } else {
            for (; k < ADPCM_FRAME && count; k++, count--) {
                const uint8_t b = f[1 + k / 2];
                int32_t s = adpcm_next((int8_t)(k & 1 ? b << 4 : b) >> 4, scale, c0, c1, h0, h1);
                h1 = h0;
                h0 = s;
                *out++ = (float)s;
            }
            k = 0;
        }
        f += 8;
    }
    history[0] = (int16_t)h0;
    history[1] = (int16_t)h1;
}

// ---- the walk through the wave buffers
int audio_buffer_empty(const AudrenWaveBuffer *b) { return !b->address || !b->size || b->end <= b->start; }

// `count` samples from sample `at` of the buffer, or silence when its memory is not there.
static void read_run(AudioRenderer *r, ServerVoice *v, const AudrenWaveBuffer *b, uint32_t at, uint32_t count,
                     uint32_t to, float *const out[VOICE_CHANNELS]) {
    const int format = v->in.sample_format, channels = (int)v->in.channel_count;
    if (format == FMT_ADPCM) {
        uint64_t first = (uint64_t)(at / ADPCM_FRAME) * 8, last = at + count - 1;
        uint64_t bytes = last / ADPCM_FRAME * 8 + 2 + last % ADPCM_FRAME / 2 - first;
        if (mem_guest_readable(b->address + first, bytes) && mem_guest_readable(v->in.extra_address, 32)) {
            int16_t coef[16];
            memcpy(coef, (const void *)(uintptr_t)v->in.extra_address, sizeof coef);
            read_adpcm(out[0] + to, (const uint8_t *)(uintptr_t)b->address, coef, v->adpcm, at, count);
            for (int c = 1; c < channels; c++) memcpy(out[c] + to, out[0] + to, count * sizeof(float));
            return;
        }
    } else {
        const uint32_t size = sample_bytes(format);
        const uint64_t from = b->address + (uint64_t)at * size * (uint32_t)channels;
        if (!size) audio_odd(r, ODD_FORMAT, (uint64_t)format);
        else if (mem_guest_readable(from, (uint64_t)count * size * (uint32_t)channels)) {
            for (int c = 0; c < channels; c++)
                read_pcm(out[c] + to, (const uint8_t *)(uintptr_t)from + (uint32_t)c * size, format,
                         (uint32_t)channels, count);
            return;
        }
    }
    if (format <= FMT_ADPCM && format) audio_odd(r, ODD_MEMORY, b->address);
    for (int c = 0; c < channels; c++) memset(out[c] + to, 0, count * sizeof(float));
}

void audio_source_read(AudioRenderer *r, ServerVoice *v, uint32_t count, float *const out[VOICE_CHANNELS]) {
    uint32_t got = 0;
    while (got < count && v->valid[v->index]) {
        const AudrenWaveBuffer *b = &v->buffers[v->index];
        int32_t start = b->start, end = b->end;
        if (v->loops_done && b->loop_start > 0 && b->loop_start <= b->loop_end)
            start = b->loop_start, end = b->loop_end;
        uint32_t length = audio_buffer_empty(b) || end <= start ? 0 : (uint32_t)(end - start), run = 0;
        if (v->offset < length) {
            if (!v->offset && v->in.sample_format == FMT_ADPCM && b->context_address) {
                int16_t context[3];   // the header of the start's frame, and the two samples before the start
                if (mem_guest_readable(b->context_address, sizeof context)) {
                    memcpy(context, (const void *)(uintptr_t)b->context_address, sizeof context);
                    v->adpcm[0] = context[1];
                    v->adpcm[1] = context[2];
                } else
                    audio_odd(r, ODD_MEMORY, b->context_address);
            }
            run = length - v->offset;
            if (run > count - got) run = count - got;
            read_run(r, v, b, (uint32_t)start + v->offset, run, got, out);
            got += run;
            v->offset += run;
            v->played += run;
        }
        if (v->offset < length) break;
        v->offset = 0;
        if (b->loop && (b->loop_count < 0 || v->loops_done < b->loop_count)) {
            if (v->loops_done < INT32_MAX) v->loops_done++;
            if (r->rev >= 5 && v->in.flags & VOICE_RESET_PLAYED_AT_LOOP) v->played = 0;
            if (!run) break;   // (an empty loop)
            continue;
        }
        v->loops_done = 0;
        v->valid[v->index] = 0;
        v->consumed++;
        v->index = (v->index + 1) & 3;
        v->ended = b->end_of_stream != 0;
        if (v->ended) v->played = 0;
    }
    if (got == count) return;
    for (uint32_t c = 0; c < v->in.channel_count; c++) memset(out[c] + got, 0, (count - got) * sizeof(float));
    v->dry = !v->ended;
}
