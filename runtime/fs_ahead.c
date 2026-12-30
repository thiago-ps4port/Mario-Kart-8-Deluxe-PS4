// The RomFS read ahead of the program. A hard disk needs some 15 ms to open a file and as long again to get to its data;
// a scene of hundreds of small files waits for that far longer than for their bytes. But a program loads the same things
// in the same order every time. So the order is written down, in pieces of 1 MiB (most files are one): the list. When the
// program goes on as it did before, the list says what it asks for next, and a thread reads that into memory whenever
// the program itself does not wait for the disk: during the menus, while it unpacks, while the player plays.
//
// Two lists: the package's (made by runs on the PC, `nx2j order`) and this console's own, which every session goes on
// writing. The plan is what comes after the place where the program is now; it is made anew when a place fits the last
// pieces better than the plan did, and may join older sessions where the last one ended. A file that is read bit by bit
// (music, a movie) is read ahead without any list. A wrong plan costs nothing but the disk's idle time: what the program
// asks for and is not there, it reads itself, at once.
//
// In a RomFS that is packed (nx2j pack) the files lie side by side in the order of the list. So what the plan has next is
// mostly next on the disk too, and one read of whole blocks brings all of it that lies in one MiB.
//
// The memory is the upper end of the direct memory in segments of 32 MiB (platform.h plat_high_take), taken when they are
// needed. It goes back when memory runs low (fs.c fs_cache_give). A segment is used again when no piece in it is still
// to be used by the plan. Copies are made without the lock, on pinned segments: a copy can stop in a page fault that
// waits for the very memory ahead_give frees.
#include "fs_ahead.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rt.h"

#define PIECE (1u << 20)
#define PLAN 1024u             // pieces planned at most (a power of two)
#define BACK 32u               // the program may take planned pieces this far out of order
#define RECENT 256u            // a piece asked for again within so many others is the same use of it
#define LAST 8u                // places in the list are compared by the last pieces
#define NEAR 24u               // ... of which each may lie so far before the place
#define TAIL 32u               // ... and an ended session by one of so many last ones
#define SOON 16u
#define LEAD 48u               // with fewer planned pieces than that in front of the program, the disk is this file's alone
#define START 0xffffffffu      // in the list: a session begins
#define SESSION_MAX 65536u     // pieces a session adds, and those of old sessions that are kept
#define SAVE_EVERY 20000000000ull
#define REPORT_EVERY 10000000000ull
#define OTHERS_QUIET 30000000ull   // ns without a read of others (ahead_disk_wanted)
#define BLOCK (64u << 10)      // of the pack: it is read ahead in whole ones, as the console reads a package
#define RUN PIECE              // read at once from the pack, with
#define RUN_PIECES 128u        // ... at most so many pieces
#define GAP (128u << 10)       // what lies between two of them is read along up to here: finding the next place takes longer

enum { ABSENT, COMING, HERE };
typedef struct {
    uint8_t *p;
    uint32_t file, last;       // its last place in the list + 1
    uint32_t noted;            // when the program asked for it last (g_notes)
    uint32_t next;             // in the segment, + 1
    uint8_t seg, state, used;
} Piece;
static struct { uint8_t *p; uint32_t fill, first, last_use; int pins, dying, needed; } g_seg[AHEAD_SEGS];

static AheadFiles g_f;
static PlatMutex g_lock;       // everything below
static PlatCond g_cond;        // a piece came, or there is something to do
static int g_on, g_nseg, g_allowed, g_fill = -1;
static uint64_t g_bytes;
static Piece *g_piece;
static uint32_t g_pieces, *g_base;       // [file]: its first piece
static uint64_t *g_end;                  // [file]: where the program's last read of it ended
static uint32_t *g_list, *g_prev, g_len, g_cap, g_own, g_saved;   // g_prev: the piece's place before that one, + 1
static uint32_t g_plan[PLAN], g_from, g_at, g_scan, g_stop, g_tail;   // counters; next in the list: g_tail
static uint32_t g_soon[SOON], g_nsoon;
static uint32_t g_notes, g_recent[LAST], g_hits = 3;   // g_hits: a bit for each of the last pieces that was planned
static int g_reading, g_waiting, g_others, g_full, g_rests;   // g_rests: the thread has nothing to read
static uint64_t g_others_end, g_reading_end;
static uint64_t g_head;                  // where the last read of the pack ended
static struct {                          // since the last report
    uint64_t reads, bytes, worst, stream, stream_worst, hit, waited, wait_ns, missed, ahead, disk_ns, opens, open_ns, open_worst, jumps, packs, seeks;
    uint32_t worst_file, stream_file;
} g_n;
static uint64_t g_all_hit, g_all_missed, g_all_ahead, g_given;

