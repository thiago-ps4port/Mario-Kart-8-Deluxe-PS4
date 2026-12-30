// Plays the H.264 or VP9 track of an MP4 file, or an IVF file (what FF_MOVIE_RAW writes for VP8 and VP9), through the
// entries of runtime/movie.c, as a program with the SDK's movie library does: they are called with a Cpu as lifted code
// calls them, and the library's small helpers (Buffer, MediaData, nn::os events and threads) are stand-ins here.
// test_movie.py builds it, with movie.c and platform_linux.c; a file of a program's own goes on the command line:
//
//   movie_test [options] <file>
//     --loops n      plays the file n times: back to the first sample without a word to the decoder
//     --flush n      after n pictures and a pause: Flush, back to the file's start, then to the end
//     --csd          the parameter sets with start codes in the format ("csd-0"...), not the file's record ("avcc")
//     --config-input the parameter sets as an input with the codec config flag, not in the format
//     --configure WxH other dimensions for Configure than the file says
//     --short-ctor   the constructor without a priority
//     --fps n        takes at most n pictures a second (default: all at once)
//     --cpu caps     what libavcodec may use of the processor, "avx" for example (av_parse_cpu_caps)
//     --quiet        no line per picture
// Prints a line per picture (number, time stamp in us, size, MD5 of the NV12 bytes) and a summary; a time stamp that is
// not the next one of the file's, in ascending order, counts as wrong. Exit status 1: the decoder reported an error, or
// something it was asked for failed. FF_MOVIE_DUMP and the other variables of movie.c work here too.
#include <libavutil/cpu.h>
#include <libavutil/md5.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "rt.h"

void movie_register(void);
void movie_install(void);

static void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "movie_test: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(1);
}

// ---- what movie.c takes from the runtime
void kern_core_free(void) {}
void kern_core_check(Cpu *c) { (void)c; }
unsigned rt_trace;
void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char line[1024];
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    fprintf(stderr, "[rt] %s\n", line);
}
void rt_fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    exit(2);
}
void *mem_kernel_alloc(uint64_t size, uint64_t align) {
    void *p = aligned_alloc(align, (size + align - 1) / align * align);
    if (p) memset(p, 0, size);
    return p;
}
void mem_kernel_free(void *p, uint64_t size) { (void)size; free(p); }

// ---- the library's helpers: Buffer, MediaData, events
typedef struct { uint8_t *base; uint64_t capacity; int offset, size; } Buffer;
typedef struct { char key[24]; int kind, i; const char *s; Buffer *b; } Item;
typedef struct { Item item[32]; int n; } MediaData;
typedef struct { pthread_mutex_t mu; int set; } Event;
#define PTR(type, v) ((type *)(uintptr_t)(v))

