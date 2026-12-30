// movie::Decoder (the SDK movie library in subsdk0) for H.264, VP8 and VP9 on the host, with libavcodec.
// Adapted from TotK Recomp runtime/ov_movie.c (MIT; itself from MacNativeGames games/totk/runtime/movie_host.c @
// b75be8cf, MIT, Copyright (c) 2026 MacNativeGames contributors), with libavcodec in place of libvpx and the pacing,
// picture fitting and core accounting of that file left out.
//
// Movies are demuxed as guest code (CRI Sofdec2 for .usm files, the library's own movie::Extractor for .mp4), which
// hands every compressed frame to the SDK's movie::Decoder (Android MediaCodec semantics). The library decodes through
// NvMM/NvTvmr on nvhost-nvdec and nvhost-vic, which services_nv.c does not model, so every frame would come out black.
// The program imports a constructor (the one with a priority, or the one without) and calls the decoder through the
// vtable for movie::Decoder, whose slots point at the exported entries; movie_install (boot.c) reroutes those entries in
// the dispatch table to the functions below. A program without the movie library has none of them, and nothing is
// rerouted. An H.264, VP8 or VP9 decoder in buffer mode (type 1, 2 or 3, mode 1) becomes a host object (+0 the
// library's vtable, +8 the host Movie); any other decoder (AAC, Vorbis, or one that decodes into a texture) runs the
// library's code.
// Behaviour follows the library's DecoderImpl as TotK's port found it:
// - output format 4 is packed NV12 (Y plane, then interleaved UV; stride = width), copied into the client's Buffer;
// - input and output buffers are indices handed out FIFO, as MediaCodec does; input flag 4 / output flag 4 = end of
//   stream;
// - client events {input available, output available, format changed, error} (DecoderEvents, 4 EventType pointers)
//   are signalled with nn::os::SignalEvent on the next guest thread that calls an entry;
// - pictures come out in the order they are shown, each with the time stamp of its input, in the size the stream says
//   (cropped); a new size is a format change.
// H.264 inputs are access units with start codes (Annex B). The parameter sets come with the format given to Configure
// ("avcc": the library's extractor passes the file's avcC record on), as an input of their own with flag 2, or in the
// stream. The sample values go to the program as they are coded: the colour matrix and range are its shader's matter.
// Decoding runs on one host worker thread per decoder (libavcodec adds its frame threads), never on the game's
// threads: SendInputBufferForDecode queues the input and returns. Frames are handed over as soon as they are decoded;
// CRI Mana keeps its own clock and picks the frame to show.
// Environment: FF_MOVIE_HOST=0 leaves every decoder to the library (black movies, the old behaviour);
// FF_MOVIE_THREADS=n libavcodec threads per decoder (default: thread_count below);
// FF_MOVIE_DUMP=dir writes every FF_MOVIE_DUMP_EVERY-th (120th) decoded frame of each movie as a PPM there;
// FF_MOVIE_RAW=dir writes the compressed frames of each movie there, VP8 and VP9 as movie<n>.ivf, H.264 as
// movie<n>.h264, for decoding them outside the game (timings);
// FF_MOVIE_LOG=1 logs every entry call.
// Built only with FF_MOVIE_AVCODEC (nx2j host with NX2J_FFMPEG, ps4/CMakeLists.txt when libavcodec is found); without it
// movie_install does nothing.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rt.h"

#ifndef FF_MOVIE_AVCODEC
void movie_register(void) {}
void movie_install(void) { rt_log("movie: built without libavcodec: movies run on the library (no picture)"); }
#else
#include <emmintrin.h>

#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/mem.h>
#include <libavutil/pixdesc.h>

#ifdef FF_PS4
// The PS4's libavcodec is a full build. Its option tables (options.c: the child classes of a codec context) and
// avcodec_open2 (avcodec.c, utils.c) reach the codec list through the five functions of allcodecs.o, which would link
// every codec of the build (+19 MiB of PT_LOAD, and libswresample and zlib). These definitions are found first, so
// the archive's allcodecs.o is never linked; the runtime opens only the decoders of g_codecs. If anything else ever
// needs allcodecs.o, the link fails with a duplicate symbol.
extern const AVCodec ff_h264_decoder, ff_vp8_decoder, ff_vp9_decoder;
static const AVCodec *const g_linked[] = {&ff_h264_decoder, &ff_vp8_decoder, &ff_vp9_decoder};
enum { LINKED = sizeof g_linked / sizeof *g_linked };
const AVCodec *av_codec_iterate(void **opaque) {
    uintptr_t i = (uintptr_t)*opaque;
    if (i >= LINKED) return NULL;
    *opaque = (void *)(i + 1);
    return g_linked[i];
}
const AVCodec *avcodec_find_decoder(enum AVCodecID id) {
    for (int i = 0; i < LINKED; i++)
        if (g_linked[i]->id == id) return g_linked[i];
    return NULL;
}
const AVCodec *avcodec_find_decoder_by_name(const char *name) {
    for (int i = 0; i < LINKED; i++)
        if (name && !strcmp(g_linked[i]->name, name)) return g_linked[i];
    return NULL;
}
const AVCodec *avcodec_find_encoder(enum AVCodecID id) { (void)id; return NULL; }
const AVCodec *avcodec_find_encoder_by_name(const char *name) { (void)name; return NULL; }
#endif

enum { MOVIE_CTOR, MOVIE_D2, MOVIE_D1, MOVIE_D0, MOVIE_CONFIGURE, MOVIE_REGISTER_EVENTS, MOVIE_GET_OUTPUT_FORMAT,
       MOVIE_START, MOVIE_STOP, MOVIE_RESET, MOVIE_FLUSH, MOVIE_ACQUIRE_INPUT, MOVIE_GET_INPUT, MOVIE_SEND_INPUT,
       MOVIE_ACQUIRE_OUTPUT, MOVIE_GET_OUTPUT, MOVIE_GET_OUTPUT_SIZE, MOVIE_RELEASE_OUTPUT, MOVIE_GET_LAST_ERROR,
       MOVIE_GET_OUTPUT_MD, MOVIE_GET_OUTPUT_BUFFER_FORMAT,
       MOVIE_CTOR_SHORT, MOVIE_ENTRIES };
enum { MOVIE_EV_INPUT, MOVIE_EV_OUTPUT, MOVIE_EV_FORMAT, MOVIE_EV_ERROR };   // DecoderEvents: EventType * per event
enum { MOVIE_TYPE_AVC = 1, MOVIE_TYPE_VP8 = 2, MOVIE_TYPE_VP9 = 3, MOVIE_MODE_BUFFER = 1, MOVIE_FORMAT_NV12 = 4,
       MOVIE_PRIORITY = 16 };   // of the constructor without one
enum { MOVIE_FLAG_CONFIG = 2, MOVIE_FLAG_EOS = 4 };   // MediaCodec's buffer flags
enum { IN_BUFS = 4, IN_CAP = 2 << 20, OUT_BUFS = 8, MAX_MOVIES = 16 };
enum { ST_OK = 0, ST_ERROR = 0x1000, ST_NULL = 0x100b, ST_NO_OUTPUT = 0x100e, ST_NO_INPUT = 0x1011,
       ST_UNSUPPORTED = 0x2001, ST_NOT_CONFIGURED = 0x2002 };

// What the host decodes. lib: libavcodec's own decoder by its name, whatever else a build has for the format; a build
// without it leaves the type to the library.
typedef struct { int type; const char *label, *mime, *lib; } Codec;
static const Codec g_codecs[] = {{MOVIE_TYPE_AVC, "H.264", "video/avc", "h264"},
                                 {MOVIE_TYPE_VP8, "VP8", "video/x-vnd.on2.vp8", "vp8"},
                                 {MOVIE_TYPE_VP9, "VP9", "video/x-vnd.on2.vp9", "vp9"}};
enum { CODECS = sizeof g_codecs / sizeof *g_codecs };

