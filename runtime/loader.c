// Module loader: maps the relocated images of the program's modules at their layout bases. The images are the NSO
// contents with bss and every relocation already applied, imports bound across the modules by name (the image step of
// the build writes them; Horizon's rtld does the same at boot). The loader reads each module's MOD0 and dynamic
// section for DT_INIT, the init array and the dynamic symbol table, and the NSO header in the ExeFS for the build ID
// and the text, rodata and data boundaries QueryMemory reports. Takes the role of TotK Recomp runtime/loader.c (MIT),
// which links the NSOs itself.
// An image is read from <dir>/<name>.ffz when that exists (FFZ1, ffz.h: compressed, decoded on several threads; the
// PS4's disk is the slow part of its boot), else from <dir>/<name>.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ffz.h"
#include "rt.h"
#include "layout.h"

#define DT_NULL 0
#define DT_HASH 4
#define DT_STRTAB 5
#define DT_SYMTAB 6
#define DT_INIT 12
#define DT_INIT_ARRAY 25
#define DT_INIT_ARRAYSZ 27
#define DT_GNU_HASH 0x6ffffef5

typedef struct { uint32_t name; uint8_t info, other; uint16_t shndx; uint64_t value, size; } Sym;

static RtLoaded g_mods[MOD_COUNT];
static int g_count;

int ldr_count(void) { return g_count; }
const RtLoaded *ldr_module(int i) { return i >= 0 && i < g_count ? &g_mods[i] : NULL; }

// Text and data bounds and the build ID, from the header of the module's NSO.
static void nso_header(const char *exefs, const char *name, RtLoaded *m) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", exefs, name);
    PlatFile *f = plat_open(path, 0);
    uint8_t h[0x60];
    if (!f || plat_pread(f, h, sizeof h, 0) != (int64_t)sizeof h || memcmp(h, "NSO0", 4))
        rt_fatal("loader: no NSO header in %s: the bounds of %s's segments are unknown", path, name);
    plat_close(f);
    uint32_t tmem, tsize, dmem;
    memcpy(&tmem, h + 0x14, 4);
    memcpy(&tsize, h + 0x18, 4);
    memcpy(&dmem, h + 0x34, 4);
    m->text_end = (uint64_t)tmem + tsize;
    m->data_off = dmem;
    if (!tsize || m->text_end > m->data_off || m->data_off > m->size)
        rt_fatal("loader: the NSO header in %s does not fit the module", path);
    int n = 0x20;
    while (n > 1 && !h[0x40 + n - 1]) n--;   // (a 20-byte ID is padded with zeros)
    char id[65];
    for (int i = 0; i < n; i++) snprintf(id + 2 * i, 3, "%02x", h[0x40 + i]);
    rt_log("loader: %s: build ID %s", name, id);
}

// Symbols of a DT_GNU_HASH table: one past the last symbol a chain reaches.
static uint64_t gnu_hash_symbols(uint64_t h) {
    uint32_t buckets = LD32(h), first = LD32(h + 4), last = 0;
    uint64_t bucket = h + 16 + 8ull * LD32(h + 8), chain = bucket + 4ull * buckets;
    for (uint32_t i = 0; i < buckets; i++)
        if (LD32(bucket + 4ull * i) > last) last = LD32(bucket + 4ull * i);
    if (last < first) return first;
    while (!(LD32(chain + 4ull * (last - first)) & 1)) last++;
    return last + 1ull;
}

// The modules' ARM code runs as lifted code; the guest hardly reads the original. Its pages stay unbacked, which
// leaves the memory to the game, and one that is read is filled from the file by the fault handler. FF_LOAD_TEXT=1
// loads it.
__attribute__((weak)) int plat_lazy_fill(uint64_t a, uint64_t n, int (*fill)(uint64_t, void *, uint64_t)) {
    (void)a, (void)n, (void)fill;
    return 0;
}
static struct { uint64_t lo, hi, base; FfzFile *z; PlatFile *f; } g_text[MOD_COUNT];
static int g_ntext;
static int text_fill(uint64_t va, void *dst, uint64_t n) {
    static int busy;
    int ok = 0;
    while (__atomic_exchange_n(&busy, 1, __ATOMIC_ACQUIRE)) plat_yield();
    for (int i = 0; i < g_ntext && !ok; i++)
        if (va >= g_text[i].lo && va < g_text[i].hi)
            ok = g_text[i].z ? ffz_read(g_text[i].z, dst, n, va - g_text[i].base, 0, NULL)
                             : plat_pread(g_text[i].f, dst, n, va - g_text[i].base) == (int64_t)n;
    __atomic_store_n(&busy, 0, __ATOMIC_RELEASE);
    return ok;
}

