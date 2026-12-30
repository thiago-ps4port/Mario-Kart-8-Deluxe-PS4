// One frame of the audio renderer's sound: the voices resampled, filtered and mixed into the buffers of their mixes
// (directly or through splitters), the submixes with their effects into one another and into the final mix, and that
// into the device sink's host stream (services_host.h) or the client's circular buffer.
//
// The order of a frame's steps is the DSP's: each voice's biquads, its volume and its mix volumes as ramps over the
// frame; per mix the fading rest of voices that were cut, the effects in their order, then its volumes. Nothing here
// allocates, logs or waits while a frame is made: memory comes with the client's updates, and what goes wrong is
// counted (audio_odd) and said by the next update.
//
// Adapted from TotK Recomp runtime/audio_mixer.c (MIT; from MacNativeGames games/totk/runtime/audio_mixer.c @ b75be8c,
// MIT, Copyright (c) 2026 MacNativeGames contributors). Effect algorithms follow Ryujinx.Audio (MIT, Copyright (c)
// Ryujinx Team and Contributors).
#include <math.h>
#include <smmintrin.h>
#include <stdlib.h>
#include <string.h>

#include "audio_effects.h"
#include "audio_render.h"
#include "intro.h"
#include "rt.h"

typedef struct { uint32_t count; int32_t *ids; } Splitter;
typedef struct {
    float mix[MIX_BUFFERS], previous[MIX_BUFFERS];
    int32_t mix_id;
    int in_use;
    AudrenBiquadFloat filters[2];
    float z[2][2];
} Destination;

typedef struct {
    uint8_t type, usage, channels, dead;   // dead: its state blew up, or the DSP does not take its parameters
    uint8_t in[6], out[6];                 // mix buffers, in the order the algorithm wants
    AudioEffect *dsp;
    AudrenBiquadFloat filter;
    float z[6][2];
    uint32_t taken;                        // aux: up to here the client took what was sent to it
    uint8_t follows, gone;                 // it takes it at all; it does no more (audio_mixer_ahead)
} EffectState;
enum { USAGE_NONE, USAGE_NEW, USAGE_ENABLED, USAGE_DISABLED };

typedef struct { uint64_t address; uint32_t size, at, last, reported; } CircularState;

struct AudioMixer {
    int frame, stride, nbuf, nmix, nsplit, ndest, norder, neffects;
    float *buf, *rest, decay;       // rest: per mix buffer, what cut voices left to fade out
    int *offset, *order, *incoming, *effect_order;
    Splitter *split;
    Destination *dest;
    EffectState *effect;
    CircularState *circular;
    float source[VOICE_CHANNELS][MAX_SOURCE + 8] __attribute__((aligned(16)));
    float work[VOICE_CHANNELS][MAX_FRAME] __attribute__((aligned(16)));
    // the frame's sound for the host, and the stream it goes to
    float sound[6][MAX_FRAME + 4] __attribute__((aligned(16)));
    float tail[6][4];               // 32 kHz: the last four samples of the frame before
    int16_t pcm[MAX_FRAME * 2 * 6];
    int sound_channels, host_channels, host_tried;
    HostAudio *host;
    AudioStretch stretch;
};

static float *buffer(AudioMixer *m, int i) { return m->buf + (size_t)i * (size_t)m->stride; }
static int mix_used(const AudioRenderer *r, int32_t id) {
    return id >= 0 && id <= r->param.submix_count && r->mixes[id].in_use && r->mixes[id].buffer_count > 0;
}
static void sane(float *v, int n) {
    for (int i = 0; i < n; i++)
        if (!(fabsf(v[i]) < 1e6f)) v[i] = 0;
}

// ---- kernels; n is a multiple of 4 but for odd frame sizes, where the rest is done one by one
static void add_gain(float *restrict to, const float *restrict from, float g0, float g1, int n) {
    int k = 0;
    if (g0 == g1) {
        const __m128 g = _mm_set1_ps(g0);
        for (; k + 8 <= n; k += 8) {
            _mm_store_ps(to + k, _mm_add_ps(_mm_load_ps(to + k), _mm_mul_ps(_mm_load_ps(from + k), g)));
            _mm_store_ps(to + k + 4, _mm_add_ps(_mm_load_ps(to + k + 4), _mm_mul_ps(_mm_load_ps(from + k + 4), g)));
        }
        for (; k < n; k++) to[k] += from[k] * g0;
        return;
    }
    const float d = (g1 - g0) / (float)n;
    const __m128 step = _mm_set1_ps(4 * d);
    __m128 g = _mm_setr_ps(g0, g0 + d, g0 + 2 * d, g0 + 3 * d);
    for (; k + 4 <= n; k += 4, g = _mm_add_ps(g, step))
        _mm_store_ps(to + k, _mm_add_ps(_mm_load_ps(to + k), _mm_mul_ps(_mm_load_ps(from + k), g)));
    for (; k < n; k++) to[k] += from[k] * (g0 + d * (float)k);
}

static void scale(float *x, float g0, float g1, int n) {
    if (g0 == 1 && g1 == 1) return;
    const float d = (g1 - g0) / (float)n;
    const __m128 step = _mm_set1_ps(4 * d);
    __m128 g = _mm_setr_ps(g0, g0 + d, g0 + 2 * d, g0 + 3 * d);
    int k = 0;
    for (; k + 4 <= n; k += 4, g = _mm_add_ps(g, step)) _mm_store_ps(x + k, _mm_mul_ps(_mm_load_ps(x + k), g));
    for (; k < n; k++) x[k] *= g0 + d * (float)k;
}

// A biquad with its coefficients as the wire has them (the feedback ones negated). 0: it ran away, its state is reset.
static int biquad(const AudrenBiquadFloat *f, float z[2], const float *in, float *out, int n) {
    const float b0 = f->numerator[0], b1 = f->numerator[1], b2 = f->numerator[2], a1 = f->denominator[0],
                a2 = f->denominator[1];
    float z0 = z[0], z1 = z[1];
    for (int k = 0; k < n; k++) {
        float x = in[k], y = b0 * x + z0;
        z0 = b1 * x + a1 * y + z1;
        z1 = b2 * x + a2 * y;
        out[k] = y;
    }
    const int ok = fabsf(z0) + fabsf(z1) < 1e12f;
    z[0] = ok ? z0 : 0;
    z[1] = ok ? z1 : 0;
    if (!ok) memset(out, 0, (size_t)n * sizeof *out);
    return ok;
}