int ahead_on(void) { return g_on; }
uint64_t ahead_bytes(void) { return __atomic_load_n(&g_bytes, __ATOMIC_RELAXED); }

static uint64_t piece_off(uint32_t k) { return (uint64_t)(k - g_base[g_piece[k].file]) * PIECE; }
static uint32_t piece_len(uint32_t k) {
    const uint64_t left = g_f.size(g_piece[k].file) - piece_off(k);
    return left < PIECE ? (uint32_t)left : PIECE;
}

static uint64_t piece_place(uint32_t k) { return g_f.place(g_piece[k].file) + piece_off(k); }

// For the log: a read of the disk ended that began at t0. place: in the pack, when there is one.
static void disk_took(uint64_t t0, uint64_t place, uint64_t n) {
    plat_mutex_lock(&g_lock);
    g_n.disk_ns += plat_now_ns() - t0;
    if (g_f.place) {
        g_n.packs++, g_n.seeks += place < g_head || place - g_head > GAP;
        g_head = place + n;
    }
    plat_mutex_unlock(&g_lock);
}

// ---- memory (all holding g_lock)
static void seg_empty(int i) {
    for (uint32_t k = g_seg[i].first; k; k = g_piece[k - 1].next) g_piece[k - 1].state = ABSENT, g_piece[k - 1].p = NULL;
    g_seg[i].first = g_seg[i].fill = 0;
}

static void seg_drop(int i) {
    seg_empty(i);
    plat_high_give(g_seg[i].p, g_f.above + (uint64_t)i * AHEAD_SEG, AHEAD_SEG);
    memset(&g_seg[i], 0, sizeof g_seg[i]);
    if (g_fill == i) g_fill = -1;
    g_given++;
}

static void seg_unpin(int i) {
    if (!--g_seg[i].pins && g_seg[i].dying) seg_drop(i);
}

// A segment with room for a piece: the one being filled, a new one, or the one that was used longest ago among those with
// nothing the plan still needs. -1: all of it is needed.
static int seg_for(uint32_t len) {
    if (g_fill >= 0 && !g_seg[g_fill].dying && g_seg[g_fill].fill + len <= AHEAD_SEG) return g_fill;
    for (int i = 0; i < g_allowed; i++) {
        if (g_seg[i].p) continue;
        if (!(g_seg[i].p = plat_high_take(g_f.above + (uint64_t)i * AHEAD_SEG, AHEAD_SEG))) {   // others have it: no more than this
            g_allowed = i;
            break;
        }
        __atomic_fetch_add(&g_bytes, AHEAD_SEG, __ATOMIC_RELAXED);
        return g_fill = i;
    }
    for (int i = 0; i < g_nseg; i++) g_seg[i].needed = 0;
    for (uint32_t i = g_at - g_from < BACK ? g_from : g_at - BACK; i != g_stop; i++) {
        const Piece *p = &g_piece[g_plan[i % PLAN]];
        if (p->state == HERE && !p->used) g_seg[p->seg].needed = 1;
    }
    int best = -1;
    for (int i = 0; i < g_nseg; i++)
        if (g_seg[i].p && !g_seg[i].pins && !g_seg[i].dying && !g_seg[i].needed &&
            (best < 0 || (int32_t)(g_seg[i].last_use - g_seg[best].last_use) < 0)) best = i;
    if (best >= 0) seg_empty(best), g_fill = best;
    return best;
}

