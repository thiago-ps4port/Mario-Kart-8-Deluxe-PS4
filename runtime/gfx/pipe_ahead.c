// See pipe_ahead.h. The file (little endian, made by nx2j):
//   "FFAHEAD1", u32 version 1 or 2, groups G, shaders S, links L, states T, records R, state size, 0
//   G x {u64 offset in the container (NX_STREAM_FILE), u32 bytes, u32 first link}, by offset   (a shader group: one
//     compressed chunk)
//   L x u32 shader                                                               (the shaders of the groups)
//   S x {u8 pack key[32], u8 code hash[32]}, by code hash
//   R x {u32 vertex (or compute) shader, u32 fragment shader or ~0, u32 state or ~0 (compute), u32 class}
//   T x state
// Version 2 goes by files: G x {u64 hash of the path in the RomFS (path_hash), u32 0, u32 first link}, by hash; its links
// are records. What only one mode draws has a group of its own, of the path with ":docked" or ":handheld" behind it. A
// group may also be a pipeline's, by the hash of its recipe: what the game may draw in its place a moment later, when it
// changes an option of the material (something is captured, a scene begins).
// A record is announced once the game has read a group with each of its shaders, or a file that links to it. The newest
// announcement goes first within a class: what a battle has just loaded comes before what is left from the boot.
#include <stdlib.h>
#include <string.h>

#include "gfx.h"
#include "gfx_platform.h"
#include "host.h"
#include "pipe_ahead.h"
#include "../ff_cfg.h"
#include "../profile.h"

#define NONE 0xffffffffu
#define CLASSES ((uint32_t)AHEAD_ALL)
typedef struct { uint64_t off; uint32_t len, link; } Group;
typedef struct { uint8_t key[32], code[32]; } Shader;
typedef struct { uint32_t vs, fs, state, cls; } Rec;
enum { R_IDLE, R_TAKEN, R_WAITS };        // R_WAITS + its class
enum { BY_TABLE, BY_PROGRAM, BY_DRAW };   // announce

static PlatMutex m = PLAT_MUTEX_INIT;
static int ready;                         // 0 not tried, 1 there, -1 none (set last)
static uint8_t *file;
static uint32_t ng, ns, nl, nt, nr, state_bytes;
static int by_file;                       // version 2
static const Group *groups;
static const uint32_t *links;
static const Shader *shaders;
static const Rec *recs;
static const uint8_t *states;
static uint8_t *group_read, *shader_there, *rec_state, *rec_own;
static uint32_t *uses_at, *uses;          // the records of shader i: uses[uses_at[i] .. uses_at[i + 1])
static uint32_t *stack[AHEAD_ALL], depth[AHEAD_ALL], room[AHEAD_ALL];
static uint32_t n_read, n_announced, n_taken, n_waiting, waiting[AHEAD_ALL];   // waiting: by class

static int table_ok(uint64_t size) {
    uint32_t h[8];
    if (size < 40 || memcmp(file, "FFAHEAD1", 8)) return 0;
    memcpy(h, file + 8, sizeof h);
    ng = h[1], ns = h[2], nl = h[3], nt = h[4], nr = h[5], state_bytes = h[6];
    by_file = h[0] == 2;
    if ((h[0] != 1 && !by_file) || !state_bytes || state_bytes % 8 || state_bytes > 65536 || ng > 1u << 20 || ns > 1u << 20 || nl > 1u << 24 || nt > 1u << 16 || nr > 1u << 20)
        return 0;
    uint64_t at = 40;
    groups = (const Group *)(file + at), at += (uint64_t)ng * sizeof(Group);
    links = (const uint32_t *)(file + at), at += (uint64_t)nl * 4;
    at = (at + 7) & ~7ull;
    shaders = (const Shader *)(file + at), at += (uint64_t)ns * sizeof(Shader);
    recs = (const Rec *)(file + at), at += (uint64_t)nr * sizeof(Rec);
    states = file + at, at += (uint64_t)nt * state_bytes;
    if (at != size) return 0;
    for (uint32_t i = 0; i < ng; i++)
        if (groups[i].link > nl || (i && (groups[i].off < groups[i - 1].off || groups[i].link < groups[i - 1].link))) return 0;
    for (uint32_t i = 0; i < nl; i++) if (links[i] >= (by_file ? nr : ns)) return 0;
    for (uint32_t i = 0; i < nr; i++)
        if (recs[i].vs >= ns || (recs[i].fs != NONE && recs[i].fs >= ns) || (recs[i].state != NONE && recs[i].state >= nt)) return 0;
    return 1;
}