// The client's ring of int32 samples: `n` samples at `at`, which may wrap.
static void ring_put(int32_t *ring, uint32_t size, uint32_t at, const float *in, int n) {
    const __m128 top = _mm_set1_ps(2147483520.f), low = _mm_set1_ps(-2147483648.f);
    for (int k = 0; k < n;) {
        if (at >= size) at -= size;
        if (k + 4 <= n && at + 4 <= size) {
            __m128 v = _mm_max_ps(_mm_min_ps(_mm_load_ps(in + k), top), low);
            _mm_storeu_si128((__m128i *)(ring + at), _mm_cvttps_epi32(v));
            k += 4, at += 4;
        } else
            ring[at++] = _mm_cvttss_si32(_mm_max_ss(_mm_min_ss(_mm_load_ss(in + k++), top), low));
    }
}
static void ring_get(const int32_t *ring, uint32_t size, uint32_t at, float *out, int n) {
    for (int k = 0; k < n; k++) {
        if (at >= size) at -= size;
        out[k] = (float)ring[at++];
    }
}

// ---- opening and closing
void audio_mixer_open(AudioRenderer *r) {
    AudioMixer *m = calloc(1, sizeof *m);
    if (!m) rt_fatal("audren: mixer allocation");
    r->mixer = m;
    m->frame = r->param.sample_count;
    m->stride = (m->frame + 3) & ~3;
    m->nbuf = r->param.mix_buffer_count;
    m->nmix = r->param.submix_count + 1;
    m->nsplit = r->param.splitter_count;
    m->ndest = r->param.splitter_destination_count;
    m->decay = r->param.sample_rate == 32000 ? 30923 / 32768.f : 31529 / 32768.f;
    const size_t buffers = (size_t)(m->nbuf + 1), effects = (size_t)(r->param.effect_count + 1),
                 mixes = (size_t)m->nmix;
    m->buf = aligned_alloc(64, (buffers * (size_t)m->stride * sizeof(float) + 63) & ~(size_t)63);
    m->rest = calloc(buffers, sizeof *m->rest);
    m->offset = calloc(mixes, sizeof *m->offset);
    m->order = calloc(mixes, sizeof *m->order);
    m->incoming = calloc(mixes, sizeof *m->incoming);
    m->split = calloc((size_t)m->nsplit + 1, sizeof *m->split);
    m->dest = calloc((size_t)m->ndest + 1, sizeof *m->dest);
    m->effect = calloc(effects, sizeof *m->effect);
    m->effect_order = calloc(effects, sizeof *m->effect_order);
    m->circular = calloc((size_t)r->param.sink_count + 1, sizeof *m->circular);
    if (!m->buf || !m->rest || !m->offset || !m->order || !m->incoming || !m->split || !m->dest || !m->effect ||
        !m->effect_order || !m->circular)
        rt_fatal("audren: mixer allocation");
}

void audio_mixer_close(AudioRenderer *r) {
    AudioMixer *m = r->mixer;
    host_audio_close(m->host);
    for (int i = 0; i < r->param.effect_count; i++) audio_effect_free(m->effect[i].dsp);
    for (int i = 0; i < m->nsplit; i++) free(m->split[i].ids);
    free(m->buf);
    free(m->rest);
    free(m->offset);
    free(m->order);
    free(m->incoming);
    free(m->split);
    free(m->dest);
    free(m->effect);
    free(m->effect_order);
    free(m->circular);
    free(m);
    r->mixer = NULL;
}

// ---- the client's updates: splitters, mixes, effects, sinks
#define SPLITTER_HEADER 0x48444E53u        // "SNDH", "SNDI", "SNDD"
#define SPLITTER_INFO 0x49444E53u
#define SPLITTER_DESTINATION 0x44444E53u

const char *audio_mixer_splitters(AudioRenderer *r, const uint8_t *p, uint32_t bytes) {
    AudioMixer *m = r->mixer;
    if (!bytes) return NULL;
    AudrenSplitterHeader h;
    if (bytes < sizeof h) return "splitter section size";
    memcpy(&h, p, sizeof h);
    if (h.magic != SPLITTER_HEADER) return "splitter section header";
    uint32_t at = sizeof h;
    for (uint32_t i = 0; i < h.infos; i++) {
        AudrenSplitterInfo s;
        if (bytes - at < sizeof s + 12) return "splitter section size";
        memcpy(&s, p + at, sizeof s);
        if (s.magic != SPLITTER_INFO || s.id >= (uint32_t)m->nsplit || s.count > (uint32_t)m->ndest) return "splitter";
        if (bytes - at < sizeof s + 12 + 4 * s.count) return "splitter section size";
        Splitter *to = &m->split[s.id];
        // before REV5 a splitter had its even share of the destinations at most
        uint32_t count = r->rev < 5 && s.count > (uint32_t)(m->ndest / m->nsplit) ? (uint32_t)(m->ndest / m->nsplit)
                                                                                 : s.count;
        int32_t *ids = realloc(to->ids, (count + 1) * sizeof *ids);
        if (!ids) rt_fatal("audren: splitter allocation");
        memcpy(ids, p + at + sizeof s, count * sizeof *ids);
        to->ids = ids;
        to->count = count;
        for (uint32_t k = 0; k < count; k++)
            if (ids[k] < 0 || ids[k] >= m->ndest) {
                to->count = 0;
                return "splitter destination id";
            }
        at += (uint32_t)sizeof s + 12 + 4 * s.count;
    }
    // REV12 and REV15 put two filters between the mix and the flag
    const uint32_t stride = r->rev >= 15 ? 0xa8 : r->rev >= 12 ? 0x90 : 0x70;
    const uint32_t used = r->rev >= 15 ? 0x9c : r->rev >= 12 ? 0x84 : 0x6c;
    for (uint32_t i = 0; i < h.destinations; i++, at += stride) {
        AudrenSplitterDestination d;
        if (at > bytes || bytes - at < stride) return "splitter section size";
        memcpy(&d, p + at, sizeof d);
        if (d.magic != SPLITTER_DESTINATION || d.id >= (uint32_t)m->ndest) return "splitter destination";
        Destination *to = &m->dest[d.id];
        sane(d.mix, MIX_BUFFERS);
        const int in_use = p[at + used] != 0;
        memcpy(to->mix, d.mix, sizeof to->mix);
        if (in_use && !to->in_use) memcpy(to->previous, d.mix, sizeof to->previous);
        to->mix_id = d.mix_id;
        to->in_use = in_use;
        for (int f = 0; r->rev >= 12 && f < 2; f++) {
            AudrenBiquadFloat b = {0};
            if (r->rev >= 15) memcpy(&b, p + at + 0x6c + (size_t)f * sizeof b, sizeof b);
            else {
                AudrenBiquad q;
                memcpy(&q, p + at + 0x6c + (size_t)f * sizeof q, sizeof q);
                b.enable = q.enable;
                for (int c = 0; c < 3; c++) b.numerator[c] = q.numerator[c] / 16384.f;
                for (int c = 0; c < 2; c++) b.denominator[c] = q.denominator[c] / 16384.f;
            }
            sane(b.numerator, 3);
            sane(b.denominator, 2);
            if (!b.enable || !to->filters[f].enable || !in_use) memset(to->z[f], 0, sizeof to->z[f]);
            to->filters[f] = b;
        }
    }
    return at > bytes || bytes - at >= 16 ? "splitter section size" : NULL;   // (padded to 16 bytes)
}