static Item *md_item(MediaData *md, const char *key, int make) {
    for (int i = 0; i < md->n; i++)
        if (!strcmp(md->item[i].key, key)) return &md->item[i];
    if (!make) return NULL;
    if (md->n == 32) die("too many keys in a format");
    snprintf(md->item[md->n].key, sizeof md->item[0].key, "%s", key);
    return &md->item[md->n++];
}
static uint64_t set_range(const uint64_t *a) {
    PTR(Buffer, a[0])->offset = (int)a[1];
    PTR(Buffer, a[0])->size = (int)a[2];
    return 0;
}
static uint64_t set_data(const uint64_t *a) {
    PTR(Buffer, a[0])->base = PTR(uint8_t, a[1]);
    PTR(Buffer, a[0])->capacity = a[2];
    return 0;
}
static uint64_t buf_base(const uint64_t *a) { return (uint64_t)(uintptr_t)PTR(Buffer, a[0])->base; }
static uint64_t buf_capacity(const uint64_t *a) { return PTR(Buffer, a[0])->capacity; }
static uint64_t find(const uint64_t *a, int kind) {
    Item *i = md_item(PTR(MediaData, a[0]), PTR(const char, a[1]), 0);
    if (!i || i->kind != kind) return 0;
    if (kind == 1) *PTR(int, a[2]) = i->i;
    else if (kind == 2) *PTR(const char *, a[2]) = i->s;
    else *PTR(Buffer *, a[2]) = i->b;
    return 1;
}
static uint64_t find_int(const uint64_t *a) { return find(a, 1); }
static uint64_t find_string(const uint64_t *a) { return find(a, 2); }
static uint64_t find_buffer(const uint64_t *a) { return find(a, 3); }
static uint64_t set_int(const uint64_t *a) {
    Item *i = md_item(PTR(MediaData, a[0]), PTR(const char, a[1]), 1);
    i->kind = 1, i->i = (int)a[2];
    return 0;
}
static uint64_t set_string(const uint64_t *a) {
    Item *i = md_item(PTR(MediaData, a[0]), PTR(const char, a[1]), 1);
    i->kind = 2, i->s = PTR(const char, a[2]);
    return 0;
}
static uint64_t set_rect(const uint64_t *a) { (void)a; return 0; }
static uint64_t signal_event(const uint64_t *a) {
    Event *e = PTR(Event, a[0]);
    pthread_mutex_lock(&e->mu);
    e->set = 1;
    pthread_mutex_unlock(&e->mu);
    return 0;
}
static int take_event(Event *e) {
    pthread_mutex_lock(&e->mu);
    int set = e->set;
    e->set = 0;
    pthread_mutex_unlock(&e->mu);
    return set;
}

// ---- addresses: every symbol movie.c asks for has one, 16 bytes apart; the vtable is a real one of 21 slots
typedef uint64_t (*Helper)(const uint64_t *a);
static GuestFn g_thread_entry;
static void *thread_main(void *p) {
    static Cpu cpu;
    (void)p;
    g_thread_entry(&cpu);
    return NULL;
}
static uint64_t create_thread(const uint64_t *a) { (void)a; return 0; }
static uint64_t set_thread_name(const uint64_t *a) { (void)a; return 0; }
static uint64_t start_thread(const uint64_t *a) {
    pthread_t t;
    (void)a;
    if (pthread_create(&t, NULL, thread_main, NULL)) die("no event thread");
    pthread_detach(t);
    return 0;
}
static uint64_t aligned(const uint64_t *a) { return (uint64_t)(uintptr_t)aligned_alloc(a[0], a[1]); }

static const struct { const char *name; Helper fn; } g_helpers[] = {
    {"_ZN2nn2os11SignalEventEPNS0_9EventTypeE", signal_event},
    {"_ZN5movie6Buffer8SetRangeEii", set_range},
    {"_ZN5movie6Buffer18SetDataAndCapacityEPvm", set_data},
    {"_ZNK5movie6Buffer4BaseEv", buf_base},
    {"_ZNK5movie6Buffer8CapacityEv", buf_capacity},
    {"_ZNK5movie9MediaData9FindInt32EPKcPi", find_int},
    {"_ZNK5movie9MediaData10FindStringEPKcPS2_", find_string},
    {"_ZNK5movie9MediaData10FindBufferEPKcPPNS_6BufferE", find_buffer},
    {"_ZN5movie9MediaData8SetInt32EPKci", set_int},
    {"_ZN5movie9MediaData7SetRectEPKciiii", set_rect},
    {"_ZN5movie9MediaData9SetStringEPKcS2_", set_string},
    {"_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mi", create_thread},
    {"_ZN2nn2os11StartThreadEPNS0_10ThreadTypeE", start_thread},
    {"_ZN2nn2os13SetThreadNameEPNS0_10ThreadTypeEPKc", set_thread_name},
    {"aligned_alloc", aligned}};
