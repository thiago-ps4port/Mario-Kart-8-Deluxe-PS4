// runtime/fs_mods.inc against a table of files that this makes up: mods_test <a folder with save and mods> <on or off>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ff_cfg.h"
#include "platform.h"
#include "rt.h"

typedef struct Extent { uint64_t off, size; int kind; const char *path, *mod; } Extent;
static Extent g_ext[16] = {{0, 64, 0}, {1000, 10, 1, "/rom/Course/A/a.szs"}, {1010, 20, 1, "/rom/UI/b.sarc"}, {1030, 30, 1, "/rom/c.bin"}};
static uint32_t g_next = 4, g_ext_max = 16, g_rom_files = 4;
static uint64_t g_rom_size = 1060;
static uint8_t table[4][24];   // (of an entry: where at 8, how long at 16)
static RtConfig config = {.romfs_root = "/rom"};
static const char *setting;

const RtConfig *rt_config(void) { return &config; }
const char *ff_cfg(const char *key, const char *none) { return strcmp(key, "mods") ? none : setting; }
void rt_log(const char *f, ...) {
    va_list v;
    va_start(v, f);
    vprintf(f, v);
    va_end(v);
    puts("");
}

static uint8_t *rom_entry(const Extent *file, uint64_t *data) {
    uint8_t *e = table[file - g_ext];
    uint64_t where;
    memcpy(&where, e + 8, 8);
    *data = 1000;
    return where + 1000 == file->off ? e : NULL;
}

#include "../runtime/fs_mods.inc"

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    char save[900];
    snprintf(save, sizeof save, "%s/save", argv[1]);
    config.save = save, setting = argv[2];
    for (int i = 1; i < 4; i++) {
        const uint64_t where = g_ext[i].off - 1000;
        memcpy(table[i] + 8, &where, 8);
        memcpy(table[i] + 16, &g_ext[i].size, 8);
    }
    const uint32_t n = mods_find();
    mods_serve();
    printf("found %u\n", n);
    for (uint32_t i = 4; i < g_next; i++) {
        int of = 0;
        for (int k = 1; k < 4; k++) {
            uint64_t w[2];
            memcpy(w, table[k] + 8, 16);
            if (w[0] + 1000 == g_ext[i].off && w[1] == g_ext[i].size) of = k;
        }
        char b[8] = "";
        PlatFile *f = plat_open(g_ext[i].mod, 0);
        plat_pread(f, b, 7, 0);
        plat_close(f);
        printf("%s = %s, %llu bytes, entry %d, %s\n", g_ext[i].path, b, (unsigned long long)g_ext[i].size, of,
               g_ext[i].off >= 1060 && !(g_ext[i].off & 15) && g_ext[i].off + g_ext[i].size <= g_rom_size ? "behind" : "WRONG PLACE");
    }
    return 0;
}
