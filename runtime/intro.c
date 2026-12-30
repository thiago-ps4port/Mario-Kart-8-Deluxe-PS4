// The intro ([boot] intro): a film of up to 1920x1080, made by tools/make_film.py, which also describes the file. Its
// H.264 High 10 goes through libavcodec into a queue of pictures; each becomes 8 bits a colour with an ordered dither, so
// that a dark gradient has no bands, and goes to the screen a few refreshes ahead of its time (intro_screen_ps4.c:
// VideoOut, long before the GPU's driver is up).
//
// Three threads and libavcodec's: "intro" writes and queues the pictures, reads the controller and ends it all; "intro
// sound" feeds the audio device; "intro pictures" reads the file and decodes. All of them go before the threads that load
// the program behind the film, which have what it leaves of the CPU. The film begins when its sound is heard, and the
// sound is the clock from then on: a picture that would come a whole one late is left out, one that would come a whole
// refresh early waits.
//
// Cross, Circle or Options of any controller end it within a third of a second. The last picture stays on the screen
// until the program's first. Whatever goes wrong ends the intro with a line in the log, and the program starts as
// without one.
//
// FF_INTRO=0 leaves it out. On Linux it is left out unless FF_INTRO=1. Another value is the film to play instead.
// FF_INTRO_DUMP=n (Linux): every n-th picture as intro_<number>.ppm in FF_GFX_DUMP_DIR, as it goes to the screen.
// Built with FF_MOVIE_AVCODEC only, as movie.c; without it there is a line in the log and no intro.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "intro.h"
#include "players.h"
#include "rt.h"

#ifdef FF_PS4
#define FILM "/app0/intro.film"
#else
#define FILM NX_HOST_INTRO
#endif

enum { NONE, PLAYS, OVER };
enum { SKIPS = PAD_A | PAD_B | PAD_PLUS };
static struct {
    int state;                       // OVER also when nothing was to be seen; `lock` guards the way there
    PlatMutex lock, pads;            // the queue of pictures and the end; who reads the controllers
    PlatCond moved;
    uint64_t first_picture, first_sound;   // when the program had some and was made to wait; 0: it never was
    int hid;                         // the program's controller thread runs, and reads them for the intro too
    uint64_t seen[PLAYERS_MAX], down[PLAYERS_MAX];   // a controller's buttons now, and all pressed during the intro
    uint64_t skip;                   // the button that ends it
} I;

static int plays(void) { return __atomic_load_n(&I.state, __ATOMIC_ACQUIRE) == PLAYS; }

void intro_hold_picture(void) {
    if (!plays()) return;
    plat_mutex_lock(&I.lock);
    if (!I.first_picture) I.first_picture = plat_now_ns();
    while (I.state == PLAYS) plat_cond_wait(&I.moved, &I.lock);
    plat_mutex_unlock(&I.lock);
}

