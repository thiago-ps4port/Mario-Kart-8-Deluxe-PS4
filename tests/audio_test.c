// The audio renderer through its wire format (audio_client.h), on voices made here; each check compares samples with
// what they should be, worked out apart from the renderer. tests/test_audio.py builds and runs it:
//   audio_test              every check: "ok <name>" or "FAIL <name>: ..." per check, exit code 1 with any FAIL
//   audio_test bench      what a frame costs
#include "audio_client.h"

static int g_failed;
static const char *g_test;
#define CHECK(cond, ...) do { if (!(cond)) { g_failed++; printf("FAIL %s: ", g_test); printf(__VA_ARGS__); puts(""); \
                                             return; } } while (0)

#define LAG 3   // the resampler's: an output sample lies between the second and third of its four taps
#define RATE 48000
static int16_t g_noise[1 << 17];
static uint32_t g_seed = 1;
static uint32_t rnd(void) { return g_seed = g_seed * 1664525u + 1013904223u, g_seed >> 8; }

static int nearly(double a, double b, double by) { return fabs(a - b) <= by; }

// The sine of frequency f in x: its amplitude, and what is left without it (root mean square).
static double sine_in(const double *x, int n, double f, double *rest) {
    double s = 0, c = 0, left = 0, w = 2 * M_PI * f / RATE;
    for (int i = 0; i < n; i++) s += x[i] * sin(w * i), c += x[i] * cos(w * i);
    s *= 2. / n, c *= 2. / n;
    for (int i = 0; i < n; i++) left += pow(x[i] - s * sin(w * i) - c * cos(w * i), 2);
    if (rest) *rest = sqrt(left / n);
    return hypot(s, c);
}
static double *output(uint64_t from, int n, int channel) {
    static double x[1 << 17];
    for (int i = 0; i < n; i++) x[i] = played(from + (uint64_t)i, channel);
    return x;
}
static double energy(uint64_t from, int n, int channel) {
    double e = 0;
    for (int i = 0; i < n; i++) e += pow(played(from + (uint64_t)i, channel), 2);
    return e / n;
}
static Client *fresh(int rev, int voices) {
    static Client c;
    memset(&c, 0, sizeof c);
    g_out.frames = 0;
    c.rev = rev, c.voices = voices, c.sinks = 1;
    g_host.log_size = 0, g_host.log[0] = 0;
    return &c;
}

// ---- voices
static void test_samples(void) {
    Client *c = fresh(7, 4);
    client_open(c, RATE, 6);
    client_output(c, 2, 2);
    AudrenVoiceIn *v = client_voice(c, 1, FMT_PCM16, RATE, 1, 0);
    client_buffer(v, 0, g_noise, 2000, 1000);
    client_buffer(v, 1, g_noise + 5000, 6000, 3000)->start = 100;
    c->channel[1].mix[0] = 1, c->channel[1].mix[1] = 0.5f;
    client_update(c);
    CHECK(c->voice_out[1].played_samples == 0, "played before a frame");
    let_pass(4);
    client_update(c);
    CHECK(c->voice_out[1].played_samples == 960 && c->voice_out[1].wave_buffers_consumed == 0,
          "played %llu, consumed %u", (unsigned long long)c->voice_out[1].played_samples,
          c->voice_out[1].wave_buffers_consumed);
    let_pass(1);
    client_update(c);
    CHECK(c->voice_out[1].played_samples == 1200 && c->voice_out[1].wave_buffers_consumed == 1, "one buffer returned");
    let_pass(15);
    client_update(c);
    CHECK(c->voice_out[1].played_samples == 3900 && c->voice_out[1].wave_buffers_consumed == 2,
          "both returned (%llu, %u)", (unsigned long long)c->voice_out[1].played_samples,
          c->voice_out[1].wave_buffers_consumed);
    CHECK(c->elapsed == 20 && g_out.frames == 4800, "20 frames (%llu, %llu)", (unsigned long long)c->elapsed,
          (unsigned long long)g_out.frames);
    for (int i = 0; i < 3900; i++) {
        int s = i < 1000 ? g_noise[i] : g_noise[5000 + 100 + i - 1000];
        CHECK(played((uint64_t)i + LAG, 0) == s && nearly(played((uint64_t)i + LAG, 1), s / 2., 0.51), "sample %d", i);
    }
    for (uint64_t i = 4000; i < 4800; i++) CHECK(!played(i, 0) && !played(i, 1), "sound after the end");
    client_close(c);
}

static void test_formats(void) {
    static uint8_t pcm8[2400], pcm24[7200];
    static int32_t pcm32[2400];
    static float f32[2400];
    for (int i = 0; i < 2400; i++) {
        pcm8[i] = (uint8_t)(g_noise[i] >> 8);
        pcm24[3 * i] = 0, pcm24[3 * i + 1] = (uint8_t)g_noise[i], pcm24[3 * i + 2] = (uint8_t)(g_noise[i] >> 8);
        pcm32[i] = g_noise[i] * 65536;
        f32[i] = g_noise[i] / 32768.f;
    }
    const struct { int format; const void *data; size_t bytes; } form[] = {
        {FMT_PCM8, pcm8, 2400}, {FMT_PCM24, pcm24, 7200}, {FMT_PCM32, pcm32, 9600}, {FMT_PCMF32, f32, 9600}};
    for (unsigned f = 0; f < 4; f++) {
        Client *c = fresh(8, 4);
        client_open(c, RATE, 2);
        client_output(c, 2, 2);
        client_buffer(client_voice(c, 0, form[f].format, RATE, 2, 0), 0, form[f].data, form[f].bytes, 1200);
        c->channel[0].mix[0] = c->channel[1].mix[1] = 1;
        client_update(c);
        let_pass(5);
        for (int i = 0; i < 2 * (1200 - LAG); i++) {
            int s = f ? g_noise[i] : g_noise[i] & ~255;
            CHECK(played((uint64_t)i / 2 + LAG, i & 1) == s, "format %d, sample %d", form[f].format, i);
        }
        client_close(c);
    }
}

static void test_pitch(void) {
    static int16_t sine[96000];
    const struct { int rate; float pitch; double tone, rest; } want[] = {
        {32000, 1.0f, 1000, 0.004}, {32000, 1.2f, 1000, 0.004}, {48000, 0.5f, 1000, 0.004}, {48000, 1.25f, 1000, 0.004},
        {48000, 2.0f, 1000, 0.004}, {22050, 1.0f, 700, 0.004}, {11025, 3.0f, 300, 0.004}, {48000, 5.5f, 500, 0.004}};
    for (unsigned k = 0; k < sizeof want / sizeof *want; k++) {
        for (int i = 0; i < 96000; i++)
            sine[i] = (int16_t)lrint(20000 * sin(2 * M_PI * want[k].tone * i / want[k].rate));
        Client *c = fresh(7, 1);
        client_open(c, RATE, 2);
        client_output(c, 2, 2);
        AudrenVoiceIn *v = client_voice(c, 0, FMT_PCM16, want[k].rate, 1, 0);
        v->pitch = want[k].pitch;
        client_buffer(v, 0, sine, sizeof sine, 96000);
        c->channel[0].mix[0] = 1;
        client_update(c);
        let_pass(60);
        client_update(c);
        const double ratio = floor((double)want[k].rate * want[k].pitch / RATE * 32768) / 32768;
        const double played = ratio * 60 * 240, tone = want[k].tone * ratio * RATE / want[k].rate;
        CHECK(nearly((double)c->voice_out[0].played_samples, played, 1), "played %llu, not %.0f",
              (unsigned long long)c->voice_out[0].played_samples, played);
        double rest, a = sine_in(output(480, 13440, 0), 13440, tone, &rest);
        CHECK(a > 18500 && a < 20100, "%d Hz x %.2f: amplitude %.0f at %.1f Hz", want[k].rate, want[k].pitch, a, tone);
        CHECK(rest < 20000 * want[k].rest + 60, "%d Hz x %.2f: %.1f besides the tone", want[k].rate, want[k].pitch,
              rest);
        client_close(c);
    }
    // from REV5 on a voice may skip the resampler
    Client *c = fresh(5, 1);
    client_open(c, RATE, 2);
    client_output(c, 2, 2);
    AudrenVoiceIn *v = client_voice(c, 0, FMT_PCM16, 32000, 1, 0);
    v->pitch = 1.7f, v->flags = VOICE_SKIP_PITCH_AND_SRC;
    client_buffer(v, 0, g_noise, 2000, 1000);
    c->channel[0].mix[0] = 1;
    client_update(c);
    let_pass(5);
    for (int i = 0; i < 1000; i++) CHECK(played((uint64_t)i + LAG, 0) == g_noise[i], "without resampler: sample %d", i);
    client_close(c);
}