// The k-th mix that mix x sends to, or -1; *more: there may be further ones.
static int sends_to(const AudioRenderer *r, const AudrenMixIn *x, uint32_t k, int *more) {
    const AudioMixer *m = r->mixer;
    *more = 0;
    if (x->dest_mix_id != MIX_NONE) return !k && mix_used(r, x->dest_mix_id) ? x->dest_mix_id : -1;
    if (x->dest_splitter_id >= (uint32_t)m->nsplit) return -1;
    const Splitter *s = &m->split[x->dest_splitter_id];
    if (k >= s->count) return -1;
    *more = 1;
    const Destination *d = &m->dest[s->ids[k]];
    return d->in_use && mix_used(r, d->mix_id) ? d->mix_id : -1;
}

// The submixes in an order in which each comes after all that send to it.
static void order_mixes(AudioRenderer *r) {
    AudioMixer *m = r->mixer;
    int more = 1, used = 0;
    memset(m->incoming, 0, (size_t)m->nmix * sizeof *m->incoming);
    for (int i = 1; i < m->nmix; i++) {
        if (!mix_used(r, i)) continue;
        used++;
        more = 1;
        for (uint32_t k = 0; more; k++) {
            int to = sends_to(r, &r->mixes[i], k, &more);
            if (to > 0) m->incoming[to]++;
        }
    }
    m->norder = 0;
    for (int i = 1; i < m->nmix; i++)
        if (mix_used(r, i) && !m->incoming[i]) m->order[m->norder++] = i;
    for (int n = 0; n < m->norder; n++) {
        more = 1;
        for (uint32_t k = 0; more; k++) {
            int to = sends_to(r, &r->mixes[m->order[n]], k, &more);
            if (to > 0 && !--m->incoming[to]) m->order[m->norder++] = to;
        }
    }
    if (m->norder != used) audio_odd(r, ODD_MIX_CYCLE, (uint64_t)(used - m->norder));   // those in a circle stay silent
}

const char *audio_mixer_mixes(AudioRenderer *r, const uint8_t *p, uint32_t bytes) {
    AudioMixer *m = r->mixer;
    const uint32_t all = (uint32_t)m->nmix * (uint32_t)sizeof(AudrenMixIn);
    AudrenDirtyMixes h = {0, m->nmix, {0}};
    const int dirty = r->rev >= 7 && bytes >= sizeof h && (bytes - sizeof h) % sizeof(AudrenMixIn) == 0;
    if (dirty) memcpy(&h, p, sizeof h);
    if (dirty ? h.count < 0 || (uint64_t)h.count * sizeof(AudrenMixIn) != bytes - sizeof h : bytes && bytes != all)
        return "mix section size";
    for (int i = 0; bytes && i < h.count; i++) {
        AudrenMixIn x;
        memcpy(&x, p + (dirty ? sizeof h : 0) + (size_t)i * sizeof x, sizeof x);
        const int id = dirty ? x.mix_id : i;
        if (id < 0 || id >= m->nmix) return "mix id";
        if (x.in_use && (x.buffer_count < 0 || x.buffer_count > MIX_BUFFERS)) return "mix buffer count";
        sane(&x.volume, 1);
        sane(x.mix[0], MIX_BUFFERS * MIX_BUFFERS);
        r->mixes[id] = x;
    }
    int at = 0;
    for (int i = 0; i < m->nmix; i++) {
        if (!mix_used(r, i)) continue;
        if (m->offset[i] != at) {   // its buffers move: what was fading there belongs to another mix now
            m->offset[i] = at;
            for (int b = 0; b < r->mixes[i].buffer_count && at + b < m->nbuf; b++) m->rest[at + b] = 0;
        }
        at += r->mixes[i].buffer_count;
        if (at > m->nbuf) return "more mix buffers than the renderer was opened with";
    }
    order_mixes(r);
    return NULL;
}

static uint32_t status_of(const AudrenEffectIn *e) {
    switch (e->type) {
    case EFFECT_DELAY: return e->specific[offsetof(DelayParam, status)];
    case EFFECT_REVERB: return e->specific[offsetof(ReverbParam, status)];
    case EFFECT_REVERB_3D: return e->specific[offsetof(Reverb3dParam, status)];
    case EFFECT_LIMITER: return e->specific[offsetof(LimiterParam, status)];
    default: return e->specific[offsetof(CompressorParam, status)];
    }
}

static void biquad_effect(AudioRenderer *r, EffectState *s, const uint8_t *p, int begin) {
    AudrenBiquad q = {0};
    AudrenBiquadFloat *f = &s->filter;
    uint8_t status;
    if (r->rev >= 15) {
        memcpy(f->numerator, p + 16, 12);
        memcpy(f->denominator, p + 28, 8);
        s->channels = p[36];
        status = p[37];
    } else {
        memcpy(q.numerator, p + 12, 6);
        memcpy(q.denominator, p + 18, 4);
        for (int c = 0; c < 3; c++) f->numerator[c] = q.numerator[c] / 16384.f;
        for (int c = 0; c < 2; c++) f->denominator[c] = q.denominator[c] / 16384.f;
        s->channels = p[22];
        status = p[23];
    }
    sane(f->numerator, 3);
    sane(f->denominator, 2);
    // before REV6 new parameters cleared the filter's state too
    if (begin || status == EFFECT_BEGIN || (status == EFFECT_CHANGED && r->rev < 6)) memset(s->z, 0, sizeof s->z);
    if (s->channels <= 6) return;
    s->channels = 0;
    audio_odd(r, ODD_EFFECT, EFFECT_BIQUAD);
}