int intro_holds_sound(const int16_t *pcm, uint64_t samples) {
    if (!plays()) return 0;
    uint64_t i = 0;
    while (i < samples && !pcm[i]) i++;
    if (i == samples) return 0;
    uint64_t never = 0;
    __atomic_compare_exchange_n(&I.first_sound, &never, plat_now_ns(), 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    return 1;
}

void intro_pads(void) {
    if (!__atomic_load_n(&I.state, __ATOMIC_ACQUIRE)) return;
    plat_mutex_lock(&I.pads);
    I.hid = 1;
    plat_mutex_unlock(&I.pads);
}

void intro_pad(int index, HostPad *pad) {
    if (index < 0 || index >= PLAYERS_MAX) return;
    if (plays()) {
        const uint64_t pressed = pad->buttons & ~I.seen[index];   // (not one that is held since the console's menu)
        I.seen[index] = pad->buttons, I.down[index] |= pad->buttons;
        if (pressed & SKIPS) __atomic_store_n(&I.skip, pressed & SKIPS, __ATOMIC_RELEASE);
        pad->buttons = 0, pad->lx = pad->ly = pad->rx = pad->ry = 0;
    } else if (I.down[index])
        pad->buttons &= ~(I.down[index] &= pad->buttons);
}

#ifdef FF_MOVIE_AVCODEC
#include <tmmintrin.h>

#include <libavcodec/avcodec.h>

enum {
    AHEAD = 16,                      // decoded pictures that wait at most
    SPARE = 8,                       // and those libavcodec has in work or refers to
    THREADS = 2,                     // libavcodec's
    RATE = 48000, GRAIN = 256,       // the sound's frames a second, and those of a turn
    FADE = RATE / 4,                 // frames of the sound over which both fade when a button ends the intro
    PIECE = 1 << 20,                 // read at a time
    PRIO_SCREEN = 340, PRIO_DECODE = 640,   // (docs/DESIGN.md, Threads; the sound's is host_audio_thread's)
};
#define REFRESH_NS 16683333ull       // the PS4's 59.94 Hz
#define GIVE_UP_NS 3000000000ull     // no new picture on the screen for so long: something does not work

typedef struct { uint32_t bytes, frames; } Entry;   // of the file's index: a picture's stream, and its sound behind it
typedef struct { char magic[8]; uint32_t w, h, fps, pictures, sound, index; } Head;

static struct {
    char path[512];
    PlatFile *file;
    Head head;
    uint8_t *memory, *film, *frames; // one block: the file, then AHEAD + SPARE pictures
    uint64_t memory_size, size, there;   // the file's size, and how much of it is in memory
    const Entry *index;
    AVCodecContext *av;
    AVBufferPool *pool;
    uint64_t frame_size;
    int stride[3], rows, frames_used;
    PlatThread *decoder, *speaker;
    AVFrame *queue[AHEAD];           // decoded pictures `taken` .. `made` - 1
    uint32_t made, taken;
    int stop;                        // nobody wants more pictures or sound
    char trouble[256];
    uint64_t decode_ns, decoded, read_ns;   // what libavcodec's threads ran, for so many pictures
    HostAudio *audio;
    HostAudioStats heard;
    int sound_go, sound_over;
    uint64_t start;                  // when the sound's first frame was heard, by what the device has played; 0: not yet
    uint64_t fade;                   // the sound's frame from which both fade; 0: they do not
    IntroScreen screen;
} F;

static void trouble(const char *fmt, ...) {   // the first one counts
    char text[sizeof F.trouble];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    plat_mutex_lock(&I.lock);
    if (!F.trouble[0] && !F.stop) memcpy(F.trouble, text, sizeof text);
    F.stop = 1;
    plat_cond_broadcast(&I.moved);
    plat_mutex_unlock(&I.lock);
}

static int stopped(void) { return __atomic_load_n(&F.stop, __ATOMIC_ACQUIRE); }

// ---- the file and its pictures
static int read_to(uint64_t end) {
    while (F.there < end && F.there < F.size) {
        const uint64_t n = F.size - F.there < PIECE ? F.size - F.there : PIECE, t0 = plat_now_ns();
        if (plat_pread(F.file, F.film + F.there, n, F.there) != (int64_t)n)
            return trouble("%s cannot be read", F.path), 0;
        F.read_ns += plat_now_ns() - t0;
        __atomic_store_n(&F.there, F.there + n, __ATOMIC_RELEASE);
    }
    return 1;
}

static void frame_kept(void *opaque, uint8_t *p) { (void)opaque, (void)p; }   // (F.memory goes as a whole)
static AVBufferRef *frame_alloc(void *opaque, size_t size) {
    (void)opaque;
    const int k = F.frames_used++;
    return k < AHEAD + SPARE ? av_buffer_create(F.frames + (uint64_t)k * F.frame_size, size, frame_kept, NULL, 0)
                             : av_buffer_alloc(size);
}

// libavcodec's own threads come by here before each picture, one at a time: that is where they get their priority, and
// where what they ran for the one before is known.
static int frame_get(AVCodecContext *av, AVFrame *f, int flags) {
    (void)av, (void)flags;
    static _Thread_local uint64_t before;
    const uint64_t now = plat_thread_cpu_ns();
    if (before) F.decode_ns += now - before, F.decoded++;
    before = now;
    plat_thread_priority(PRIO_DECODE);
    if (f->format != AV_PIX_FMT_YUV420P10 || f->width * 2 > F.stride[0] || f->height > F.rows) return AVERROR(EINVAL);
    if (!(f->buf[0] = av_buffer_pool_get(F.pool))) return AVERROR(ENOMEM);
    f->data[0] = f->buf[0]->data;
    f->data[1] = f->data[0] + (uint64_t)F.stride[0] * (uint64_t)F.rows;
    f->data[2] = f->data[1] + (uint64_t)F.stride[1] * (uint64_t)F.rows / 2;
    for (int i = 0; i < 3; i++) f->linesize[i] = F.stride[i];
    f->extended_data = f->data;
    return 0;
}

static int film_open(void) {
    Head *h = &F.head;
    if (!(F.file = plat_open(F.path, 0))) return trouble("there is no %s", F.path), 0;
    const int64_t size = plat_file_size(F.file);
    if (size < (int64_t)sizeof *h || size > 256 << 20 || plat_pread(F.file, h, sizeof *h, 0) != sizeof *h ||
        memcmp(h->magic, "NXFILM1", 8))
        return trouble("%s is no film of tools/make_film.py", F.path), 0;
    F.size = (uint64_t)size;
    uint64_t bytes = sizeof *h + h->index, frames = 0;
    if (!h->w || !h->h || h->w > 1920 || h->h > 1080 || h->w % 16 || h->h % 2 || h->fps < 10 || h->fps > 60 ||
        !h->pictures || h->index != (uint64_t)h->pictures * sizeof(Entry) || bytes > F.size) {
        trouble("%s: %u pictures of %ux%u, %u a second, cannot be played", F.path, h->pictures, h->w, h->h, h->fps);
        return 0;
    }
    const AVCodec *codec = avcodec_find_decoder_by_name("h264");
    if (!codec || !(F.av = avcodec_alloc_context3(codec))) return trouble("libavcodec has no H.264"), 0;
    int w = (int)h->w, rows = (int)h->h, align[AV_NUM_DATA_POINTERS];
    F.av->pix_fmt = AV_PIX_FMT_YUV420P10;
    avcodec_align_dimensions2(F.av, &w, &rows, align);
    F.rows = (rows + 1) & ~1;
    F.stride[0] = (w * 2 + 127) & ~127;
    F.stride[1] = F.stride[2] = F.stride[0] / 2;
    F.frame_size = ((uint64_t)F.stride[0] * (uint64_t)F.rows * 3 / 2 + 64 + 4095) & ~4095ull;
    const uint64_t film = (F.size + AV_INPUT_BUFFER_PADDING_SIZE + 4095) & ~4095ull;
    F.memory_size = film + (AHEAD + SPARE) * F.frame_size;
    if (!(F.memory = intro_memory(&F.memory_size)))
        return trouble("no %llu MiB of memory", (unsigned long long)(F.memory_size >> 20)), 0;
    F.film = F.memory, F.frames = F.memory + film;
    if (!read_to(bytes)) return 0;
    F.index = (const Entry *)(F.film + sizeof *h);
    for (uint32_t i = 0; i < h->pictures; i++)
        bytes += F.index[i].bytes + 4ull * F.index[i].frames, frames += F.index[i].frames;
    if (bytes != F.size || frames != h->sound) return trouble("%s is damaged", F.path), 0;
    F.av->thread_count = THREADS;
    F.av->thread_type = FF_THREAD_FRAME;
    F.av->get_buffer2 = frame_get;
#if LIBAVCODEC_VERSION_MAJOR < 60   // (from then on they always are)
    _Pragma("clang diagnostic push") _Pragma("clang diagnostic ignored \"-Wdeprecated-declarations\"")
    F.av->thread_safe_callbacks = 1;
    _Pragma("clang diagnostic pop")
#endif
    if (!(F.pool = av_buffer_pool_init2(F.frame_size, NULL, frame_alloc, NULL)) || avcodec_open2(F.av, codec, NULL) < 0)
        return trouble("libavcodec does not start"), 0;
    return 1;
}

// Until there is room for one more picture; meanwhile the rest of the file is read. 0: no more are wanted.
static int room(void) {
    for (;;) {
        plat_mutex_lock(&I.lock);
        while (!F.stop && F.made - F.taken >= AHEAD && F.there == F.size) plat_cond_wait(&I.moved, &I.lock);
        const int room = F.made - F.taken < AHEAD, stop = F.stop;
        plat_mutex_unlock(&I.lock);
        if (stop || room) return !stop;
        if (!read_to(F.there + 1)) return 0;
    }
}

static void pictures(void *arg) {
    (void)arg;
    plat_thread_name("intro pictures");
    plat_thread_priority(PRIO_DECODE);
    AVPacket *pkt = av_packet_alloc();
    AVFrame *f = av_frame_alloc();
    uint64_t at = sizeof(Head) + F.head.index;
    uint32_t sent = 0;
    int r = AVERROR(ENOMEM);
    while (pkt && f && room()) {
        r = avcodec_receive_frame(F.av, f);
        if (r == AVERROR(EAGAIN)) {
            const Entry *e = sent < F.head.pictures ? &F.index[sent++] : NULL;   // (NULL: give out what is left)
            if (e) {
                if (!read_to(at + e->bytes)) break;
                pkt->data = F.film + at, pkt->size = (int)e->bytes;
                at += e->bytes + 4ull * e->frames;
            }
            if ((r = avcodec_send_packet(F.av, e ? pkt : NULL)) < 0) break;
            continue;
        }
        if (r < 0) break;
        plat_mutex_lock(&I.lock);
        F.queue[F.made++ % AHEAD] = f;
        plat_cond_broadcast(&I.moved);
        plat_mutex_unlock(&I.lock);
        f = av_frame_alloc();
    }
    if (F.made < F.head.pictures)   // (nothing of it is said when no more were wanted)
        trouble("only %u of %u pictures can be decoded (%#x)", F.made, F.head.pictures, (unsigned)r);
    av_frame_free(&f);
    av_packet_free(&pkt);
}

// ---- the sound
static void sound(void *arg) {
    (void)arg;
    plat_thread_name("intro sound");
    host_audio_thread();
    if (F.head.sound) F.audio = host_audio_open("intro", RATE, 2);   // (NULL: the film runs by the clock)
    plat_mutex_lock(&I.lock);
    while (!F.sound_go && !F.stop) plat_cond_wait(&I.moved, &I.lock);
    plat_mutex_unlock(&I.lock);
    uint64_t start = plat_now_ns(), written = 0, at = sizeof(Head) + F.head.index;
    uint32_t picture = 0, done = 0;   // where the sound goes on: behind that picture's stream, so many frames in
    if (!F.audio) __atomic_store_n(&F.start, start, __ATOMIC_RELEASE);
    while (F.audio && written < F.head.sound && !stopped()) {
        const uint64_t fade = __atomic_load_n(&F.fade, __ATOMIC_ACQUIRE);
        if (fade && written >= fade + FADE) break;
        const int64_t wait = host_audio_pace(F.audio, GRAIN);
        const uint64_t due = start + written * 1000000000 / RATE, now = plat_now_ns();
        if (wait > 0 || (wait < 0 && due > now)) {
            plat_sleep_ns(wait > 0 ? (uint64_t)wait : due - now);
            if (wait > 0) continue;
        }
        int16_t turn[GRAIN * 2];
        uint32_t n = 0;
        while (n < GRAIN && picture < F.head.pictures) {
            const Entry *e = &F.index[picture];
            const uint64_t from = at + e->bytes + 4ull * done;
            const uint32_t k = e->frames - done < GRAIN - n ? e->frames - done : GRAIN - n;
            if (__atomic_load_n(&F.there, __ATOMIC_ACQUIRE) < from + 4ull * k) break;
            memcpy(turn + 2 * n, F.film + from, 4ull * k);
            n += k, done += k;
            if (done == e->frames) at += e->bytes + 4ull * e->frames, picture++, done = 0;
        }
        if (!n) {   // not read yet: the sound stands still, and the pictures with it
            plat_sleep_ns(2000000);
            if (wait < 0) start = plat_now_ns() - written * 1000000000 / RATE;
            continue;
        }
        for (uint32_t i = 0; fade && i < n; i++) {
            const int64_t left = (int64_t)(fade + FADE) - (int64_t)(written + i);
            const int32_t part = left < 0 ? 0 : left < FADE ? (int32_t)left : FADE;
            for (int c = 0; c < 2; c++) turn[2 * i + (uint32_t)c] = (int16_t)(turn[2 * i + (uint32_t)c] * part / FADE);
        }
        host_audio_write(F.audio, turn, n);
        written += n;
        if (wait == 0) {   // the device takes its sound in turns: only the mean of what it says is exact
            const int64_t heard = (int64_t)written - (int64_t)host_audio_queued(F.audio);
            const uint64_t since = plat_now_ns() - (uint64_t)(heard * 1000000000 / RATE);
            start = F.start ? start + (uint64_t)((int64_t)(since - start) / 16) : since;
        }
        __atomic_store_n(&F.start, start, __ATOMIC_RELEASE);
    }
    if (F.audio && !stopped()) plat_sleep_ns((uint64_t)host_audio_queued(F.audio) * 1000000000 / RATE);
    host_audio_stats(F.audio, &F.heard);
    host_audio_close(F.audio);
    __atomic_store_n(&F.sound_over, 1, __ATOMIC_RELEASE);
}

// ---- a picture to the screen
// BT.709 over the whole range. A sample of the colours lies between two rows and two columns of the brightness: bilinear.
// Values have 16 bits, 64 to a step of the screen's, and the ordered dither goes below that. light: of 32768.
static void convert(const AVFrame *f, uint32_t *out, uint32_t pitch, int light) {
    static const uint8_t bayer[8][8] = {{0, 32, 8, 40, 2, 34, 10, 42}, {48, 16, 56, 24, 50, 18, 58, 26},
        {12, 44, 4, 36, 14, 46, 6, 38}, {60, 28, 52, 20, 62, 30, 54, 22}, {3, 35, 11, 43, 1, 33, 9, 41},
        {51, 19, 59, 27, 49, 17, 57, 25}, {15, 47, 7, 39, 13, 45, 5, 37}, {63, 31, 55, 23, 61, 29, 53, 21}};
    const __m128i three = _mm_set1_epi16(3), middle = _mm_set1_epi16(8192), full = _mm_set1_epi8(-1);
    const __m128i rv = _mm_set1_epi16(18835), bu = _mm_set1_epi16(28036);   // 1.5748 - 1, 1.8556 - 1
    const __m128i gu = _mm_set1_epi16(6138), gv = _mm_set1_epi16(15339);     // 0.1873, 0.4681
    const __m128i dim = _mm_set1_epi16((int16_t)(light > 32767 ? 32767 : light));
    _Alignas(16) uint16_t row[2][8 + 960 + 16];
    const int w = f->width, h = f->height, half = w / 2;
    for (int y = 0; y < h; y++) {
        const int near = y / 2, far = y & 1 ? (near + 1 < h / 2 ? near + 1 : near) : near ? near - 1 : 0;
        for (int c = 0; c < 2; c++) {
            const uint8_t *p = f->data[1 + c];
            const uint16_t *a = (const uint16_t *)(p + (int64_t)near * f->linesize[1 + c]);
            const uint16_t *b = (const uint16_t *)(p + (int64_t)far * f->linesize[1 + c]);
            uint16_t *o = row[c] + 8;
            for (int x = 0; x < half; x += 8) {
                const __m128i m = _mm_mullo_epi16(_mm_loadu_si128((const __m128i *)(a + x)), three);
                _mm_store_si128((__m128i *)(o + x), _mm_add_epi16(m, _mm_loadu_si128((const __m128i *)(b + x))));
            }
            o[-1] = o[0], o[half] = o[half - 1];
        }
        const uint16_t *luma = (const uint16_t *)(f->data[0] + (int64_t)y * f->linesize[0]);
        const uint8_t *d = bayer[y & 7];
        const __m128i dither = _mm_setr_epi16(d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7]);
        uint32_t *o = out + (uint64_t)y * pitch;
        for (int x = 0; x < w; x += 16) {
            __m128i up[2][2];
            for (int c = 0; c < 2; c++) {
                const uint16_t *s = row[c] + 8 + x / 2;
                const __m128i m = _mm_sub_epi16(_mm_mullo_epi16(_mm_load_si128((const __m128i *)s), three), middle);
                const __m128i l = _mm_add_epi16(m, _mm_loadu_si128((const __m128i *)(s - 1)));
                const __m128i r = _mm_add_epi16(m, _mm_loadu_si128((const __m128i *)(s + 1)));
                up[c][0] = _mm_unpacklo_epi16(l, r), up[c][1] = _mm_unpackhi_epi16(l, r);
            }
            __m128i px[3][2];
            for (int k = 0; k < 2; k++) {
                const __m128i u = up[0][k], v = up[1][k];
                const __m128i l = _mm_slli_epi16(_mm_loadu_si128((const __m128i *)(luma + x + 8 * k)), 4);
                px[0][k] = _mm_add_epi16(_mm_add_epi16(l, u), _mm_mulhrs_epi16(u, bu));
                px[1][k] = _mm_sub_epi16(_mm_sub_epi16(l, _mm_mulhrs_epi16(u, gu)), _mm_mulhrs_epi16(v, gv));
                px[2][k] = _mm_add_epi16(_mm_add_epi16(l, v), _mm_mulhrs_epi16(v, rv));
            }
            for (int c = 0; c < 3; c++) {
                for (int k = 0; k < 2; k++) {
                    if (light < 32768) px[c][k] = _mm_mulhrs_epi16(px[c][k], dim);
                    px[c][k] = _mm_srai_epi16(_mm_add_epi16(px[c][k], dither), 6);
                }
                px[c][0] = _mm_packus_epi16(px[c][0], px[c][1]);
            }
            const __m128i bg0 = _mm_unpacklo_epi8(px[0][0], px[1][0]), bg1 = _mm_unpackhi_epi8(px[0][0], px[1][0]);
            const __m128i ra0 = _mm_unpacklo_epi8(px[2][0], full), ra1 = _mm_unpackhi_epi8(px[2][0], full);
            _mm_stream_si128((__m128i *)(o + x), _mm_unpacklo_epi16(bg0, ra0));
            _mm_stream_si128((__m128i *)(o + x + 4), _mm_unpackhi_epi16(bg0, ra0));
            _mm_stream_si128((__m128i *)(o + x + 8), _mm_unpacklo_epi16(bg1, ra1));
            _mm_stream_si128((__m128i *)(o + x + 12), _mm_unpackhi_epi16(bg1, ra1));
        }
    }
    _mm_sfence();
}