static void test_loops(void) {
    // REV8: the whole buffer, then the loop's part three times, then the next buffer
    int16_t want[4800];
    int n = 0;
    for (int i = 50; i < 400; i++) want[n++] = g_noise[i];
    for (int k = 0; k < 3; k++)
        for (int i = 120; i < 300; i++) want[n++] = g_noise[i];
    for (int i = 0; i < 333; i++) want[n++] = g_noise[1000 + i];
    Client *c = fresh(8, 2);
    client_open(c, RATE, 2);
    client_output(c, 2, 2);
    AudrenVoiceIn *v = client_voice(c, 0, FMT_PCM16, RATE, 1, 0);
    AudrenWaveBuffer *b = client_buffer(v, 0, g_noise, 800, 400);
    b->start = 50, b->loop = 1, b->loop_count = 3, b->loop_start = 120, b->loop_end = 300;
    client_buffer(v, 1, g_noise + 1000, 666, 333);
    c->channel[0].mix[0] = 1;
    client_update(c);
    let_pass(8);
    client_update(c);
    CHECK(c->voice_out[0].played_samples == (uint64_t)n && c->voice_out[0].wave_buffers_consumed == 2,
          "REV8: played %llu", (unsigned long long)c->voice_out[0].played_samples);
    for (int i = 0; i < n; i++) CHECK(played((uint64_t)i + LAG, 0) == want[i], "REV8: sample %d", i);
    client_close(c);

    // before: endless, whatever is in the fields that came later; the count starts anew at each loop if asked to
    for (int reset = 0; reset < 2; reset++) {
        c = fresh(7, 2);
        client_open(c, RATE, 2);
        client_output(c, 2, 2);
        v = client_voice(c, 0, FMT_PCM16, RATE, 1, 0);
        v->flags = reset ? VOICE_RESET_PLAYED_AT_LOOP : 0;
        b = client_buffer(v, 0, g_noise, 2000, 1000);
        b->start = 300, b->loop = 1, b->loop_count = 0, b->loop_start = 0x5a5a5a5, b->loop_end = 0x5a5a5a6;
        c->channel[0].mix[0] = 1;
        client_update(c);
        let_pass(30);
        client_update(c);
        const uint64_t played_samples = reset ? 7200 % 700 : 7200;
        CHECK(c->voice_out[0].played_samples == played_samples && !c->voice_out[0].wave_buffers_consumed,
              "REV7: played %llu", (unsigned long long)c->voice_out[0].played_samples);
        for (int i = 0; i + LAG < 7200; i++)
            CHECK(played((uint64_t)i + LAG, 0) == g_noise[300 + i % 700], "REV7: sample %d", i);
        client_close(c);
    }
}

// DSP-ADPCM as its description has it, one sample at a time in wide arithmetic.
static int adpcm_sample(const uint8_t *data, const int16_t *coef, int i, int before[2]) {
    const uint8_t *frame = data + i / 14 * 8;
    int nibble = frame[1 + i % 14 / 2];
    nibble = i % 2 ? nibble & 15 : nibble >> 4;
    if (nibble > 7) nibble -= 16;
    const int predictor = frame[0] / 16 % 8;
    long long scale = 1ll << frame[0] % 16;
    long long sum = nibble * scale * 2048 + 1024 + (long long)coef[2 * predictor] * before[0] +
                    (long long)coef[2 * predictor + 1] * before[1];
    long long s = sum >= 0 ? sum / 2048 : -((2047 - sum) / 2048);
    s = s > 32767 ? 32767 : s < -32768 ? -32768 : s;
    before[1] = before[0];
    before[0] = (int)s;
    return (int)s;
}

static void adpcm_make(uint8_t *data, int frames, int16_t coef[16]) {
    static const int16_t usual[16] = {0, 0, 2048, 0, 0, 0, 512, 512, 4096, -2048, 3680, -1664, 3135, -1100, 1900, -100};
    memcpy(coef, usual, sizeof usual);
    for (int f = 0; f < frames; f++) {
        data[8 * f] = (uint8_t)(rnd() % 8 << 4 | rnd() % 12);
        for (int k = 1; k < 8; k++) data[8 * f + k] = (uint8_t)rnd();
    }
}

static void test_adpcm(void) {
    static uint8_t data[8 * 400];
    int16_t coef[16], context[3];
    int before[2] = {0, 0}, want[5600];
    adpcm_make(data, 400, coef);
    Client *c = fresh(7, 2);
    client_open(c, RATE, 2);
    client_output(c, 2, 2);
    AudrenVoiceIn *v = client_voice(c, 0, FMT_ADPCM, RATE, 1, 0);
    v->extra_address = (uintptr_t)coef, v->extra_size = sizeof coef;
    client_buffer(v, 0, data, sizeof data, 5003);
    client_buffer(v, 1, data + 8 * 100, 8 * 100, 1400);   // the history goes on into the next buffer
    c->channel[0].mix[0] = 1;
    client_update(c);
    let_pass(30);
    int loud = 0;
    for (int i = 0; i < 5003; i++) want[i] = adpcm_sample(data, coef, i, before), loud += abs(want[i]) > 1000;
    CHECK(loud > 1000, "the data say little (%d)", loud);
    for (int i = 0; i < 5003; i++) CHECK(played((uint64_t)i + LAG, 0) == want[i], "sample %d: %d, not %d", i,
                                        played((uint64_t)i + LAG, 0), want[i]);
    for (int i = 0; i < 1400; i++) {
        int s = adpcm_sample(data + 800, coef, i, before);
        CHECK(played((uint64_t)i + 5003 + LAG, 0) == s, "second buffer, sample %d", i);
    }
    client_close(c);

    // a loop within the data: each round starts with the context of its first sample
    enum { START = 14 * 21 + 5, END = 14 * 90 + 9 };
    before[0] = before[1] = 0;
    for (int i = 0; i < START; i++) adpcm_sample(data, coef, i, before);
    context[0] = data[START / 14 * 8], context[1] = (int16_t)before[0], context[2] = (int16_t)before[1];
    c = fresh(7, 2);
    client_open(c, RATE, 2);
    client_output(c, 2, 2);
    v = client_voice(c, 0, FMT_ADPCM, RATE, 1, 0);
    v->extra_address = (uintptr_t)coef, v->extra_size = sizeof coef;
    AudrenWaveBuffer *b = client_buffer(v, 0, data, sizeof data, END);
    b->start = START, b->loop = 1, b->context_address = (uintptr_t)context, b->context_size = sizeof context;
    c->channel[0].mix[0] = 1;
    client_update(c);
    let_pass(20);
    for (int i = 0; i + LAG < 4800; i++) {
        const int k = i % (END - START);
        if (!k) before[0] = context[1], before[1] = context[2];
        int s = adpcm_sample(data, coef, START + k, before);
        CHECK(played((uint64_t)i + LAG, 0) == s, "loop: sample %d", i);
    }
    client_close(c);
}

// Every way a voice ends or pauses, and what its buffers and counts are then.
static void test_states(void) {
    Client *c = fresh(7, 2);
    client_open(c, RATE, 2);
    client_output(c, 2, 2);
    AudrenVoiceIn *v = client_voice(c, 0, FMT_PCM16, RATE, 1, 0);
    client_buffer(v, 0, g_noise, 20000, 10000);
    client_buffer(v, 1, g_noise, 20000, 10000);
    c->channel[0].mix[0] = 1;
    client_update(c);
    let_pass(2);
    v->play_state = PLAY_PAUSED;
    client_update(c);
    let_pass(3);
    client_update(c);
    CHECK(c->voice_out[0].played_samples == 480 && !c->voice_out[0].wave_buffers_consumed, "paused");
    v->play_state = PLAY_STARTED;
    client_update(c);
    let_pass(1);
    // it goes on where it was, and as a ramp over the frame
    for (int i = 0; i < 240; i++) {
        double s = (i < LAG ? g_noise[480 - LAG + i] : g_noise[480 + i - LAG]) * (i / 240.);
        CHECK(nearly(played(5 * 240 + (uint64_t)i, 0), s, 1), "after the pause: sample %d is %d, not %.1f", i,
              played(5 * 240 + (uint64_t)i, 0), s);
    }
    v->play_state = PLAY_STOPPED;
    client_update(c);
    let_pass(1);
    client_update(c);
    CHECK(c->voice_out[0].played_samples == 0 && c->voice_out[0].wave_buffers_consumed == 2, "stopped: %llu, %u",
          (unsigned long long)c->voice_out[0].played_samples, c->voice_out[0].wave_buffers_consumed);
    // the next buffer goes to slot 0 again, which is where the server waits after two
    v->play_state = PLAY_STARTED;
    client_buffer(v, 2, g_noise + 7, 2000, 1000);
    client_update(c);
    let_pass(5);
    client_update(c);
    CHECK(c->voice_out[0].wave_buffers_consumed == 3 && c->voice_out[0].played_samples == 1000, "started again");
    for (int i = 300; i < 900; i++)
        CHECK(played(7 * 240 + (uint64_t)i + LAG, 0) == g_noise[7 + i], "again: sample %d", i);
    // flushed: the buffers come back unplayed
    client_buffer(v, 3, g_noise, 2000, 1000);
    client_buffer(v, 0, g_noise, 2000, 1000);
    v->wave_buffer_index = 3;
    client_update(c);
    let_pass(1);
    v->flush_wave_buffer_count = 2;
    client_update(c);
    let_pass(1);
    client_update(c);
    CHECK(c->voice_out[0].wave_buffers_consumed == 5, "flushed: %u", c->voice_out[0].wave_buffers_consumed);
    // the slot is given up, and used by another voice from zero on
    v->in_use = 0, v->id = 0xabcdef, v->wave_buffer_index = 9999;
    client_update(c);
    let_pass(1);
    client_buffer(client_voice(c, 0, FMT_PCM16, RATE, 1, 0), 0, g_noise, 480, 240);
    client_update(c);
    CHECK(!c->voice_out[0].wave_buffers_consumed && !c->voice_out[0].played_samples, "a new voice in its slot");
    let_pass(1);
    client_update(c);
    CHECK(c->voice_out[0].wave_buffers_consumed == 1 && c->voice_out[0].played_samples == 240, "it plays");
    client_close(c);
}

// A flush gives back every buffer the client has out, those the voice never came to as well: sent while it was paused,
// or in the update of the flush.
static void test_flush(void) {
    Client *c = fresh(7, 1);
    client_open(c, RATE, 2);
    client_output(c, 2, 2);
    AudrenVoiceIn *v = client_voice(c, 0, FMT_PCM16, RATE, 1, 0);
    v->play_state = PLAY_PAUSED;
    c->channel[0].mix[0] = 1;
    client_buffer(v, 0, g_noise, 2000, 1000);
    client_buffer(v, 1, g_noise, 2000, 1000);
    client_update(c);
    let_pass(1);
    client_buffer(v, 2, g_noise, 2000, 1000);
    v->flush_wave_buffer_count = 3;
    client_update(c);
    let_pass(1);
    client_update(c);
    CHECK(c->voice_out[0].wave_buffers_consumed == 3, "%u of 3 come back", c->voice_out[0].wave_buffers_consumed);
    v->play_state = PLAY_STARTED;
    v->wave_buffer_index = 3;
    client_buffer(v, 3, g_noise + 9, 960, 480);
    client_update(c);
    let_pass(3);
    client_update(c);
    CHECK(c->voice_out[0].wave_buffers_consumed == 4 && c->voice_out[0].played_samples == 480, "the next: %u, %llu",
          c->voice_out[0].wave_buffers_consumed, (unsigned long long)c->voice_out[0].played_samples);
    for (int i = 0; i < 480 - LAG; i++) CHECK(played(480 + (uint64_t)i + LAG, 0) == g_noise[9 + i], "sample %d", i);
    client_close(c);
}