void audio_mixer_effects(AudioRenderer *r, const AudrenEffectIn *in) {
    AudioMixer *m = r->mixer;
    m->neffects = 0;
    for (int i = 0; i < r->param.effect_count; i++) {
        AudrenEffectIn *e = &r->effects[i];
        EffectState *s = &m->effect[i];
        memcpy(e, in + i, sizeof *e);
        const int begin = e->is_new || s->type != e->type;
        if (begin) {
            audio_effect_free(s->dsp);
            *s = (EffectState){.type = e->type, .usage = USAGE_NEW};
        }
        if (e->type) m->neffects++;
        const int has_state = (e->type >= EFFECT_DELAY && e->type <= EFFECT_REVERB_3D) || e->type == EFFECT_LIMITER ||
                              e->type == EFFECT_COMPRESSOR;
        if (has_state) {
            const uint32_t status = status_of(e);
            uint16_t channels;
            memcpy(&channels, e->specific + 14, 2);
            if (begin || status != EFFECT_SAME || (s->dsp && s->dead)) {
                if (!s->dsp || s->dead || status == EFFECT_BEGIN || begin || !audio_effect_set(s->dsp, e->specific)) {
                    audio_effect_free(s->dsp);
                    s->dsp = channels ? audio_effect_new(e->type, e->specific, r->rev) : NULL;
                }
                s->dead = channels && !s->dsp;
                if (s->dead) audio_odd(r, ODD_EFFECT, e->type);
                s->channels = (uint8_t)(channels <= 6 ? channels : 0);
            }
        } else if (e->type == EFFECT_BIQUAD)
            biquad_effect(r, s, e->specific, begin);
        else if (e->type > EFFECT_COMPRESSOR && e->enabled)
            audio_odd(r, ODD_EFFECT_TYPE, e->type);
        // The algorithms have their six channels as L, R, then back or centre, by type; REV11 turned the client's.
        static const uint8_t turned[6] = {0, 1, 4, 5, 2, 3};
        const int reverb = e->type == EFFECT_REVERB || e->type == EFFECT_REVERB_3D;
        const int turn = s->channels == 6 && ((e->type == EFFECT_DELAY && r->rev < 11) || (reverb && r->rev >= 11));
        for (int c = 0; c < 6; c++) {
            s->in[c] = e->specific[turn ? turned[c] : c];
            s->out[c] = e->specific[6 + (turn ? turned[c] : c)];
        }
    }
    // the effects in use, by mix and within it by the client's order; mostly unchanged since the last update
    for (int i = 0, n = 0; i < r->param.effect_count; i++)
        if (r->effects[i].type) m->effect_order[n++] = i;
    for (int i = 1; i < m->neffects; i++) {
        const int id = m->effect_order[i];
        const AudrenEffectIn *e = &r->effects[id];
        int j = i;
        for (; j > 0; j--) {
            const AudrenEffectIn *o = &r->effects[m->effect_order[j - 1]];
            if (o->mix_id < e->mix_id || (o->mix_id == e->mix_id && o->order <= e->order)) break;
            m->effect_order[j] = m->effect_order[j - 1];
        }
        m->effect_order[j] = id;
    }
}

// Horizon's EffectStatus: 3 in use, 4 may be removed. An effect turned off is reported so once a frame ran without it.
void audio_mixer_effect_out(AudioRenderer *r, int id, uint8_t *out, uint32_t bytes) {
    const EffectState *s = &r->mixer->effect[id];
    out[0] = (r->state == 0 ? s->usage != USAGE_DISABLED : s->usage == USAGE_NEW) ? 3 : 4;
    if (s->dsp && bytes > 0x10) audio_effect_results(s->dsp, out + 0x10, bytes - 0x10);
}

void audio_mixer_sinks(AudioRenderer *r) {
    AudioMixer *m = r->mixer;
    for (int i = 0; i < r->param.sink_count; i++) {
        AudrenCircularSink p;
        memcpy(&p, r->sinks[i].name, sizeof p);
        CircularState *s = &m->circular[i];
        if (r->sinks[i].type != SINK_CIRCULAR || !r->sinks[i].in_use) *s = (CircularState){0};
        else if (s->address != p.address || s->size != p.size)
            *s = (CircularState){.address = p.address, .size = p.size};
    }
}

uint32_t audio_mixer_sink_written(AudioRenderer *r, int id) { return r->mixer->circular[id].reported; }

// ---- voices
static void send(AudioRenderer *r, const float *from, int mix, const float *g0, const float *g1) {
    AudioMixer *m = r->mixer;
    for (int b = 0, n = r->mixes[mix].buffer_count; b < n; b++)
        if (g0[b] != 0 || g1[b] != 0) add_gain(buffer(m, m->offset[mix] + b), from, g0[b], g1[b], m->frame);
}

static void leave_rest(AudioRenderer *r, int mix, float last, const float *gains) {
    AudioMixer *m = r->mixer;
    for (int b = 0; b < r->mixes[mix].buffer_count; b++) m->rest[m->offset[mix] + b] += last * gains[b];
}

void audio_voice_cut(AudioRenderer *r, ServerVoice *v) {
    AudioMixer *m = r->mixer;
    if (v->state != SV_STARTED) v->volume = 0;   // it comes back as a ramp from nothing; one without data does not
    if (!v->sounding) return;
    v->sounding = 0;
    const uint32_t channels = v->in.channel_count;
    for (uint32_t c = 0; c < channels; c++) {
        const float last = v->ch[c].last;
        v->ch[c].last = 0;
        if (last == 0) continue;
        if (v->in.mix_id != MIX_NONE) {
            if (mix_used(r, v->in.mix_id))
                leave_rest(r, v->in.mix_id, last, r->channels[v->in.channel_ids[c]].previous);
        } else if (v->in.splitter_id < (uint32_t)m->nsplit) {
            const Splitter *s = &m->split[v->in.splitter_id];
            for (uint32_t k = c; k < s->count; k += channels) {
                const Destination *d = &m->dest[s->ids[k]];
                if (d->in_use && mix_used(r, d->mix_id)) leave_rest(r, d->mix_id, last, d->previous);
            }
        }
    }
}