uint64_t ahead_give(uint64_t want) {
    uint64_t got = 0;
    if (!g_on) return 0;
    plat_mutex_lock(&g_lock);
    for (int i = g_nseg - 1; i >= 0 && got < want; i--) {   // (the lowest first: it joins the free memory below)
        g_allowed = i;
        if (!g_seg[i].p || g_seg[i].dying) continue;
        __atomic_fetch_sub(&g_bytes, AHEAD_SEG, __ATOMIC_RELAXED);
        if (g_seg[i].pins) g_seg[i].dying = 1;   // (goes when the copy ends)
        else seg_drop(i), got += AHEAD_SEG;
    }
    plat_mutex_unlock(&g_lock);
    return got;
}
int ahead_grow(void) {
    int ok = 0;
    if (!g_on) return 0;
    plat_mutex_lock(&g_lock);
    if (g_allowed < g_nseg && !g_seg[g_allowed].p) ok = 1, g_allowed++, g_full = 0;
    plat_cond_broadcast(&g_cond);
    plat_mutex_unlock(&g_lock);
    return ok;
}

// ---- the list and the plan (holding g_lock)
static void list_add(uint32_t k) {
    if (g_len == g_cap) return;   // (a session of 64 GiB: enough learned)
    g_prev[g_len] = k == START ? 0 : g_piece[k].last;
    g_list[g_len++] = k;
    if (k != START) g_piece[k].last = g_len;
}

// How many of the last pieces lie just before place j of the list.
static uint32_t place_fits(uint32_t j, const uint32_t *last, uint32_t n) {
    uint32_t fits = 0;
    for (uint32_t m = 0; m < n; m++)
        for (uint32_t i = j; i-- > 0 && j - i <= NEAR && g_list[i] != START;)
            if (g_list[i] == last[m]) { fits++; break; }
    return fits;
}

// The place of piece k in the list, before place `below`, where most of the last pieces come before it; of places that
// fit alike the latest.
static uint32_t place_of(uint32_t k, uint32_t below, const uint32_t *last, uint32_t n, uint32_t *place) {
    uint32_t best = 0;
    for (uint32_t j = g_piece[k].last, tries = 0; j && tries < 64; j = g_prev[j - 1]) {
        if (j - 1 >= below) continue;
        const uint32_t fits = 1 + place_fits(j - 1, last, n);
        if (fits > best) best = fits, *place = j - 1;
        tries++;
    }
    return best;
}

static void plan_extend(void) {
    for (uint32_t joins = 0; g_stop - g_at < PLAN - BACK - 1;) {
        if (g_tail < g_len && g_list[g_tail] != START) {
            g_plan[g_stop++ % PLAN] = g_list[g_tail++];
            continue;
        }
        // that session ended here: an older one that came by the same place went on. (The very last pieces may be music
        // that no other session has.)
        uint32_t last[LAST], n = 0, j = 0, fits = 0;
        for (uint32_t end = g_tail; fits < 2 && end && g_tail - end < TAIL && g_list[end - 1] != START; end--) {
            n = 0;
            for (uint32_t i = end; n < LAST && i-- > 0 && g_list[i] != START;) last[n++] = g_list[i];
            fits = place_of(last[0], end - 1, last + 1, n - 1, &j);
        }
        if (fits < 2 || joins++ == 8) break;
        g_tail = j + 1;
    }
}

static void note(uint32_t k) {   // the program asks for piece k
    Piece *p = &g_piece[k];
    if (p->noted && g_notes - p->noted < RECENT) return;
    const uint32_t here = g_len;
    p->noted = ++g_notes;
    list_add(k);
    int planned = 0;
    for (uint32_t i = g_at - g_from < BACK ? g_from : g_at - BACK; i != g_stop && !planned; i++)
        if (g_plan[i % PLAN] == k) {
            planned = 1;
            if ((int32_t)(i - g_at) >= 0) g_at = i + 1;
            if ((int32_t)(g_scan - g_at) < 0 && g_at - g_scan > BACK) g_scan = g_at - BACK;
        }
    g_hits = g_at == g_stop && !planned ? 0 : (g_hits << 1 | (uint32_t)planned) & ((1u << LAST) - 1);
    uint32_t j, n = g_notes - 1 < LAST - 1 ? g_notes - 1 : LAST - 1, last[LAST];
    for (uint32_t i = 0; i < n; i++) last[i] = g_recent[(g_notes - 2 - i) % LAST];
    const uint32_t fits = planned ? 0 : place_of(k, here, last, n, &j);
    if (fits > (uint32_t)__builtin_popcount(g_hits)) {
        g_from = g_at = g_scan = g_stop, g_tail = j + 1;
        g_hits = (1u << fits) - 1;
        g_n.jumps++;
    }
    if (g_stop - g_at < PLAN / 2) plan_extend();
    g_recent[(g_notes - 1) % LAST] = k;
    g_full = 0;
}