static void constant(int16_t *to, int n, int value) {
    for (int i = 0; i < n; i++) to[i] = (int16_t)value;
}
static int16_t g_flat[48000];

static void test_volumes(void) {
    Client *c = fresh(7, 2);
    c->submixes = 2;
    client_open(c, RATE, 8);
    client_output(c, 2, 2);
    client_submix(c, 1, 2, 2);         // 1 -> 2 -> final, so the renderer has to find the order
    client_submix(c, 2, 2, MIX_FINAL);
    constant(g_flat, 48000, 10000);
    AudrenVoiceIn *v = client_voice(c, 0, FMT_PCM16, RATE, 1, 1);
    client_buffer(v, 0, g_flat, sizeof g_flat, 48000)->loop = 1;
    v->volume = 0.5f;
    c->channel[0].mix[0] = 0.8f, c->channel[0].mix[1] = 0.4f;
    c->mix[1].volume = 0.9f, c->mix[1].mix[0][0] = 1, c->mix[1].mix[1][0] = 0.25f;
    c->mix[2].volume = 1, c->mix[2].mix[0][0] = 1, c->mix[2].mix[0][1] = -0.5f;
    c->mix[0].volume = 1.5f;
    client_update(c);
    let_pass(2);
    const double level = 10000 * 0.5 * (0.8 * 0.9 + 0.4 * 0.9 * 0.25) * 1.5;
    for (uint64_t i = LAG; i < 480; i++)
        CHECK(nearly(played(i, 0), level, 1) && nearly(played(i, 1), -level / 2, 1), "sample %llu: %d, not %.1f",
              (unsigned long long)i, played(i, 0), level);
    // new volumes come as a ramp over one frame: the voice's and those of its mix
    v->volume = 1;
    c->channel[0].mix[0] = 0.2f, c->channel[0].mix[1] = 0;
    client_update(c);
    let_pass(2);
    for (int i = 0; i < 480; i++) {
        const double t = i < 240 ? i / 240. : 1;
        const double s = 10000 * (0.5 + 0.5 * t) * ((0.8 - 0.6 * t) * 0.9 + (0.4 - 0.4 * t) * 0.9 * 0.25) * 1.5;
        CHECK(nearly(played(480 + (uint64_t)i, 0), s, 1.5), "ramp: sample %d is %d, not %.1f", i,
              played(480 + (uint64_t)i, 0), s);
    }
    // only the mix that changed (REV7)
    c->mix[0].volume = 0.5f;
    c->dirty_mixes = 1;
    client_update(c);
    let_pass(1);
    CHECK(nearly(played(4 * 240 + 100, 0), 10000 * 0.2 * 0.9 * 0.5, 1), "a changed mix: %d", played(4 * 240 + 100, 0));
    // too loud is the loudest
    c->mix[0].volume = 100;
    client_update(c);
    let_pass(1);
    CHECK(played(5 * 240 + 100, 0) == 32767 && played(5 * 240 + 100, 1) == -32768, "clipping");
    client_close(c);
    CHECK(!strstr(g_host.log, "WARNING"), "a warning: %s", g_host.log);
}

// A voice that is cut leaves no step but a decay: a frame later it is down by the constant's 240th power.
static void test_cut(void) {
    for (int rate = 32000; rate <= RATE; rate += 16000) {
        Client *c = fresh(7, 2);
        client_open(c, rate, 2);
        client_output(c, 2, 2);
        client_buffer(client_voice(c, 0, FMT_PCM16, rate, 1, 0), 0, g_flat, sizeof g_flat, 48000);
        c->channel[0].mix[0] = 1;
        client_update(c);
        let_pass(2);
        c->voice[0].play_state = PLAY_PAUSED;
        client_update(c);
        let_pass(4);
        const double decay = rate == RATE ? 31529 / 32768. : 30923 / 32768.;
        for (int i = 0; i < 100; i++) {
            const int at = rate == RATE ? 480 + i : 480 + 2 + 3 * i;   // 32 kHz: every second sample lies on a third
            const double s = 10000 * pow(decay, rate == RATE ? i + 1 : 2 * i + 1);
            CHECK(nearly(played((uint64_t)at, 0), s, 2) || rate != RATE, "%d Hz: sample %d is %d, not %.1f", rate, at,
                  played((uint64_t)at, 0), s);
        }
        for (uint64_t i = 1; i < 300; i++)
            CHECK(abs(played(470 + i, 0) - played(469 + i, 0)) < 700, "%d Hz: a step at %llu", rate,
                  (unsigned long long)i);
        CHECK(!played(1400, 0), "%d Hz: it stays", rate);
        client_close(c);
    }
}

static void test_filters(void) {
    // the voice's biquad, and the one that is an effect: a low pass at 1 kHz (bilinear transform of Butterworth's)
    const double w = tan(M_PI * 1000 / RATE), k = 1 / (1 + M_SQRT2 * w + w * w);
    const double b[3] = {w * w * k, 2 * w * w * k, w * w * k},
                 a[2] = {-2 * (w * w - 1) * k, -(1 - M_SQRT2 * w + w * w) * k};
    static int16_t sine[24000];
    for (int rev = 7; rev <= 15; rev += 8)
        for (int f = 0; f < 4; f++) {
            const double tone[4] = {200, 1000, 4000, 8000};
            for (int i = 0; i < 24000; i++) sine[i] = (int16_t)lrint(20000 * sin(2 * M_PI * tone[f] * i / RATE));
            Client *c = fresh(rev, 2);
            c->effects = rev == 7;
            client_open(c, RATE, 3);
            client_output(c, 3, 2);
            AudrenVoiceIn *v = client_voice(c, 0, FMT_PCM16, RATE, 1, 0);
            client_buffer(v, 0, sine, sizeof sine, 24000);
            v->biquads[1].enable = 1;
            for (int i = 0; i < 3; i++) v->biquads[1].numerator[i] = (int16_t)lrint(b[i] * 16384);
            for (int i = 0; i < 2; i++) v->biquads[1].denominator[i] = (int16_t)lrint(a[i] * 16384);
            c->channel[0].mix[0] = 1;
            if (rev == 7) {
                client_voice(c, 1, FMT_PCM16, RATE, 1, 0);
                client_buffer(&c->voice[1], 0, sine, sizeof sine, 24000);
                c->channel[1].mix[2] = 1;
                AudrenEffectIn *e = client_effect(c, 0, EFFECT_BIQUAD, 0, 0);
                e->specific[0] = 2, e->specific[6] = 1;
                memcpy(e->specific + 12, v->biquads[1].numerator, 6);
                memcpy(e->specific + 18, v->biquads[1].denominator, 4);
                e->specific[22] = 1;
            }
            client_update(c);
            let_pass(50);
            const double x = pow(tan(M_PI * tone[f] / RATE) / w, 2), want = 20000 / sqrt(1 + x * x);
            for (int ch = 0; ch < (rev == 7 ? 2 : 1); ch++) {
                const double got = sine_in(output(2400, 9600, ch), 9600, tone[f], NULL);
                CHECK(nearly(got, want, 20 + want * 0.03), "REV%d, %s, %.0f Hz: %.1f, not %.1f", rev,
                      ch ? "effect" : "voice", tone[f], got, want);
            }
            client_close(c);
        }
}

static void test_splitters(void) {
    // A stereo voice to a splitter with four destinations: left and right to two mixes with other volumes; and a submix
    // that sends its two buffers through another splitter.
    Client *c = fresh(7, 4);
    c->submixes = 2, c->splitters = 2, c->destinations = 6;
    client_open(c, RATE, 8);
    client_output(c, 2, 2);
    client_submix(c, 1, 2, MIX_NONE);
    c->mix[1].dest_splitter_id = 1;
    client_submix(c, 2, 1, MIX_FINAL);
    c->mix[2].mix[0][0] = 1;
    static int16_t stereo[96000];
    for (int i = 0; i < 48000; i++) stereo[2 * i] = 8000, stereo[2 * i + 1] = 2000;
    AudrenVoiceIn *v = client_voice(c, 0, FMT_PCM16, RATE, 2, MIX_NONE);
    client_buffer(v, 0, stereo, sizeof stereo, 48000);
    v->splitter_id = 0;
    AudrenSplitterHeader h = {0x48444E53, 2, 6, {0}};
    AudrenSplitterInfo s[2] = {{0x49444E53, 0, 0, 4}, {0x49444E53, 1, 0, 2}};
    const int32_t ids[2][4] = {{0, 1, 2, 3}, {5, 4}};
    AudrenSplitterDestination d[6];
    memset(d, 0, sizeof d);
    for (uint32_t i = 0; i < 6; i++) d[i].magic = 0x44444E53, d[i].id = i, d[i].in_use = 1;
    d[0].mix_id = d[1].mix_id = 1;               // left and right to the submix's two buffers
    d[0].mix[0] = 1, d[1].mix[1] = 1;
    d[2].mix_id = d[3].mix_id = MIX_FINAL;       // and to the final mix, turned round
    d[2].mix[1] = 0.5f, d[3].mix[0] = 0.5f;
    d[5].mix_id = 2, d[5].mix[0] = 0.25f;        // the submix's buffer 0
    d[4].mix_id = MIX_FINAL, d[4].mix[1] = 0.1f; // and its buffer 1
    uint8_t *p = c->splitter;
    memcpy(p, &h, sizeof h), p += sizeof h;
    for (int i = 0; i < 2; i++) {
        memcpy(p, &s[i], sizeof s[i]);
        memcpy(p + sizeof s[i], ids[i], 4 * s[i].count);
        p += sizeof s[i] + 12 + 4 * s[i].count;
    }
    memcpy(p, d, sizeof d), p += sizeof d;
    c->splitter_size = (uint32_t)((p - c->splitter + 15) & ~15);
    client_update(c);
    c->splitter_size = 0;
    let_pass(2);
    CHECK(nearly(played(300, 0), 1000 + 2000, 1) && nearly(played(300, 1), 4000 + 200, 1), "%d %d", played(300, 0),
          played(300, 1));
    // cut, its rest fades in every mix it went to
    v->play_state = PLAY_STOPPED;
    client_update(c);
    let_pass(1);
    const double decay = pow(31529 / 32768., 21);
    CHECK(nearly(played(500, 0), 3000 * decay, 2) && nearly(played(500, 1), 4200 * decay, 2), "cut: %d %d",
          played(500, 0), played(500, 1));
    client_close(c);
    CHECK(!strstr(g_host.log, "WARNING"), "a warning: %s", g_host.log);
}