static void voice_render(AudioRenderer *r, ServerVoice *v) {
    AudioMixer *m = r->mixer;
    const uint32_t channels = v->in.channel_count;
    const int skip = r->rev >= 5 && v->in.flags & VOICE_SKIP_PITCH_AND_SRC;
    uint32_t ratio = 0x8000;
    if (!skip) {
        float pitch = isfinite(v->in.pitch) && v->in.pitch > 0 ? v->in.pitch : 1;
        double q = (double)v->in.sample_rate / r->param.sample_rate * pitch * 32768;
        ratio = q < 1 ? 1 : q > 64 * 32768. ? 64 * 32768u : (uint32_t)q;
    }
    const float volume = v->in.volume;
    if (v->is_new) v->volume = volume;
    const int silent = volume == 0 && v->volume == 0 && !v->filters[0].enable && !v->filters[1].enable;
    float *source[VOICE_CHANNELS];
    for (uint32_t c = 0; c < channels; c++) source[c] = m->source[c] + 4;
    const int most = (int)(((uint64_t)MAX_SOURCE << 15) / ratio);
    for (int done = 0; done < m->frame;) {
        const int count = m->frame - done < most ? m->frame - done : most;
        const uint64_t end = v->fraction + (uint64_t)ratio * (uint32_t)count;
        const uint32_t need = (uint32_t)(end >> 15);
        audio_source_read(r, v, need, source);
        for (uint32_t c = 0; c < channels; c++) {
            memcpy(m->source[c], v->ch[c].history, sizeof v->ch[c].history);
            if (!silent) audio_resample(m->work[c] + done, m->source[c], ratio, v->fraction, count);
            memcpy(v->ch[c].history, m->source[c] + need, sizeof v->ch[c].history);
        }
        v->fraction = end & 0x7fff;
        done += count;
    }
    const uint8_t filters = (uint8_t)((v->filters[0].enable != 0) | (v->filters[1].enable != 0) << 1);
    for (uint32_t c = 0; c < channels; c++) {
        VoiceChannel *ch = &v->ch[c];
        ChannelResource *mix = &r->channels[v->in.channel_ids[c]];
        float *work = m->work[c];
        if (v->is_new) memcpy(mix->previous, mix->mix, sizeof mix->previous);
        for (int f = 0; f < 2; f++) {
            if (!(filters & 1 << f)) continue;
            if (!(v->filtered & 1 << f)) memset(ch->filter[f], 0, sizeof ch->filter[f]);
            if (!biquad(&v->filters[f], ch->filter[f], work, work, m->frame)) audio_odd(r, ODD_UNSTABLE, v->in.id);
        }
        if (!silent) {
            scale(work, v->volume, volume, m->frame);
            ch->last = work[m->frame - 1];
            if (v->in.mix_id != MIX_NONE) {
                if (mix_used(r, v->in.mix_id)) send(r, work, v->in.mix_id, mix->previous, mix->mix);
            } else if (v->in.splitter_id < (uint32_t)m->nsplit) {
                const Splitter *s = &m->split[v->in.splitter_id];
                for (uint32_t k = c; k < s->count; k += channels) {
                    Destination *d = &m->dest[s->ids[k]];
                    if (!d->in_use || !mix_used(r, d->mix_id)) continue;
                    const float *from = work;
                    float filtered[MAX_FRAME] __attribute__((aligned(16)));
                    for (int f = 0; f < 2; f++)
                        if (d->filters[f].enable) {
                            if (!biquad(&d->filters[f], d->z[f], from, filtered, m->frame))
                                audio_odd(r, ODD_UNSTABLE, v->in.id);
                            from = filtered;
                        }
                    send(r, from, d->mix_id, d->previous, d->mix);
                }
            }
        } else
            ch->last = 0;
        memcpy(mix->previous, mix->mix, sizeof mix->previous);
    }
    v->filtered = filters;
    v->volume = volume;
    v->is_new = 0;
    v->sounding = 1;
}

// ---- effects
typedef struct {
    uint8_t input[24], output[24];
    uint32_t channels, sample_rate, capacity, channel_max;   // capacity: samples of the ring
    uint64_t send, send_storage, back, back_storage;
    uint32_t storage_frames, storage_samples, frame;
} AuxParam;
_Static_assert(offsetof(AuxParam, send) == 64, "aux effect");
typedef struct { uint8_t input[24], output[24]; float volume[24]; uint32_t count; } BufferMixParam;
_Static_assert(sizeof(BufferMixParam) == 148, "buffer mix effect");

// A ring shared with the client: its header, the DSP's header, then int32 samples.
typedef struct { uint32_t read, write, lost, total; uint32_t pad[12]; } RingHeader;
typedef struct { RingHeader client, dsp; int32_t samples[]; } Ring;
_Static_assert(sizeof(Ring) == 128, "aux ring header");

static Ring *ring_at(AudioRenderer *r, uint64_t address, uint32_t capacity) {
    if (!address || !capacity) return NULL;
    if (capacity <= 16u << 20 && mem_guest_readable(address, sizeof(Ring) + capacity * 4ull))
        return (Ring *)(uintptr_t)address;
    audio_odd(r, ODD_MEMORY, address);
    return NULL;
}

static void effect_through(AudioMixer *m, const float *in, float *out) {
    if (in != out) memcpy(out, in, (size_t)m->frame * sizeof *out);
}

// The client's own effects: what the mix holds goes into the send ring, and what the client put into the return ring
// (some frames later) comes back. Each side moves its own cursor only.
static void effect_aux(AudioRenderer *r, int mix, const AudrenEffectIn *e, EffectState *s) {
    AudioMixer *m = r->mixer;
    AuxParam p;
    memcpy(&p, e->specific, sizeof p);
    const int count = r->mixes[mix].buffer_count, first = m->offset[mix];
    if (!p.channels || p.channels > MIX_BUFFERS) return;
    Ring *to = ring_at(r, p.send, p.capacity), *from = ring_at(r, p.back, p.capacity);
    if (!to || !from) return;
    const uint32_t frame = (uint32_t)m->frame, all = p.channels * frame;
    const uint32_t write = to->dsp.write, read = from->dsp.read;
    const uint32_t taken = __atomic_load_n(&to->client.read, __ATOMIC_ACQUIRE);
    if (taken != s->taken) s->taken = taken, s->follows = 1, s->gone = 0;
    for (uint32_t c = 0; c < p.channels; c++) {
        if (p.input[c] >= count || p.output[c] >= count) {
            audio_odd(r, ODD_EFFECT, e->type);
            continue;
        }
        float *in = buffer(m, first + p.input[c]), *out = buffer(m, first + p.output[c]);
        if (!e->enabled) {
            effect_through(m, in, out);
            continue;
        }
        const uint32_t w = write + c * frame, k = read + c * frame;
        if (w <= p.capacity && p.capacity >= frame) ring_put(to->samples, p.capacity, w, in, m->frame);
        if (k <= p.capacity && p.capacity >= frame) ring_get(from->samples, p.capacity, k, out, m->frame);
        else memset(out, 0, frame * sizeof *out);
        if (s->gone) {      // silence, not the same round over and over
            memset(out, 0, frame * sizeof *out);
            if (k <= p.capacity && p.capacity >= frame) ring_put(from->samples, p.capacity, k, out, m->frame);
        }
    }
    if (!e->enabled) {
        memset(&to->dsp, 0, 16);
        memset(&from->dsp, 0, 16);
        s->follows = s->gone = 0;
        return;
    }
    const uint32_t past = all - frame;   // the last channel moves the cursors, if it was in reach
    if (write + past <= p.capacity) __atomic_store_n(&to->dsp.write, (write + all) % p.capacity, __ATOMIC_RELEASE);
    if (read + past <= p.capacity) __atomic_store_n(&from->dsp.read, (read + all) % p.capacity, __ATOMIC_RELEASE);
}