static const char *const movie_symbols[MOVIE_ENTRIES] = {
    "_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi", "_ZN5movie7DecoderD2Ev",
    "_ZN5movie7DecoderD1Ev", "_ZN5movie7DecoderD0Ev", "_ZN5movie7Decoder9ConfigureEPNS_9MediaDataE",
    "_ZN5movie7Decoder20RegisterClientEventsEPNS_13DecoderEventsE", "_ZN5movie7Decoder15GetOutputFormatEPNS_9MediaDataE",
    "_ZN5movie7Decoder5StartEv", "_ZN5movie7Decoder4StopEv", "_ZN5movie7Decoder5ResetEv", "_ZN5movie7Decoder5FlushEv",
    "_ZN5movie7Decoder23AcquireInputBufferIndexEPiS1_", "_ZN5movie7Decoder14GetInputBufferEiPNS_6BufferE",
    "_ZN5movie7Decoder24SendInputBufferForDecodeEiiilj", "_ZN5movie7Decoder24AcquireOutputBufferIndexEPiPlPjS1_",
    "_ZN5movie7Decoder15GetOutputBufferEiPNS_6BufferE", "_ZN5movie7Decoder19GetOutputBufferSizeEPiS1_",
    "_ZN5movie7Decoder24ReleaseOutputBufferIndexEi", "_ZN5movie7Decoder12GetLastErrorEv",
    "_ZN5movie7Decoder15GetOutputBufferEiPNS_6BufferEPNS_9MediaDataE",
    "_ZN5movie7Decoder21GetOutputBufferFormatEiPNS_9MediaDataE",
    "_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeE"};

typedef struct {
    uint64_t frames, inputs, busy_ns, max_ns, errors, damaged, convert_ns, first_ns, last_ns;
    int peak_held;
} MovieStats;
typedef struct { int index; unsigned flags; int64_t time; } Ready;
typedef struct { int index, offset, size; int64_t time; unsigned flags; } Pending;
typedef struct { uint8_t *p; int size; } Bytes;
typedef struct { uint8_t *p; int cap, bytes, w, h, held; } OutBuf;   // an NV12 picture; bytes 0: the end marker
typedef struct {
    uint64_t guest;                          // the movie::Decoder object
    const Codec *codec;
    int id, format, configured, started, w, h, eos_sent, eos_in, format_sent, last_error;
    uint64_t events;                         // guest DecoderEvents *: EventType * per MOVIE_EV_*
    Bytes csd;                               // H.264: the parameter sets of the format
    Bytes config;                            // H.264: inputs without a picture, which wait for the next one
    AVCodecContext *av;
    AVPacket *pkt;
    AVFrame *frm;
    uint8_t *in[IN_BUFS];                    // kernel region: the game writes the compressed frames here
    int in_free[IN_BUFS], nin_free;
    Pending pending[IN_BUFS];                // sent, not decoded yet (the worker takes them in order)
    int npending;
    OutBuf out[OUT_BUFS];
    Ready ready[OUT_BUFS];                   // decoded: AcquireOutputBufferIndex returns these
    int nready;
    unsigned owed;                           // events to signal on the next guest thread (bit per MOVIE_EV_*)
    MovieStats st;
    PlatFile *raw;                           // FF_MOVIE_RAW: the compressed inputs as a file
    uint64_t raw_off;
    PlatMutex mu;
    PlatCond work, idle;
    PlatThread *thread;
    int busy, quit, halted;                  // halted: calls that wait in quiesce; the worker takes no input meanwhile
    uint64_t gen;                            // bumped by Flush, Stop, Reset, destruction: a decode in flight is dropped
} Movie;

static struct {
    uint64_t signal_event, buf_set_range, buf_set_data, buf_base, buf_capacity;
    uint64_t md_find_int32, md_find_string, md_find_buffer, md_set_int32, md_set_rect, md_set_string;
    uint64_t vptr, create_thread, start_thread, set_thread_name, aligned_alloc;
    GuestFn orig[MOVIE_ENTRIES];
} G;
static Movie *g_movies[MAX_MOVIES];
static PlatMutex g_lock;                     // lock order: g_lock, then Movie.mu
static int g_threads, g_dump_every = 120, g_trace, g_next_id;

// Events owed while no guest thread calls in (the worker decoded a frame or freed an input while CRI Mana waits on
// them) are signalled by a guest thread of our own, "MovieEvents": nn::os::SignalEvent needs a guest thread (its
// ThreadType). The worker wakes it; it also looks every 50 ms.
static PlatMutex g_sig_mu;
static PlatCond g_sig_cv;
static int g_sig_pending, g_sig_started;
static uint64_t g_sig_entry;
#define SIG_STACK 0x10000

static void wake_signaller(void) {
    plat_mutex_lock(&g_sig_mu);
    g_sig_pending = 1;
    plat_cond_signal(&g_sig_cv);
    plat_mutex_unlock(&g_sig_mu);
}
static const char *g_dump, *g_raw;

#define U(x) ((uint64_t)(uintptr_t)(x))
#define P(c, i) ((void *)(uintptr_t)arg_x(c, i))

static int env_int(const char *name, int def) {
    const char *e = plat_getenv(name);
    return e && *e ? atoi(e) : def;
}

static void buf_set_range(Cpu *c, uint64_t b, int off, int n) { rt_call(c, G.buf_set_range, 3, b, (uint64_t)off, (uint64_t)n); }
static void buf_set_data(Cpu *c, uint64_t b, uint64_t p, uint64_t n) { rt_call(c, G.buf_set_data, 3, b, p, n); }
static int md_find_int32(Cpu *c, uint64_t md, const char *k, int *v) {
    return (uint8_t)rt_call(c, G.md_find_int32, 3, md, U(k), U(v));
}
static void md_set_int32(Cpu *c, uint64_t md, const char *k, int v) {
    rt_call(c, G.md_set_int32, 3, md, U(k), (uint64_t)(uint32_t)v);
}

static Movie *find(uint64_t guest) {
    Movie *m = NULL;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_MOVIES && !m; i++)
        if (g_movies[i] && g_movies[i]->guest == guest) m = g_movies[i];
    plat_mutex_unlock(&g_lock);
    return m;
}

// The library's own code for an entry, with the caller's registers.
#define PASS(c, which) do { G.orig[which](c); return; } while (0)
#define TRACE(...) do { if (g_trace) rt_log(__VA_ARGS__); } while (0)

// Events are signalled after the locks are released: the woken game thread calls straight back in.
typedef struct { uint64_t ev[4]; int n; } Signals;
static void collect(Movie *m, Signals *s) {   // m->mu held
    for (int k = 0; k < 4; k++)
        if (m->owed & (1u << k) && m->events && s->n < 4) {
            uint64_t ev = LD64(m->events + 8 * (uint64_t)k);
            if (ev) s->ev[s->n++] = ev;
        }
    m->owed = 0;
}
static void fire(Cpu *c, const Signals *s) {
    kern_core_check(c);
    for (int i = 0; i < s->n; i++) rt_call(c, G.signal_event, 1, s->ev[i]);
}

static void bytes_free(Bytes *b) {
    free(b->p);
    *b = (Bytes){0};
}
static void bytes_add(Bytes *b, const void *p, int n) {
    uint8_t *q = realloc(b->p, (size_t)b->size + (size_t)n);
    if (!q) rt_fatal("movie: no memory for %d bytes of a stream", b->size + n);
    memcpy(q + b->size, p, (size_t)n);
    b->p = q;
    b->size += n;
}

static int frame_bytes(int w, int h) { return w * h + (w / 2) * (h / 2) * 2; }

// I420 -> packed NV12: Y rows, then rows of interleaved U, V.
static void to_nv12(const AVFrame *f, uint8_t *dst) {
    int w = f->width, h = f->height;
    for (int y = 0; y < h; y++) memcpy(dst + (size_t)y * w, f->data[0] + (size_t)y * f->linesize[0], (size_t)w);
    uint8_t *uv = dst + (size_t)w * h;
    int cw = w / 2;
    for (int y = 0; y < h / 2; y++) {
        const uint8_t *u = f->data[1] + (size_t)y * f->linesize[1];
        const uint8_t *v = f->data[2] + (size_t)y * f->linesize[2];
        uint8_t *o = uv + (size_t)y * w;
        int x = 0;
        for (; x + 16 <= cw; x += 16) {
            __m128i a = _mm_loadu_si128((const __m128i *)(u + x)), b = _mm_loadu_si128((const __m128i *)(v + x));
            _mm_storeu_si128((__m128i *)(o + 2 * x), _mm_unpacklo_epi8(a, b));
            _mm_storeu_si128((__m128i *)(o + 2 * x + 16), _mm_unpackhi_epi8(a, b));
        }
        for (; x < cw; x++) {
            o[2 * x] = u[x];
            o[2 * x + 1] = v[x];
        }
    }
}