// ---- sinks
static void test_downmix(void) {
    for (int mode = 0; mode < 4; mode++) {   // downmixed, 5.1 as it is, one channel, 32 kHz
        Client *c = fresh(7, 6);
        client_open(c, mode == 3 ? 32000 : RATE, 6);
        client_output(c, 6, mode == 2 ? 1 : mode == 3 ? 2 : 6);
        static int16_t level[6][48000];
        for (int k = 0; k < 6; k++) {
            constant(level[k], 48000, 1000 << k);
            client_buffer(client_voice(c, k, FMT_PCM16, mode == 3 ? 32000 : RATE, 1, 0), 0, level[k], 96000, 48000);
            c->channel[k].mix[k] = 1;
        }
        c->sink[0].downmix_enabled = mode == 0;
        const float down[4] = {1, 0.7f, 0.25f, 0.5f};
        memcpy(c->sink[0].downmix, down, sizeof down);
        client_update(c);
        let_pass(4);
        CHECK(g_out.frames == 960 && g_out.stream.rate == RATE && g_out.stream.channels == (mode == 1 ? 6 : 2),
              "mode %d: %llu frames of %u channels", mode, (unsigned long long)g_out.frames, g_out.stream.channels);
        if (mode == 0)
            CHECK(nearly(played(900, 0), 1000 + 0.7 * 4000 + 0.25 * 8000 + 0.5 * 16000, 1) &&
                  nearly(played(900, 1), 2000 + 0.7 * 4000 + 0.25 * 8000 + 0.5 * 32000, 1), "%d %d", played(900, 0),
                  played(900, 1));
        if (mode == 1) for (int k = 0; k < 6; k++) CHECK(played(900, k) == 1000 << k, "5.1, channel %d", k);
        if (mode == 2) CHECK(played(900, 0) == 1000 && played(900, 1) == 1000, "one channel plays on both sides");
        if (mode == 3) CHECK(played(900, 0) == 1000 && played(900, 1) == 2000, "32 kHz");
        client_close(c);
    }
    // a 32 kHz renderer's tone at 48 kHz
    static int16_t sine[64000];
    for (int i = 0; i < 64000; i++) sine[i] = (int16_t)lrint(20000 * sin(2 * M_PI * 1000 * i / 32000));
    Client *c = fresh(7, 1);
    client_open(c, 32000, 2);
    client_output(c, 2, 2);
    client_buffer(client_voice(c, 0, FMT_PCM16, 32000, 1, 0), 0, sine, sizeof sine, 64000);
    c->channel[0].mix[0] = 1;
    client_update(c);
    let_pass(50);
    double rest, a = sine_in(output(480, 9600, 0), 9600, 1000, &rest);
    CHECK(a > 19800 && a < 20100 && rest < 60, "32 kHz: amplitude %.0f, %.1f besides", a, rest);
    client_close(c);
}

static void test_circular_sink(void) {
    static int16_t ring[2 * 240 * 5];
    Client *c = fresh(7, 2);
    c->sinks = 2;
    client_open(c, RATE, 2);
    client_output(c, 2, 2);
    client_buffer(client_voice(c, 0, FMT_PCM16, RATE, 1, 0), 0, g_noise, 60000, 30000);
    c->channel[0].mix[0] = 1, c->channel[0].mix[1] = 0.5f;
    AudrenCircularSink p = {.address = (uintptr_t)ring, .size = sizeof ring, .channels = 2, .samples = 240,
                            .format = FMT_PCM16, .input = {0, 1}};
    c->sink[1].type = SINK_CIRCULAR, c->sink[1].in_use = 1;
    memcpy(c->sink[1].name, &p, sizeof p);
    client_update(c);
    for (int f = 0; f < 12; f++) {
        let_pass(1);
        client_update(c);
        const uint32_t two_before = (uint32_t)(f < 1 ? 0 : f - 1) * 960 % sizeof ring;
        CHECK(c->sink_out[1].last_written_offset == two_before, "frame %d: written to %u, not %u", f,
              c->sink_out[1].last_written_offset, two_before);
        const int16_t *at = ring + f % 5 * 480;
        for (int i = 0; i < 240; i++)
            CHECK(at[i] == played((uint64_t)(f * 240 + i), 0) && nearly(at[240 + i], at[i] / 2., 1),
                  "frame %d, sample %d", f, i);
    }
    client_close(c);
}

// ---- effects
static AudrenVoiceIn *click(Client *c, int slot, int mix, int buffer, int volume) {   // one frame of a constant
    static int16_t block[240];
    constant(block, 240, volume);
    AudrenVoiceIn *v = client_voice(c, slot, FMT_PCM16, RATE, 1, mix);
    client_buffer(v, 0, block, sizeof block, 240 - LAG);
    c->channel[slot].mix[buffer] = 1;
    return v;
}

static void test_buffer_mix(void) {
    Client *c = fresh(7, 1);
    c->effects = 2;
    client_open(c, RATE, 4);
    client_output(c, 4, 2);
    client_buffer(client_voice(c, 0, FMT_PCM16, RATE, 1, 0), 0, g_flat, sizeof g_flat, 48000);
    c->channel[0].mix[3] = 1;
    struct { uint8_t in[24], out[24]; float volume[24]; uint32_t count; } p = {{3, 3}, {0, 2}, {0.5f, 0.25f}, 2};
    memcpy(client_effect(c, 0, EFFECT_BUFFER_MIX, 0, 1)->specific, &p, sizeof p);
    p.in[0] = 2, p.out[0] = 1, p.volume[0] = 2, p.count = 1;   // after the other, though it comes later in the list
    memcpy(client_effect(c, 1, EFFECT_BUFFER_MIX, 0, 2)->specific, &p, sizeof p);
    client_update(c);
    let_pass(2);
    CHECK(nearly(played(300, 0), 5000, 1) && nearly(played(300, 1), 5000, 1), "%d %d", played(300, 0), played(300, 1));
    c->effect[0].order = 3;                                     // and now before it: nothing is there yet
    client_update(c);
    let_pass(1);
    CHECK(nearly(played(600, 0), 5000, 1) && !played(600, 1), "other order: %d %d", played(600, 0), played(600, 1));
    c->effect[0].enabled = 0;
    client_update(c);
    CHECK(c->effect_out[0][0] == 3, "status %d", c->effect_out[0][0]);
    let_pass(1);
    client_update(c);
    CHECK(!played(900, 0) && c->effect_out[0][0] == 4 && c->effect_out[1][0] == 3, "turned off: %d, status %d %d",
          played(900, 0), c->effect_out[0][0], c->effect_out[1][0]);
    client_close(c);
}

static void test_delay(void) {
    Client *c = fresh(7, 1);
    c->effects = 1;
    client_open(c, RATE, 4);
    client_output(c, 4, 2);
    click(c, 0, 0, 2, 10000);
    c->channel[0].mix[3] = 0;
    DelayParam p = {.input = {2, 3},
                    .output = {0, 1},
                    .channel_max = 2,
                    .channels = 2,
                    .delay_max = 100,
                    .delay = 50,
                    .sample_rate = 48000u << 14,
                    .in_gain = 16384,
                    .feedback = 8192,
                    .out_gain = 16384,
                    .dry_gain = 8192,
                    .spread = 0,
                    .lowpass = 0};
    memcpy(client_effect(c, 0, EFFECT_DELAY, 0, 0)->specific, &p, sizeof p);
    client_update(c);
    let_pass(60);
    client_update(c);
    // half of it at once, then an echo every 50 ms, each half (and a little) of the one before
    CHECK(nearly(played(100, 0), 5000, 2), "dry: %d", played(100, 0));
    double before = 0;
    for (int e = 1; e <= 4; e++) {
        const double s = played((uint64_t)(e * 2400 + 100), 0);
        CHECK(!played((uint64_t)(e * 2400 - 100), 0) && !played((uint64_t)(e * 2400 + 700), 0),
              "sound between the echoes");
        if (e == 1) CHECK(s > 9000 && s <= 10000, "first echo: %.0f", s);
        else CHECK(nearly(s / before, 0.49, 0.001), "echo %d: %.0f after %.0f", e, s, before);
        before = s;
    }
    CHECK(energy(0, 14400, 1) == 0, "sound in the other channel");
    // alone, a channel comes back with the feedback as it is
    p.channels = 1, p.status = EFFECT_BEGIN;
    memcpy(c->effect[0].specific, &p, sizeof p);
    client_update(c);
    let_pass(1);
    uint64_t at = g_out.frames;
    click(c, 0, 0, 2, 10000);
    client_update(c);
    let_pass(40);
    for (int e = 1; e <= 3; e++)
        CHECK(nearly(played(at + (uint64_t)(e * 2400 + 100), 0), 10000 >> (e - 1), 2), "one channel, echo %d: %d", e,
              played(at + (uint64_t)(e * 2400 + 100), 0));
    p.channels = 2;
    // a shorter delay is another delay line, empty
    p.delay = 20, p.status = EFFECT_BEGIN;
    memcpy(c->effect[0].specific, &p, sizeof p);
    client_update(c);
    let_pass(1);
    at = g_out.frames;
    click(c, 0, 0, 2, 10000);
    client_update(c);
    let_pass(8);
    CHECK(played(at + 960 + 100, 0) > 9000 && !played(at + 800, 0), "20 ms: %d", played(at + 960 + 100, 0));
    client_close(c);
}