static void soon(uint32_t k) {
    for (uint32_t i = 0; i < g_nsoon; i++)
        if (g_soon[i] == k) return;
    if (g_nsoon == SOON) memmove(g_soon, g_soon + 1, --g_nsoon * sizeof *g_soon);
    g_soon[g_nsoon++] = k;
}

static int to_read(const Piece *p) { return p->state == ABSENT && !(p->noted && g_notes - p->noted < RECENT); }
// A plan that does not fit is not read: its reads would only be in the program's way.
static int plan_fits(void) { return __builtin_popcount(g_hits) >= 2; }

static uint32_t pick(void) {   // the piece to read now, START: none
    while (g_nsoon) {
        const uint32_t k = g_soon[0];
        memmove(g_soon, g_soon + 1, --g_nsoon * sizeof *g_soon);
        if (g_piece[k].state == ABSENT && g_end[g_piece[k].file] < piece_off(k) + piece_len(k)) return k;
    }
    for (; g_scan != g_stop && plan_fits(); g_scan++)
        if (to_read(&g_piece[g_plan[g_scan % PLAN]])) return g_plan[g_scan % PLAN];
    return START;
}

// What is read at once: piece k and, from the pack, what the plan has next and lies beside it. All of it is COMING then.
typedef struct { uint64_t from; uint32_t len, n, k[RUN_PIECES]; } Run;   // from, len: in the pack, or in k's file
static void run_of(uint32_t k, Run *r) {
    r->n = 1, r->k[0] = k, r->from = piece_off(k), r->len = piece_len(k);
    g_piece[k].state = COMING;
    if (!g_f.place) return;
    uint64_t end = piece_place(k) + r->len;
    r->from = piece_place(k) / BLOCK * BLOCK;
    for (uint32_t i = g_scan, n = 0; i != g_stop && n < 2 * RUN_PIECES && r->n < RUN_PIECES && plan_fits(); i++, n++) {
        const uint32_t q = g_plan[i % PLAN];
        const uint64_t at = piece_place(q), z = at + piece_len(q);
        if (!to_read(&g_piece[q]) || at < r->from || at > end + GAP || z > r->from + RUN) continue;
        g_piece[q].state = COMING, r->k[r->n++] = q;
        if (z > end) end = z;
    }
    r->len = (uint32_t)((end - r->from + BLOCK - 1) / BLOCK * BLOCK);
}

// ---- the program's reads
void ahead_read(uint32_t file, uint8_t *out, uint64_t off, uint64_t n) {
    const uint64_t t0 = plat_now_ns(), size = g_f.size(file), end = off + n;
    uint64_t from = off, at = off;   // [from, at): not there, still to be read
    if (!n) return;
    plat_mutex_lock(&g_lock);
    const int goes_on = off == g_end[file];
    g_end[file] = end;
    while (at < end || from < at) {
        uint32_t k = 0;
        Piece *p = NULL;
        uint64_t next = end;
        if (at < end) {
            k = g_base[file] + (uint32_t)(at / PIECE), p = &g_piece[k];
            next = (at / PIECE + 1) * PIECE < end ? (at / PIECE + 1) * PIECE : end;
            note(k);
            if (p->state == ABSENT) {
                g_n.missed++, g_all_missed++;
                at = next;
                if (at < end) continue;
            }
        }
        if (from < at) {   // what is missing up to here, in one read
            g_reading++;
            plat_mutex_unlock(&g_lock);
            const uint64_t t1 = plat_now_ns();
            g_f.read(file, out + (from - off), from, at - from);
            disk_took(t1, g_f.place ? g_f.place(file) + from : 0, at - from);
            plat_mutex_lock(&g_lock);
            g_reading_end = plat_now_ns();
            if (!--g_reading) plat_cond_broadcast(&g_cond);
            from = at;
            continue;   // (what was here before the read may be gone)
        }
        if (p->state == COMING) {
            const uint64_t w = plat_now_ns();
            g_waiting++;
            while (p->state == COMING) plat_cond_wait(&g_cond, &g_lock);
            g_waiting--;
            g_n.waited++, g_n.wait_ns += plat_now_ns() - w;
        }
        if (p->state != HERE) continue;   // (its read failed, or the memory went back)
        const int s = p->seg;
        const uint8_t *data = p->p;
        g_seg[s].pins++;
        plat_mutex_unlock(&g_lock);
        memcpy(out + (at - off), data + at % PIECE, next - at);
        plat_mutex_lock(&g_lock);
        if (next == size || next % PIECE == 0) p->used = 1;
        g_seg[s].last_use = g_notes;
        seg_unpin(s);
        g_n.hit++, g_all_hit++;
        from = at = next;
    }
    if (goes_on && end < size) {   // bit by bit: the rest of this piece, and the next one in time
        const uint32_t k = g_base[file] + (uint32_t)(end / PIECE);
        soon(k);
        if (end % PIECE >= PIECE / 2 && piece_off(k) + PIECE < size) soon(k + 1);
    }
    const uint64_t took = plat_now_ns() - t0;
    g_n.reads++, g_n.bytes += n;
    if (took > g_n.worst) g_n.worst = took, g_n.worst_file = file;
    if (goes_on && off && n < PIECE) {
        g_n.stream++;
        if (took > g_n.stream_worst) g_n.stream_worst = took, g_n.stream_file = file;
    }
    plat_cond_broadcast(&g_cond);
    plat_mutex_unlock(&g_lock);
}

