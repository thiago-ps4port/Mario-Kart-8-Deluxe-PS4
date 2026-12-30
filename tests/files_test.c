// The read-ahead (runtime/fs_ahead.c) on files made here, with a disk of one head that needs a while for each read.
// Every byte is compared. A session is a process of its own; what it learns goes to the next in the list's file.
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fs_ahead.c"
#include "fs_keep.h"

#define FILES 700u
static const char *t_dir;
static uint64_t t_image = 1;
static _Atomic uint64_t t_disk, t_disk_ahead;   // reads
static uint64_t t_seek = 1000000, t_mib = 400000;   // ns
static int t_loud;

void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (t_loud) vfprintf(stderr, fmt, ap), fputc('\n', stderr);
    va_end(ap);
}
static uint64_t size_of(uint32_t f) {   // mostly small, a few large, some empty
    return f % 50 == 7 ? 0 : f % 97 == 3 ? 5000000 + f * 1000 : f % 7 == 1 ? 900000 + f * 700 : 300 + f * 97;
}
static const char *name_of(uint32_t f) {
    static __thread char b[16];
    snprintf(b, sizeof b, "file %u", f);
    return b;
}
static uint8_t byte_of(uint32_t f, uint64_t o) { return (uint8_t)((o >> 12) * 31 + (o >> 4) + o + f * 7); }
static void wait_disk(uint64_t n) {
    static pthread_mutex_t head = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&head);
    plat_sleep_ns(t_seek + n * t_mib / PIECE);
    pthread_mutex_unlock(&head);
}
static void disk(uint32_t f, uint8_t *out, uint64_t o, uint64_t n) {
    wait_disk(n);
    for (uint64_t i = 0; i < n; i++) out[i] = byte_of(f, o + i);
}
static void read_must(uint32_t f, uint8_t *out, uint64_t o, uint64_t n) { t_disk++, disk(f, out, o, n); }

// The pack: every file once, in the order t_order, with other bytes between them. It is made up while it is read.
static uint32_t t_order[FILES];
static uint64_t t_place[FILES], t_total;
static int t_packed;
static uint64_t place_of_file(uint32_t f) { return t_place[f]; }
static void lay_out(void) {   // as nx2j pack does
    t_packed = 1, t_total = 0;
    for (uint32_t i = 0; i < FILES; i++) {
        const uint64_t size = size_of(t_order[i]);
        if (t_total % BLOCK + size > BLOCK) t_total = (t_total + BLOCK - 1) / BLOCK * BLOCK;
        t_place[t_order[i]] = t_total;
        t_total = (t_total + size + 63) / 64 * 64;
    }
}
static int read_pack(uint8_t *out, uint64_t place, uint64_t n) {
    const uint64_t end = place + n < t_total ? place + n : t_total;
    t_disk_ahead++;
    if (place % BLOCK || n % BLOCK || n > RUN) fprintf(stderr, "a read of %#llx at %#llx\n", (unsigned long long)n, (unsigned long long)place), _exit(1);
    if (t_disk_ahead % 101 == 100) return 0;
    wait_disk(n);
    memset(out, 0xee, end - place);
    uint32_t i = 0, more = FILES;   // the first file that ends behind the place
    while (more) {
        const uint32_t half = more / 2, f = t_order[i + half];
        if (t_place[f] + size_of(f) <= place) i += half + 1, more -= half + 1;
        else more = half;
    }
    for (; i < FILES && t_place[t_order[i]] < end; i++) {
        const uint32_t f = t_order[i];
        const uint64_t at = t_place[f], z = at + size_of(f) < end ? at + size_of(f) : end;
        for (uint64_t p = at > place ? at : place; p < z; p++) out[p - place] = byte_of(f, p - at);
    }
    return 1;
}
static int read_try(uint32_t f, uint8_t *out, uint64_t o, uint64_t n) {
    t_disk_ahead++;
    if (t_disk_ahead % 101 == 100) return 0;   // now and then one fails
    disk(f, out, o, n);
    return 1;
}

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: not so: %s\n", __FILE__, __LINE__, #x); _exit(1); } } while (0)
static void get(uint32_t f, uint64_t o, uint64_t n) {
    static __thread uint8_t *b;
    if (!b) b = malloc(8 << 20);
    ahead_read(f, b, o, n);
    for (uint64_t i = 0; i < n; i++)
        if (b[i] != byte_of(f, o + i)) CHECK(!"the right bytes");
}
static void whole(uint32_t f) {   // in parts of 2 MiB, as games do
    for (uint64_t o = 0, z = size_of(f); o < z; o += 2 << 20) get(f, o, z - o < 2 << 20 ? z - o : 2 << 20);
}
static void start(const char *shipped, const char *own, int segments) {
    static char a[256], b[256];
    snprintf(a, sizeof a, "%s/%s", t_dir, shipped), snprintf(b, sizeof b, "%s/%s", t_dir, own);
    ahead_start(&(AheadFiles){FILES, size_of, name_of, read_must, read_try,
                               t_packed ? place_of_file : NULL, read_pack, a, b, t_image}, segments);
    CHECK(ahead_on());
}
static void ends(void) {   // what the thread does every 20 s
    list_save();
    CHECK(g_saved == g_len);
}
static void pause_ms(int ms) { plat_sleep_ns((uint64_t)ms * 1000000); }
static void settle(int ms) {   // until nothing is left to be read ahead, on a busy PC too
    for (int idle = 0; !idle && ms > 0; ms -= 2) {
        pause_ms(2);
        plat_mutex_lock(&g_lock);
        idle = !g_nsoon && (g_full || g_scan == g_stop || __builtin_popcount(g_hits) < 2);
        plat_mutex_unlock(&g_lock);
    }
}
static void scene(uint32_t s) {   // 120 files, strewn over all of them
    for (uint32_t i = 0; i < 120; i++) whole((s * 131 + i * 37) % FILES);
}
static double from_memory(void) { return (double)g_all_hit / (double)(g_all_hit + g_all_missed); }