enum { HELPERS = sizeof g_helpers / sizeof *g_helpers, HELPER_BASE = 0x10000, ENTRY_BASE = 0x20000 };
enum { CTOR, D0, CONFIGURE, REGISTER_EVENTS, GET_OUTPUT_FORMAT, START, STOP, RESET, FLUSH, ACQUIRE_INPUT, GET_INPUT,
       SEND_INPUT, ACQUIRE_OUTPUT, GET_OUTPUT, GET_OUTPUT_SIZE, RELEASE_OUTPUT, GET_LAST_ERROR, GET_BUFFER_FORMAT,
       CTOR_SHORT, OTHER, ENTRIES = OTHER + 3 };
static const char *const g_names[OTHER] = {   // the part of the mangled name behind _ZN5movie7Decoder
    "C1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi", "D0Ev", "9ConfigureEPNS_9MediaDataE",
    "20RegisterClientEventsEPNS_13DecoderEventsE", "15GetOutputFormatEPNS_9MediaDataE", "5StartEv", "4StopEv",
    "5ResetEv", "5FlushEv", "23AcquireInputBufferIndexEPiS1_", "14GetInputBufferEiPNS_6BufferE",
    "24SendInputBufferForDecodeEiiilj", "24AcquireOutputBufferIndexEPiPlPjS1_", "15GetOutputBufferEiPNS_6BufferE",
    "19GetOutputBufferSizeEPiS1_", "24ReleaseOutputBufferIndexEi", "12GetLastErrorEv",
    "21GetOutputBufferFormatEiPNS_9MediaDataE",
    "C1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeE"};
static GuestFn g_entry[ENTRIES];
static uint64_t g_vtable[24];
static int g_library_calls;
static void library_code(Cpu *c) { g_library_calls++; c->x[0] = 0; }

uint64_t ldr_symbol(const char *name) {
    static const char prefix[] = "_ZN5movie7Decoder";
    if (!strcmp(name, "_ZTVN5movie7DecoderE")) return (uint64_t)(uintptr_t)g_vtable;
    for (int i = 0; i < HELPERS; i++)
        if (!strcmp(g_helpers[i].name, name)) return HELPER_BASE + 16 * (uint64_t)i;
    if (strncmp(name, prefix, sizeof prefix - 1)) return 0;
    name += sizeof prefix - 1;
    for (int i = 0; i < OTHER; i++)
        if (!strcmp(g_names[i], name)) return ENTRY_BASE + 16 * (uint64_t)i;
    // D1, D2 and GetOutputBuffer with a format
    return ENTRY_BASE + 16 * (uint64_t)(OTHER + (*name == 'D' ? name[1] - '1' : 2));
}
GuestFn rt_dispatch_lookup(uint64_t pc) { (void)pc; return library_code; }
int rt_dispatch_reroute(uint64_t a, GuestFn fn) {
    g_entry[(a - ENTRY_BASE) / 16] = fn;
    return 1;
}
uint64_t hostfn_register(const char *name, GuestFn fn) {
    (void)name;
    g_thread_entry = fn;
    return 0x30000;
}
uint64_t rt_call(Cpu *c, uint64_t fn, int n, ...) {
    uint64_t a[8] = {0};
    va_list ap;
    (void)c;
    va_start(ap, n);
    for (int i = 0; i < n; i++) a[i] = va_arg(ap, uint64_t);
    va_end(ap);
    return g_helpers[(fn - HELPER_BASE) / 16].fn(a);
}
// One entry of the decoder, called as the program does.
static uint32_t call(int entry, void *self, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
    static Cpu c;
    c.x[0] = (uint64_t)(uintptr_t)self;
    c.x[1] = a1, c.x[2] = a2, c.x[3] = a3, c.x[4] = a4, c.x[5] = a5;
    g_entry[entry](&c);
    return (uint32_t)c.x[0];
}
#define CALL(entry, a1, a2, a3, a4, a5) \
    call(entry, dec, (uint64_t)(a1), (uint64_t)(a2), (uint64_t)(a3), (uint64_t)(a4), (uint64_t)(a5))
