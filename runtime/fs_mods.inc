// Mods: files of the player's own in place of the game's (fs.c includes this). They lie in the folder mods beside the save
// data, either as in the RomFS (mods/Course/...) or each mod in a folder of its own (mods/<name>/romfs/Course/...): what
// stands before the path that the RomFS has is passed over. Two mods with the same file: the first by name has it. Read
// once, when the RomFS is loaded; the setting mods=off leaves them all out. A file that the game does not have
// cannot be added, and add-on content is no part of the RomFS.
typedef struct { char *path; uint64_t size; } ModFile;   // path: behind the folder
static struct { ModFile *v; uint32_t n, max; char at[1024]; size_t root; int deep; } g_mods;

static void mods_add(void *ctx, const char *name, int is_dir, uint64_t size) {
    (void)ctx;
    const size_t k = strlen(g_mods.at);
    if (*name == '.' || k + strlen(name) + 2 > sizeof g_mods.at || g_mods.n >= 20000) return;
    sprintf(g_mods.at + k, "/%s", name);
    if (is_dir) {
        if (g_mods.deep < 16) {
            g_mods.deep++;
            plat_dir_list(g_mods.at, mods_add, NULL);
            g_mods.deep--;
        }
    } else if (size) {
        if (g_mods.n == g_mods.max) g_mods.v = realloc(g_mods.v, (g_mods.max = g_mods.max * 2 + 64) * sizeof *g_mods.v);
        g_mods.v[g_mods.n++] = (ModFile){strdup(g_mods.at + g_mods.root), size};
    }
    g_mods.at[k] = 0;
}

static int mods_order(const void *a, const void *b) { return strcmp(((const ModFile *)a)->path, ((const ModFile *)b)->path); }

static uint32_t mods_find(void) {   // how many files there are
    if (rt_config()->save) snprintf(g_mods.at, sizeof g_mods.at, "%s/../mods", rt_config()->save);
    if (!g_mods.at[0]) return 0;
    if (!plat_exists(g_mods.at)) plat_mkdir(g_mods.at);   // (there to be seen)
    g_mods.root = strlen(g_mods.at) + 1;
    if (!strcmp(ff_cfg("mods", "on"), "off")) {
        rt_log("mods: off");
        return 0;
    }
    plat_dir_list(g_mods.at, mods_add, NULL);
    if (g_mods.n) qsort(g_mods.v, g_mods.n, sizeof *g_mods.v, mods_order);
    return g_mods.n;
}

static void mods_serve(void) {
    if (!g_mods.n) return;
    uint32_t served = 0, other = 0;
    const size_t root = strlen(rt_config()->romfs_root) + 1;
    for (uint32_t i = 0; i < g_mods.n; i++) {
        const ModFile *m = &g_mods.v[i];
        Extent *file = NULL;
        for (const char *p = m->path; p && !file; p = strchr(p, '/'), p = p ? p + 1 : NULL)
            for (uint32_t k = 0; k < g_rom_files && !file; k++)
                if (g_ext[k].kind == 1 && !strcmp(g_ext[k].path + root, p)) file = &g_ext[k];
        uint64_t data;
        uint8_t *entry = file && g_next < g_ext_max ? rom_entry(file, &data) : NULL;
        if (!entry) {
            if (other++ < 20) rt_log("mods: %s: %s", m->path, file ? "another mod has this file already" : "the game has no such file");
            continue;
        }
        const uint64_t at = (g_rom_size + 15) & ~15ull, where = at - data;
        char *path = malloc(g_mods.root + strlen(m->path) + 1);
        sprintf(path, "%s/%s", g_mods.at, m->path);
        memcpy(entry + 8, &where, 8);
        memcpy(entry + 16, &m->size, 8);
        g_ext[g_next++] = (Extent){.off = at, .size = m->size, .kind = 1, .path = file->path, .mod = path};
        g_rom_size = at + m->size;
        if (served++ < 20) rt_log("mods: %s (%.1f KiB) in place of %s", m->path, m->size / 1024.0, file->path + root);
    }
    rt_log("mods: %u files of %s are used, %u are not", served, g_mods.at, other);
}