static void first(void) {   // nothing is known: all of it comes from the disk, and is learned
    start("none", "own", 4);
    scene(1), scene(2);
    CHECK(from_memory() < 0.2);   // (the later parts of large files)
    ends();
}
static void second(void) {   // the same again: read ahead before it is asked for
    start("none", "own", 8);
    CHECK(g_len > 200);
    settle(20000);
    scene(1);
    settle(20000);
    scene(2);
    CHECK(from_memory() > 0.97);
    CHECK(g_n.worst < 100000000);
    ends();
}
static void other(void) {   // another scene after the first: what was planned was wrong, this one is learned
    start("none", "own", 8);
    pause_ms(500);
    scene(1), scene(3);
    ends();
}
static void joined(void) {   // the last session went 1, 3; the older ones 1, 2: after 2 begins, its rest is known
    start("none", "own", 8);
    pause_ms(500);
    scene(1);
    const uint64_t missed = g_all_missed;
    for (uint32_t i = 0; i < 120; i++) {
        whole((2 * 131 + i * 37) % FILES);
        settle(1000);
    }
    CHECK(g_all_missed - missed < 40);
}
static void music(void) {   // after what others have read as well, files of its own
    for (uint32_t f = 0, n = 0; n < 12; f++) {
        int in = 0;
        for (uint32_t i = 0; i < 360; i++) in |= ((1 + i / 120) * 131 + i % 120 * 37) % FILES == f;
        if (!in && size_of(f)) whole(f), n++;
    }
}
static void ended(void) {
    start("own", "ended", 8);
    settle(20000);
    scene(1), music();
    ends();
}
static void goes_on(void) {
    start("own", "ended", 8);
    settle(20000);
    scene(1), music();
    settle(20000);
    CHECK(g_stop - g_at > 20);
}
static void shipped(void) {   // the console's own list is empty, the package's is not
    CHECK(!rename("own", "shipped"));
    start("shipped", "new", 8);
    CHECK(g_own > 200 && g_saved == g_own);
    pause_ms(800);
    scene(1);
    CHECK(from_memory() > 0.9);
    ends();
}
static void unknown(void) {   // reads that fit no plan: nearly none is made ahead of them, and none waits long
    start("own", "new2", 8);
    uint64_t x = 88172645463325252ull, before = t_disk_ahead;
    for (int i = 0; i < 200; i++) {
        x ^= x << 13, x ^= x >> 7, x ^= x << 17;
        whole((uint32_t)(x % FILES));
    }
    CHECK(t_disk_ahead - before < 200);
}
static void pack_as_read(void) {   // scene 1, scene 2, and the rest
    uint32_t n = 0;
    static uint8_t in[FILES];
    for (uint32_t s = 1; s <= 2; s++)
        for (uint32_t i = 0; i < 120; i++) {
            const uint32_t f = (s * 131 + i * 37) % FILES;
            if (!in[f]) in[f] = 1, t_order[n++] = f;
        }
    for (uint32_t f = 0; f < FILES; f++)
        if (!in[f]) t_order[n++] = f;
    lay_out();
}
static void packed(void) {   // the same from the pack: many files in one read, and hardly one of them somewhere else
    pack_as_read();
    second();
    CHECK(t_disk < 3 && t_disk_ahead < 110 && g_n.seeks < 10);   // 240 files, 60 MiB, 130 pieces
}
static void elsewhere(void) {   // a pack in another order than the list: right, if slower
    for (uint32_t i = 0; i < FILES; i++) t_order[i] = (i * 401 + 11) % FILES;
    lay_out();
    second();
    for (uint32_t f = 0; f < FILES; f++) whole(f), get(f, size_of(f) / 3, size_of(f) / 2);
}
static void stream(void) {   // a file read bit by bit, 200 KB each time, no list
    start("none", "none", 4);
    for (uint32_t f = 3; f < FILES; f += 97)
        for (uint64_t o = 0, z = size_of(f); o < z; o += 200000) get(f, o, z - o < 200000 ? z - o : 200000), settle(1000);
    CHECK(from_memory() > 0.9);
}
static void damaged(void) {   // a list that is cut off, changed or of another RomFS is not used
    char cmd[600];
    snprintf(cmd, sizeof cmd, "cd %s && head -c 500 own > cut && head -c 200 own > bad && printf xxxx >> bad && tail -c +205 own >> bad", t_dir);
    CHECK(!system(cmd));
    start("cut", "bad", 4);
    CHECK(g_len == 1);   // (this session's begin)
    whole(5);
    ends();
}
static void another(void) {
    t_image = 2;
    start("own", "none", 4);
    CHECK(g_len == 1);
}