#define ADDR(p) ((uint64_t)(uintptr_t)(p))

// ---- the MP4 file: its first video track, samples in the file's (decoding) order
typedef struct { uint64_t at; uint32_t size; int64_t time; int sync; } Sample;
static uint8_t *g_file;
static uint64_t g_size;
static Sample *g_samples;
static int g_nsamples, g_w, g_h, g_nal_size, g_type;
static Buffer g_csd[8];
static int g_ncsd;
static Buffer g_avcc;   // the avcC record
static int64_t *g_times;   // the samples' time stamps, ascending

static uint32_t be(const uint8_t *p, int n) {
    uint32_t v = 0;
    while (n--) v = v << 8 | *p++;
    return v;
}
static int box(uint64_t *at, uint64_t end, uint32_t *type, uint64_t *body, uint64_t *body_end) {
    if (*at + 8 > end) return 0;
    uint64_t n = be(g_file + *at, 4), head = 8;
    *type = be(g_file + *at + 4, 4);
    if (n == 1) n = (uint64_t)be(g_file + *at + 8, 4) << 32 | be(g_file + *at + 12, 4), head = 16;
    if (!n) n = end - *at;
    if (n < head || *at + n > end) die("a damaged box at %llu", (unsigned long long)*at);
    *body = *at + head, *body_end = *at + n;
    *at += n;
    return 1;
}
#define TYPE(s) be((const uint8_t *)(s), 4)
// The first box under a path of types ("mdia" "minf" ...); 0 when there is none.
static int find_box(uint64_t from, uint64_t to, const char *path, uint64_t *body, uint64_t *end) {
    uint32_t t;
    uint64_t b, e;
    while (box(&from, to, &t, &b, &e)) {
        if (t != TYPE(path)) continue;
        if (!path[4]) { *body = b, *end = e; return 1; }
        if (find_box(b, e, path + 4, body, end)) return 1;
    }
    return 0;
}
static void add_nal(const uint8_t *p, int n) {   // a parameter set with its start code
    Buffer *b = &g_csd[g_ncsd++];
    b->base = malloc((size_t)n + 4);
    memcpy(b->base, "\0\0\0\1", 4);
    memcpy(b->base + 4, p, (size_t)n);
    b->size = n + 4, b->capacity = (uint64_t)b->size;
}
static void read_entry(uint64_t b) {   // stsd's first entry
    uint32_t type = be(g_file + b + 12, 4);
    g_w = (int)be(g_file + b + 40, 2), g_h = (int)be(g_file + b + 42, 2);
    if (type == TYPE("vp09")) { g_type = 3; return; }
    if (type != TYPE("avc1")) die("the video is neither H.264 (avc1) nor VP9 (vp09)");
    g_type = 1;
    uint64_t c, e;
    if (!find_box(b + 94, b + 8 + be(g_file + b + 8, 4), "avcC", &c, &e)) die("no avcC");
    const uint8_t *p = g_file + c;
    g_avcc = (Buffer){g_file + c, e - c, 0, 0};
    g_nal_size = (p[4] & 3) + 1;
    p += 5;
    for (int pass = 0; pass < 2; pass++)
        for (int n = *p++ & (pass ? 255 : 31); n--; p += 2 + be(p, 2)) add_nal(p + 2, (int)be(p, 2));
}
static void read_track(uint64_t b, uint64_t e) {
    uint64_t s, se, x, xe;
    if (!find_box(b, e, "mdiamdhd", &x, &xe)) die("no mdhd");
    int64_t scale = be(g_file + x + (g_file[x] ? 20 : 12), 4);
    if (!find_box(b, e, "mdiaminfstbl", &s, &se) || !find_box(s, se, "stsd", &x, &xe)) die("no sample table");
    read_entry(x);
    if (!find_box(s, se, "stsz", &x, &xe)) die("no stsz");
    uint32_t one = be(g_file + x + 4, 4);
    g_nsamples = (int)be(g_file + x + 8, 4);
    g_samples = calloc((size_t)g_nsamples + 1, sizeof *g_samples);
    for (int i = 0; i < g_nsamples; i++) g_samples[i].size = one ? one : be(g_file + x + 12 + 4 * (uint64_t)i, 4);
    int wide = 0;
    uint64_t c, ce;
    if (!find_box(s, se, "stco", &c, &ce) && !(wide = find_box(s, se, "co64", &c, &ce))) die("no chunk offsets");
    if (!find_box(s, se, "stsc", &x, &xe)) die("no stsc");
    int chunks = (int)be(g_file + c + 4, 4), runs = (int)be(g_file + x + 4, 4), i = 0;
    for (int k = 0, run = 0; k < chunks; k++) {
        while (run + 1 < runs && (int)be(g_file + x + 8 + 12 * (uint64_t)(run + 1), 4) <= k + 1) run++;
        uint64_t at = be(g_file + c + 8 + (wide ? 8 : 4) * (uint64_t)k, 4);
        if (wide) at = at << 32 | be(g_file + c + 12 + 8 * (uint64_t)k, 4);
        for (int n = (int)be(g_file + x + 12 + 12 * (uint64_t)run, 4); n-- && i < g_nsamples; i++) {
            g_samples[i].at = at;
            if ((at += g_samples[i].size) > g_size) die("sample %d lies behind the file's end", i);
        }
    }
    if (i != g_nsamples) die("%d of %d samples have a place", i, g_nsamples);
    if (!find_box(s, se, "stts", &x, &xe)) die("no stts");
    int64_t t = 0;
    for (uint32_t r = 0, k = 0; r < be(g_file + x + 4, 4); r++)
        for (uint32_t n = be(g_file + x + 8 + 8 * (uint64_t)r, 4); n-- && k < (uint32_t)g_nsamples; k++) {
            g_samples[k].time = t;
            t += be(g_file + x + 12 + 8 * (uint64_t)r, 4);
        }
    if (find_box(s, se, "ctts", &x, &xe))
        for (uint32_t r = 0, k = 0; r < be(g_file + x + 4, 4); r++)
            for (uint32_t n = be(g_file + x + 8 + 8 * (uint64_t)r, 4); n-- && k < (uint32_t)g_nsamples; k++)
                g_samples[k].time += (int32_t)be(g_file + x + 12 + 8 * (uint64_t)r, 4);
    for (int k = 0; k < g_nsamples; k++) g_samples[k].time = g_samples[k].time * 1000000 / scale;
}
static void read_ivf(void) {   // a 32-byte header; frames with a header of 12: size, time in units of the time base
    g_type = g_file[10] == '8' ? 2 : 3;   // VP80, VP90
    g_w = g_file[12] | g_file[13] << 8, g_h = g_file[14] | g_file[15] << 8;
    uint32_t rate, scale, size;
    memcpy(&rate, g_file + 16, 4);
    memcpy(&scale, g_file + 20, 4);
    if (!rate) die("no time base");
    g_samples = calloc(g_size / 12 + 1, sizeof *g_samples);
    for (uint64_t at = 32; at + 12 <= g_size; at += size) {
        int64_t t;
        memcpy(&size, g_file + at, 4);
        memcpy(&t, g_file + at + 4, 8);
        at += 12;
        if (size > g_size - at) break;   // cut off while it was written
        g_samples[g_nsamples++] = (Sample){at, size, t * 1000000 * scale / rate, 0};
    }
}
static int by_time(const void *a, const void *b) {
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}
static void read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) die("cannot open %s", path);
    fseek(f, 0, SEEK_END);
    g_size = (uint64_t)ftell(f);
    rewind(f);
    g_file = malloc(g_size + 1);
    if (fread(g_file, 1, g_size, f) != g_size) die("cannot read %s", path);
    fclose(f);
    if (g_size >= 32 && !memcmp(g_file, "DKIF", 4)) {
        read_ivf();
        return;
    }
    uint64_t moov, end, b, e, x, xe;
    uint32_t type;
    if (!find_box(0, g_size, "moov", &moov, &end)) die("%s is no MP4 file", path);
    while (box(&moov, end, &type, &b, &e))
        if (type == TYPE("trak") && find_box(b, e, "mdiahdlr", &x, &xe) && be(g_file + x + 8, 4) == TYPE("vide")) {
            read_track(b, e);
            return;
        }
    die("%s has no video", path);
}
// A sample as the library's extractor hands it over: the NAL units behind start codes instead of their lengths.
static int read_sample(const Sample *s, uint8_t *out, uint64_t cap) {
    const uint8_t *p = g_file + s->at, *end = p + s->size;
    uint64_t n = 0;
    if (g_type != 1) {
        if (s->size > cap) die("a sample of %u bytes for a buffer of %llu", s->size, (unsigned long long)cap);
        memcpy(out, p, s->size);
        return (int)s->size;
    }
    while (p + g_nal_size <= end) {
        uint32_t len = be(p, g_nal_size);
        p += g_nal_size;
        if (len > (uint64_t)(end - p) || n + 4 + len > cap) die("a damaged sample");
        memcpy(out + n, "\0\0\0\1", 4);
        memcpy(out + n + 4, p, len);
        n += 4 + len, p += len;
    }
    return (int)n;
}

