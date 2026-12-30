// The package and the files in the game folder belong together (data_id.c).
#pragma once
#include <stdint.h>

// Whether path is the file the package was built with. name: as in nx2j.id ("game_full.so", "images/main"); size and
// sha256: of the uncompressed file, sha256 NULL when it is not known (a raw file). Stops with a message when it is not.
void rt_data_check(const char *name, const char *path, uint64_t size, const uint8_t *sha256);
// Says so in the log when the folder is there that an older version kept the game's files in, and this one has them itself.
void rt_data_old(void);
// Data of another game or another build: stops, or only warns with FF_DATA_CHECK=0.
void rt_data_mismatch(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
