// The game's button pictures as PS4 buttons: buttons.bin (nx2jaguar/buttons, which tells its format), made on the
// player's PC from their own copy of the game, says which files of the RomFS show buttons, and what they become: parts
// of the file, and data of its own between them. While fs.c loads the RomFS it gets these files in place of the old
// ones. Nothing on the disk changes, and the game reads what it reads anyway.
// fs.c compares each file before the game gets a changed one: with other game data the game keeps its own pictures.
//
// Setting button_icons (settings.h, quick menu "Button icons"): ps4 (default) | switch. FF_BUTTONS: another buttons.bin.
#include <stdlib.h>
#include <string.h>

#include "ff_cfg.h"
#include "platform.h"
#include "rt.h"
#include "services_host.h"

typedef struct { char magic[4]; uint32_t version, files, pieces, names, zero; } Head;
// when: 0 always, 1 Cross confirms, 2 Circle; TIED: only if the last file without that mark is changed too
typedef struct { uint64_t old, sum, size; uint32_t when, name, first, count; } File;
typedef struct { uint64_t at; uint32_t size, kind; } Piece;   // kind: 1 the old file
#define TIED 4u
_Static_assert(sizeof(Head) == 24 && sizeof(File) == 40 && sizeof(Piece) == 16, "as nx2jaguar/buttons writes them");

static const char *buttons_path(void) {
    const char *path = plat_getenv("FF_BUTTONS");
#ifdef FF_PS4
    return path && *path ? path : "/app0/buttons.bin";
#else
    return path && *path ? path : "";
#endif
}

int buttons_there(void) {   // for the quick menu, which asks for every frame
    static int known;
    int k = __atomic_load_n(&known, __ATOMIC_RELAXED);
    if (!k) {
        const char *path = buttons_path();
        __atomic_store_n(&known, k = *path && plat_exists(path) == 1 ? 2 : 1, __ATOMIC_RELAXED);
    }
    return k == 2;
}

// Why buttons.bin (n bytes at d) does not hold together, or NULL
static const char *damaged(const uint8_t *d, uint64_t n) {
    Head h;
    if (n < sizeof h) return "cut off";
    memcpy(&h, d, sizeof h);
    if (memcmp(h.magic, "NXRB", 4) || h.version != 1) return "not a file of buttons for this version";
    const uint64_t names = sizeof h + h.files * (uint64_t)sizeof(File) + h.pieces * (uint64_t)sizeof(Piece);
    if (names > n || h.names > n - names || !h.names || d[names + h.names - 1]) return "cut off";
    const File *f = (const File *)(d + sizeof h);
    const Piece *p = (const Piece *)(f + h.files);
    for (uint32_t i = 0; i < h.files; i++) {
        if (f[i].name >= h.names || f[i].first > h.pieces || f[i].count > h.pieces - f[i].first || !f[i].count) return "damaged";
        uint64_t size = 0;
        for (uint32_t k = f[i].first; k < f[i].first + f[i].count; size += p[k++].size) {
            const uint64_t room = p[k].kind ? f[i].old : n;
            if (!p[k].size || p[k].at > room || p[k].size > room - p[k].at) return "damaged";
        }
        if (size != f[i].size || size < f[i].old) return "damaged";
    }
    return NULL;
}

void buttons_serve(void) {
    const char *want = ff_cfg("button_icons", "ps4"), *path = buttons_path();
    if (!buttons_there()) return;
    if (!strcmp(want, "switch") || !strcmp(want, "off")) {
        rt_log("buttons: the game's own pictures (button_icons=%s)", want);
        return;
    }
    const uint64_t t0 = plat_now_ns();
    PlatFile *in = plat_open(path, 0);
    const int64_t n = in ? plat_file_size(in) : 0;
    uint8_t *d = n > 0 && n < 64 << 20 ? malloc((size_t)n) : NULL;   // (kept: the game reads from it)
    const char *why = !d || plat_pread(in, d, (uint64_t)n, 0) != n ? "cannot be read" : damaged(d, (uint64_t)n);
    if (in) plat_close(in);
    if (why) {
        rt_log("buttons: %s: %s; the game's own pictures stay", path, why);
        free(d);
        return;
    }
    const Head *h = (const Head *)d;
    const File *file = (const File *)(h + 1);
    const Piece *piece = (const Piece *)(file + h->files);
    const char *names = (const char *)(piece + h->pieces);
    const int circle = host_input_confirm_is_circle() == 1;
    int served = 0, other = 0, untied = 0;   // untied: the last file without the mark was changed
    for (uint32_t i = 0; i < h->files; i++) {
        const File *f = &file[i];
        const uint32_t when = f->when & ~TIED, tied = f->when & TIED;
        if (when && when != (circle ? 2u : 1u)) continue;
        RomPiece *p = malloc(f->count * sizeof *p);
        for (uint32_t k = 0; p && k < f->count; k++) {
            const Piece *q = &piece[f->first + k];
            p[k] = (RomPiece){q->kind ? NULL : d + q->at, q->kind ? q->at : 0, q->size};
        }
        const int done = p && (!tied || untied) &&
                         fs_rom_replace(names + f->name, f->old, f->sum, p, f->count, f->size, tied != 0);
        if (!tied) untied = done;
        if (done) served++;
        else if (!other++) rt_log("buttons: the RomFS has no %s of %llu bytes", names + f->name, (unsigned long long)f->old);
        free(p);
    }
    if (!served) free(d);
    rt_log("buttons: PS4 buttons in %d files of the RomFS, %s confirms (%s, %.0f KiB, %.0f ms)%s", served,
           circle ? "Circle" : "Cross", path, n / 1024.0, (plat_now_ns() - t0) / 1e6,
           other ? "; not in all of them: they are of another version of the game" : "");
}