// The rings have cursors and no counts: a ring the DSP has filled looks empty, and a client that comes so late loses
// all of it, while the DSP plays the last round again. The console's sound thread is never late; one here may be.
int audio_mixer_ahead(AudioRenderer *r, int give_up) {
    AudioMixer *m = r->mixer;
    int ahead = 0;
    for (int i = 0; i < m->neffects; i++) {
        const AudrenEffectIn *e = &r->effects[m->effect_order[i]];
        EffectState *s = &m->effect[m->effect_order[i]];
        if (e->type != EFFECT_AUX || !e->enabled || !s->follows) continue;
        AuxParam p;
        memcpy(&p, e->specific, sizeof p);
        const Ring *to = ring_at(r, p.send, p.capacity);
        if (!to) continue;
        const uint64_t taken = __atomic_load_n(&to->client.read, __ATOMIC_ACQUIRE) % p.capacity,
                       room = (taken + p.capacity - to->dsp.write % p.capacity) % p.capacity;   // 0: all of it
        if (!room || room > (uint64_t)p.channels * (uint32_t)m->frame) continue;
        ahead = 1;
        if (give_up) s->follows = 0, s->gone = 1;
    }
    return ahead;
}

// Copies of the mix for the client, with counters of what was written and what it came too late for.
static uint32_t count_on(uint32_t client, uint32_t dsp, uint32_t n) {
    uint32_t next = dsp + n;
    return next - client < dsp - client ? client - 1 : next;   // (the difference saturates)
}
static void effect_capture(AudioRenderer *r, int mix, const AudrenEffectIn *e) {
    AudioMixer *m = r->mixer;
    AuxParam p;
    memcpy(&p, e->specific, sizeof p);
    Ring *to = p.channels && p.channels <= MIX_BUFFERS ? ring_at(r, p.send, p.capacity) : NULL;
    if (!to) return;
    if (!e->enabled) {
        memset(&to->dsp, 0, 16);
        return;
    }
    const uint32_t frame = (uint32_t)m->frame, all = p.channels * frame, write = to->dsp.write;
    for (uint32_t c = 0; c < p.channels; c++) {
        if (p.input[c] >= r->mixes[mix].buffer_count) {
            audio_odd(r, ODD_EFFECT, e->type);
            continue;
        }
        if (write + c * frame <= p.capacity && p.capacity >= frame)
            ring_put(to->samples, p.capacity, write + c * frame, buffer(m, m->offset[mix] + p.input[c]), m->frame);
    }
    if (write + all - frame > p.capacity) return;
    if (to->dsp.total - to->client.total >= p.capacity) to->dsp.lost = count_on(to->client.lost, to->dsp.lost, all);
    __atomic_store_n(&to->dsp.write, (write + all) % p.capacity, __ATOMIC_RELEASE);
    __atomic_store_n(&to->dsp.total, count_on(to->client.total, to->dsp.total, all), __ATOMIC_RELEASE);
}

static void effect_buffer_mix(AudioRenderer *r, int mix, const AudrenEffectIn *e) {
    AudioMixer *m = r->mixer;
    BufferMixParam p;
    memcpy(&p, e->specific, sizeof p);
    if (!e->enabled) return;
    for (uint32_t c = 0; c < p.count && c < MIX_BUFFERS; c++) {
        const int count = r->mixes[mix].buffer_count;
        if (p.input[c] >= count || p.output[c] >= count || !(fabsf(p.volume[c]) < 1e6f)) {
            audio_odd(r, ODD_EFFECT, e->type);
            continue;
        }
        float *in = buffer(m, m->offset[mix] + p.input[c]), *out = buffer(m, m->offset[mix] + p.output[c]);
        if (in == out) scale(in, 1 + p.volume[c], 1 + p.volume[c], m->frame);
        else if (p.volume[c] != 0) add_gain(out, in, p.volume[c], p.volume[c], m->frame);
    }
}

static void effect_run(AudioRenderer *r, int mix, int id) {
    AudioMixer *m = r->mixer;
    const AudrenEffectIn *e = &r->effects[id];
    EffectState *s = &m->effect[id];
    s->usage = e->enabled ? USAGE_ENABLED : USAGE_DISABLED;
    if (e->type == EFFECT_BUFFER_MIX) effect_buffer_mix(r, mix, e);
    else if (e->type == EFFECT_AUX) effect_aux(r, mix, e, s);
    else if (e->type == EFFECT_CAPTURE) effect_capture(r, mix, e);
    else if (s->channels && e->type <= EFFECT_COMPRESSOR) {
        float *in[6], *out[6];
        for (int c = 0; c < s->channels; c++) {
            if (s->in[c] >= r->mixes[mix].buffer_count || s->out[c] >= r->mixes[mix].buffer_count) {
                audio_odd(r, ODD_EFFECT, e->type);
                return;
            }
            in[c] = buffer(m, m->offset[mix] + s->in[c]);
            out[c] = buffer(m, m->offset[mix] + s->out[c]);
        }
        if (!e->enabled || s->dead) {
            for (int c = 0; c < s->channels; c++) effect_through(m, in[c], out[c]);
            return;
        }
        int ok = 1;
        if (e->type == EFFECT_BIQUAD)
            for (int c = 0; c < s->channels; c++) ok &= biquad(&s->filter, s->z[c], in[c], out[c], m->frame);
        else {
            audio_effect_run(s->dsp, in, out, m->frame);
            for (int c = 0; c < s->channels; c++) ok &= fabsf(out[c][m->frame - 1]) < 1e12f;
            if (!ok) {   // begins anew with the next update
                s->dead = 1;
                for (int c = 0; c < s->channels; c++) memset(out[c], 0, (size_t)m->frame * sizeof *out[c]);
            }
        }
        if (!ok) audio_odd(r, ODD_UNSTABLE, e->type);
    }
}