// FF_MOVIE_DUMP: a decoded NV12 frame as an RGB PPM: limited range; BT.709, what VP8 and VP9 movies are taken to be
// whatever their streams say, or BT.601 for an H.264 stream that says so.
static void dump_frame(const Movie *m, const AVFrame *f, const uint8_t *nv12, uint64_t n) {
    char path[512];
    snprintf(path, sizeof path, "%s/movie%d_%05llu.ppm", g_dump, m->id, (unsigned long long)n);
    int w = f->width, h = f->height;
    int sd = m->codec->type == MOVIE_TYPE_AVC &&
             (f->colorspace == AVCOL_SPC_SMPTE170M || f->colorspace == AVCOL_SPC_BT470BG);
    int rv = sd ? 409 : 459, gu = sd ? 100 : 55, gv = sd ? 208 : 136, bu = sd ? 516 : 541;
    size_t hdr = 32, bytes = (size_t)w * h * 3;
    uint8_t *buf = malloc(hdr + bytes);
    if (!buf) return;
    int hl = snprintf((char *)buf, hdr, "P6\n%d %d\n255\n", w, h);
    uint8_t *o = buf + hl;
    const uint8_t *uv = nv12 + (size_t)w * h;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int Y = nv12[(size_t)y * w + x] - 16, Cb = uv[(size_t)(y / 2) * w + (x & ~1)] - 128,
                Cr = uv[(size_t)(y / 2) * w + (x & ~1) + 1] - 128;
            int r = (298 * Y + rv * Cr + 128) >> 8, g = (298 * Y - gu * Cb - gv * Cr + 128) >> 8,
                b = (298 * Y + bu * Cb + 128) >> 8;
            *o++ = (uint8_t)(r < 0 ? 0 : r > 255 ? 255 : r);
            *o++ = (uint8_t)(g < 0 ? 0 : g > 255 ? 255 : g);
            *o++ = (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
        }
    PlatFile *o_f = plat_open(path, 1);
    if (o_f) {
        plat_pwrite(o_f, buf, (uint64_t)hl + bytes, 0);
        plat_close(o_f);
    }
    free(buf);
}

// FF_MOVIE_RAW: a file per configured movie: VP8 and VP9 as IVF (32-byte header, then 12-byte frame headers: size,
// timestamp), H.264 as the stream itself with the format's parameter sets in front.
static void raw_write(Movie *m, const uint8_t *p, int size) {
    int ivf = m->codec->type != MOVIE_TYPE_AVC;
    if (!m->raw) {
        char path[512];
        snprintf(path, sizeof path, "%s/movie%d.%s", g_raw, m->id, ivf ? "ivf" : "h264");
        if (!(m->raw = plat_open(path, 1))) return;
        uint8_t h[32] = {'D', 'K', 'I', 'F', 0, 0, 32, 0, 'V', 'P', '9', '0'};
        if (m->codec->type == MOVIE_TYPE_VP8) h[10] = '8';
        h[12] = (uint8_t)m->w, h[13] = (uint8_t)(m->w >> 8), h[14] = (uint8_t)m->h, h[15] = (uint8_t)(m->h >> 8);
        h[16] = 30, h[20] = 1;   // time base 1/30 (the files are 29.97/30 fps)
        m->raw_off = ivf ? sizeof h : (uint64_t)m->csd.size;
        if (m->raw_off) plat_pwrite(m->raw, ivf ? h : m->csd.p, m->raw_off, 0);
    }
    if (ivf) {
        uint8_t fh[12] = {0};
        uint64_t n = m->st.inputs + (uint64_t)m->npending;
        memcpy(fh, &size, 4);
        memcpy(fh + 4, &n, 8);
        plat_pwrite(m->raw, fh, 12, m->raw_off);
        m->raw_off += 12;
    }
    plat_pwrite(m->raw, p, (uint64_t)size, m->raw_off);
    m->raw_off += (uint64_t)size;
}

// An input buffer is the program's again. After the end of the stream was sent MediaCodec offers none until a Flush
// (ACodec::BaseState::postFillThisBuffer), and a player that takes inputs until none remain relies on it. VP8 and VP9
// decoders give them back, as they always did here.
static void give_input(Movie *m, int index) {   // m->mu held
    if (m->eos_sent && m->codec->type == MOVIE_TYPE_AVC) return;
    for (int i = 0; i < m->nin_free; i++)
        if (m->in_free[i] == index) return;   // sent twice by the program: it is free once
    m->in_free[m->nin_free++] = index;
    m->owed |= 1u << MOVIE_EV_INPUT;
}

static int free_out(const Movie *m) {
    for (int i = 0; i < OUT_BUFS; i++)
        if (!m->out[i].held) return i;
    return -1;
}

static void codec_close(Movie *m) {
    if (m->av) avcodec_free_context(&m->av);
    if (m->pkt) av_packet_free(&m->pkt);
    if (m->frm) av_frame_free(&m->frm);
}

// Measured with libavcodec held to AVX: H.264 of 640x352 costs up to 3 ms a picture on one 4.8 GHz desktop core. With
// some nine times that on a 1.6 GHz Jaguar core (an estimate) one thread would be busy for most of a 30 Hz movie.
static int thread_count(const Movie *m) {
    if (g_threads) return g_threads;
#ifdef FF_PS4
    return m->codec->type == MOVIE_TYPE_AVC && m->w * m->h < 1280 * 720 ? 2 : 3;
#else
    return 4;
#endif
}

static int codec_open(Movie *m) {
    codec_close(m);
    const AVCodec *codec = avcodec_find_decoder_by_name(m->codec->lib);
    m->av = avcodec_alloc_context3(codec);
    m->pkt = av_packet_alloc();
    m->frm = av_frame_alloc();
    if (!m->av || !m->pkt || !m->frm) return 0;
    m->av->thread_count = thread_count(m);
    m->av->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
    // The size of the format is no matter of an H.264 decoder: libavcodec would crop the pictures to a smaller one.
    if (m->codec->type != MOVIE_TYPE_AVC) m->av->width = m->w, m->av->height = m->h;
    if (m->codec->type == MOVIE_TYPE_AVC) {
        // Order: without the stream's own word on it, libavcodec would guess the reordering delay and lose pictures
        // when the guess was too small; "strict" takes the most the stream's level allows.
        m->av->strict_std_compliance = FF_COMPLIANCE_STRICT;
        // Every input gives its picture, also after a seek to a key frame that is no IDR; crops are exact.
        m->av->flags |= AV_CODEC_FLAG_OUTPUT_CORRUPT | AV_CODEC_FLAG_UNALIGNED;
        if (m->csd.size) {
            if (!(m->av->extradata = av_mallocz((size_t)m->csd.size + AV_INPUT_BUFFER_PADDING_SIZE))) return 0;
            memcpy(m->av->extradata, m->csd.p, (size_t)m->csd.size);
            m->av->extradata_size = m->csd.size;
        }
    }
    if (avcodec_open2(m->av, codec, NULL) < 0) {
        codec_close(m);
        return 0;
    }
    return 1;
}

// busy_ns: the worker's time inside avcodec_send_packet/receive_frame. With frame threads that is the wait for a free
// decoding thread, not the decoding cost (decode an FF_MOVIE_RAW file with threads 1 for that).
static void stats_line(const Movie *m, const char *why) {
    const MovieStats *s = &m->st;
    double wall = s->frames > 1 ? (s->last_ns - s->first_ns) / 1e9 : 0, f = s->frames ? (double)s->frames : 1;
    rt_log("movie %d: %s: %dx%d, %llu frames from %llu inputs, %.1f frames/s (as the game takes them); per frame "
           "%.2f ms waiting in libavcodec (max %.2f), %.2f ms to NV12; %d of %d output frames in use at most, %llu "
           "errors, %llu damaged pictures", m->id, why, m->w, m->h, (unsigned long long)s->frames,
           (unsigned long long)s->inputs,
           wall > 0 ? (double)(s->frames - 1) / wall : 0.0, s->busy_ns / 1e6 / f, s->max_ns / 1e6,
           s->convert_ns / 1e6 / f, s->peak_held, OUT_BUFS, (unsigned long long)s->errors,
           (unsigned long long)s->damaged);
}

