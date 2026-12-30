// The package and the files in the game folder are copied to the console separately, so either can be out of date or
// another game's. nx2jaguar/package.py writes /app0/nx2j.id with what the package was built with, one item a line:
//   game <project ID> <program ID>
//   file <SHA-256> <bytes> <name>        game_full.so and images/<module>, uncompressed
// A compressed file (FFZ1, ffz.h) carries the SHA-256 of its raw bytes in the header, so comparing costs no reading.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "data_id.h"
#include "rt.h"

#ifndef PS4_APP0_DIR   // (as platform_ps4.c)
#define PS4_APP0_DIR "/app0"
#endif
#if defined NX_OLD_GAME_DIR && !defined PS4_OLD_GAME_DIR   // ps4.data = "package": all of the game is in it
#define PS4_OLD_GAME_DIR NX_OLD_GAME_DIR
#endif
#define AGAIN "copy the files that ps4/upload/manifest.txt in the project's build folder lists"

static struct { char name[32], sha[65]; unsigned long long size; } g_file[24];
static int g_files = -1;   // -1: nx2j.id not read yet

static void read_id(void) {
    char text[4096];
    g_files = 0;
    PlatFile *f = plat_open(PS4_APP0_DIR "/nx2j.id", 0);
    int64_t n = f ? plat_pread(f, text, sizeof text - 1, 0) : 0;
    plat_close(f);
    text[n > 0 ? n : 0] = 0;
    for (char *line = strtok(text, "\r\n"); line; line = strtok(NULL, "\r\n"))
        if (g_files < (int)(sizeof g_file / sizeof *g_file) &&
            sscanf(line, "file %64[0-9a-f] %llu %31s", g_file[g_files].sha, &g_file[g_files].size,
                   g_file[g_files].name) == 3)
            g_files++;
    if (!g_files) rt_log("data: the package has no nx2j.id: the files in the game folder are not checked");
}

void rt_data_mismatch(const char *fmt, ...) {
    char why[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, sizeof why, fmt, ap);
    va_end(ap);
    const char *e = plat_getenv("FF_DATA_CHECK");
    if (!e || strcmp(e, "0")) rt_fatal("data: %s (NX2J_DATA_CHECK=0 goes on with it)", why);
    rt_log("data: WARNING: %s; going on (NX2J_DATA_CHECK=0)", why);
}

void rt_data_old(void) {
#ifdef PS4_OLD_GAME_DIR
    if (plat_exists(PS4_OLD_GAME_DIR) == 2)
        rt_log("data: all of the game is in the package: %s, from a version that had files there, is not read and may be deleted",
               PS4_OLD_GAME_DIR);
#endif
}

void rt_data_check(const char *name, const char *path, uint64_t size, const uint8_t *sha256) {
    if (!sha256 && !strncmp(path, PS4_APP0_DIR "/", sizeof PS4_APP0_DIR)) return;   // came with the package
    if (g_files < 0) read_id();
    if (!g_files) return;
    int i = 0;
    while (i < g_files && strcmp(g_file[i].name, name)) i++;
    if (i == g_files) {
        rt_data_mismatch("this package was built without %s, but %s is there: " AGAIN, name, path);
        return;
    }
    char sha[65] = "";
    for (int k = 0; sha256 && k < 32; k++) snprintf(sha + 2 * k, 3, "%02x", sha256[k]);
    if (size != g_file[i].size || (sha256 && strcmp(sha, g_file[i].sha)))
        rt_data_mismatch("%s is not the file this package was built with (%llu bytes, SHA-256 %.16s; expected %llu "
                         "bytes, %.16s): it is another game's or another build's; " AGAIN, path,
                         (unsigned long long)size, sha256 ? sha : "unknown", g_file[i].size, g_file[i].sha);
    else if (!sha256)
        rt_log("data: %s is not compressed: only its size was compared", path);
}