// Every piece that is there or coming lies in the list of its segment, once, and no other piece does.
static void segments_right(void) {
    uint32_t in = 0, held = 0;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < AHEAD_SEGS; i++)
        for (uint32_t k = g_seg[i].first; k; k = g_piece[k - 1].next, in++)
            CHECK(g_piece[k - 1].state != ABSENT && g_piece[k - 1].seg == i && in < g_pieces);
    for (uint32_t i = 0; i < g_pieces; i++) held += g_piece[i].state != ABSENT;
    plat_mutex_unlock(&g_lock);
    CHECK(in == held);
}

static _Atomic int t_stop, t_quiet;
static void *reader(void *arg) {
    uint64_t x = 88172645463325252ull * (2 * (uint64_t)(uintptr_t)arg + 1);
    while (!t_stop) {
        if (t_quiet) { pause_ms(1); continue; }
        x ^= x << 13, x ^= x >> 7, x ^= x << 17;
        const uint32_t f = (uint32_t)(x >> 8) % FILES;
        const uint64_t z = size_of(f);
        if (x & 7) whole(f);
        else if (z) {
            const uint64_t o = (x >> 24) % z, n = 1 + (x >> 40) % (z - o < 3000000 ? z - o : 3000000);
            get(f, o, n);
        }
    }
    return NULL;
}
static void *in_order(void *arg) {
    (void)arg;
    while (!t_stop) scene(1), scene(2);
    return NULL;
}
static void stress(void) {   // many threads, little memory, and that goes away and comes back
    pthread_t th[6];
    t_seek = 20000, t_mib = 20000;
    start("own", "stress", 3);
    for (uintptr_t i = 0; i < 6; i++) pthread_create(&th[i], NULL, i ? reader : in_order, (void *)i);
    uint64_t gave = 0, grew = 0;
    for (int i = 0; i < 400; i++) {
        pause_ms(8);
        t_quiet = i % 20 >= 10;   // (reading ahead gives way to who needs the disk now, so there have to be pauses)
        if (i % 5 == 4) gave += ahead_give(i % 3 ? 1 : ~0ull) > 0;
        else grew += (uint64_t)ahead_grow();
        if (i % 20 < 2) ahead_disk_wanted(i & 1 ? -1 : 1);
        if (i % 50 == 0) report(), scene(1);
        segments_right();
    }
    t_stop = 1;
    for (int i = 0; i < 6; i++) pthread_join(th[i], NULL);
    CHECK(gave && grew);
    ahead_give(~0ull);
    pause_ms(50);
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < AHEAD_SEGS; i++) CHECK(!g_seg[i].pins && !g_seg[i].p);
    for (uint32_t i = 0; i < g_pieces; i++) CHECK(g_piece[i].state == ABSENT);
    CHECK(!ahead_bytes());
    plat_mutex_unlock(&g_lock);
}