// Worker side of one decoded frame: wait for a free output slot (outside the lock while converting), then queue it.
// Returns 0 when the decoder was flushed, stopped or destroyed meanwhile. m->mu held on entry and exit.
static int take_frame(Movie *m, uint64_t gen, uint64_t *convert_ns) {
    AVFrame *f = m->frm;
    int slot;
    while ((slot = free_out(m)) < 0 && !m->quit && m->gen == gen) plat_cond_wait(&m->work, &m->mu);
    if (m->quit || m->gen != gen) return 0;
    // (yuvj420p: the same planes, a stream that says full range)
    if ((f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) || (f->width | f->height) & 1) {
        const char *format = av_get_pix_fmt_name((enum AVPixelFormat)f->format);
        m->last_error = ST_ERROR;
        m->owed |= 1u << MOVIE_EV_ERROR;
        wake_signaller();
        if (m->st.errors++ < 4)
            rt_log("movie %d: a picture of %dx%d %s cannot be given out as NV12: dropped", m->id, f->width, f->height,
                   format ? format : "?");
        return 1;
    }
    if (f->width != m->w || f->height != m->h) {
        rt_log("movie %d: the stream's pictures are %dx%d now, not %dx%d", m->id, f->width, f->height, m->w, m->h);
        m->w = f->width;
        m->h = f->height;
        m->format_sent = 0;
    }
    OutBuf *b = &m->out[slot];
    int bytes = frame_bytes(f->width, f->height);
    if (b->cap < bytes) {
        free(b->p);
        if (!(b->p = malloc((size_t)bytes))) rt_fatal("movie: output buffers");
        b->cap = bytes;
    }
    b->held = 1;   // reserved: in no queue, so the game cannot release it
    int held = 0;
    for (int i = 0; i < OUT_BUFS; i++) held += m->out[i].held;
    if (held > m->st.peak_held) m->st.peak_held = held;
    plat_mutex_unlock(&m->mu);
    uint64_t t0 = plat_now_ns();
    to_nv12(f, b->p);
    *convert_ns += plat_now_ns() - t0;
    if (g_dump && m->st.frames % (uint64_t)g_dump_every == 0) dump_frame(m, f, b->p, m->st.frames);
    int64_t pts = f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : f->pts;
    plat_mutex_lock(&m->mu);
    if (m->gen != gen) {
        b->held = 0;
        return 0;
    }
    b->bytes = bytes, b->w = f->width, b->h = f->height;
    // No error for libavcodec: it filled in what was missing or damaged and goes on. The log says so. (FFmpeg 5.0 with
    // several threads can hand a picture out before the thread that decodes it has found the damage: not every one is
    // counted there.)
    if ((f->decode_error_flags || f->flags & AV_FRAME_FLAG_CORRUPT) && m->st.damaged++ < 4)
        rt_log("movie %d: the picture of %lld us is damaged, or one it was made from is missing", m->id,
               (long long)pts);
    m->ready[m->nready++] = (Ready){slot, 0, pts};
    m->owed |= 1u << MOVIE_EV_OUTPUT;
    if (!m->format_sent) {
        m->format_sent = 1;
        m->owed |= 1u << MOVIE_EV_FORMAT;
        rt_log("movie %d: frame %llu %dx%d (pts %lld us), %d libavcodec threads", m->id,
               (unsigned long long)m->st.frames, m->w, m->h, (long long)pts, m->av->thread_count);
    }
    if (!m->st.frames) m->st.first_ns = plat_now_ns();
    m->st.last_ns = plat_now_ns();
    m->st.frames++;
    if (m->st.frames % 600 == 0) stats_line(m, "progress");
    wake_signaller();
    return 1;
}

// Every frame libavcodec has ready. m->mu held on entry and exit; released around the decoder calls.
static int drain(Movie *m, uint64_t gen, uint64_t *convert_ns, uint64_t *dec_ns) {
    for (;;) {
        plat_mutex_unlock(&m->mu);
        uint64_t t0 = plat_now_ns();
        int r = avcodec_receive_frame(m->av, m->frm);
        *dec_ns += plat_now_ns() - t0;
        plat_mutex_lock(&m->mu);
        if (r < 0) return r == AVERROR(EAGAIN) || r == AVERROR_EOF ? 1 : r;
        int ok = take_frame(m, gen, convert_ns);
        av_frame_unref(m->frm);
        if (!ok) return 0;
    }
}

// An H.264 input that has no picture of its own: codec config, or NAL units of which none is a slice (types 1 to 5).
// libavcodec wants it in front of the next picture; alone it is an error there. An input without start codes is none.
static int without_picture(const Movie *m, const uint8_t *p, int n, unsigned flags) {
    if (m->codec->type != MOVIE_TYPE_AVC || n <= 0) return 0;
    if (flags & MOVIE_FLAG_CONFIG) return 1;
    int units = 0;
    for (int i = 0; i + 3 < n; i++) {
        if (p[i] || p[i + 1] || p[i + 2] != 1) continue;
        int type = p[i + 3] & 31;
        if (type >= 1 && type <= 5) return 0;
        units++;
        i += 2;
    }
    return units > 0;
}

// The worker: takes inputs in order and feeds them to libavcodec; decoded frames go to free output slots.
static void worker(void *arg) {
    Movie *m = arg;
    char name[24];
    snprintf(name, sizeof name, "movie %d", m->id);
    plat_thread_name(name);
    plat_mutex_lock(&m->mu);
    for (;;) {
        while (!m->quit && !(m->started && m->av && m->npending && !m->halted)) plat_cond_wait(&m->work, &m->mu);
        if (m->quit) break;
        Pending p = m->pending[0];
        memmove(m->pending, m->pending + 1, (size_t)--m->npending * sizeof *m->pending);
        uint64_t gen = m->gen, convert_ns = 0, dt = 0;
        int err = 0, live = 1, returned = 0;
        m->busy = 1;
        const uint8_t *data = m->in[p.index] + p.offset;
        if (without_picture(m, data, p.size, p.flags)) {
            if (m->config.size + p.size <= IN_CAP) bytes_add(&m->config, data, p.size);
            else err = AVERROR_INVALIDDATA;
        } else if (p.size > 0) {
            Bytes joined = {0};
            if (m->config.size) {
                joined = m->config;
                m->config = (Bytes){0};
                bytes_add(&joined, data, p.size);
            }
            AVPacket *k = m->pkt;
            av_packet_unref(k);
            k->data = joined.p ? joined.p : (uint8_t *)data;   // not reference counted: libavcodec copies it
            k->size = joined.p ? joined.size : p.size;
            k->pts = p.time;
            for (;;) {
                plat_mutex_unlock(&m->mu);
                uint64_t t0 = plat_now_ns();
                int r = avcodec_send_packet(m->av, k);
                dt += plat_now_ns() - t0;
                plat_mutex_lock(&m->mu);
                if (r == AVERROR(EAGAIN)) {   // output first
                    int d = drain(m, gen, &convert_ns, &dt);
                    if (d <= 0) { live = d == 0 ? 0 : live, err = d < 0 ? d : err; break; }
                    continue;
                }
                if (r < 0) err = r;
                else if (m->gen == gen) {   // libavcodec has its own copy: the game may fill the buffer again
                    give_input(m, p.index);
                    wake_signaller();
                    returned = 1;
                }
                break;
            }
            k->data = NULL;
            k->size = 0;
            bytes_free(&joined);
            if (live && !err) {
                int d = drain(m, gen, &convert_ns, &dt);
                if (d == 0) live = 0;
                else if (d < 0) err = d;
            }
        }
        if (live && p.flags & MOVIE_FLAG_EOS && !m->eos_in) {   // the frames libavcodec still holds, then the marker
            plat_mutex_unlock(&m->mu);
            avcodec_send_packet(m->av, NULL);
            plat_mutex_lock(&m->mu);
            // With several threads a damaged picture may be reported only here, with good ones behind it. (libavcodec
            // itself ends the stream after some errors in a row.)
            int d;
            while ((d = drain(m, gen, &convert_ns, &dt)) < 0) err = d;
            if (d == 0) live = 0;
            else {
                plat_mutex_unlock(&m->mu);
                avcodec_flush_buffers(m->av);   // takes packets again (a loop restarts without Flush)
                plat_mutex_lock(&m->mu);
                int slot;
                while ((slot = free_out(m)) < 0 && !m->quit && m->gen == gen) plat_cond_wait(&m->work, &m->mu);
                if (m->quit || m->gen != gen) live = 0;
                else {
                    m->eos_in = 1;
                    m->out[slot].held = 1;
                    m->out[slot].bytes = 0;
                    m->ready[m->nready++] = (Ready){slot, MOVIE_FLAG_EOS, p.time};
                    m->owed |= 1u << MOVIE_EV_OUTPUT;
                    wake_signaller();
                    stats_line(m, "end of stream");
                }
            }
        }
        m->busy = 0;
        plat_cond_broadcast(&m->idle);
        if (!live || m->gen != gen) continue;   // flushed, stopped or reset meanwhile: the queues were reset after this
        if (!returned) {
            give_input(m, p.index);
            wake_signaller();
        }
        m->st.inputs++;
        m->st.busy_ns += dt;
        m->st.convert_ns += convert_ns;
        if (dt > m->st.max_ns) m->st.max_ns = dt;
        if (err) {
            m->st.errors++;
            m->last_error = ST_ERROR;
            m->owed |= 1u << MOVIE_EV_ERROR;
            wake_signaller();
            if (m->st.errors <= 4) {
                char e[128];
                av_strerror(err, e, sizeof e);
                rt_log("movie %d: %s decode error on a %d-byte input at %lld us: %s", m->id, m->codec->label, p.size,
                       (long long)p.time, e);
            }
        }
    }
    plat_mutex_unlock(&m->mu);
}