// A burst into an effect; the level (dB) of what follows, over 50 ms at a time from its start on.
static void tail(int type, const void *param, size_t bytes, int channels, double level[40], int channel) {
    Client *c = fresh(7, 1);
    c->effects = 1;
    client_open(c, RATE, channels * 2);
    client_output(c, channels * 2, channels == 6 ? 6 : 2);
    AudrenVoiceIn *v = client_voice(c, 0, FMT_PCM16, RATE, 1, 0);
    client_buffer(v, 0, g_noise, 4800, 2400);
    for (int k = 0; k < channels; k++) c->channel[0].mix[channels + k] = 0.5f;
    memcpy(client_effect(c, 0, type, 0, 0)->specific, param, bytes);
    client_update(c);
    let_pass(10 * 41);
    client_update(c);
    for (int i = 0; i < 40; i++) level[i] = 10 * log10(energy((uint64_t)(2400 * (i + 1)), 2400, channel) + 1e-3);
    client_close(c);
}

static void test_reverb(void) {
    for (int channels = 1; channels <= 6; channels += channels == 1 ? 1 : 2)
        for (int slow = 0; slow < 2; slow++) {
            ReverbParam p = {.channel_max = 6, .channels = (uint16_t)channels, .sample_rate = 48 << 14, .early_mode = 2,
                             .early_gain = 8192, .pre_delay = 10 << 14, .late_mode = 2, .late_gain = 16384,
                             .decay = slow ? 2 << 14 : 1 << 13, .hf_decay = 16000, .coloration = 8192,
                             .reverb_gain = 16384, .out_gain = 16384, .dry_gain = 0};
            for (int k = 0; k < channels; k++) p.input[k] = (uint8_t)(channels + k), p.output[k] = (uint8_t)k;
            double level[40];
            tail(EFFECT_REVERB, &p, sizeof p, channels, level, 0);
            const double fell = (level[2] - level[slow ? 14 : 8]) / (slow ? 0.6 : 0.3);   // dB per second
            CHECK(level[0] > 40, "%d channels: %.1f dB after the burst", channels, level[0]);
            CHECK(fell > (slow ? 20 : 80) && fell < (slow ? 45 : 200), "%d channels, decay %.1f s: %.0f dB/s", channels,
                  slow ? 2. : 0.5, fell);
            if (!slow) CHECK(level[39] < 0, "%d channels: it does not end (%.1f dB)", channels, level[39]);
        }
}

static void test_reverb_3d(void) {
    for (int channels = 1; channels <= 6; channels += channels == 1 ? 1 : 2)
        for (int slow = 0; slow < 2; slow++) {
            Reverb3dParam p = {.channel_max = 6,
                               .channels = (uint16_t)channels,
                               .sample_rate = RATE,
                               .room_hf = -500,
                               .hf_reference = 5000,
                               .decay_time = slow ? 2 : 0.5f,
                               .hf_decay_ratio = 0.8f,
                               .room_gain = 0,
                               .reflections_gain = -1000,
                               .reverb_gain = 0,
                               .diffusion = 100,
                               .reflection_delay = 0.01f,
                               .reverb_delay = 0.02f,
                               .density = 100,
                               .dry_gain = 0};
            for (int k = 0; k < channels; k++) p.input[k] = (uint8_t)(channels + k), p.output[k] = (uint8_t)k;
            double level[40];
            tail(EFFECT_REVERB_3D, &p, sizeof p, channels, level, 0);
            const double fell = (level[2] - level[slow ? 14 : 8]) / (slow ? 0.6 : 0.3);
            CHECK(level[0] > 30, "%d channels: %.1f dB after the burst", channels, level[0]);
            CHECK(fell > (slow ? 20 : 80) && fell < (slow ? 60 : 220), "%d channels, decay %.1f s: %.0f dB/s", channels,
                  slow ? 2. : 0.5, fell);
            if (!slow) CHECK(level[39] < 0, "%d channels: it does not end (%.1f dB)", channels, level[39]);
        }
}

static void test_limiter(void) {
    Client *c = fresh(7, 1);
    c->effects = 1;
    client_open(c, RATE, 2);
    client_output(c, 2, 2);
    static int16_t sine[24000];
    for (int i = 0; i < 24000; i++)
        sine[i] = (int16_t)lrint((i < 12000 ? 8000 : 30000) * sin(2 * M_PI * 500 * i / RATE));
    client_buffer(client_voice(c, 0, FMT_PCM16, RATE, 1, 0), 0, sine, sizeof sine, 24000);
    c->channel[0].mix[0] = c->channel[0].mix[1] = 1;
    LimiterParam p = {.input = {0, 1},
                      .output = {0, 1},
                      .channel_max = 2,
                      .channels = 2,
                      .sample_rate = RATE,
                      .lookahead_max = 1500,
                      .attack_time = 1000,
                      .release_time = 50000,
                      .lookahead = 1500,
                      .attack = 0.05f,
                      .release = 0.0005f,
                      .threshold = 0.5f,
                      .input_gain = 1,
                      .output_gain = 1,
                      .delay_min = 72,
                      .delay_max = 72};
    memcpy(client_effect(c, 0, EFFECT_LIMITER, 0, 0)->specific, &p, sizeof p);
    client_update(c);
    let_pass(100);
    CHECK(nearly(sine_in(output(2400, 9600, 0), 9600, 500, NULL), 8000, 100), "a quiet tone is not left alone");
    const double loud = sine_in(output(14400, 9600, 0), 9600, 500, NULL);
    CHECK(loud > 12000 && loud < 17500, "a loud one: %.0f", loud);
    client_close(c);
}

typedef struct {
    uint32_t read, write, lost, total, pad[12];
    uint32_t dsp_read, dsp_write, dsp_lost, dsp_total, pad2[12];
    int32_t samples[];
} Ring;
typedef struct {
    uint8_t in[24], out[24];
    uint32_t channels, rate, size, channel_max;
    uint64_t send, send_storage, back, back_storage;
    uint32_t storage, pad;
} AuxParam;

static void test_aux(void) {
    enum { SIZE = 4 * 480 };
    static uint32_t memory[2][32 + SIZE];
    memset(memory, 0, sizeof memory);
    Ring *to = (Ring *)(void *)memory[0], *from = (Ring *)(void *)memory[1];
    Client *c = fresh(7, 2);
    c->effects = 1;
    client_open(c, RATE, 4);
    client_output(c, 4, 2);
    client_buffer(client_voice(c, 0, FMT_PCM16, RATE, 2, 0), 0, g_noise, 96000, 24000);
    c->channel[0].mix[2] = c->channel[1].mix[3] = 0.5f;
    AuxParam p = {{2, 3},
           {0, 1},
           2,
           RATE,
           SIZE,
           2,
           (uintptr_t)to,
           (uintptr_t)to->samples,
           (uintptr_t)from,
           (uintptr_t)from->samples,
           SIZE,
           0};
    memcpy(client_effect(c, 0, EFFECT_AUX, 0, 0)->specific, &p, sizeof p);
    client_update(c);
    // the client's side: takes a frame, negates it, turns its channels round, gives it back; two frames in advance
    uint32_t taken = 0, given = 960;
    for (int f = 0; f < 40; f++) {
        let_pass(1);
        CHECK(to->dsp_write == (uint32_t)(f + 1) * 480 % SIZE, "frame %d: written to %u", f, to->dsp_write);
        CHECK(from->dsp_read == (uint32_t)(f + 1) * 480 % SIZE, "frame %d: read to %u", f, from->dsp_read);
        for (int i = 0; i < 240; i++) {
            from->samples[(given + 240 + (uint32_t)i) % SIZE] = -to->samples[(taken + (uint32_t)i) % SIZE];
            from->samples[(given + (uint32_t)i) % SIZE] = -to->samples[(taken + 240 + (uint32_t)i) % SIZE];
        }
        taken += 480, given += 480;
        to->read = taken % SIZE, from->write = given % SIZE;
    }
    for (int i = 0; i < 38 * 240 - LAG; i++)
        for (int k = 0; k < 2; k++) {
            const int s = g_noise[2 * i + (k ^ 1)], got = played((uint64_t)(2 * 240 + i + LAG), k);
            CHECK(nearly(got, -s / 2., 0.51), "sample %d.%d: %d, not %.1f", i, k, got, -s / 2.);
        }
    // off: what goes in comes out, and the rings start again
    c->effect[0].enabled = 0;
    client_update(c);
    const uint64_t at = g_out.frames;
    let_pass(2);
    CHECK(!to->dsp_write && !from->dsp_read, "the rings of an effect that is off");
    for (int i = 240; i < 480; i++)
        CHECK(nearly(played(at + (uint64_t)i, 0), g_noise[2 * (at + (uint64_t)i - LAG)] / 2., 0.51), "off: sample %d",
              i);
    // its memory goes away: silence from it, no crash
    c->effect[0].enabled = 1;
    g_host.bad = (uintptr_t)from, g_host.bad_size = sizeof memory[1];
    client_update(c);
    let_pass(2);
    client_update(c);
    g_host.bad = 0;
    CHECK(strstr(g_host.log, "memory that is not there"), "unreadable rings go unnoticed");
    client_close(c);
}