void ahead_opened(uint64_t ns) {
    if (!g_on) return;
    plat_mutex_lock(&g_lock);
    g_n.opens++, g_n.open_ns += ns;
    if (ns > g_n.open_worst) g_n.open_worst = ns;
    plat_mutex_unlock(&g_lock);
}

void ahead_disk_wanted(int on) {
    if (!g_on) return;
    plat_mutex_lock(&g_lock);
    g_others += on;
    g_others_end = plat_now_ns();
    plat_mutex_unlock(&g_lock);
}

int ahead_rests(uint64_t ns) {   // the disk is free: nothing to read ahead now, and no read of the program's own for that long
    if (!g_on) return 0;
    plat_mutex_lock(&g_lock);
    const int r = g_rests && !g_reading && plat_now_ns() - g_reading_end >= ns;
    plat_mutex_unlock(&g_lock);
    return r;
}

int ahead_busy(void) {
    plat_mutex_lock(&g_lock);
    const int r = g_reading || g_waiting || g_others || (!g_rests && (int32_t)(g_scan - g_at) < (int32_t)LEAD);
    plat_mutex_unlock(&g_lock);
    return r;
}

// ---- the lists' files: a head, then the pieces in the order they were asked for
typedef struct { char magic[4]; uint32_t version, pieces, n; uint64_t image, sum; } ListHead;
#define SUM0 0xcbf29ce484222325ull
static uint64_t list_sum(uint64_t h, const uint32_t *v, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) h = (h ^ v[i]) * 0x100000001b3ull;
    return h;
}

static uint32_t *list_load(const char *path, uint32_t *n) {
    PlatFile *f = path[0] ? plat_open(path, 0) : NULL;
    ListHead h;
    uint32_t *v = NULL;
    *n = 0;
    if (!f) return NULL;
    int ok = plat_pread(f, &h, sizeof h, 0) == sizeof h && !memcmp(h.magic, "NXRO", 4) && h.version == 1 &&
             h.pieces == g_pieces && h.image == g_f.image && h.n <= 1u << 20 && (v = malloc(h.n * 4ull + 4)) &&
             plat_pread(f, v, h.n * 4ull, sizeof h) == (int64_t)(h.n * 4ull) && list_sum(SUM0, v, h.n) == h.sum;
    for (uint32_t i = 0; ok && i < h.n; i++) ok = v[i] < g_pieces || v[i] == START;
    plat_close(f);
    if (ok) *n = h.n;
    else rt_log("fs: %s is damaged or of another RomFS: ignored", path);
    return v;
}