// With m->mu held: invalidate a decode in flight and wait for the worker to leave it. The worker must not go on with
// the next input before this thread runs again: with every output buffer taken it would wait there for ever, and so
// would this thread. It gives the core away: whoever calls this calls kern_core_check before the guest code goes on.
static void quiesce(Movie *m) {
    m->gen++;
    m->halted++;
    plat_cond_broadcast(&m->work);
    while (m->busy) plat_cond_wait(&m->idle, &m->mu);
    if (!--m->halted) plat_cond_broadcast(&m->work);   // it runs when the caller lets go of m->mu
}

static void reset_queues(Movie *m) {
    m->nin_free = 0;
    for (int i = 0; i < IN_BUFS; i++) m->in_free[m->nin_free++] = i;
    for (int i = 0; i < OUT_BUFS; i++) m->out[i].held = 0;
    m->npending = m->nready = 0;
    m->eos_sent = m->eos_in = 0;
}
static void release_codec(Movie *m) {   // m->mu held, worker quiesced
    codec_close(m);
    for (int i = 0; i < IN_BUFS; i++) {
        if (m->in[i]) mem_kernel_free(m->in[i], IN_CAP);
        m->in[i] = NULL;
    }
    for (int i = 0; i < OUT_BUFS; i++) {
        free(m->out[i].p);
        m->out[i] = (OutBuf){0};
    }
    bytes_free(&m->csd);
    bytes_free(&m->config);
    if (m->raw) {
        plat_close(m->raw);
        m->raw = NULL;
    }
    m->configured = m->started = 0;
    reset_queues(m);
}

// The "MovieEvents" guest thread: signals what the decoders owe. Never returns.
static void signaller(Cpu *c) {
    rt_log("movie: event thread running");
    kern_core_free();   // it signals with the movies' locks held, so it must not wait for a core
    for (;;) {
        plat_mutex_lock(&g_sig_mu);
        if (!g_sig_pending) plat_cond_wait_until(&g_sig_cv, &g_sig_mu, plat_now_ns() + 50000000ull);
        g_sig_pending = 0;
        plat_mutex_unlock(&g_sig_mu);
        // g_lock stays held while signalling, so no decoder (and its DecoderEvents) is destroyed meanwhile; a woken
        // game thread that calls an entry waits for it briefly.
        plat_mutex_lock(&g_lock);
        for (int i = 0; i < MAX_MOVIES; i++) {
            Movie *m = g_movies[i];
            if (!m) continue;
            Signals s = {0};
            plat_mutex_lock(&m->mu);
            collect(m, &s);
            plat_mutex_unlock(&m->mu);
            fire(c, &s);
        }
        plat_mutex_unlock(&g_lock);
    }
}

// From the first decoder's constructor (a guest thread): nn::os::CreateThread with a stack from the guest heap.
static void start_signaller(Cpu *c) {
    if (__atomic_exchange_n(&g_sig_started, 1, __ATOMIC_ACQ_REL)) return;
    uint64_t th = U(mem_kernel_alloc(0x400, 64));
    uint64_t stack = rt_call(c, G.aligned_alloc, 2, (uint64_t)0x1000, (uint64_t)SIG_STACK);
    if (!th || !stack) rt_fatal("movie: no memory for the event thread");
    uint32_t r = (uint32_t)rt_call(c, G.create_thread, 6, th, g_sig_entry, (uint64_t)0, stack, (uint64_t)SIG_STACK,
                                   (uint64_t)16);
    if (r) rt_fatal("movie: nn::os::CreateThread for the event thread -> %#x", r);
    rt_call(c, G.set_thread_name, 2, th, U("MovieEvents"));
    rt_call(c, G.start_thread, 1, th);
}

static char g_served[32];   // " H.264 VP8 VP9": the formats the host decodes, for the log
static int served(const Codec *k) {
    if (k->type == MOVIE_TYPE_AVC && !G.md_find_buffer) return 0;
    return avcodec_find_decoder_by_name(k->lib) != NULL;
}

// ---- entries
// The constructor "which", with the priority it gives the library's threads (here it is only logged).
static void construct(Cpu *c, int which, int prio) {
    uint64_t obj = arg_x(c, 0);
    int type = (int)arg_x(c, 1), format = (int)arg_x(c, 2), mode = (int)arg_x(c, 3);
    const Codec *codec = NULL;
    for (int i = 0; i < CODECS && mode == MOVIE_MODE_BUFFER; i++)
        if (g_codecs[i].type == type && served(&g_codecs[i])) codec = &g_codecs[i];
    if (!codec) {
        rt_log("movie: decoder type %d mode %d format %d left to the library (only%s in buffer mode runs on the host)",
               type, mode, format, g_served);
        PASS(c, which);
    }
    start_signaller(c);
    Movie *m = calloc(1, sizeof *m);
    if (!m) rt_fatal("movie: decoder allocation");
    m->guest = obj;
    m->codec = codec;
    m->format = format;
    plat_mutex_init(&m->mu);
    plat_cond_init(&m->work);
    plat_cond_init(&m->idle);
    plat_mutex_lock(&g_lock);
    m->id = ++g_next_id;
    int i = 0;
    while (i < MAX_MOVIES && g_movies[i] && g_movies[i]->guest != obj) i++;
    if (i == MAX_MOVIES) rt_fatal("movie: more than %d live decoders", MAX_MOVIES);
    if (g_movies[i]) rt_fatal("movie: decoder object %#llx constructed twice", (unsigned long long)obj);
    g_movies[i] = m;
    plat_mutex_unlock(&g_lock);
    m->thread = plat_thread_start(worker, m, "movie", 256u << 10);
    if (!m->thread) rt_fatal("movie: cannot start the worker thread");
    ST64(obj, G.vptr);
    ST64(obj + 8, U(m));
    rt_log("movie %d: %s decoder %#llx on the host (libavcodec %s), output format %d, priority %d", m->id, codec->label,
           (unsigned long long)obj, av_version_info(), format, prio);
}
// Decoder(DecoderType type, DecoderOutputFormat format, DecoderMode mode, int priority)
static void ov_ctor(Cpu *c) { construct(c, MOVIE_CTOR, (int)arg_x(c, 4)); }
// Decoder(DecoderType type, DecoderOutputFormat format, DecoderMode mode): x4 holds nothing. A function of its own in
// the library, which does not go through the other one.
static void ov_ctor_short(Cpu *c) { construct(c, MOVIE_CTOR_SHORT, MOVIE_PRIORITY); }