// ---- mixes
static void fade_rests(AudioMixer *m, int first, int count) {
    const float d = m->decay, d4 = d * d * d * d;
    for (int b = first; b < first + count; b++) {
        float rest = m->rest[b];
        if (!(fabsf(rest) >= 0.5f)) {
            m->rest[b] = 0;
            continue;
        }
        float *to = buffer(m, b);
        __m128 v = _mm_mul_ps(_mm_set1_ps(rest), _mm_setr_ps(d, d * d, d * d * d, d4));
        for (int k = 0; k < m->frame; k += 4) {
            _mm_store_ps(to + k, _mm_add_ps(_mm_load_ps(to + k), v));
            rest = _mm_cvtss_f32(_mm_shuffle_ps(v, v, 0xff));
            v = _mm_mul_ps(v, _mm_set1_ps(d4));
        }
        m->rest[b] = rest;
    }
}

static void mix_prepare(AudioRenderer *r, int mix) {
    AudioMixer *m = r->mixer;
    fade_rests(m, m->offset[mix], r->mixes[mix].buffer_count);
    int lo = 0, hi = m->neffects;   // the first of its effects
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (r->effects[m->effect_order[mid]].mix_id < mix) lo = mid + 1;
        else hi = mid;
    }
    for (; lo < m->neffects && r->effects[m->effect_order[lo]].mix_id == mix; lo++)
        effect_run(r, mix, m->effect_order[lo]);
}

static void submix_send(AudioRenderer *r, int mix) {
    AudioMixer *m = r->mixer;
    const AudrenMixIn *x = &r->mixes[mix];
    float gains[MIX_BUFFERS];
    int more = 1;
    for (uint32_t k = 0; more; k++) {
        const int to = sends_to(r, x, k, &more);
        if (to < 0) continue;
        // a destination of a splitter takes one buffer of the mix, a mix takes all of them
        const float *splitter = x->dest_mix_id == MIX_NONE ? m->dest[m->split[x->dest_splitter_id].ids[k]].mix : NULL;
        for (int c = splitter ? (int)(k % (uint32_t)x->buffer_count) : 0; c < x->buffer_count; c++) {
            for (int b = 0; b < MIX_BUFFERS; b++) gains[b] = x->volume * (splitter ? splitter[b] : x->mix[c][b]);
            send(r, buffer(m, m->offset[mix] + c), to, gains, gains);
            if (splitter) break;
        }
    }
}

// ---- sinks
static void sink_device(AudioRenderer *r, const AudrenSinkIn *s) {
    AudioMixer *m = r->mixer;
    const float *in[6] = {0};
    const uint32_t count = s->input_count < 6 ? s->input_count : 6;
    for (uint32_t c = 0; c < count; c++) {
        if (s->inputs[c] < 0 || !mix_used(r, MIX_FINAL) || s->inputs[c] >= r->mixes[MIX_FINAL].buffer_count) {
            audio_odd(r, ODD_SINK, (uint64_t)(uint8_t)s->inputs[c]);
            return;
        }
        in[c] = buffer(m, m->offset[MIX_FINAL] + s->inputs[c]);
    }
    if (!count) return;
    const size_t bytes = (size_t)m->frame * sizeof(float);
    m->sound_channels = count == 6 && !s->downmix_enabled ? 6 : 2;
    if (count == 6 && s->downmix_enabled) {   // front left, right, centre, low frequency, back left, right
        const float *g = s->downmix;
        for (int c = 0; c < 2; c++) {
            memset(m->sound[c], 0, bytes);
            add_gain(m->sound[c], in[c], g[0], g[0], m->frame);
            add_gain(m->sound[c], in[2], g[1], g[1], m->frame);
            add_gain(m->sound[c], in[3], g[2], g[2], m->frame);
            add_gain(m->sound[c], in[4 + c], g[3], g[3], m->frame);
        }
    } else
        for (int c = 0; c < m->sound_channels; c++) memcpy(m->sound[c], in[(uint32_t)c < count ? c : 0], bytes);
}

static void sink_circular(AudioRenderer *r, int id) {
    AudioMixer *m = r->mixer;
    CircularState *s = &m->circular[id];
    AudrenCircularSink p;
    memcpy(&p, r->sinks[id].name, sizeof p);
    const uint32_t bytes = p.channels * (uint32_t)m->frame * 2;
    if (!p.address || p.channels < 1 || p.channels > 6 || p.format != FMT_PCM16 || p.size % 2 || p.size < bytes ||
        !mix_used(r, MIX_FINAL)) {
        audio_odd(r, ODD_SINK, p.address);
        return;
    }
    if (!mem_guest_readable(p.address, p.size)) {
        audio_odd(r, ODD_MEMORY, p.address);
        return;
    }
    int16_t *to = (int16_t *)(uintptr_t)p.address;
    uint32_t at = s->at;
    for (uint32_t c = 0; c < p.channels; c++) {   // a frame of one channel after the other
        if (p.input[c] >= r->mixes[MIX_FINAL].buffer_count) {
            audio_odd(r, ODD_SINK, p.input[c]);
            return;
        }
        const float *in = buffer(m, m->offset[MIX_FINAL] + p.input[c]);
        for (int k = 0; k < m->frame; k++) {
            float v = in[k] > 32767 ? 32767 : in[k] > -32768 ? in[k] : -32768;
            to[at / 2] = (int16_t)v;
            at = at + 2 < p.size ? at + 2 : 0;
        }
    }
    // the client is told of a frame's end two frames later, when the DSP is surely past it
    s->reported = s->last;
    s->last = s->at;
    s->at = at;
}

// ---- the frame
// A voice that ran out of data in the middle of its sound has some again (or, `v->dry` at 0, had some all the time).
static void data_again(AudioRenderer *r, ServerVoice *v) {
    if (!v->dry) return;
    const int kind = v->in.sample_format != FMT_ADPCM;
    r->stats.dry[kind]++;
    if (v->dry > r->stats.dry_max[kind]) r->stats.dry_max[kind] = v->dry;
    v->dry = 0;
}

static void perf_note(AudioRenderer *r, int kind, uint32_t node, uint64_t from) {
    if (!r->perf) return;
    PerfFrame *f = &r->perf[r->perf_write];
    const uint64_t now = plat_now_ns();
    const int32_t start = (int32_t)((from - r->perf_start_ns) / 1000), time = (int32_t)((now - from) / 1000);
    if (f->entries < r->perf_max)
        r->perf_entries[r->perf_write * r->perf_max + f->entries++] = (PerfEntry){node, start, time, (uint8_t)kind};
}
#define PERF_FROM (r->perf ? plat_now_ns() : 0)

