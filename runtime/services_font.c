// pl:u, the six fonts the system shares with programs. The console's own are Nintendo's and are not here: each comes
// from a file of the player's, else from Lato (gfx/fonts, SIL Open Font License), which has Latin, Greek and Cyrillic
// letters.
//
// Files: <user folder>/fonts, or the folder NX2J_FONTS names; per font one of the names below with .bfttf, .ttf or
// .otf. A BFTTF is what the console's font titles hold: big-endian words XORed with a key, first a magic number that
// tells the key, then the font's size, then the font (nn::fontll::ScalableFontEngineHelper::Decode of SDK 7.3.2).
//
// The shared memory is laid out as the console's: 0x1100000 bytes, for each font the magic number of a font that is
// decoded, its size, and the font itself, to which the offset a program asks for points. The SDK's text engine takes
// the plain font there, or the eight bytes before it as a decoded BFTTF.
#include <stdio.h>
#include <string.h>

#include "services.h"

#define FONT_SHM_SIZE 0x1100000ull
#define BFTTF_MAGIC 0x7f9a0218u             // the first word, decoded
#define BFTTF_DECODED 0x18029a7fu           // the first word (little endian) of one that is decoded
#define BFTTF_KEY 0x49621806u               // the key the size keeps then
#define HEADER 8u
enum { FONTS = 6 };

static const uint8_t lato[] = {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wpragmas"
#pragma clang diagnostic ignored "-Wunknown-warning-option"
#pragma clang diagnostic ignored "-Wc23-extensions"
#embed "gfx/fonts/Lato-Regular.ttf"
#pragma clang diagnostic pop
};

// In the order of nn::pl::SharedFontType: our name and the one the font has in the console's own font title.
static const char *const font_names[FONTS][2] = {
    {"standard", "nintendo_udsg-r_std_003"},
    {"chinese-simplified", "nintendo_udsg-r_org_zh-cn_003"},
    {"chinese-simplified-extension", "nintendo_udsg-r_ext_zh-cn_003"},
    {"chinese-traditional", "nintendo_udjxh-db_zh-tw_003"},
    {"korean", "nintendo_udsg-r_ko_003"},
    {"nintendo-extension", "nintendo_ext_003"},
};
static struct Font {
    char path[1024];          // "": Lato
    uint32_t offset, size;    // of the font itself in the shared memory
} fonts[FONTS];

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static int is_sfnt(uint32_t tag) {   // TrueType, "OTTO", "true"
    return tag == 0x00010000 || tag == 0x4F54544F || tag == 0x74727565;
}

// The size of the font in a file and where it begins there; 0 if the file has none.
static uint32_t font_in(const char *path, uint64_t *at, uint32_t *key) {
    uint8_t h[12];
    PlatFile *f = plat_open(path, 0);
    if (!f) return 0;
    int64_t len = plat_file_size(f);
    int ok = len > 12 && len <= (int64_t)FONT_SHM_SIZE && plat_pread(f, h, sizeof h, 0) == (int64_t)sizeof h;
    plat_close(f);
    if (!ok) return 0;
    *at = 0, *key = 0;
    if (is_sfnt(be32(h))) return (uint32_t)len;
    *at = HEADER, *key = be32(h) ^ BFTTF_MAGIC;
    uint32_t size = be32(h + 4) ^ *key;
    return is_sfnt(be32(h + 8) ^ *key) && size <= len - HEADER ? size : 0;
}

static void find_file(int type, const char *folder) {
    static const char *const endings[] = {"bfttf", "ttf", "otf"};
    struct Font *f = &fonts[type];
    for (int n = 0; n < 2; n++)
        for (int e = 0; e < 3; e++) {
            uint64_t at;
            uint32_t key;
            snprintf(f->path, sizeof f->path, "%s/%s.%s", folder, font_names[type][n], endings[e]);
            if (plat_exists(f->path) != 1) continue;
            f->size = font_in(f->path, &at, &key);
            if (f->size) return;
            rt_log("pl: %s is not a TrueType or OpenType font or a BFTTF of up to 17 MiB", f->path);
        }
    f->path[0] = 0;
}

static void lay_out(void) {
    const char *own = plat_getenv("FF_FONTS");
    uint64_t files = 0;             // the room six files take; the console's own six leave none for Lato
    for (int i = 0; i < FONTS; i++) {
        find_file(i, own && *own ? own : RT_USER_DIR "/fonts");
        files += fonts[i].path[0] ? (HEADER + fonts[i].size + 15) & ~15u : FONT_SHM_SIZE + 1;
    }
    // Else Lato is there once for all fonts without a file, and its place is kept free.
    uint32_t at = 0, lato_at = 0, lato_room = files <= FONT_SHM_SIZE ? 0 : HEADER + (uint32_t)sizeof lato + 15;
    for (int i = 0; i < FONTS; i++) {
        struct Font *f = &fonts[i];
        int64_t room = (int64_t)FONT_SHM_SIZE - at - (lato_at ? 0 : lato_room);
        if (f->path[0] && HEADER + (int64_t)f->size > room) {
            rt_log("pl: no room for %s after the other fonts", f->path);
            f->path[0] = 0;
        }
        if (!f->path[0]) f->size = sizeof lato;
        if (f->path[0] || !lato_at) {
            f->offset = at + HEADER;
            at = (f->offset + f->size + 15) & ~15u;
            if (!f->path[0]) lato_at = f->offset;
        } else f->offset = lato_at;
        rt_log("pl: shared font %d (%s): %u bytes at %#x from %s", i, font_names[i][0], f->size, f->offset,
               f->path[0] ? f->path : "Lato");
    }
}