static void destroy(uint64_t obj) {
    Movie *m = NULL;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_MOVIES; i++)
        if (g_movies[i] && g_movies[i]->guest == obj) {
            m = g_movies[i];
            g_movies[i] = NULL;
        }
    plat_mutex_unlock(&g_lock);
    if (!m) return;
    plat_mutex_lock(&m->mu);
    m->quit = 1;
    m->gen++;
    plat_cond_broadcast(&m->work);
    plat_mutex_unlock(&m->mu);
    plat_wait_begins();
    plat_thread_join(m->thread);
    stats_line(m, "destroyed");
    release_codec(m);
    free(m);
    ST64(obj, G.vptr);   // what the library's destructor leaves (no DecoderImpl)
    ST64(obj + 8, 0);
}

static void ov_d2(Cpu *c) {
    uint64_t obj = arg_x(c, 0);
    if (!find(obj)) PASS(c, MOVIE_D2);
    destroy(obj);
    kern_core_check(c);
}
static void ov_d1(Cpu *c) {
    uint64_t obj = arg_x(c, 0);
    if (!find(obj)) PASS(c, MOVIE_D1);
    destroy(obj);
    kern_core_check(c);
}
// Deleting destructor: free the host state, then the library's deleting destructor frees the object (impl now 0).
static void ov_d0(Cpu *c) {
    uint64_t obj = arg_x(c, 0);
    if (find(obj)) destroy(obj);
    kern_core_check(c);
    PASS(c, MOVIE_D0);
}

// A buffer of the format: its bytes from Base(), Capacity() of them, as the library itself reads it.
static int find_data(Cpu *c, uint64_t md, const char *key, const uint8_t **p, int *n) {
    uint64_t b = 0;
    if (!(uint8_t)rt_call(c, G.md_find_buffer, 3, md, U(key), U(&b)) || !b) return 0;
    *p = (const uint8_t *)(uintptr_t)rt_call(c, G.buf_base, 1, b);
    *n = (int)rt_call(c, G.buf_capacity, 1, b);
    return *p && *n > 0;
}

// The parameter sets of an H.264 format with start codes, as movie::convertMediaDataToMessage makes them for the
// decoder: from "avcc", the avcC record of the file, or from "csd-0" and "csd-1", which have start codes already. None
// is no error, the stream can have them; 0: a damaged record.
static int read_csd(Cpu *c, uint64_t md, Bytes *all) {
    static const uint8_t start[4] = {0, 0, 0, 1};
    const uint8_t *p;
    int n;
    if (find_data(c, md, "avcc", &p, &n)) {
        int at = 5;   // version, profile (3 bytes), length size; then the SPS (count in 5 bits) and the PPS
        for (int set = 0; set < 2; set++) {
            if (at >= n) return 0;
            for (int left = p[at++] & (set ? 255 : 31); left; left--) {
                int len = at + 2 <= n ? p[at] << 8 | p[at + 1] : n;
                if (at + 2 + len > n) return 0;
                bytes_add(all, start, 4);
                bytes_add(all, p + at + 2, len);
                at += 2 + len;
            }
        }
        return 1;
    }
    if (find_data(c, md, "csd-0", &p, &n)) bytes_add(all, p, n);
    if (find_data(c, md, "csd-1", &p, &n)) bytes_add(all, p, n);
    return 1;
}

// Status Configure(MediaData *format)
static void ov_configure(Cpu *c) {
    uint64_t obj = arg_x(c, 0), md = arg_x(c, 1);
    Movie *m = find(obj);
    if (!m) PASS(c, MOVIE_CONFIGURE);
    if (!md) { ret_x(c, ST_NULL); return; }
    if (m->format != MOVIE_FORMAT_NV12) {
        rt_log("movie %d: output format %d not implemented on the host (NV12 = 4 only)", m->id, m->format);
        ret_x(c, ST_UNSUPPORTED);
        return;
    }
    uint64_t mime_p = 0;
    int w = 0, h = 0;
    rt_call(c, G.md_find_string, 3, md, U("mime"), U(&mime_p));
    md_find_int32(c, md, "width", &w);
    md_find_int32(c, md, "height", &h);
    const char *mime = (const char *)(uintptr_t)mime_p;
    if (!mime || strcmp(mime, m->codec->mime) || w <= 0 || h <= 0 || w > 8192 || h > 8192 || (w | h) & 1) {
        rt_log("movie %d: configure: mime %s %dx%d not supported", m->id, mime ? mime : "(none)", w, h);
        ret_x(c, ST_UNSUPPORTED);
        return;
    }
    Bytes csd = {0};
    if (m->codec->type == MOVIE_TYPE_AVC && !read_csd(c, md, &csd)) {
        rt_log("movie %d: the format's avcC record is damaged", m->id);
        bytes_free(&csd);
        ret_x(c, ST_ERROR);
        return;
    }
    plat_mutex_lock(&m->mu);
    quiesce(m);
    release_codec(m);
    m->w = w;
    m->h = h;
    m->csd = csd;
    if (!codec_open(m)) rt_fatal("movie: libavcodec %s decoder initialisation", m->codec->label);
    for (int i = 0; i < IN_BUFS; i++) m->in[i] = mem_kernel_alloc(IN_CAP, 0x1000);
    for (int i = 0; i < OUT_BUFS; i++) {
        m->out[i].cap = frame_bytes(w, h);
        if (!(m->out[i].p = malloc((size_t)m->out[i].cap))) rt_fatal("movie: output buffers");
    }
    reset_queues(m);
    memset(&m->st, 0, sizeof m->st);
    m->format_sent = 0;
    m->configured = 1;
    m->last_error = 0;
    plat_mutex_unlock(&m->mu);
    rt_log("movie %d: configured %dx%d %s, %d bytes of codec data, %d input buffers of %d KiB, %d output frames of %d "
           "bytes", m->id, w, h, m->codec->label, csd.size, IN_BUFS, IN_CAP >> 10, OUT_BUFS, frame_bytes(w, h));
    kern_core_check(c);
    ret_x(c, ST_OK);
}

// Status RegisterClientEvents(DecoderEvents *events)
static void ov_register_events(Cpu *c) {
    Movie *m = find(arg_x(c, 0));
    if (!m) PASS(c, MOVIE_REGISTER_EVENTS);
    plat_mutex_lock(&m->mu);
    m->events = arg_x(c, 1);
    plat_mutex_unlock(&m->mu);
    ret_x(c, ST_OK);
}

static void set_format(Cpu *c, int w, int h, uint64_t md) {
    rt_call(c, G.md_set_string, 3, md, U("mime"), U("video/raw"));
    md_set_int32(c, md, "width", w);
    md_set_int32(c, md, "height", h);
    md_set_int32(c, md, "stride", w);
    md_set_int32(c, md, "slice-height", h);
    md_set_int32(c, md, "color-format", 21);   // COLOR_FormatYUV420SemiPlanar
    rt_call(c, G.md_set_rect, 6, md, U("crop"), (uint64_t)0, (uint64_t)0, (uint64_t)(uint32_t)(w - 1),
            (uint64_t)(uint32_t)(h - 1));
    md_set_int32(c, md, "crop-width", w);
    md_set_int32(c, md, "crop-height", h);
    md_set_int32(c, md, "nv12-y-stride", w);
    md_set_int32(c, md, "nv12-uv-stride", w);
    md_set_int32(c, md, "nv12-y-offset", 0);
    md_set_int32(c, md, "nv12-uv-offset", w * h);
}

// Status GetOutputFormat(MediaData *format)
static void ov_get_output_format(Cpu *c) {
    uint64_t md = arg_x(c, 1);
    Movie *m = find(arg_x(c, 0));
    if (!m) PASS(c, MOVIE_GET_OUTPUT_FORMAT);
    if (!md) { ret_x(c, ST_NULL); return; }
    plat_mutex_lock(&m->mu);
    int ok = m->configured, w = m->w, h = m->h;
    plat_mutex_unlock(&m->mu);
    if (!ok) { ret_x(c, ST_ERROR); return; }
    set_format(c, w, h, md);
    ret_x(c, ST_OK);
}

static void ov_start(Cpu *c) {
    Movie *m = find(arg_x(c, 0));
    if (!m) PASS(c, MOVIE_START);
    Signals s = {0};
    plat_mutex_lock(&m->mu);
    int st = ST_NOT_CONFIGURED;
    if (m->configured) {
        m->started = 1;
        m->owed |= 1u << MOVIE_EV_INPUT;
        plat_cond_signal(&m->work);
        st = ST_OK;
    }
    collect(m, &s);
    plat_mutex_unlock(&m->mu);
    fire(c, &s);
    TRACE("movie %d: start -> %#x", m->id, st);
    ret_x(c, (uint32_t)st);
}