static void table_load(void) {
    const char *path = plat_getenv("FF_PIPELINE_AHEAD");
#ifdef FF_PS4
    if (!path) path = "/app0/pipelines.nxa";
#endif
    PlatFile *f = path && *path && strcmp(path, "0") ? plat_open(path, 0) : NULL;
    int64_t size = f ? plat_file_size(f) : 0;
    int ok = 0;
    if (f && size > 0 && size < 64 << 20 && (file = plat_alloc_pages((uint64_t)size))) {   // (not of the heap)
        ok = plat_pread(f, file, (uint64_t)size, 0) == size && table_ok((uint64_t)size);
        if (!ok) rt_log("ahead: %s is not a table this version reads: not used", path);
    }
    if (f) plat_close(f);
    if (ok) {
        group_read = calloc(ng + 1, 1), shader_there = calloc(ns + 1, 1), rec_state = calloc(nr + 1, 1), rec_own = calloc(nr + 1, 1);
        uses_at = calloc((size_t)ns + 2, 4), uses = malloc(((size_t)nr * 2 + 1) * 4);
        ok = group_read && shader_there && rec_state && rec_own && uses_at && uses;
    }
    if (!ok) {
        ng = ns = nr = 0;
        __atomic_store_n(&ready, -1, __ATOMIC_RELEASE);
        return;
    }
    // counts at i + 2, summed to starts at i + 1, which become the ends while filling
    for (uint32_t i = 0; i < nr; i++) {
        uses_at[recs[i].vs + 2]++;
        if (recs[i].fs != NONE && recs[i].fs != recs[i].vs) uses_at[recs[i].fs + 2]++;
    }
    for (uint32_t i = 2; i < ns + 2; i++) uses_at[i] += uses_at[i - 1];
    for (uint32_t i = 0; i < nr; i++) {
        uses[uses_at[recs[i].vs + 1]++] = i;
        if (recs[i].fs != NONE && recs[i].fs != recs[i].vs) uses[uses_at[recs[i].fs + 1]++] = i;
    }
    if (by_file) rt_log("ahead: %s: %u pipelines of %u shaders, in %u groups", path, nr, ns, ng);
    else rt_log("ahead: %s: %u pipelines of %u shaders, by the %u shader groups of the container %s", path, nr, ns, ng,
           NX_STREAM_FILE[0] ? NX_STREAM_FILE : "(none is named: only by the programs the game makes)");
    __atomic_store_n(&ready, 1, __ATOMIC_RELEASE);
}

static int there(void) {   // the first caller reads it (the game's first read of the container, before there is a device)
    int r = __atomic_load_n(&ready, __ATOMIC_ACQUIRE);
    if (r) return r > 0;
    plat_mutex_lock(&m);
    if (!ready) table_load();
    r = ready;
    plat_mutex_unlock(&m);
    return r > 0;
}
int ahead_init(uint32_t state_size) {
    if (!there()) return 0;
    if (state_bytes == state_size) return 1 + by_file;
    rt_log("ahead: the table's pipeline states have %u bytes, this version's %u: not used", state_bytes, state_size);
    __atomic_store_n(&ready, -1, __ATOMIC_RELEASE);
    return 0;
}

