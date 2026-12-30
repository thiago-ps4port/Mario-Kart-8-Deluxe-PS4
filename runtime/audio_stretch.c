// Sound that takes longer and is not lower for it: now and then a piece of 10 to 30 ms is played a second time, chosen
// so that its beginning looks like what would have come, with a crossfade of one frame between the two. Nothing waits
// for later sound, so a frame that is passed through goes out as it came and when it came.
#include <math.h>
#include <string.h>

#include "audio_render.h"

#define LEAST STRETCH_LEAST
#define MOST STRETCH_MOST
#define ALIKE 480      // frames that are compared: the last ones before the place and the new ones

static float likeness(const float *a, const float *b, int step) {
    float ab = 0, bb = 1;
    for (int i = 0; i < ALIKE; i += step) ab += a[i] * b[i], bb += b[i] * b[i];
    return ab / sqrtf(bb);
}

void audio_stretch(AudioStretch *s, int16_t *pcm, int n, int channels, float extra) {
    if (channels != s->channels) *s = (AudioStretch){.channels = channels};
    if (n > ALIKE) return;
    const size_t frame = (size_t)channels * sizeof *pcm;
    int16_t *all = s->sound, *now = all + PAST * channels;     // what was, then what is new
    memmove(all, all + s->last * channels, PAST * frame);
    memcpy(now, pcm, (size_t)n * frame);
    s->last = n;
    s->past = s->past + n < PAST ? s->past + n : PAST;
    s->owed = extra > 0 ? s->owed + (float)n * extra : 0;
    if (s->owed < (LEAST + MOST) / 4 || s->past < PAST) return;

    float mono[PAST + ALIKE];
    for (int i = 0; i < PAST + n; i++) {
        int sum = 0;
        for (int c = 0; c < channels; c++) sum += all[i * channels + c];
        mono[i] = (float)sum;
    }
    const float *end = mono + PAST + n - ALIKE;
    int back = LEAST;
    float best = -INFINITY;
    for (int d = LEAST; d <= MOST; d += 4) {
        const float l = likeness(end, end - d, 4);
        if (l > best) best = l, back = d;
    }
    best = -INFINITY;
    for (int d = back - 3, at = back; d <= at + 3; d++) {
        if (d < LEAST || d > MOST) continue;
        const float l = likeness(end, end - d, 1);
        if (l > best) best = l, back = d;
    }
    // out now: from the new frame into the one `back` earlier; then all that followed that one, up to the new frame
    const int16_t *old = now - back * channels;
    for (int i = 0; i < n; i++)
        for (int c = 0; c < channels; c++) {
            const int k = i * channels + c;
            pcm[k] = (int16_t)(now[k] + (old[k] - now[k]) * (i + 1) / (n + 1));
        }
    memcpy(s->rest, old + n * channels, (size_t)back * frame);
    s->at = 0, s->left = back;
    s->owed -= (float)back;
}

int audio_stretch_rest(AudioStretch *s, const int16_t **pcm, int most) {
    const int n = s->left < most ? s->left : most;
    *pcm = s->rest + s->at * s->channels;
    s->at += n, s->left -= n;
    return n;
}