// ---- the film
typedef struct {
    int64_t queued, shown;           // flips handed over, and the one on the screen
    uint64_t when, moved;            // that one came, and when that was seen
    uint64_t due[8];                 // of a flip: when the sound of its picture is heard; 0: it has none
    uint64_t first, convert_ns, longest;
    uint32_t pictures, left_out, stood, fewest;   // stood: longer on the screen than their time
    int64_t apart;                   // the furthest a picture was from its sound, ns
} Show;

static void look(Show *s) {   // at the screen and the controller
    uint64_t when;
    const int64_t shown = intro_screen_shown(&when);
    const uint64_t now = plat_now_ns(), period = 1000000000 / F.head.fps;
    if (shown < 0) trouble("the program has the screen already");
    if (shown > s->shown) {
        const uint64_t due = s->due[shown & 7], turn = period > REFRESH_NS ? period : REFRESH_NS;
        const int64_t apart = due ? (int64_t)(when - due) : 0;
        if (llabs(apart) > llabs(s->apart)) s->apart = apart;
        if (!s->shown) s->first = intro_process_ns() - (now - when);
        else if (s->due[s->shown & 7] && when - s->when > (uint64_t)(shown - s->shown) * turn + REFRESH_NS * 3 / 4) s->stood++;
        s->shown = shown, s->when = when, s->moved = now;
    }
    if (now - s->moved > GIVE_UP_NS) trouble("no new picture came to the screen for 3 s");
    plat_mutex_lock(&I.pads);
    for (int i = 0; i < PLAYERS_MAX && !I.hid; i++) {
        HostPad pad;
        host_input_pad(i, &pad);
        host_input_script(i, &pad);
        intro_pad(i, &pad);
    }
    plat_mutex_unlock(&I.pads);
}