// Writes the shared memory's contents; the map is zeroed.
static void fill(uint8_t *to) {
    for (int i = 0; i < FONTS; i++) {
        const struct Font *f = &fonts[i];
        uint8_t *p = to + f->offset;
        uint32_t head[2] = {BFTTF_DECODED, __builtin_bswap32(f->size ^ BFTTF_KEY)};
        memcpy(p - HEADER, head, HEADER);
        if (!f->path[0]) {
            memcpy(p, lato, sizeof lato);
            continue;
        }
        uint64_t at;
        uint32_t key;
        if (font_in(f->path, &at, &key) != f->size) rt_fatal("pl: %s has changed while the program runs", f->path);
        PlatFile *file = plat_open(f->path, 0);
        int64_t got = file ? plat_pread(file, p, f->size, at) : -1;
        if (file) plat_close(file);
        if (got != (int64_t)f->size) rt_fatal("pl: cannot read %s", f->path);
        for (uint32_t k = 0; key && k < f->size; k++) p[k] ^= (uint8_t)(key >> (24 - 8 * (k & 3)));
    }
}

static RtShmem g_font_shm = {.size = FONT_SHM_SIZE, .name = "shared fonts", .fill = fill};

// The order in which a language's text looks a letter up in the fonts.
static const uint8_t *priority(uint64_t language) {
    static const uint8_t usual[FONTS] = {0, 1, 2, 3, 4, 5}, chinese[FONTS] = {1, 2, 0, 3, 4, 5},
                         taiwan[FONTS] = {3, 0, 1, 2, 4, 5}, korean[FONTS] = {4, 0, 1, 2, 3, 5};
    if (language == svc_language_code("zh-CN") || language == svc_language_code("zh-Hans")) return chinese;
    if (language == svc_language_code("zh-TW") || language == svc_language_code("zh-Hant")) return taiwan;
    return language == svc_language_code("ko") ? korean : usual;
}

static uint32_t font_type(const IpcRequest *rq) {
    uint32_t t = ipc_u32(rq, 0);
    if (t >= FONTS) rt_fatal("pl: there is no shared font %u", t);
    return t;
}

static void pl_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: font_type(rq); return;                              // RequestLoad(u32 type)
    case 1: font_type(rq), ipc_out_u32(rs, 1); return;          // GetLoadState: 1 loaded
    case 2: ipc_out_u32(rs, fonts[font_type(rq)].size); return;
    case 3: ipc_out_u32(rs, fonts[font_type(rq)].offset); return;   // GetSharedMemoryAddressOffset
    case 4: ipc_out_copy(rs, kern_shmem_new(&g_font_shm)); return;  // GetSharedMemoryNativeHandle
    case 5: case 6: {   // GetSharedFontInOrderOfPriority(ForSystem)(language code; u32 types[], offsets[], sizes[])
        const uint8_t *order = priority(ipc_u64(rq, 0));
        uint32_t v[3][FONTS], n = FONTS;
        for (int i = 0; i < FONTS; i++) {
            v[0][i] = order[i], v[1][i] = fonts[order[i]].offset, v[2][i] = fonts[order[i]].size;
        }
        for (int i = 0; i < 3; i++)
            if (ipc_out_buf(rq, i).size / 4 < n) n = (uint32_t)(ipc_out_buf(rq, i).size / 4);
        for (int i = 0; i < 3; i++) svc_out_buf(rq, i, v[i], n * 4);
        ipc_out_u32(rs, 1), ipc_out_u32(rs, n);                 // u8 all of them are loaded, u32 count
        return;
    }
    default: ipc_unimplemented(o, rq, rs);
    }
}

IpcObject *services_open_font(const char *name) {
    static const struct { const char *name; IpcHandler h; } table[] = {{"pl:u", pl_service}, {"pl:s", pl_service}};
    for (unsigned i = 0; i < sizeof table / sizeof *table; i++)
        if (!strcmp(table[i].name, name)) {
            static int state;   // the first of several threads lays the fonts out
            int none = 0;
            if (__atomic_compare_exchange_n(&state, &none, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                lay_out();
                __atomic_store_n(&state, 2, __ATOMIC_RELEASE);
            }
            while (__atomic_load_n(&state, __ATOMIC_ACQUIRE) != 2) plat_yield();
            return svc_obj(name, table[i].h);
        }
    return NULL;
}