// The client's side of the rings comes late: the mixer waits, and the sound has no piece twice and none too few. It
// stays away: the mixer goes on, and what comes back is silence.
static void test_late_client(void) {
    enum { SIZE = 5 * 240 };
    static uint32_t memory[2][32 + SIZE];
    memset(memory, 0, sizeof memory);
    Ring *to = (Ring *)(void *)memory[0], *from = (Ring *)(void *)memory[1];
    Client *c = fresh(7, 1);
    c->effects = 1;
    client_open(c, RATE, 2);
    client_output(c, 2, 2);
    client_buffer(client_voice(c, 0, FMT_PCM16, RATE, 1, 0), 0, g_noise, 96000, 48000);
    c->channel[0].mix[0] = 1;
    AuxParam p = {.channels = 1, .rate = RATE, .size = SIZE, .channel_max = 1, .send = (uintptr_t)to,
                  .send_storage = (uintptr_t)to->samples, .back = (uintptr_t)from,
                  .back_storage = (uintptr_t)from->samples, .storage = SIZE};
    memcpy(client_effect(c, 0, EFFECT_AUX, 0, 0)->specific, &p, sizeof p);
    client_update(c);
    uint32_t made = 0, taken = 0;
    for (int round = 0; round < 60; round++) {
        let_pass(round % 4 == 3 ? 12 : 1);         // three frames in time, then the client is away for a while
        const uint32_t n = (to->dsp_write + SIZE - taken % SIZE) % SIZE;
        CHECK(n && n <= SIZE - 240, "round %d: %u samples to take", round, n);
        for (uint32_t i = 0; i < n; i++) from->samples[(taken + i) % SIZE] = to->samples[(taken + i) % SIZE];
        taken += n, made++;
        to->read = from->write = taken % SIZE;
    }
    CHECK(taken > 60 * 240 && made == 60, "%u samples", taken);
    for (uint32_t i = 0; i < taken - SIZE - LAG; i++)
        CHECK(played(SIZE + LAG + i, 0) == g_noise[i], "sample %u: %d, not %d", i, played(SIZE + LAG + i, 0),
              g_noise[i]);
    const uint64_t at = g_out.frames;
    let_pass(400);
    CHECK(g_out.frames > at + 150 * 240 && g_out.frames < at + 210 * 240, "%llu frames without the client",
          (unsigned long long)(g_out.frames - at));
    CHECK(energy(at + SIZE, 240 * 100, 0) == 0, "a round is played over and over");
    client_close(c);
}

// The effect loses the thread that worked on it, and the sound thread takes it from the renderer at its next event: that
// one has to come although the mixer waits for the effect. Here: the update, once the event was signalled again.
static void test_effect_ends(void) {
    enum { SIZE = 5 * 240 };
    static uint32_t memory[2][32 + SIZE];
    memset(memory, 0, sizeof memory);
    Ring *to = (Ring *)(void *)memory[0], *from = (Ring *)(void *)memory[1];
    Client *c = fresh(7, 1);
    c->effects = 1;
    client_open(c, RATE, 2);
    client_output(c, 2, 2);
    client_buffer(client_voice(c, 0, FMT_PCM16, RATE, 1, 0), 0, g_noise, 96000, 48000);
    c->channel[0].mix[0] = 1;
    AuxParam p = {.channels = 1, .rate = RATE, .size = SIZE, .channel_max = 1, .send = (uintptr_t)to,
                  .send_storage = (uintptr_t)to->samples, .back = (uintptr_t)from,
                  .back_storage = (uintptr_t)from->samples, .storage = SIZE};
    memcpy(client_effect(c, 0, EFFECT_AUX, 0, 0)->specific, &p, sizeof p);
    client_update(c);
    let_pass(1);
    to->read = from->write = to->dsp_write;    // it follows, and never again
    let_pass(5);
    int passes = 0;
    for (const int before = g_host.signals; g_host.signals == before && passes < 200; passes++) let_pass(1);
    CHECK(passes <= 13, "%d times 0.5 ms until the next event", passes);
    const uint64_t at = g_out.frames;
    c->effect[0].enabled = 0;
    client_update(c);
    let_pass(3);
    CHECK(g_out.frames >= at + 240, "no frame after the effect has ended");
    client_close(c);
}

static void test_capture(void) {
    enum { SIZE = 4 * 240 };
    static uint32_t memory[32 + SIZE];
    Ring *to = (Ring *)(void *)memory;
    Client *c = fresh(10, 1);
    c->effects = 1;
    client_open(c, RATE, 2);
    client_output(c, 2, 2);
    client_buffer(client_voice(c, 0, FMT_PCM16, RATE, 1, 0), 0, g_noise, 60000, 30000);
    c->channel[0].mix[0] = 1;
    struct { uint8_t in[24], out[24]; uint32_t channels, rate, size, channel_max; uint64_t send; } p = {
        {0}, {0}, 1, RATE, SIZE, 1, (uintptr_t)to};
    memcpy(client_effect(c, 0, EFFECT_CAPTURE, 0, 0)->specific, &p, sizeof p);
    client_update(c);
    let_pass(3);
    CHECK(to->dsp_write == 720 && to->dsp_total == 720 && !to->dsp_lost, "%u %u %u", to->dsp_write, to->dsp_total,
          to->dsp_lost);
    for (uint32_t i = 0; i < 720; i++) CHECK(to->samples[i] == played(i, 0), "sample %u", i);
    client_close(c);
}

// A voice that ran out of data and gets more goes on at its volume; only a paused or stopped one comes back as a ramp.
static void test_run_out(void) {
    Client *c = fresh(7, 1);
    client_open(c, RATE, 2);
    client_output(c, 2, 2);
    AudrenVoiceIn *v = client_voice(c, 0, FMT_PCM16, RATE, 1, 0);
    c->channel[0].mix[0] = 1;
    for (int k = 0; k < 3; k++) {
        client_buffer(v, k, g_flat, 480, 240);
        if (k == 2) v->play_state = PLAY_PAUSED;
        client_update(c);
        let_pass(3);
        v->play_state = PLAY_STARTED;
    }
    client_update(c);
    let_pass(1);
    for (int i = LAG; i < 240; i++)
        CHECK(played(720 + (uint64_t)i, 0) == 10000 && nearly(played(2160 + (uint64_t)i, 0), 10000 * i / 240., 1),
              "sample %d: %d and %d", i, played(720 + (uint64_t)i, 0), played(2160 + (uint64_t)i, 0));
    client_close(c);
}

// ---- what must not go wrong
static void test_bad_memory(void) {
    Client *c = fresh(7, 3);
    client_open(c, RATE, 2);
    client_output(c, 2, 2);
    client_buffer(client_voice(c, 0, FMT_PCM16, RATE, 1, 0), 0, g_noise, 20000, 10000);
    client_buffer(client_voice(c, 1, FMT_PCM16, RATE, 1, 0), 0, g_flat, sizeof g_flat, 48000);
    int16_t coef[16] = {0};
    AudrenVoiceIn *v = client_voice(c, 2, FMT_ADPCM, RATE, 1, 0);
    client_buffer(v, 0, g_noise, 800, 1400);
    v->extra_address = 0x40, (void)coef;                       // coefficients at no address
    c->channel[0].mix[0] = c->channel[1].mix[0] = c->channel[2].mix[0] = 1;
    g_host.bad = (uintptr_t)g_flat, g_host.bad_size = sizeof g_flat;
    client_update(c);
    CHECK(c->errors == 2 && c->error[0].result == 0x5499 && c->error[0].address == (uintptr_t)g_flat &&
          c->error[1].result == 0x5499 && c->error[1].address == 0x40, "%u errors in the answer", c->errors);
    let_pass(10);
    client_update(c);
    let_pass(10);
    client_update(c);
    g_host.bad = 0;
    CHECK(!c->errors, "errors that are not this update's");
    for (int i = 0; i + LAG < 4800; i++)
        CHECK(played((uint64_t)i + LAG, 0) == g_noise[i], "the others' sound: sample %d", i);
    CHECK(c->voice_out[1].played_samples == 4800, "it does not go on (%llu)",
          (unsigned long long)c->voice_out[1].played_samples);
    const char *said = strstr(g_host.log, "memory that is not there");
    CHECK(said && !strstr(said + 1, "memory that is not there"), "not said once: %s", g_host.log);
    client_close(c);
    CHECK(strstr(g_host.log, "counted 2"), "not counted: %s", g_host.log);
}

static void test_refused(void) {   // a buffer with samples outside it: its slot stays as it was
    int16_t coef[16] = {0};
    const struct { int format, bytes, start, end, taken; } buffer[] = {
        {FMT_PCM16, 480, 0, 240, 1}, {FMT_PCM16, 479, 0, 240, 0},  {FMT_PCM16, 480, -8, 240, 0},
        {FMT_PCM16, 480, 0, -1, 0},  {FMT_ADPCM, 136, 0, 238, 1},  {FMT_ADPCM, 135, 0, 238, 0},
        {FMT_ADPCM, 138, 0, 239, 1}, {FMT_ADPCM, 137, 0, 239, 0},  {FMT_ADPCM, 138, 0, 240, 1},
        {FMT_ADPCM, 139, 0, 241, 1}, {FMT_ADPCM, 138, 0, 241, 0},  {FMT_ADPCM, 139, -1, 240, 0}};
    for (unsigned i = 0; i < sizeof buffer / sizeof *buffer; i++) {
        Client *c = fresh(7, 1);
        client_open(c, RATE, 2);
        client_output(c, 2, 2);
        AudrenVoiceIn *v = client_voice(c, 0, buffer[i].format, RATE, 1, 0);
        v->extra_address = (uintptr_t)coef;
        client_buffer(v, 0, g_noise, (size_t)buffer[i].bytes, buffer[i].end)->start = buffer[i].start;
        client_update(c);
        CHECK(c->errors == !buffer[i].taken, "buffer %u: %u errors", i, c->errors);
        CHECK(buffer[i].taken || (c->error[0].result == 0x5299 && c->error[0].address == (uintptr_t)g_noise),
              "buffer %u: error %#x", i, c->error[0].result);
        let_pass(3);
        client_update(c);
        CHECK(c->voice_out[0].wave_buffers_consumed == (uint32_t)buffer[i].taken &&
                  c->voice_out[0].played_samples == (uint64_t)(buffer[i].taken ? buffer[i].end : 0),
              "buffer %u: %u, played %llu", i, c->voice_out[0].wave_buffers_consumed,
              (unsigned long long)c->voice_out[0].played_samples);
        CHECK(buffer[i].taken == !strstr(g_host.log, "too small for its samples"), "buffer %u: %s", i, g_host.log);
        client_close(c);
    }
}

