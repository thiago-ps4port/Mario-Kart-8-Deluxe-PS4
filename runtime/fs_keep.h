// One file of the package that is kept in memory whole (fs_keep.c): the shader pack ([gfx] shaders_in_memory).
#pragma once
#include <stdint.h>

// The memory it takes at the end of the direct memory, 0: none. busy: whether something is waited for that the disk reads.
uint64_t keep_start(const char *path, int (*busy)(void));
int keep_read(uint8_t *out, uint64_t off, uint64_t n);   // 1: they were in memory
// The memory, as fs.c's cache has it: the bytes; it goes as a whole (the bytes that are free now) and does not come back.
uint64_t keep_bytes(void);
int keep_coming(void);   // it is still being read
int keep_hurry(int on);   // 1: somebody waits for all of it, it gives way to nobody; returns keep_coming()
uint64_t keep_give(void);