// The buffer of flip n is n % INTRO_BUFFERS: one is written while up to two wait behind the one on the screen.
static void flip(Show *s, uint64_t due) {
    const int64_t n = s->queued + 1;
    s->due[n & 7] = due;
    if (intro_screen_flip((int)(n % INTRO_BUFFERS), n)) s->queued = n;
    else trouble("the screen takes no picture");
}

static AVFrame *take(Show *s, uint32_t *waited) {   // the next decoded picture, or NULL
    AVFrame *f = NULL;
    plat_mutex_lock(&I.lock);
    *waited = F.made - F.taken;
    if (F.made < F.head.pictures && *waited < s->fewest) s->fewest = *waited;
    if (*waited) f = F.queue[F.taken++ % AHEAD], plat_cond_broadcast(&I.moved);
    plat_mutex_unlock(&I.lock);
    return f;
}

static int pressed(void) { return __atomic_load_n(&I.skip, __ATOMIC_ACQUIRE) != 0; }

static void show(Show *s) {
    const IntroScreen *d = &F.screen;
    const uint64_t period = 1000000000 / F.head.fps, turn = 1000000;
    const uint64_t corner = (uint64_t)((d->h - F.head.h) / 2) * d->pitch + ((d->w - F.head.w) / 2 & ~3u);
    s->moved = plat_now_ns(), s->fewest = AHEAD;
    while (!stopped() && !pressed() && __atomic_load_n(&F.made, __ATOMIC_ACQUIRE) < AHEAD / 4)
        look(s), plat_sleep_ns(turn);
    if (stopped() || pressed()) return;
    flip(s, 0);   // black, which also takes the console's own picture away
    while (!stopped() && s->shown < s->queued) look(s), plat_sleep_ns(turn);
    plat_mutex_lock(&I.lock);
    F.sound_go = 1;
    plat_cond_broadcast(&I.moved);
    plat_mutex_unlock(&I.lock);
    uint32_t next = 0;
    for (int light = 32768; light && next < F.head.pictures && !stopped(); plat_sleep_ns(turn)) {
        look(s);
        const uint64_t start = __atomic_load_n(&F.start, __ATOMIC_ACQUIRE), now = plat_now_ns();
        const int64_t n = s->queued + 1;
        if (n - INTRO_BUFFERS >= s->shown || !start) continue;
        uint64_t at = s->when + (uint64_t)(n - s->shown) * REFRESH_NS;   // when this flip will come
        while (at < now) at += REFRESH_NS;
        // At 60 pictures a second only a whole refresh is worth a repeated picture: the clocks differ by a thousandth.
        const uint64_t due = start + next * 1000000000ull / F.head.fps;
        if (at + (next && period < REFRESH_NS * 3 / 2 ? REFRESH_NS : REFRESH_NS / 2) < due) continue;
        if (pressed() && !F.fade) {
            const uint64_t heard = now > start ? (now - start) * RATE / 1000000000 : 0;
            __atomic_store_n(&F.fade, heard + RATE / 20, __ATOMIC_RELEASE);   // (behind what the device has already)
        }
        uint32_t waited;
        AVFrame *f = take(s, &waited);
        if (!f) continue;
        next++;
        if (at > due + period && waited > 1) {
            s->left_out++;
            av_frame_free(&f);
            continue;
        }
        if (F.fade) {
            const int64_t left = (int64_t)(F.fade + FADE) - (int64_t)((at - start) * RATE / 1000000000);
            light = left <= 0 ? 0 : left < FADE ? (int)(left * 32768 / FADE) : 32768;
        }
        const uint64_t t0 = plat_now_ns();
        convert(f, d->px[n % INTRO_BUFFERS] + corner, d->pitch, light);
        av_frame_free(&f);
        const uint64_t took = plat_now_ns() - t0;
        s->convert_ns += took, s->pictures++;
        if (took > s->longest) s->longest = took;
        flip(s, due);
    }
    while (!stopped() && s->shown < s->queued) look(s), plat_sleep_ns(turn);
    while (!stopped() && !pressed() && !__atomic_load_n(&F.sound_over, __ATOMIC_ACQUIRE))
        s->moved = plat_now_ns(), look(s), plat_sleep_ns(turn);
}