// ---- under m
static void push(uint32_t r, uint32_t cls) {
    if (depth[cls] == room[cls]) {
        uint32_t cap = room[cls] ? room[cls] * 2 : 256;
        uint32_t *v = realloc(stack[cls], cap * sizeof *v);
        if (!v) return;
        stack[cls] = v, room[cls] = cap;
    }
    stack[cls][depth[cls]++] = r;
}
// BY_PROGRAM: the game has created a program of it, it draws any moment. BY_DRAW: it may draw it one day.
static void announce(uint32_t r, int how) {
    uint32_t c = how == BY_PROGRAM || rec_own[r] ? 0 : how == BY_DRAW || recs[r].cls >= CLASSES ? CLASSES - 1 : recs[r].cls;
    if (rec_state[r] == R_TAKEN || (rec_state[r] >= R_WAITS && c && c >= rec_state[r] - R_WAITS)) return;
    if (rec_state[r] == R_IDLE) n_announced++, n_waiting++;
    else waiting[rec_state[r] - R_WAITS]--;
    waiting[c]++;
    rec_state[r] = (uint8_t)(R_WAITS + c);
    push(r, c);   // (pushed twice: taken once)
}
static void shader_mark(uint32_t s, int made) {
    if (shader_there[s] && !made) return;
    shader_there[s] = 1;
    for (uint32_t i = uses_at[s]; i < uses_at[s + 1]; i++) {
        const Rec *r = &recs[uses[i]];
        uint32_t other = r->vs == s ? r->fs : r->vs;
        if (other == NONE || shader_there[other]) announce(uses[i], made ? BY_PROGRAM : BY_TABLE);
    }
}
static void group_mark(uint32_t g, int how) {
    if (group_read[g] && !by_file) return;   // (what a file brought may have been dropped since)
    n_read += !group_read[g] && how == BY_TABLE;
    group_read[g] = 1;
    uint32_t end = g + 1 < ng ? groups[g + 1].link : nl;
    // (a file's records are taken in its order, last pushed first: so their shaders lie in the pack, one after another)
    if (by_file) for (uint32_t i = end; i-- > groups[g].link;) announce(links[i], how);
    else for (uint32_t i = groups[g].link; i < end; i++) shader_mark(links[i], 0);
}

static uint64_t path_hash(uint64_t h, const char *p) {   // (shaders/ahead.py)
    while (*p) h = (h ^ (uint8_t)*p++) * 0x100000001b3ull;
    return h;
}
static void hash_mark(uint64_t h, int how) {
    uint32_t lo = 0, hi = ng;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (groups[mid].off < h) lo = mid + 1;
        else hi = mid;
    }
    if (lo == ng || groups[lo].off != h) return;
    plat_mutex_lock(&m);
    group_mark(lo, how);
    plat_mutex_unlock(&m);
}
static void both_mark(uint64_t h, int how) {
    hash_mark(h, how);
    hash_mark(path_hash(h, ff_handheld() ? ":handheld" : ":docked"), how);
}
void ahead_rom_file(const char *path) {
    if (there() && by_file) both_mark(path_hash(0xcbf29ce484222325ull, path), BY_TABLE);
}
void ahead_drawn(uint64_t recipe) {
    if (__atomic_load_n(&ready, __ATOMIC_ACQUIRE) > 0 && by_file) both_mark(recipe, BY_DRAW);
}

void ahead_rom_read(uint64_t off, uint64_t n) {
    if (!n || !there() || by_file) return;
    uint32_t lo = 0, hi = ng;   // the first group that ends after off
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (groups[mid].off + groups[mid].len <= off) lo = mid + 1;
        else hi = mid;
    }
    for (uint32_t g = lo; g < ng && groups[g].off < off + n; g++) {
        if (__atomic_load_n(&group_read[g], __ATOMIC_RELAXED)) continue;
        plat_mutex_lock(&m);
        group_mark(g, BY_TABLE);
        plat_mutex_unlock(&m);
    }
}