void audio_mixer_render(AudioRenderer *r) {
    AudioMixer *m = r->mixer;
    int buffers = 0;
    for (int i = 0; i < m->nmix; i++) buffers += mix_used(r, i) ? r->mixes[i].buffer_count : 0;
    memset(m->buf, 0, (size_t)buffers * (size_t)m->stride * sizeof(float));
    int paused = 0;
    for (int i = 0; i < r->param.voice_count; i++) {
        ServerVoice *v = &r->voices[i];
        paused |= v->in.in_use && v->in.play_state == PLAY_PAUSED;
        if (v->in.in_use && v->state == SV_STARTED && v->valid[v->index] && v->in.sample_rate) {
            uint64_t from = PERF_FROM;
            data_again(r, v);
            voice_render(r, v);
            perf_note(r, PERF_VOICE, v->in.node_id, from);
            r->stats.sounding++;
        } else {
            if (v->in.in_use && v->state == SV_STARTED && (v->dry || (v->sounding && !v->ended))) v->dry++;
            audio_voice_cut(r, v);
        }
    }
    r->stats.paused += (uint64_t)paused;
    for (int i = 0; i < m->norder; i++) {
        uint64_t from = PERF_FROM;
        mix_prepare(r, m->order[i]);
        submix_send(r, m->order[i]);
        perf_note(r, PERF_SUBMIX, r->mixes[m->order[i]].node_id, from);
    }
    if (mix_used(r, MIX_FINAL)) {
        uint64_t from = PERF_FROM;
        const AudrenMixIn *x = &r->mixes[MIX_FINAL];
        mix_prepare(r, MIX_FINAL);
        for (int b = 0; b < x->buffer_count; b++)
            scale(buffer(m, m->offset[MIX_FINAL] + b), x->volume, x->volume, m->frame);
        perf_note(r, PERF_FINAL_MIX, x->node_id, from);
    }
    m->sound_channels = 0;
    for (int i = 0; i < r->param.sink_count; i++) {
        const AudrenSinkIn *s = &r->sinks[i];
        if (!s->in_use || (s->type == SINK_DEVICE && m->sound_channels)) continue;   // (one device plays)
        uint64_t from = PERF_FROM;
        if (s->type == SINK_DEVICE) sink_device(r, s);
        else if (s->type == SINK_CIRCULAR) sink_circular(r, i);
        perf_note(r, PERF_SINK, s->node_id, from);
    }
    for (int i = 0; i < m->ndest; i++)
        if (m->dest[i].in_use) memcpy(m->dest[i].previous, m->dest[i].mix, sizeof m->dest[i].previous);
}

// ---- to the host: 48 kHz, S16
static int to_pcm(AudioMixer *m, int rate, float volume) {
    const int n = m->sound_channels;
    int frames = m->frame;
    const float *in[6];
    float up[6][MAX_FRAME * 3 / 2 + 4] __attribute__((aligned(16)));
    for (int c = 0; c < n; c++) {
        in[c] = m->sound[c];
        if (rate == 48000) continue;
        // 32 kHz: three samples for two, at 0, 2/3 and 1/3 between the source's, with the cubic of the resampler
        float t[MAX_FRAME + 4] __attribute__((aligned(16)));
        memcpy(t, m->tail[c], sizeof m->tail[c]);
        memcpy(t + 4, m->sound[c], (size_t)m->frame * sizeof *t);
        memcpy(m->tail[c], t + m->frame, sizeof m->tail[c]);
        for (int k = 0, o = 0; k + 1 < m->frame; k += 2, o += 3) {
            const float *a = t + k, *b = t + k + 1;
            up[c][o] = a[1];
            up[c][o + 1] = (a[0] * -1 + a[1] * 9 + a[2] * 21 - a[3] * 2) * (1.f / 27);   // Catmull-Rom at 2/3
            up[c][o + 2] = (b[0] * -2 + b[1] * 21 + b[2] * 9 - b[3] * 1) * (1.f / 27);   // and at 1/3
        }
        in[c] = up[c];
    }
    if (rate != 48000) frames = m->frame / 2 * 3;
    const __m128 g = _mm_set1_ps(volume), top = _mm_set1_ps(32767), low = _mm_set1_ps(-32768);
    int k = 0;
    if (n == 2)
        for (; k + 4 <= frames; k += 4) {
            __m128i l = _mm_cvtps_epi32(_mm_max_ps(_mm_min_ps(_mm_mul_ps(_mm_load_ps(in[0] + k), g), top), low));
            __m128i h = _mm_cvtps_epi32(_mm_max_ps(_mm_min_ps(_mm_mul_ps(_mm_load_ps(in[1] + k), g), top), low));
            l = _mm_packs_epi32(l, l), h = _mm_packs_epi32(h, h);
            _mm_storeu_si128((__m128i *)(m->pcm + 2 * k), _mm_unpacklo_epi16(l, h));
        }
    for (; k < frames; k++)
        for (int c = 0; c < n; c++) {
            float v = in[c][k] * volume;
            m->pcm[k * n + c] = (int16_t)lrintf(v > 32767 ? 32767 : v > -32768 ? v : -32768);
        }
    return frames;
}

void audio_mixer_output(AudioRenderer *r, float volume, float extra) {
    AudioMixer *m = r->mixer;
    if (!m->sound_channels) return;
    if (!m->host_tried || m->host_channels != m->sound_channels) {
        plat_mutex_lock(&r->lock);   // (audio_mixer_stats)
        host_audio_close(m->host);
        m->host = host_audio_open("audren", 48000, (uint32_t)m->sound_channels);
        m->host_channels = m->sound_channels;
        m->host_tried = 1;
        plat_mutex_unlock(&r->lock);
    }
    if (!m->host) return;
    const int n = to_pcm(m, r->param.sample_rate, volume);
    while (intro_holds_sound(m->pcm, (uint64_t)n * (uint64_t)m->host_channels)) plat_sleep_ns(1000000);
    audio_stretch(&m->stretch, m->pcm, n, m->host_channels, extra);
    host_audio_write(m->host, m->pcm, (uint32_t)n);
}

int audio_mixer_rest(AudioRenderer *r) {
    AudioMixer *m = r->mixer;
    const int16_t *pcm;
    const int n = audio_stretch_rest(&m->stretch, &pcm, r->param.sample_rate == 48000 ? m->frame : m->frame / 2 * 3);
    if (n) host_audio_write(m->host, pcm, (uint32_t)n);
    return n;
}

int audio_mixer_stats(AudioRenderer *r, HostAudioStats *s) { return host_audio_stats(r->mixer->host, s); }

int64_t audio_mixer_pace(AudioRenderer *r) {
    const AudioMixer *m = r->mixer;
    if (!m->host) return -1;
    return host_audio_pace(m->host, (uint32_t)(r->param.sample_rate == 48000 ? m->frame : m->frame / 2 * 3));
}