// ---- the player
static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
static uint64_t cpu_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
#define CHECK(what, r) do { uint32_t r_ = (r); if (r_) die("%s gives %#x", what, r_); } while (0)

// The inputs the decoder offers, filled with the next samples; behind the last loop the end marker: an H.264 decoder
// gets it in every input that is left, a VP8 or VP9 decoder in one. Returns whether there was one.
static uint64_t dec[2];   // the movie::Decoder object
static Event g_input = {PTHREAD_MUTEX_INITIALIZER, 0};
static int g_next, g_loops = 1, g_configs, g_sent_end;
static uint64_t g_total;
static int feed(void) {
    int moved = 0;
    if (!take_event(&g_input) || (g_sent_end && g_type != 1)) return 0;
    for (int index, left = 1; left > 0 && !CALL(ACQUIRE_INPUT, ADDR(&index), ADDR(&left), 0, 0, 0);) {
        Buffer in = {0};
        CHECK("GetInputBuffer", CALL(GET_INPUT, index, ADDR(&in), 0, 0, 0));
        int64_t time = 0;
        int n = 0, flags = 0;
        if (g_configs) {
            const Buffer *b = &g_csd[g_ncsd - g_configs--];
            memcpy(in.base, b->base, (size_t)b->size);
            n = b->size, flags = 2;
        } else if (g_next < g_nsamples * g_loops) {
            const Sample *s = &g_samples[g_next++ % g_nsamples];
            n = read_sample(s, in.base, in.capacity), time = s->time;
            g_total += (uint64_t)n;
        } else flags = 4, g_sent_end = 1;
        CHECK("SendInputBufferForDecode", CALL(SEND_INPUT, index, 0, n, time, flags));
        moved = 1;
        if (flags == 4 && g_type != 1) break;
    }
    return moved;
}