static void ov_stop(Cpu *c) {
    Movie *m = find(arg_x(c, 0));
    if (!m) PASS(c, MOVIE_STOP);
    plat_mutex_lock(&m->mu);
    quiesce(m);
    if (m->st.inputs) stats_line(m, "stop");
    release_codec(m);
    plat_mutex_unlock(&m->mu);
    kern_core_check(c);
    ret_x(c, ST_OK);
}

static void ov_reset(Cpu *c) {
    Movie *m = find(arg_x(c, 0));
    if (!m) PASS(c, MOVIE_RESET);
    plat_mutex_lock(&m->mu);
    quiesce(m);
    release_codec(m);
    m->last_error = 0;
    plat_mutex_unlock(&m->mu);
    kern_core_check(c);
    ret_x(c, ST_OK);
}

// Drop queued work; the next input starts a new decode (after a seek: a key frame).
static void ov_flush(Cpu *c) {
    Movie *m = find(arg_x(c, 0));
    if (!m) PASS(c, MOVIE_FLUSH);
    plat_mutex_lock(&m->mu);
    quiesce(m);
    if (m->configured) {
        if (m->av) avcodec_flush_buffers(m->av);
        reset_queues(m);
    }
    plat_mutex_unlock(&m->mu);
    TRACE("movie %d: flush", m->id);
    kern_core_check(c);
    ret_x(c, ST_OK);
}

// Status AcquireInputBufferIndex(int *index, int *remaining)
static void ov_acquire_input(Cpu *c) {
    int *index = P(c, 1), *remaining = P(c, 2);
    Movie *m = find(arg_x(c, 0));
    if (!m) PASS(c, MOVIE_ACQUIRE_INPUT);
    if (!index || !remaining) { ret_x(c, ST_NULL); return; }
    Signals s = {0};
    plat_mutex_lock(&m->mu);
    *index = -1;
    *remaining = 0;
    int st = ST_NO_INPUT;
    if (m->started && m->nin_free > 0) {
        *index = m->in_free[0];
        memmove(m->in_free, m->in_free + 1, (size_t)--m->nin_free * sizeof *m->in_free);
        *remaining = m->nin_free;
        st = ST_OK;
    }
    collect(m, &s);
    plat_mutex_unlock(&m->mu);
    fire(c, &s);
    ret_x(c, (uint32_t)st);
}

// Status GetInputBuffer(int index, Buffer *buffer)
static void ov_get_input(Cpu *c) {
    int index = (int)arg_x(c, 1);
    uint64_t buf = arg_x(c, 2);
    Movie *m = find(arg_x(c, 0));
    if (!m) PASS(c, MOVIE_GET_INPUT);
    if (!buf) { ret_x(c, ST_NULL); return; }
    plat_mutex_lock(&m->mu);
    uint8_t *p = index >= 0 && index < IN_BUFS ? m->in[index] : NULL;
    plat_mutex_unlock(&m->mu);
    buf_set_range(c, buf, 0, p ? IN_CAP : 0);
    buf_set_data(c, buf, U(p), p ? IN_CAP : 0);
    ret_x(c, p ? ST_OK : ST_ERROR);
}

// Status SendInputBufferForDecode(int index, int offset, int size, long time, unsigned flags)
static void ov_send_input(Cpu *c) {
    int index = (int)arg_x(c, 1), offset = (int)arg_x(c, 2), size = (int)arg_x(c, 3);
    int64_t time = (int64_t)arg_x(c, 4);
    unsigned flags = (unsigned)arg_x(c, 5);
    Movie *m = find(arg_x(c, 0));
    if (!m) PASS(c, MOVIE_SEND_INPUT);
    if (index < 0 || index >= IN_BUFS || offset < 0 || size < 0 || (int64_t)offset + size > IN_CAP) {
        ret_x(c, ST_ERROR);
        return;
    }
    TRACE("movie %d: input %d: %d bytes at +%d, time %lld us, flags %#x", m->id, index, size, offset, (long long)time,
          flags);
    Signals s = {0};
    plat_mutex_lock(&m->mu);
    if (g_raw && size > 0) raw_write(m, m->in[index] + offset, size);
    int st = ST_OK;
    if (!m->started || m->npending == IN_BUFS) st = ST_ERROR;
    else if (m->eos_in) give_input(m, index);   // after the end of the stream: not decoded
    else {
        m->eos_sent |= (flags & MOVIE_FLAG_EOS) != 0;
        m->pending[m->npending++] = (Pending){index, offset, size, time, flags};
        plat_cond_signal(&m->work);
    }
    collect(m, &s);
    plat_mutex_unlock(&m->mu);
    fire(c, &s);
    ret_x(c, (uint32_t)st);
}

// Status AcquireOutputBufferIndex(int *index, long *time, unsigned *flags, int *remaining)
static void ov_acquire_output(Cpu *c) {
    int *index = P(c, 1), *remaining = P(c, 4);
    int64_t *time = P(c, 2);
    unsigned *flags = P(c, 3);
    Movie *m = find(arg_x(c, 0));
    if (!m) PASS(c, MOVIE_ACQUIRE_OUTPUT);
    if (!index || !time || !flags || !remaining) { ret_x(c, ST_NULL); return; }
    Signals s = {0};
    plat_mutex_lock(&m->mu);
    *index = -1;
    *time = 0;
    *flags = 0;
    *remaining = 0;
    int st = ST_NO_OUTPUT;
    if (m->nready > 0) {
        Ready r = m->ready[0];
        memmove(m->ready, m->ready + 1, (size_t)--m->nready * sizeof *m->ready);
        *index = r.index;
        *time = r.time;
        *flags = r.flags;
        *remaining = m->nready;
        st = ST_OK;
    }
    collect(m, &s);
    plat_mutex_unlock(&m->mu);
    fire(c, &s);
    if (st == ST_OK) TRACE("movie %d: output %d, time %lld us, flags %#x", m->id, *index, (long long)*time, *flags);
    ret_x(c, (uint32_t)st);
}

static int get_output(Cpu *c, Movie *m, int index, uint64_t buf) {
    buf_set_range(c, buf, 0, 0);
    uint8_t *dst = (uint8_t *)(uintptr_t)rt_call(c, G.buf_base, 1, buf);
    uint64_t cap = rt_call(c, G.buf_capacity, 1, buf);
    int st = ST_ERROR, bytes = 0;
    plat_mutex_lock(&m->mu);
    if (index >= 0 && index < OUT_BUFS && m->out[index].held) {
        bytes = m->out[index].bytes;
        if (!bytes) st = ST_OK;
        else if (dst && cap >= (uint64_t)bytes) {
            memcpy(dst, m->out[index].p, (size_t)bytes);
            st = ST_OK;
        } else {
            rt_log("movie %d: output buffer of %llu bytes at %p for a %d-byte frame", m->id, (unsigned long long)cap,
                   (void *)dst, bytes);
            bytes = 0;
        }
    }
    plat_mutex_unlock(&m->mu);
    if (st == ST_OK && bytes) buf_set_range(c, buf, 0, bytes);
    TRACE("movie %d: output %d copied to %p (%d bytes of %llu) -> %#x", m->id, index, (void *)dst, bytes,
          (unsigned long long)cap, st);
    return st;
}

// Status GetOutputBuffer(int index, Buffer *buffer)
static void ov_get_output(Cpu *c) {
    int index = (int)arg_x(c, 1);
    uint64_t buf = arg_x(c, 2);
    Movie *m = find(arg_x(c, 0));
    if (!m) PASS(c, MOVIE_GET_OUTPUT);
    ret_x(c, buf ? (uint32_t)get_output(c, m, index, buf) : ST_NULL);
}

// Status GetOutputBufferSize(int *size, int *count)
static void ov_get_output_size(Cpu *c) {
    int *size = P(c, 1), *count = P(c, 2);
    Movie *m = find(arg_x(c, 0));
    if (!m) PASS(c, MOVIE_GET_OUTPUT_SIZE);
    if (!size || !count) { ret_x(c, ST_NULL); return; }
    plat_mutex_lock(&m->mu);
    *count = 1;
    *size = m->configured ? frame_bytes(m->w, m->h) : 0;
    plat_mutex_unlock(&m->mu);
    ret_x(c, ST_OK);
}