static void lists_read(void) {
    uint32_t n[2];
    uint32_t *v[2] = {list_load(g_f.shipped, &n[0]), list_load(g_f.own, &n[1])};
    uint32_t cut = 0, len = n[1];
    if (len > SESSION_MAX)   // old sessions go, whole ones
        for (cut = len - SESSION_MAX / 2; cut < len && v[1][cut] != START;) cut++;
    g_cap = n[0] + (len - cut) + SESSION_MAX;
    g_list = malloc(g_cap * 4ull), g_prev = malloc(g_cap * 4ull);
    for (int k = 0; k < 2; k++) {
        if (k) g_own = g_len;
        for (uint32_t i = k ? cut : 0; i < n[k]; i++) list_add(v[k][i]);
        free(v[k]);
    }
    g_saved = cut ? g_own : g_len;
    rt_log("fs: the order of files: %u pieces of 1 MiB at most from the package, %u from this console (%s)", n[0], len - cut,
           g_f.own[0] ? g_f.own : "not kept");
}

static void list_save(void) {   // without the lock: only this thread writes, and places below g_len never change
    static uint64_t sum;
    static uint32_t summed;
    if (!sum) sum = SUM0, summed = g_own;
    plat_mutex_lock(&g_lock);
    const uint32_t len = g_len;
    plat_mutex_unlock(&g_lock);
    PlatFile *f = g_f.own[0] && len != g_saved ? plat_open(g_f.own, 1) : NULL;
    if (!f) return;
    sum = list_sum(sum, g_list + summed, len - summed), summed = len;
    const ListHead h = {{'N', 'X', 'R', 'O'}, 1, g_pieces, len - g_own, g_f.image, sum};
    const int64_t n = (int64_t)(len - g_saved) * 4;
    if (plat_pwrite(f, g_list + g_saved, (uint64_t)n, sizeof h + (g_saved - g_own) * 4ull) == n &&
        plat_pwrite(f, &h, sizeof h, 0) == sizeof h) g_saved = len;
    plat_close(f);
}

// ---- the thread
static void report(void) {
    char open[128] = "", stream[256] = "";
    plat_mutex_lock(&g_lock);
    __typeof__(g_n) s = g_n;
    memset(&g_n, 0, sizeof g_n);
    uint32_t planned = g_stop - g_at, unread = 0;
    for (uint32_t i = 0; i < g_pieces; i++) unread += g_piece[i].state == HERE && !g_piece[i].used ? piece_len(i) >> 10 : 0;
    plat_mutex_unlock(&g_lock);
    if (!s.reads && !s.ahead) return;
    if (s.opens) snprintf(open, sizeof open, "; %llu files opened in %.0f ms (at most %.0f)", (unsigned long long)s.opens,
                          s.open_ns / 1e6, s.open_worst / 1e6);
    if (s.packs) snprintf(open, sizeof open, " in %llu reads of the pack, %llu of them not where the last one ended",
                          (unsigned long long)s.packs, (unsigned long long)s.seeks);
    if (s.stream) snprintf(stream, sizeof stream, "; %llu of files read bit by bit, the longest %.1f ms (%s)",
                           (unsigned long long)s.stream, s.stream_worst / 1e6, g_f.name(s.stream_file));
    rt_log("files: %llu reads, %.1f MiB, the longest %.1f ms%s%s%s%s | %llu pieces from memory, %llu of them waited for (%.0f ms), "
           "%llu from the disk | %.1f MiB read ahead, the disk busy for %.0f ms%s | %.1f of %llu MiB not used yet, %u pieces planned, %llu new plans",
           (unsigned long long)s.reads, s.bytes / 1048576.0, s.worst / 1e6, s.reads ? " (" : "",
           s.reads ? g_f.name(s.worst_file) : "", s.reads ? ")" : "", stream, (unsigned long long)s.hit,
           (unsigned long long)s.waited, s.wait_ns / 1e6, (unsigned long long)s.missed, s.ahead / 1048576.0, s.disk_ns / 1e6, open,
           unread / 1024.0, (unsigned long long)(ahead_bytes() >> 20), planned, (unsigned long long)s.jumps);
}