int main(int argc, char **argv) {
    int flush_at = 0, csd = 0, config_input = 0, short_ctor = 0, quiet = 0, fps = 0, cw = 0, ch = 0;
    const char *path = NULL;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : "";
        if (!strcmp(a, "--loops")) g_loops = atoi(v), i++;
        else if (!strcmp(a, "--flush")) flush_at = atoi(v), i++;
        else if (!strcmp(a, "--fps")) fps = atoi(v), i++;
        else if (!strcmp(a, "--configure")) { if (sscanf(v, "%dx%d", &cw, &ch) != 2) die("--configure WxH"); i++; }
        else if (!strcmp(a, "--config-input")) config_input = 1;
        else if (!strcmp(a, "--csd")) csd = 1;
        else if (!strcmp(a, "--short-ctor")) short_ctor = 1;
        else if (!strcmp(a, "--cpu")) {
            unsigned caps = 0;
            if (av_parse_cpu_caps(&caps, v) < 0) die("--cpu %s", v);
            av_force_cpu_flags((int)caps), i++;
        } else if (!strcmp(a, "--quiet")) quiet = 1;
        else if (*a == '-' || path) die("unknown option %s", a);
        else path = a;
    }
    if (!path) die("which file?");
    read_file(path);
    g_times = malloc(((size_t)g_nsamples + 1) * sizeof *g_times);
    for (int i = 0; i < g_nsamples; i++) g_times[i] = g_samples[i].time;
    qsort(g_times, (size_t)g_nsamples, sizeof *g_times, by_time);
    if (!cw) cw = g_w, ch = g_h;
    movie_register();
    movie_install();
    if (!g_entry[CTOR]) die("the entries were not rerouted");

    Event output = {PTHREAD_MUTEX_INITIALIZER, 0}, format = output, error = output;
    uint64_t events[4] = {ADDR(&g_input), ADDR(&output), ADDR(&format), ADDR(&error)};
    if (short_ctor) CALL(CTOR_SHORT, g_type, 4, 1, 0xbad, 0);   // x4 is whatever the program left there
    else CALL(CTOR, g_type, 4, 1, 16, 0);
    if (g_library_calls) die("the decoder was left to the library");
    if (dec[0] != ADDR(g_vtable) + 0x10) die("no vtable in the object");
    MediaData md = {0};
    uint64_t set[] = {ADDR(&md), ADDR("mime"), ADDR(g_type == 1   ? "video/avc"
                                                     : g_type == 2 ? "video/x-vnd.on2.vp8"
                                                                   : "video/x-vnd.on2.vp9")};
    set_string(set);
    set_int((uint64_t[]){ADDR(&md), ADDR("width"), (uint64_t)cw});
    set_int((uint64_t[]){ADDR(&md), ADDR("height"), (uint64_t)ch});
    if (g_avcc.base && !csd && !config_input) {
        Item *it = md_item(&md, "avcc", 1);
        it->kind = 3, it->b = &g_avcc;
    }
    for (int i = 0; i < g_ncsd && csd; i++) {
        char key[8];
        snprintf(key, sizeof key, "csd-%d", i);
        Item *it = md_item(&md, key, 1);
        it->kind = 3, it->b = &g_csd[i];
    }
    CHECK("RegisterClientEvents", CALL(REGISTER_EVENTS, ADDR(events), 0, 0, 0, 0));
    CHECK("Configure", CALL(CONFIGURE, ADDR(&md), 0, 0, 0, 0));
    CHECK("Start", CALL(START, 0, 0, 0, 0, 0));

    int bytes = 0, count = 0, pictures = 0, ended = 0, formats = 0, errors = 0;
    if (config_input) g_configs = g_ncsd;
    int wrong = 0, base = 0;   // base: the pictures before the last flush
    Buffer picture = {malloc(64u << 20), 64u << 20, 0, 0};
    uint64_t t0 = now_ns(), c0 = cpu_ns(), stuck = t0;
    while (!ended) {
        int moved = 0;
        // Like a player that looks at the events once per frame of its own; what an event announced is taken until
        // there is no more. Without an event nothing is asked: a lost event stops this test.
        moved |= feed();
        formats += take_event(&format);
        if (take_event(&output))
            for (int index, left = 1; left > 0;) {
                int64_t time;
                unsigned flags;
                if (CALL(ACQUIRE_OUTPUT, ADDR(&index), ADDR(&time), ADDR(&flags), ADDR(&left), 0)) break;
                moved = 1;
                if (flags == 4) {
                    ended = 1;
                    CHECK("ReleaseOutputBufferIndex", CALL(RELEASE_OUTPUT, index, 0, 0, 0, 0));
                    break;
                }
                MediaData out = {0};
                CHECK("GetOutputBufferFormat", CALL(GET_BUFFER_FORMAT, index, ADDR(&out), 0, 0, 0));
                int w = md_item(&out, "width", 1)->i, h = md_item(&out, "height", 1)->i;
                CHECK("GetOutputBuffer", CALL(GET_OUTPUT, index, ADDR(&picture), 0, 0, 0));
                CHECK("GetOutputBufferSize", CALL(GET_OUTPUT_SIZE, ADDR(&bytes), ADDR(&count), 0, 0, 0));
                if (picture.size != w * h * 3 / 2) die("a picture of %d bytes for %dx%d", picture.size, w, h);
                CHECK("ReleaseOutputBufferIndex", CALL(RELEASE_OUTPUT, index, 0, 0, 0, 0));
                wrong += time != g_times[(pictures - base) % g_nsamples];
                if (!quiet) {
                    uint8_t md5[16];
                    av_md5_sum(md5, picture.base, (size_t)picture.size);
                    printf("picture %d time %lld %dx%d ", pictures, (long long)time, w, h);
                    for (int i = 0; i < 16; i++) printf("%02x", md5[i]);
                    printf("\n");
                }
                pictures++;
                if (fps) {
                    uint64_t due = t0 + (uint64_t)pictures * 1000000000ull / (uint64_t)fps, t = now_ns();
                    if (due > t) nanosleep(&(struct timespec){0, (long)(due - t)}, NULL);
                }
                if (pictures == flush_at) {
                    // A program that stops a movie may have taken no picture for a while, with another thread that goes
                    // on reading the file: every output buffer is full by now, and inputs wait.
                    for (int i = 0; i < 50; i++) {
                        feed();
                        nanosleep(&(struct timespec){0, 1000000}, NULL);
                    }
                    CHECK("Flush", CALL(FLUSH, 0, 0, 0, 0, 0));
                    if (!quiet) printf("flush\n");
                    g_next = 0, base = pictures, g_sent_end = 0;
                    CHECK("Start", CALL(START, 0, 0, 0, 0, 0));   // announces the inputs again
                    break;
                }
            }
        if (take_event(&error)) {
            fprintf(stderr, "movie_test: the decoder reports an error (%#x)\n", CALL(GET_LAST_ERROR, 0, 0, 0, 0, 0));
            errors++;
        }
        uint64_t t = now_ns();
        if (moved) stuck = t;
        else if (t - stuck > 5000000000ull) die("nothing moves after %d inputs and %d pictures", g_next, pictures);
        else nanosleep(&(struct timespec){0, 200000}, NULL);
    }
    double wall = (double)(now_ns() - t0) / 1e9, cpu = (double)(cpu_ns() - c0) / 1e9;
    CHECK("Flush", CALL(FLUSH, 0, 0, 0, 0, 0));
    CHECK("Stop", CALL(STOP, 0, 0, 0, 0, 0));
    CALL(D0, 0, 0, 0, 0, 0);
    if (g_library_calls != 1) die("the library's deleting destructor ran %d times", g_library_calls);
    printf("end: %d samples, %d pictures, %d wrong times, %d format changes, last size %d bytes\n", g_nsamples,
           pictures, wrong, formats, bytes);
    printf("speed: %.1f pictures/s, %.3f ms of processor time per picture, %.0f bytes per sample\n", pictures / wall,
           cpu * 1000 / (pictures ? pictures : 1), g_next ? (double)g_total / g_next : 0.0);
    return errors ? 1 : 0;
}