static void packed_stress(void) {
    pack_as_read();
    stress();
}

// A file in memory: read while it comes and while its memory goes
static uint64_t t_kept;
static _Atomic int t_busy, t_asked;
static int busy(void) { return t_asked++, t_busy; }
static void *kept_reader(void *arg) {
    uint64_t x = 88172645463325252ull + (uintptr_t)arg * 7919, had = 0;
    static __thread uint8_t b[70000];
    while (!t_stop) {
        x ^= x << 13, x ^= x >> 7, x ^= x << 17;
        const uint64_t o = x % (t_kept - sizeof b), n = 1 + (x >> 40) % sizeof b;
        if (!keep_read(b, o, n)) continue;
        for (uint64_t i = 0; i < n; i++) if (b[i] != byte_of(1, o + i)) CHECK(!"the right bytes");
        had++;
    }
    return (void *)(uintptr_t)had;
}
static void kept(void) {
    uint8_t b[16];
    CHECK(!keep_read(b, 0, 1) && !keep_bytes() && !keep_give());
    CHECK(!keep_start("not there", busy));
    t_kept = 21 * PIECE + 12345;
    uint8_t *all = malloc(t_kept);
    for (uint64_t i = 0; i < t_kept; i++) all[i] = byte_of(1, i);
    FILE *f = fopen("kept", "wb");
    CHECK(f && fwrite(all, 1, t_kept, f) == t_kept && !fclose(f));
    free(all);
    t_busy = 1;
    pthread_t th[4];
    CHECK(keep_start("kept", busy) == 22 * PIECE);
    CHECK(!keep_read(b, t_kept - 16, 16) && keep_coming());
    for (uintptr_t i = 0; i < 4; i++) pthread_create(&th[i], NULL, kept_reader, (void *)i);
    for (int i = 0; i < 2000 && t_asked < 510; i++) pause_ms(5);   // it gives way, but for each part only 500 times
    CHECK(t_asked >= 510 && keep_read(b, 0, 16));
    CHECK(!keep_read(b, t_kept - 16, 16) || t_asked > 10000);
    t_busy = 0;
    for (int i = 0; i < 500 && !keep_read(b, t_kept - 16, 16); i++) pause_ms(10);
    CHECK(!keep_coming());
    CHECK(keep_read(b, t_kept - 16, 16) && b[15] == byte_of(1, t_kept - 1) && !keep_read(b, t_kept - 15, 16));
    pause_ms(50);
    keep_give();
    CHECK(!keep_bytes() && !keep_read(b, 0, 16));
    t_stop = 1;
    for (int i = 0; i < 4; i++) {
        void *had;
        pthread_join(th[i], &had);
        CHECK(had);
    }
    CHECK(!keep_give());
}

int main(int argc, char **argv) {
    static const struct { const char *name; void (*run)(void); } tests[] = {
        {"first", first}, {"second", second}, {"packed", packed}, {"other", other}, {"joined", joined}, {"ended", ended},
        {"goes_on", goes_on}, {"unknown", unknown}, {"stream", stream}, {"elsewhere", elsewhere}, {"packed_stress", packed_stress},
        {"damaged", damaged}, {"another", another}, {"stress", stress}, {"shipped", shipped}, {"kept", kept}};
    t_dir = argc > 1 ? argv[1] : ".", t_loud = argc > 2;
    if (chdir(t_dir)) return 2;
    t_dir = ".";
    int bad = 0;
    for (size_t i = 0; i < sizeof tests / sizeof *tests; i++) {
        fflush(stdout);
        const pid_t p = fork();
        if (!p) tests[i].run(), _exit(0);
        int st = 0;
        waitpid(p, &st, 0);
        printf("%s %s\n", st ? "FAILED" : "ok", tests[i].name);
        bad += st != 0;
    }
    return bad != 0;
}