static void test_wild_values(void) {   // numbers no program should send: silence or something finite, never a fault
    Client *c = fresh(7, 6);
    c->effects = 6, c->submixes = 3;
    client_open(c, RATE, 8);
    client_output(c, 2, 2);
    for (int i = 0; i < 6; i++) {
        AudrenVoiceIn *v = client_voice(c, i, FMT_PCM16, RATE, 1, i % 4);
        client_buffer(v, 0, g_noise, 200000, 100000)->loop = 1;
        c->channel[i].mix[0] = i == 1 ? NAN : 1;
        v->biquads[0] = (AudrenBiquad){1, 0, {32767, 32767, 32767}, {32767, 32767}};   // runs away
        v->pitch = i == 2 ? NAN : i == 3 ? 1e30f : i == 4 ? -4 : 1e-20f;
        v->volume = i == 5 ? INFINITY : 1;
    }
    client_submix(c, 1, 2, 2), client_submix(c, 2, 2, 1), client_submix(c, 3, 2, 3);   // in circles
    for (int i = 0; i < 6; i++) {
        AudrenEffectIn *e = client_effect(c, i, i + 1, 0, 0);
        memset(e->specific, 0xff, sizeof e->specific);
    }
    client_update(c);
    let_pass(200);
    client_update(c);
    c->mix[0].volume = NAN, c->sink[0].inputs[0] = 9;
    client_update(c);
    let_pass(2);
    client_update(c);
    CHECK(strstr(g_host.log, "a filter ran away") && strstr(g_host.log, "in a circle") &&
              strstr(g_host.log, "a sink with") && strstr(g_host.log, "it cannot have"),
          "not said: %s", g_host.log);
    client_close(c);
    // what the server cannot take at all ends the program with its name
    c = fresh(7, 2);
    client_open(c, RATE, 2);
    client_output(c, 3, 2);
    g_host.expect_fatal = 1;
    if (!setjmp(g_host.fatal)) client_update(c), g_host.fatal_text[0] = 0;
    g_host.expect_fatal = 0;
    plat_mutex_unlock(&((AudioRenderer *)c->renderer->state)->lock);   // (it stopped in the middle of the update)
    client_close(c);
    CHECK(strstr(g_host.fatal_text, "more mix buffers"), "accepted: %s", g_host.fatal_text);
}

static void test_performance(void) {
    Client *c = fresh(7, 3);
    c->submixes = 1, c->perf_frames = 3;
    client_open(c, RATE, 4);
    client_output(c, 2, 2);
    client_submix(c, 1, 2, 0);
    c->mix[0].node_id = 0x20000000, c->mix[1].node_id = 0x20000001, c->sink[0].node_id = 0x30000000;
    client_buffer(client_voice(c, 1, FMT_PCM16, RATE, 1, 1), 0, g_noise, 20000, 10000);
    c->channel[1].mix[0] = 1;
    c->perf_size = sizeof c->perf;
    client_update(c);
    CHECK(!c->perf_written, "frames before the first");
    let_pass(2);
    client_update(c);
    // two frames of a header and four entries: voice, submix, final mix, sink
    const uint32_t *w = (const uint32_t *)(const void *)c->perf;
    CHECK(c->perf_written == 2 * (0x30 + 4 * 0x18), "%u bytes", c->perf_written);
    for (int f = 0; f < 2; f++, w += (0x30 + 4 * 0x18) / 4) {
        uint32_t total = 0;
        for (int i = 0; i < 4; i++) {
            static const uint32_t node[4] = {0x10000001, 0x20000001, 0x20000000, 0x30000000};
            const uint32_t *e = w + 12 + 6 * i;
            CHECK(e[0] == node[i] && (e[3] & 255) == (uint32_t)i + 1 && e[1] < 5000 && e[2] < 5000,
                  "frame %d, entry %d: %#x", f, i, e[0]);
            total += e[2];
        }
        CHECK(w[0] == 0x46524550 && w[1] == 4 && !w[2] && w[3] == 0x30 + 4 * 0x18 && w[4] == total &&
                  w[8] == (uint32_t)f,
              "frame %d: header %#x %u %u %u %u", f, w[0], w[1], w[2], w[3], w[4]);
    }
    CHECK(!w[0], "no end after the last");
    // more frames than there is room for: the last ones stay
    let_pass(10);
    client_update(c);
    w = (const uint32_t *)(const void *)c->perf;
    CHECK(c->perf_written == 3 * (0x30 + 4 * 0x18) && w[8] == 9, "after ten: %u bytes from frame %u", c->perf_written,
          w[8]);
    client_close(c);
}

static void test_pace(void) {   // the device's clock: one frame when it is due, a wait when it is not
    Client *c = fresh(7, 1);
    client_open(c, RATE, 2);
    client_output(c, 2, 2);
    client_update(c);
    let_pass(1);
    const uint64_t signals = g_host.signals;
    const int64_t says[4] = {2000000, 0, 0, 3000000};
    memcpy(g_host.pace, says, sizeof says);
    g_host.paces = 4;
    let_pass(1);        // the frame of the timer's wait it was in; then the device says 2 ms
    CHECK(g_host.signals == signals + 1 && g_host.paces == 3, "%llu frames",
          (unsigned long long)(g_host.signals - signals));
    const uint64_t now = g_host.now;
    let_pass(1);        // after them two frames at once, and 3 ms
    CHECK(g_host.signals == signals + 3 && !g_host.paces, "%llu frames",
          (unsigned long long)(g_host.signals - signals));
    CHECK(g_host.now - now >= 2000000 && g_host.now - now < 3000000, "waited %llu us",
          (unsigned long long)((g_host.now - now) / 1000));
    let_pass(1);        // and after these the device has no clock any more: the timer's again
    CHECK(g_host.signals == signals + 3, "%llu frames", (unsigned long long)(g_host.signals - signals));
    let_pass(4);
    CHECK(g_host.signals == signals + 7, "%llu frames", (unsigned long long)(g_host.signals - signals));
    client_close(c);
    CHECK(!g_out.open, "a stream stays open");
}

static void test_intro(void) {   // while one plays silence goes on, and the first sound waits for its end
    Client *c = fresh(7, 1);
    client_open(c, RATE, 2);
    client_output(c, 2, 2);
    client_update(c);
    g_host.intro = 1;
    let_pass(5);
    CHECK(g_out.frames == 5 * 240, "%llu frames of silence", (unsigned long long)g_out.frames);
    AudrenVoiceIn *v = client_voice(c, 0, FMT_PCM16, RATE, 1, 0);
    client_buffer(v, 0, g_noise, 20000, 10000);
    c->channel[0].mix[0] = 1;
    client_update(c);
    let_pass(20);
    CHECK(g_out.frames == 5 * 240, "%llu frames during the intro", (unsigned long long)g_out.frames);
    g_host.intro = 0;
    let_pass(3);
    CHECK(g_out.frames >= 7 * 240, "%llu frames after it", (unsigned long long)g_out.frames);
    for (int i = 0; i < 480; i++) CHECK(played(1200 + (uint64_t)i + LAG, 0) == g_noise[i], "sample %d", i);
    client_close(c);
}

// Longer, not lower: a frame that is not to last longer goes out as it is, two notes keep their pitch and strength.
static void test_stretch(void) {
    static AudioStretch s;
    static double x[1 << 17];
    for (int part = 0; part < 3; part++) {
        const float extra = part == 0 ? 0 : part == 1 ? 0.25f : 0.5f;
        int n = 0, t = 0;
        double jump = 0;
        s = (AudioStretch){0};
        for (int f = 0; f < 340; f++) {
            int16_t pcm[240 * 6];
            const int16_t *more;
            for (int i = 0; i < 240; i++, t++)
                for (int k = 0; k < 6; k++)
                    pcm[6 * i + k] = (int16_t)(6000 * sin(2 * M_PI * 220 * t / RATE) +
                                               3000 * sin(2 * M_PI * 1130 * t / RATE));
            const int16_t first = pcm[0], last = pcm[6 * 239 + 5];
            audio_stretch(&s, pcm, 240, 6, extra);
            CHECK(extra || (pcm[0] == first && pcm[6 * 239 + 5] == last), "a frame that passes is changed");
            for (int i = 0; i < 240; i++) x[n++] = pcm[6 * i];
            for (int left; (left = audio_stretch_rest(&s, &more, 240));)
                for (int i = 0; i < left; i++) x[n++] = more[6 * i + 5];
        }
        CHECK(fabs((double)n / t - 1 - extra) < 0.02, "+%.2f: %.3f times as long", extra, (double)n / t);
        for (int i = 2; i < n; i++) jump = fmax(jump, fabs(x[i] - 2 * x[i - 1] + x[i - 2]));
        CHECK(jump < 150, "+%.2f: a click of %.0f", extra, jump);     // (the notes themselves: 71)
        int periods = 0;
        double low = 0, sum = 0;
        for (int i = 0; i < n; i++) {
            const double was = low;
            low += (x[i] - low) * 0.05, sum += x[i] * x[i];
            periods += was < 0 && low >= 0;
        }
        CHECK(fabs(periods / (n / (double)RATE) - 220) < 4, "+%.2f: %.1f Hz", extra, periods / (n / (double)RATE));
        CHECK(fabs(sqrt(sum / n) - 4743) < 150, "+%.2f: strength %.0f", extra, sqrt(sum / n));
    }
}