int ahead_program(const uint8_t code[32], uint8_t key[32]) {
    if (__atomic_load_n(&ready, __ATOMIC_ACQUIRE) <= 0 || by_file) return 0;
    uint32_t lo = 0, hi = ns;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (memcmp(shaders[mid].code, code, 32) < 0) lo = mid + 1;
        else hi = mid;
    }
    if (lo == ns || memcmp(shaders[lo].code, code, 32)) return 0;
    memcpy(key, shaders[lo].key, 32);
    plat_mutex_lock(&m);
    for (; lo < ns && !memcmp(shaders[lo].code, code, 32); lo++) shader_mark(lo, 1);   // (one code, other answers)
    plat_mutex_unlock(&m);
    return 1;
}

static AheadPipe rec_pipe(uint32_t i) {
    const Rec *r = &recs[i];
    return (AheadPipe){shaders[r->vs].key, r->fs == NONE ? NULL : shaders[r->fs].key,
                       r->state == NONE ? NULL : states + (uint64_t)r->state * state_bytes, i};
}
static uint32_t pipe_slot(const AheadPipe *p) {   // (the keys are hashes)
    uint32_t v, f = 0;
    memcpy(&v, p->vs, 4);
    if (p->fs) memcpy(&f, p->fs, 4);
    return v ^ f * 31;
}
static int same(const uint8_t *a, const uint8_t *b, size_t n) { return a == b || (a && b && !memcmp(a, b, n)); }
void ahead_own(const AheadPipe *p, uint32_t n, uint8_t *there) {
    if (__atomic_load_n(&ready, __ATOMIC_ACQUIRE) <= 0) return;
    uint32_t mask = 1023;
    while (mask < 2 * nr) mask = mask * 2 + 1;
    uint32_t *slot = calloc(mask + 1ull, sizeof *slot);   // records + 1
    if (!slot) return;
    for (uint32_t i = 0; i < nr; i++) {
        const AheadPipe r = rec_pipe(i);
        uint32_t s = pipe_slot(&r) & mask;
        while (slot[s]) s = (s + 1) & mask;
        slot[s] = i + 1;
    }
    plat_mutex_lock(&m);
    for (uint32_t k = 0; k < n; k++)
        for (uint32_t s = pipe_slot(&p[k]) & mask; slot[s] && !there[k]; s = (s + 1) & mask) {
            const uint32_t i = slot[s] - 1;
            const AheadPipe r = rec_pipe(i);
            if (!same(r.vs, p[k].vs, 32) || !same(r.fs, p[k].fs, 32) || !same(r.state, p[k].state, state_bytes)) continue;
            there[k] = rec_own[i] = 1;
            if (rec_state[i] >= R_WAITS) announce(i, BY_TABLE);
        }
    plat_mutex_unlock(&m);
    free(slot);
}

int ahead_next(AheadPipe *p, int upto) {
    if (__atomic_load_n(&ready, __ATOMIC_ACQUIRE) <= 0 || !__atomic_load_n(&n_waiting, __ATOMIC_RELAXED)) return 0;
    int got = 0;
    plat_mutex_lock(&m);
    for (uint32_t c = 0; c < (uint32_t)upto && !got; c++)
        while (depth[c] && !got) {
            uint32_t i = stack[c][--depth[c]];
            if (rec_state[i] != R_WAITS + c) continue;
            rec_state[i] = R_TAKEN;
            n_waiting--, waiting[c]--;
            n_taken++;
            *p = rec_pipe(i);
            got = 1;
        }
    plat_mutex_unlock(&m);
    return got;
}

int ahead_waits(int upto) {
    plat_mutex_lock(&m);
    uint32_t n = 0;
    for (int c = 0; c < upto; c++) n += waiting[c];
    plat_mutex_unlock(&m);
    return n != 0;
}
void ahead_dropped(uint32_t id) {
    plat_mutex_lock(&m);
    if (id < nr && rec_state[id] == R_TAKEN) rec_state[id] = R_IDLE;
    plat_mutex_unlock(&m);
}

void ahead_stats(uint32_t v[6]) {
    v[0] = ng, v[1] = n_read, v[2] = nr, v[3] = n_announced, v[4] = n_taken, v[5] = n_waiting;
}