// Is the file the one this build was made with? The PS4 package checks (ps4/data_id.c, which stops with a message);
// sha256 of the raw image, NULL when it is not known.
__attribute__((weak)) void rt_data_check(const char *name, const char *path, uint64_t size, const uint8_t *sha256) {
    (void)name, (void)path, (void)size, (void)sha256;
}

static void load_one(const char *dir, const char *exefs, const char *name, uint64_t base, uint64_t size) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.ffz", dir, name);
    uint64_t t0 = plat_now_ns();
    FfzStats st = {0};
    FfzFile *z = plat_exists(path) == 1 ? ffz_open(path, NULL) : NULL;
    PlatFile *f = NULL;
    if (!z) {
        snprintf(path, sizeof path, "%s/%s", dir, name);
        if (!(f = plat_open(path, 0))) rt_fatal("loader: cannot open %s", path);
    }
    int64_t n = z ? (int64_t)ffz_size(z) : plat_file_size(f);
    if (n <= 0 || (uint64_t)n > size) rt_fatal("loader: %s is %lld bytes, the layout gives %#llx", path, (long long)n,
                                               (unsigned long long)size);
    char id[40];
    snprintf(id, sizeof id, "images/%s", name);
    rt_data_check(id, path, (uint64_t)n, z ? ffz_sha256(z) : NULL);
    if (!plat_reserve(base, size) || !plat_commit(base, size))
        rt_fatal("loader: cannot map %s at %#llx+%#llx", name, (unsigned long long)base, (unsigned long long)size);
    // Freshly committed memory reads as zero: the image's zero blocks (most of .bss) are not written, so their pages
    // are backed only when the game touches them.
    RtLoaded *m = &g_mods[g_count];
    *m = (RtLoaded){.name = name, .base = base, .size = size};
    nso_header(exefs, name, m);
    const char *lt = plat_getenv("FF_LOAD_TEXT");
    uint64_t skip_lo = 0x10000, skip_hi = m->text_end & ~0xFFFFull;   // (the first 64 KiB hold the MOD0 offset)
    int lazy = !(lt && *lt == '1') && skip_hi > skip_lo && skip_hi < (uint64_t)n;
    if (lazy) {
        g_text[g_ntext].lo = base + skip_lo, g_text[g_ntext].hi = base + skip_hi, g_text[g_ntext].base = base;
        g_text[g_ntext].z = z, g_text[g_ntext].f = f;
        g_ntext++;
        if (!plat_lazy_fill(base + skip_lo, skip_hi - skip_lo, text_fill)) g_ntext--, lazy = 0;
    }
    uint64_t part[2][2] = {{0, lazy ? skip_lo : (uint64_t)n}, {skip_hi, lazy ? (uint64_t)n - skip_hi : 0}};
    for (int k = 0; k < 2; k++) {
        void *to = (void *)(uintptr_t)(base + part[k][0]);
        if (part[k][1] && (z ? !ffz_read(z, to, part[k][1], part[k][0], FFZ_DST_ZEROED, &st)
                             : plat_pread(f, to, part[k][1], part[k][0]) != (int64_t)part[k][1]))
            rt_fatal("loader: reading %s failed", path);
    }
    if (lazy)
        rt_log("loader: %s: %.1f MiB of ARM code left in the file", name, (skip_hi - skip_lo) / 1048576.0);
    else if (z) ffz_close(z);
    else plat_close(f);
    double secs = (plat_now_ns() - t0) / 1e9;
    if (z)
        rt_log("loader: %s: %.1f MiB read in %.2f s for %.1f MiB (%.1f MiB zero, not written), decoding %.2f s of "
               "thread time on %u threads", path, st.file_bytes / 1048576.0, secs, n / 1048576.0,
               st.zero_bytes / 1048576.0, st.decode_ns / 1e9, st.threads ? st.threads : 1);
    else
        rt_log("loader: %s: %.1f MiB read in %.2f s (%.0f MiB/s)", path, n / 1048576.0, secs,
               secs > 0 ? n / 1048576.0 / secs : 0.0);
    g_count++;
    uint32_t mod0 = LD32(base + 4);
    if (mod0 + 8 > (uint64_t)n || memcmp((const void *)(uintptr_t)(base + mod0), "MOD0", 4))
        rt_fatal("loader: %s has no MOD0 header", name);
    int32_t dyn_rel = (int32_t)LD32(base + mod0 + 4);
    uint64_t dyn = base + mod0 + (int64_t)dyn_rel, hash = 0, gnu_hash = 0;
    for (uint64_t d = dyn; LD64(d) != DT_NULL; d += 16) {
        uint64_t tag = LD64(d), val = LD64(d + 8);
        switch (tag) {
        case DT_INIT: m->init = base + val; break;
        case DT_INIT_ARRAY: m->init_array = base + val; break;
        case DT_INIT_ARRAYSZ: m->init_array_size = val; break;
        case DT_SYMTAB: m->dynsym = base + val; break;
        case DT_STRTAB: m->dynstr = base + val; break;
        case DT_HASH: hash = base + val; break;
        case DT_GNU_HASH: gnu_hash = base + val; break;
        }
    }
    if (hash) m->nsyms = LD32(hash + 4);
    else if (gnu_hash) m->nsyms = gnu_hash_symbols(gnu_hash);
    rt_log("loader: %s at %#llx size %#llx: text end +%#llx, data +%#llx, DT_INIT +%#llx, %llu init_array entries, "
           "%llu symbols", name, (unsigned long long)base, (unsigned long long)size, (unsigned long long)m->text_end,
           (unsigned long long)m->data_off, (unsigned long long)(m->init ? m->init - base : 0),
           (unsigned long long)(m->init_array_size / 8), (unsigned long long)m->nsyms);
}