static void ahead_thread(void *arg) {
    (void)arg;
    plat_thread_name("romfs-ahead");
    uint64_t saved = plat_now_ns(), reported = saved;
    plat_mutex_lock(&g_lock);
    for (;;) {
        const uint64_t now = plat_now_ns();
        if (now - reported >= REPORT_EVERY) {
            plat_mutex_unlock(&g_lock);
            report();
            plat_mutex_lock(&g_lock);
            reported = now;
            continue;
        }
        if (g_reading || g_others || now - g_others_end < OTHERS_QUIET) {
            plat_cond_wait_until(&g_cond, &g_lock, now + (g_reading ? 1000000000ull : OTHERS_QUIET));
            continue;
        }
        static Run r;
        const uint32_t k = g_full && !g_nsoon ? START : pick();
        if (k != START) run_of(k, &r);
        const int s = k == START ? -1 : seg_for(r.len);
        g_rests = s < 0;
        if (s < 0) {
            for (uint32_t i = 0; k != START && i < r.n; i++) g_piece[r.k[i]].state = ABSENT;
            g_full = k != START;   // (until the program has used something)
            if (now - saved >= SAVE_EVERY && g_len != g_saved) {
                plat_mutex_unlock(&g_lock);
                list_save();
                plat_mutex_lock(&g_lock);
                saved = now;
                continue;
            }
            plat_cond_wait_until(&g_cond, &g_lock, now + 1000000000ull);
            continue;
        }
        uint8_t *to = g_seg[s].p + g_seg[s].fill;
        for (uint32_t i = 0; i < r.n; i++) {
            Piece *p = &g_piece[r.k[i]];
            p->p = g_f.place ? to + (piece_place(r.k[i]) - r.from) : to, p->seg = (uint8_t)s, p->used = 0;
            p->next = g_seg[s].first, g_seg[s].first = r.k[i] + 1;
        }
        g_seg[s].fill += (r.len + 63) & ~63u, g_seg[s].last_use = g_notes, g_seg[s].pins++;
        plat_mutex_unlock(&g_lock);
        const uint64_t t0 = plat_now_ns();
        const int ok = g_f.place ? g_f.pack(to, r.from, r.len) : g_f.try_read(g_piece[k].file, to, r.from, r.len);
        disk_took(t0, r.from, r.len);
        plat_mutex_lock(&g_lock);
        // Without use they go from the segment's list, whose first they still are, the last one first (only this thread
        // adds): a piece is put into one again when it is read again, and twice in a list makes that a ring.
        for (uint32_t i = r.n; i-- > 0;) {
            Piece *p = &g_piece[r.k[i]];
            if (ok && !g_seg[s].dying) p->state = HERE;
            else p->state = ABSENT, p->p = NULL, g_seg[s].first = p->next;
            if (!ok) p->noted = g_notes ? g_notes : 1;   // not again right away
        }
        g_n.ahead += r.len, g_all_ahead += r.len;
        seg_unpin(s);
        if (g_waiting) plat_cond_broadcast(&g_cond);
    }
}

void ahead_text(char *buf, size_t n) {
    plat_mutex_lock(&g_lock);
    snprintf(buf, n, "RomFS read ahead: %llu MiB held, %llu of %llu pieces from it, %.0f MiB read, %llu segments given back",
             (unsigned long long)(ahead_bytes() >> 20), (unsigned long long)g_all_hit,
             (unsigned long long)(g_all_hit + g_all_missed), g_all_ahead / 1048576.0, (unsigned long long)g_given);
    plat_mutex_unlock(&g_lock);
}

void ahead_start(const AheadFiles *files, int segments) {
    g_f = *files;
    g_base = malloc((g_f.files + 1ull) * sizeof *g_base), g_end = calloc(g_f.files + 1ull, sizeof *g_end);
    for (uint32_t i = 0; i < g_f.files; i++) g_base[i] = g_pieces, g_pieces += (uint32_t)((g_f.size(i) + PIECE - 1) / PIECE);
    g_piece = calloc(g_pieces + 1ull, sizeof *g_piece);
    for (uint32_t i = 0; i < g_f.files; i++)
        for (uint32_t k = g_base[i]; k < (i + 1 < g_f.files ? g_base[i + 1] : g_pieces); k++) g_piece[k].file = i;
    plat_mutex_init(&g_lock);
    plat_cond_init(&g_cond);
    g_nseg = g_allowed = segments < AHEAD_SEGS ? segments : AHEAD_SEGS;
    lists_read();
    // until the program has read something: as the last session began
    for (g_tail = g_len; g_tail && g_list[g_tail - 1] == START;) g_tail--;
    while (g_tail && g_list[g_tail - 1] != START) g_tail--;
    list_add(START);
    plan_extend();
    g_on = plat_thread_start(ahead_thread, NULL, "romfs-ahead", 256u << 10) != NULL;
}
