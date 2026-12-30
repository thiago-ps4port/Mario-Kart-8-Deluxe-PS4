// main.npdm (META, ACI0 and its kernel capabilities) and control.nacp: see npdm.h. Layouts: switchbrew "NPDM", "NACP".
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rt.h"

#define USUAL_SAVE 0x4000000ull   // the save sizes without a control.nacp

RtNpdm rt_npdm = {
    .program_id = NX_PROGRAM_ID, .main_prio = NX_MAIN_PRIORITY, .main_core = NX_MAIN_CORE, .main_stack = NX_MAIN_STACK,
    .core_mask = 7, .prio_mask = 0xfffffffff0000000ull, .address_space = NPDM_AS_39,
};
RtNacp rt_nacp = {.save = {USUAL_SAVE, USUAL_SAVE}, .device_save = {USUAL_SAVE, USUAL_SAVE}};

typedef struct { uint8_t *d; uint64_t n; } Bytes;

static Bytes read_file(const char *path) {
    Bytes b = {0};
    PlatFile *f = plat_open(path, 0);
    if (!f) return b;
    int64_t n = plat_file_size(f);
    if (n > 0 && n < (1 << 20) && (b.d = malloc((size_t)n)) && plat_pread(f, b.d, (uint64_t)n, 0) == n)
        b.n = (uint64_t)n;
    plat_close(f);
    return b;
}

static uint64_t get(const Bytes *b, uint64_t at, unsigned bytes) {   // little endian; 0 beyond the end
    uint64_t v = 0;
    if (at < b->n && bytes <= b->n - at) memcpy(&v, b->d + at, bytes);
    return v;
}

// A kernel capability's type is the number of ones below its lowest zero; 3: thread priorities and cores.
static void capabilities(const Bytes *b, uint64_t at, uint64_t size) {
    for (uint64_t i = 0; i + 4 <= size; i += 4) {
        uint32_t v = (uint32_t)get(b, at + i, 4);
        if ((v & 15) != 7) continue;
        unsigned prio_hi = v >> 4 & 63, prio_lo = v >> 10 & 63, core_lo = v >> 16 & 255, core_hi = v >> 24;
        if (prio_lo > prio_hi || core_lo > core_hi || core_hi > 63) continue;
        rt_npdm.prio_mask = ~0ull >> (63 - (prio_hi - prio_lo)) << prio_lo;
        rt_npdm.core_mask = ~0ull >> (63 - (core_hi - core_lo)) << core_lo;
        rt_npdm.limits = 1;
    }
}

static void load_npdm(const char *exefs) {
    RtNpdm *n = &rt_npdm;
    char path[1024];
    snprintf(path, sizeof path, "%s/main.npdm", exefs);
    int found = plat_exists(path) != 0;
    Bytes b = read_file(path);
    if (found) {
        if (b.n < 0x80 || memcmp(b.d, "META", 4)) rt_fatal("boot: cannot read the META header of %s", path);
        n->address_space = (int)get(&b, 0xC, 1) >> 1 & 7;
        n->main_prio = (int)get(&b, 0xE, 1);
        n->main_core = (int)get(&b, 0xF, 1);
        n->system_resource = get(&b, 0x14, 4);
        if (get(&b, 0x1C, 4)) n->main_stack = get(&b, 0x1C, 4);
        uint64_t aci = get(&b, 0x70, 4);
        if (aci) {   // (a file that is only the header has none)
            uint64_t caps = aci + get(&b, aci + 0x30, 4), size = get(&b, aci + 0x34, 4);
            if (aci + 0x40 > b.n || get(&b, aci, 4) != 0x30494341 || caps + size > b.n)   // "ACI0"
                rt_fatal("boot: %s is cut off or damaged (%llu bytes, ACI0 at %#llx)", path, (unsigned long long)b.n,
                         (unsigned long long)aci);
            if (!n->program_id) n->program_id = get(&b, aci + 0x10, 8);
            capabilities(&b, caps, size);
        }
    }
    free(b.d);
    if (n->main_prio < 0 || n->main_prio > 63 || n->main_core < 0 || n->main_core > 3)
        rt_fatal("boot: %s gives the main thread priority %d and core %d; there are 0 to 63 and 0 to 3",
                 found ? path : "[boot] in game.toml", n->main_prio, n->main_core);
    n->main_stack = (n->main_stack + 0xFFF) & ~0xFFFull;
    if (NX_SYSTEM_RESOURCE >= 0) n->system_resource = (uint64_t)NX_SYSTEM_RESOURCE;
    rt_log("boot: %s: main thread priority %d, core %d, stack %#llx, cores %#llx, priorities %#llx",
           found ? "main.npdm" : "no main.npdm, the project's values", n->main_prio, n->main_core,
           (unsigned long long)n->main_stack, (unsigned long long)n->core_mask, (unsigned long long)n->prio_mask);
    rt_log("boot: program %016llX, system resource %#llx", (unsigned long long)n->program_id,
           (unsigned long long)n->system_resource);
    if (n->address_space != NPDM_AS_39)
        rt_log("boot: the program asks for a %d-bit address space; it gets a 39-bit one, and code that keeps addresses "
               "in fewer bits fails", n->address_space == NPDM_AS_36 ? 36 : 32);
}