// The program wants to pause its sound because the picture is late: the voices go on, and take longer; its other pauses
// are its own.
static void test_late_picture(void) {
    audio_install();
    CHECK(g_program.now, "the function is not found");
    Client *c = fresh(7, 1);
    client_open(c, RATE, 2);
    client_output(c, 2, 2);
    client_buffer(client_voice(c, 0, FMT_PCM16, RATE, 1, 0), 0, g_noise, 96000, 48000)->loop = 1;
    c->channel[0].mix[0] = 1;
    client_update(c);
    let_pass(20);
    Cpu cpu = {.x = {1, 1, g_module.base + 0x3000}};
    g_program.now(&cpu);
    CHECK(g_program.calls == 1, "another pause does not reach the program");
    client_update(c);
    uint64_t frames = c->elapsed, at = g_out.frames;
    let_pass(100);
    client_update(c);
    CHECK(c->elapsed == frames + 100 && g_out.frames == at + 24000, "slower without a reason");
    cpu.x[2] = g_module.base + 0x2000;
    g_program.now(&cpu);
    frames = c->elapsed, at = g_out.frames;
    let_pass(150);
    client_update(c);
    const double longer = (double)(g_out.frames - at) / 240 / (double)(c->elapsed - frames);
    CHECK(g_program.calls == 1 && longer > 1.15 && longer < 1.35, "%d calls, %.3f times as long", g_program.calls,
          longer);
    cpu.x[1] = 0;
    g_program.now(&cpu);
    let_pass(8);
    client_update(c);
    frames = c->elapsed;
    let_pass(100);
    client_update(c);
    CHECK(c->elapsed == frames + 100 && g_program.calls == 1, "still slower when the picture is there");
    cpu.x[1] = 1;       // a pause that the program forgets, and the next one
    g_program.now(&cpu);
    let_pass(24100);
    client_update(c);
    frames = c->elapsed;
    let_pass(100);
    client_update(c);
    CHECK(c->elapsed == frames + 100, "slower for ever");
    g_program.now(&cpu);
    let_pass(100);
    client_update(c);
    CHECK(c->elapsed < frames + 195, "the next pause slows nothing down");
    cpu.x[1] = 0;
    g_program.now(&cpu);
    client_close(c);
}

static void test_text(void) {   // the log's line: every 10 s, only while something plays, and what went wrong is in it
    char line[900];
    Client *c = fresh(7, 2);
    client_open(c, RATE, 2);
    client_output(c, 2, 2);
    let_pass(10);
    g_host.now += 10000000000ull;
    CHECK(!audio_text(line, sizeof line), "silence has a line: %s", line);
    let_pass(1);        // (the timer goes on from the new time)
    AudrenVoiceIn *v = client_voice(c, 0, FMT_PCM16, RATE, 1, 0);
    client_buffer(v, 0, g_flat, 960, 480);
    client_update(c);
    let_pass(6);        // two frames of sound, four without
    client_buffer(v, 1, g_flat, 960, 480)->end_of_stream = 1;
    client_update(c);
    let_pass(6);        // two more, and the end
    client_buffer(v, 2, g_flat, 960, 480)->end_of_stream = 1;
    client_update(c);
    let_pass(3);
    CHECK(!audio_text(line, sizeof line), "too early: %s", line);
    g_host.now += 10000000000ull;
    CHECK(audio_text(line, sizeof line) && strstr(line, "0 ADPCM (at most 0 ms), 1 others (20)"), "%s", line);
    CHECK(!audio_text(line, sizeof line), "said twice");
    client_close(c);
}

static const struct { const char *name; void (*run)(void); } TESTS[] = {
    {"samples and counts", test_samples}, {"formats", test_formats}, {"pitch", test_pitch}, {"loops", test_loops},
    {"adpcm", test_adpcm}, {"voice states", test_states}, {"flush", test_flush}, {"volumes", test_volumes},
    {"cut", test_cut}, {"run out", test_run_out},
    {"filters", test_filters}, {"splitters", test_splitters}, {"device sink", test_downmix},
    {"circular sink", test_circular_sink}, {"buffer mix", test_buffer_mix}, {"delay", test_delay},
    {"reverb", test_reverb}, {"3D reverb", test_reverb_3d}, {"limiter", test_limiter}, {"aux", test_aux},
    {"late client", test_late_client}, {"effect ends", test_effect_ends}, {"stretch", test_stretch}, {"late picture", test_late_picture},
    {"text", test_text},
    {"capture", test_capture}, {"bad memory", test_bad_memory}, {"refused buffers", test_refused},
    {"wild values", test_wild_values},
    {"performance", test_performance}, {"pace", test_pace}, {"intro", test_intro}};

// ---- the cost of a frame
static uint8_t g_adpcm[8 * 8000];
static double bench(int voices, int format, float pitch, int buffers, int submixes, int effects, int moving) {
    static int16_t coef[16];
    Client *c = fresh(7, VOICES);
    c->submixes = submixes, c->effects = effects;
    g_host.real_clock = 0;
    client_open(c, RATE, 24 * (submixes + 1));
    client_output(c, 24, 2);
    if (format == FMT_ADPCM) adpcm_make(g_adpcm, 8000, coef);
    for (int i = 0; i < submixes; i++) {
        client_submix(c, i + 1, 24, 0);
        for (int b = 0; b < 24; b++) c->mix[i + 1].mix[b][b] = 0.5f;
    }
    for (int i = 0; i < voices; i++) {
        AudrenVoiceIn *v = client_voice(c, i, format, 32000, 1, submixes ? i % submixes + 1 : 0);
        v->pitch = pitch;
        v->extra_address = (uintptr_t)coef;
        client_buffer(v, 0, format == FMT_ADPCM ? (void *)g_adpcm : g_noise, 64000,
                      format == FMT_ADPCM ? 112000 : 32000)
            ->loop = 1;
        for (int b = 0; b < buffers; b++) c->channel[i].mix[b] = 0.02f;
        v->volume = 0.1f;
    }
    for (int i = 0; i < effects; i++) {
        ReverbParam p = {.channel_max = 6, .channels = 6, .sample_rate = 48 << 14, .early_mode = 2, .early_gain = 8192,
                         .pre_delay = 10 << 14, .late_mode = 2, .late_gain = 16384, .decay = 2 << 14, .hf_decay = 16000,
                         .coloration = 8192, .reverb_gain = 16384, .out_gain = 16384, .dry_gain = 0};
        for (int k = 0; k < 6; k++) p.input[k] = (uint8_t)(6 * (i % 4) + k), p.output[k] = p.input[k];
        memcpy(client_effect(c, i, EFFECT_REVERB, i % (submixes + 1), i)->specific, &p, sizeof p);
    }
    client_update(c);
    let_pass(10);
    AudioRenderer *r = c->renderer->state;
    const uint64_t frames = r->elapsed_frames, ns = r->mix_ns;
    g_host.real_clock = 1;
    for (int i = 0; i < 40; i++) {
        if (moving)
            for (int k = 0; k < voices; k++)
                for (int b = 0; b < buffers; b++) c->channel[k].mix[b] = 0.01f + (float)((i + k + b) % 7) * 0.003f;
        client_update(c);
        let_pass(moving ? 1 : 50);
    }
    const double us = (double)(r->mix_ns - ns) / (double)(r->elapsed_frames - frames) / 1000;
    g_host.real_clock = 0;
    client_close(c);
    return us;
}

int main(int argc, char **argv) {
    for (size_t i = 0; i < sizeof g_noise / sizeof *g_noise; i++) g_noise[i] = (int16_t)((int)(rnd() % 40001) - 20000);
    constant(g_flat, 48000, 10000);
    audio_init();
    if (argc > 1 && !strcmp(argv[1], "bench")) {
        const char *only = argc > 2 ? argv[2] : NULL;
        static const struct {
            const char *what;
            int voices, format;
            float pitch;
            int buffers, submixes, effects, moving;
        } b[] = {
            {"nothing", 0, FMT_PCM16, 1, 0, 0, 0, 0},
            {"64 ADPCM voices, 32 kHz, into 24 buffers", 64, FMT_ADPCM, 1.1f, 24, 0, 0, 0},
            {"the same with volumes that move", 64, FMT_ADPCM, 1.1f, 24, 0, 0, 1},
            {"64 PCM16 voices into 24 buffers", 64, FMT_PCM16, 1.1f, 24, 0, 0, 0},
            {"64 ADPCM voices into 2 buffers", 64, FMT_ADPCM, 1.1f, 2, 0, 0, 0},
            {"32 ADPCM voices into 6 of 24, 4 submixes, 2 reverbs of 6 channels", 32, FMT_ADPCM, 1.1f, 6, 4, 2, 0}};
        for (unsigned i = 0; i < sizeof b / sizeof *b; i++)
            if (!only || atoi(only) == (int)i)
                printf("%7.1f us per frame of 5 ms: %s\n", bench(b[i].voices, b[i].format, b[i].pitch, b[i].buffers,
                       b[i].submixes, b[i].effects, b[i].moving), b[i].what);
        return 0;
    }
    for (unsigned i = 0; i < sizeof TESTS / sizeof *TESTS; i++) {
        if (argc > 1 && strcmp(argv[1], TESTS[i].name)) continue;
        const int failed = g_failed;
        g_test = TESTS[i].name;
        TESTS[i].run();
        g_host.bad = 0;
        if (g_failed == failed) printf("ok %s\n", g_test);
        else break;                    // (its renderer still runs)
    }
    return g_failed != 0;
}