static double ms(uint64_t ns) { return (double)ns / 1e6; }

static void intro(void *arg) {
    (void)arg;
    plat_thread_name("intro");
    plat_thread_priority(PRIO_SCREEN);
    const Head *h = &F.head;
    Show s = {0};
    int screen = 0;
    if (film_open() && !(screen = intro_screen_open(&F.screen))) trouble("there is no screen for it");
    if (screen && (h->w > F.screen.w || h->h > F.screen.h)) trouble("%s is larger than the screen", F.path);
    if (!stopped()) {
        rt_log("intro: %s: %u pictures of %ux%u, %u a second, %.1f MiB; %llu MiB of memory until it is over", F.path,
               h->pictures, h->w, h->h, h->fps, (double)F.size / 1048576, (unsigned long long)(F.memory_size >> 20));
        F.decoder = plat_thread_start(pictures, NULL, "intro pictures", 256u << 10);
        F.speaker = plat_thread_start(sound, NULL, "intro sound", 256u << 10);
        if (F.decoder && F.speaker) show(&s);
        else trouble("no threads");
    }
    const uint64_t over = plat_now_ns(), ended = intro_process_ns();
    plat_mutex_lock(&I.lock);
    F.stop = 1;
    __atomic_store_n(&I.state, OVER, __ATOMIC_RELEASE);
    plat_cond_broadcast(&I.moved);
    plat_mutex_unlock(&I.lock);
    if (F.trouble[0]) rt_log("intro: %s: the program goes on without it", F.trouble);
    if (F.decoder) plat_thread_join(F.decoder);
    if (F.speaker) plat_thread_join(F.speaker);
    if (s.first) {
        const char *by = !I.skip ? "" : I.skip & PAD_A ? ", ended with A" : I.skip & PAD_B ? ", ended with B" :
                                                                                              ", ended with Plus";
        rt_log("intro: on the screen from %.0f to %.0f ms after the process started%s: %u pictures shown, %u left out, %u "
               "stood too long, at most %.1f ms from their sound", ms(s.first), ms(ended), by, s.pictures, s.left_out,
               s.stood, (double)s.apart / 1e6);
        rt_log("intro: a picture takes %.2f ms of a core to decode (%d threads) and %.2f ms to the screen (%.2f at most); "
               "at least %u of %d waited; read in %.0f ms; sound: %u holes, %.1f ms at most",
               ms(F.decode_ns) / (double)(F.decoded ? F.decoded : 1), THREADS,
               ms(s.convert_ns) / (s.pictures ? s.pictures : 1), ms(s.longest), s.fewest, AHEAD, ms(F.read_ns),
               F.heard.holes, F.heard.longest / (RATE / 1000.0));
    }
    for (AVFrame *f; F.taken < F.made; av_frame_free(&f)) f = F.queue[F.taken++ % AHEAD];
    avcodec_free_context(&F.av);
    av_buffer_pool_uninit(&F.pool);
    if (F.memory) intro_memory_free(F.memory, F.memory_size);
    if (F.file) plat_close(F.file);
    while (screen && !intro_screen_close()) plat_sleep_ns(20000000);
    const uint64_t picture = I.first_picture, noise = __atomic_load_n(&I.first_sound, __ATOMIC_RELAXED);
    if (s.first)
        rt_log("intro: its last picture stood for %.0f ms; the program's first waited %.0f ms for it, its sound %.0f ms",
               ms(plat_now_ns() - over), picture ? ms(over - picture) : 0, noise ? ms(over - noise) : 0);
}
#endif

void intro_start(void) {
    const char *e = plat_getenv("FF_INTRO");
#ifdef FF_PS4
    const int on = !e || !*e || strcmp(e, "0");
#else
    const int on = e && *e && strcmp(e, "0");
#endif
    const char *path = e && *e && strcmp(e, "1") ? e : NX_INTRO ? FILM : NULL;
    if (!on || !path) return;
#ifdef FF_MOVIE_AVCODEC
    snprintf(F.path, sizeof F.path, "%s", path);
    plat_mutex_init(&I.lock), plat_mutex_init(&I.pads), plat_cond_init(&I.moved);
    memset(I.seen, 0xff, sizeof I.seen);
    __atomic_store_n(&I.state, PLAYS, __ATOMIC_RELEASE);
    if (plat_thread_start(intro, NULL, "intro", 256u << 10)) return;
    __atomic_store_n(&I.state, OVER, __ATOMIC_RELEASE);
    rt_log("intro: no thread for it: left out");
#else
    rt_log("intro: %s: built without libavcodec: left out", path);
#endif
}