static void load_nacp(const RtConfig *cfg) {
    RtNacp *a = &rt_nacp;
    Bytes b = {0};
    char path[1024];
    static const char *const places[] = {"%s/../control/control.nacp", "%s/control.nacp"};
    if (cfg->control && *cfg->control) {
        snprintf(path, sizeof path, "%s/control.nacp", cfg->control);
        b = read_file(path);
    } else {
        for (int i = 0; i < 2 && !b.d; i++) {
            snprintf(path, sizeof path, places[i], cfg->exefs);
            b = read_file(path);
        }
    }
    int ok = b.n >= 0x30A0;
    if (ok) {
        for (int i = 0; i < 16 && !a->name[0]; i++) memcpy(a->name, b.d + 0x300 * i, 0x200);   // the first language's
        for (char *p = a->name; *p; p++)
            if ((unsigned char)*p < 0x20) a->name[0] = p[1] = 0;   // (newer SDKs can compress the names)
        a->startup_user = b.d[0x3025] != 0;
        memcpy(a->version, b.d + 0x3060, 0x10);
        a->add_on_base = get(&b, 0x3070, 8);
        a->save.size = get(&b, 0x3080, 8), a->save.journal = get(&b, 0x3088, 8);
        a->device_save.size = get(&b, 0x3090, 8), a->device_save.journal = get(&b, 0x3098, 8);
        // A larger maximum: the program may have made its save data grow (ExtendSaveData) in an earlier session.
        a->save.known = get(&b, 0x3148, 8) <= a->save.size;
        a->device_save.known = get(&b, 0x3158, 8) <= a->device_save.size;
    }
    free(b.d);
    if (NX_DISPLAY_VERSION[0] || !a->version[0])
        snprintf(a->version, sizeof a->version, "%s", NX_DISPLAY_VERSION[0] ? NX_DISPLAY_VERSION : "1.0.0");
    if (!a->add_on_base) a->add_on_base = rt_npdm.program_id + 0x1000;
    if (NX_SAVE_SIZE >= 0) {
        a->save.size = a->device_save.size = (uint64_t)NX_SAVE_SIZE;
        a->save.known = a->device_save.known = 1;
    }
    if (NX_SAVE_JOURNAL >= 0) a->save.journal = a->device_save.journal = (uint64_t)NX_SAVE_JOURNAL;
    rt_log("boot: %s%s%s: version %s, save data %#llx + %#llx, add-on content from %016llX",
           ok ? "control.nacp: \"" : "no control.nacp", a->name, ok ? "\"" : "", a->version,
           (unsigned long long)a->save.size, (unsigned long long)a->save.journal, (unsigned long long)a->add_on_base);
}

void npdm_load(void) {
    load_npdm(rt_config()->exefs);
    load_nacp(rt_config());
}