// Status ReleaseOutputBufferIndex(int index)
static void ov_release_output(Cpu *c) {
    int index = (int)arg_x(c, 1);
    Movie *m = find(arg_x(c, 0));
    if (!m) PASS(c, MOVIE_RELEASE_OUTPUT);
    Signals s = {0};
    plat_mutex_lock(&m->mu);
    int st = ST_ERROR;
    if (index >= 0 && index < OUT_BUFS && m->out[index].held) {
        int queued = 0;
        for (int i = 0; i < m->nready; i++) queued |= m->ready[i].index == index;
        if (!queued) {
            m->out[index].held = 0;
            plat_cond_broadcast(&m->work);
            st = ST_OK;
        }
    }
    collect(m, &s);
    plat_mutex_unlock(&m->mu);
    fire(c, &s);
    ret_x(c, (uint32_t)st);
}

static void ov_get_last_error(Cpu *c) {
    Movie *m = find(arg_x(c, 0));
    if (!m) PASS(c, MOVIE_GET_LAST_ERROR);
    plat_mutex_lock(&m->mu);
    int e = m->last_error;
    plat_mutex_unlock(&m->mu);
    ret_x(c, (uint32_t)e);
}

static int output_format(Cpu *c, Movie *m, int index, uint64_t md) {
    plat_mutex_lock(&m->mu);
    int ok = index >= 0 && index < OUT_BUFS && m->out[index].held, w = m->w, h = m->h;
    if (ok && m->out[index].bytes) w = m->out[index].w, h = m->out[index].h;
    plat_mutex_unlock(&m->mu);
    if (!ok) return ST_ERROR;
    set_format(c, w, h, md);
    return ST_OK;
}

// Status GetOutputBufferFormat(int index, MediaData *format)
static void ov_get_output_buffer_format(Cpu *c) {
    int index = (int)arg_x(c, 1);
    uint64_t md = arg_x(c, 2);
    Movie *m = find(arg_x(c, 0));
    if (!m) PASS(c, MOVIE_GET_OUTPUT_BUFFER_FORMAT);
    ret_x(c, md ? (uint32_t)output_format(c, m, index, md) : ST_NULL);
}

// Status GetOutputBuffer(int index, Buffer *buffer, MediaData *format)
static void ov_get_output_md(Cpu *c) {
    int index = (int)arg_x(c, 1);
    uint64_t buf = arg_x(c, 2), md = arg_x(c, 3);
    Movie *m = find(arg_x(c, 0));
    if (!m) PASS(c, MOVIE_GET_OUTPUT_MD);
    if (!buf && !md) { ret_x(c, ST_NULL); return; }
    int st = md ? output_format(c, m, index, md) : ST_OK;
    if (st == ST_OK && buf) st = get_output(c, m, index, buf);
    ret_x(c, (uint32_t)st);
}

static const GuestFn g_entries[MOVIE_ENTRIES] = {
    ov_ctor, ov_d2, ov_d1, ov_d0, ov_configure, ov_register_events, ov_get_output_format, ov_start, ov_stop, ov_reset,
    ov_flush, ov_acquire_input, ov_get_input, ov_send_input, ov_acquire_output, ov_get_output, ov_get_output_size,
    ov_release_output, ov_get_last_error, ov_get_output_md, ov_get_output_buffer_format,
    ov_ctor_short};

static const char *g_missing;   // the first symbol no module exports: a program without the movie library, or another
static uint64_t need(const char *name) {
    uint64_t a = ldr_symbol(name);
    if (!a && !g_missing) g_missing = name;
    return a;
}

// Before hostfn_seal: the entry of the event thread.
void movie_register(void) { g_sig_entry = hostfn_register("<movie event thread>", signaller); }

// After hostfn_seal (the dispatch table exists): resolve the guest helpers and reroute the movie::Decoder entries.
void movie_install(void) {
    const char *e = plat_getenv("FF_MOVIE_HOST");
    if (e && !strcmp(e, "0")) {
        rt_log("movie: NX2J_MOVIE_HOST=0: movies run on the library (no picture)");
        return;
    }
    plat_mutex_init(&g_lock);
    plat_mutex_init(&g_sig_mu);
    plat_cond_init(&g_sig_cv);
    if (!g_sig_entry) rt_fatal("movie: movie_register was not called before hostfn_seal");
    g_threads = env_int("FF_MOVIE_THREADS", 0);
    if (g_threads < 0) g_threads = 1;
    g_trace = env_int("FF_MOVIE_LOG", 0);
    g_dump = plat_getenv("FF_MOVIE_DUMP");
    g_dump_every = env_int("FF_MOVIE_DUMP_EVERY", 120);
    if (g_dump_every < 1) g_dump_every = 1;
    if (g_dump && !*g_dump) g_dump = NULL;
    if (g_dump) plat_mkdir_p(g_dump);
    g_raw = plat_getenv("FF_MOVIE_RAW");
    if (g_raw && !*g_raw) g_raw = NULL;
    if (g_raw) plat_mkdir_p(g_raw);
    G.vptr = need("_ZTVN5movie7DecoderE") + 0x10;
    G.signal_event = need("_ZN2nn2os11SignalEventEPNS0_9EventTypeE");
    G.buf_set_range = need("_ZN5movie6Buffer8SetRangeEii");
    G.buf_set_data = need("_ZN5movie6Buffer18SetDataAndCapacityEPvm");
    G.buf_base = need("_ZNK5movie6Buffer4BaseEv");
    G.buf_capacity = need("_ZNK5movie6Buffer8CapacityEv");
    G.md_find_int32 = need("_ZNK5movie9MediaData9FindInt32EPKcPi");
    G.md_find_string = need("_ZNK5movie9MediaData10FindStringEPKcPS2_");
    G.md_set_int32 = need("_ZN5movie9MediaData8SetInt32EPKci");
    G.md_set_rect = need("_ZN5movie9MediaData7SetRectEPKciiii");
    G.md_set_string = need("_ZN5movie9MediaData9SetStringEPKcS2_");
    G.create_thread = need("_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mi");
    G.start_thread = need("_ZN2nn2os11StartThreadEPNS0_10ThreadTypeE");
    G.set_thread_name = need("_ZN2nn2os13SetThreadNameEPNS0_10ThreadTypeEPKc");
    G.aligned_alloc = need("aligned_alloc");
    G.md_find_buffer = ldr_symbol("_ZNK5movie9MediaData10FindBufferEPKcPPNS_6BufferE");   // only H.264 needs it
    uint64_t addr[MOVIE_ENTRIES];
    for (int i = 0; i < MOVIE_CTOR_SHORT; i++) addr[i] = need(movie_symbols[i]);
    addr[MOVIE_CTOR_SHORT] = ldr_symbol(movie_symbols[MOVIE_CTOR_SHORT]);   // a library may have the long one only
    if (g_missing) {
        rt_log("movie: no module exports %s: movie::Decoder is not replaced", g_missing);
        return;
    }
    // Entries that share an address (D1/D2 are often one function) are rerouted once; each keeps the original.
    for (int i = 0; i < MOVIE_ENTRIES; i++) {
        if (!addr[i]) continue;
        int k = 0;
        while (k < i && addr[k] != addr[i]) k++;
        if (k < i) {
            G.orig[i] = G.orig[k];
            continue;
        }
        G.orig[i] = rt_dispatch_lookup(addr[i]);
        if (!G.orig[i]) rt_fatal("movie: %s at %#llx is not a lifted function", movie_symbols[i], (unsigned long long)addr[i]);
        if (!rt_dispatch_reroute(addr[i], g_entries[i])) rt_fatal("movie: cannot reroute %s", movie_symbols[i]);
    }
    // D1 and D2 at one address: both behave the same (no virtual bases), so ov_d2 serves both.
    for (int i = 0; i < CODECS; i++)
        if (served(&g_codecs[i])) strcat(strcat(g_served, " "), g_codecs[i].label);
    rt_log("movie: movie::Decoder runs on the host for%s (libavcodec %s%s%s)", *g_served ? g_served : " nothing",
           av_version_info(), g_dump ? ", frames dumped to " : "", g_dump ? g_dump : "");
}
#endif