void ldr_load(const char *dir, const char *exefs) {
    if (g_count) rt_fatal("ldr_load called twice");
#define X(lower, upper) load_one(dir, exefs, #lower, MOD_##upper##_BASE, MOD_##upper##_SIZE);
    MOD_LIST(X)
#undef X
}

uint64_t ldr_symbol(const char *name) {
    for (int i = 0; i < g_count; i++) {
        const RtLoaded *m = &g_mods[i];
        for (uint64_t k = 1; k < m->nsyms; k++) {
            const Sym *s = (const Sym *)(uintptr_t)(m->dynsym + k * sizeof(Sym));
            if (!s->shndx || !s->value) continue;
            if (!strcmp((const char *)(uintptr_t)(m->dynstr + s->name), name)) return m->base + s->value;
        }
    }
    return 0;
}

// The exported symbol at or below a inside module m, or NULL.
static const char *nearest(const RtLoaded *m, uint64_t a, uint64_t *off) {
    const Sym *best = NULL;
    for (uint64_t k = 1; k < m->nsyms; k++) {
        const Sym *s = (const Sym *)(uintptr_t)(m->dynsym + k * sizeof(Sym));
        if (!s->shndx || !s->value || (s->info & 0xf) != 2) continue;   // STT_FUNC
        uint64_t v = m->base + s->value;
        if (v <= a && (!best || v > m->base + best->value)) best = s;
    }
    uint64_t span = best && best->size ? best->size : 0x400;   // a symbol's own extent, else close by only
    if (!best || a - (m->base + best->value) >= span) return NULL;
    *off = a - (m->base + best->value);
    return (const char *)(uintptr_t)(m->dynstr + best->name);
}

const char *ldr_describe(uint64_t a, char *buf, int n) {
    for (int i = 0; i < g_count; i++) {
        const RtLoaded *m = &g_mods[i];
        if (a - m->base >= m->size) continue;
        uint64_t off = 0;
        const char *s = nearest(m, a, &off);
        if (s) snprintf(buf, n, "%#llx %s+%#llx (%.100s+%#llx)", (unsigned long long)a, m->name,
                        (unsigned long long)(a - m->base), s, (unsigned long long)off);
        else snprintf(buf, n, "%#llx %s+%#llx", (unsigned long long)a, m->name, (unsigned long long)(a - m->base));
        return buf;
    }
    const char *h = hostfn_name(a);
    if (h) snprintf(buf, n, "host %s", h);
    else snprintf(buf, n, "%#llx", (unsigned long long)a);
    return buf;
}
