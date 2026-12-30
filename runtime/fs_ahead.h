// The RomFS read ahead of the program (fs_ahead.c). fs.c owns the files and hands every read of the program over.
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t files;
    uint64_t (*size)(uint32_t file);
    const char *(*name)(uint32_t file);
    void (*read)(uint32_t file, uint8_t *out, uint64_t off, uint64_t n);       // for the program: all of it, or fatal
    int (*try_read)(uint32_t file, uint8_t *out, uint64_t off, uint64_t n);    // for the read-ahead: 0 when it fails
    uint64_t (*place)(uint32_t file);   // where a file lies in the RomFS's pack (nx2j pack); NULL: each file is one of its own
    int (*pack)(uint8_t *out, uint64_t place, uint64_t n);   // reads the pack, past its end nothing: 0 when it fails
    const char *shipped, *own;   // the lists of the package and of this console; own is written ("": is not kept)
    uint64_t image;              // what the lists belong to
    uint64_t above;              // bytes at the end of the direct memory that are taken: its own lies below them
} AheadFiles;

void ahead_start(const AheadFiles *files, int segments);   // memory: at most that many times AHEAD_SEG
#define AHEAD_SEG (32u << 20)
#define AHEAD_SEGS 32
int ahead_on(void);
void ahead_read(uint32_t file, uint8_t *out, uint64_t off, uint64_t n);
// The memory of the read-ahead, as fs.c's cache has it: bytes taken; at least `want` less, as far as there is any (the
// bytes that are free now); one part may come back.
uint64_t ahead_bytes(void);
uint64_t ahead_give(uint64_t want);
int ahead_grow(void);
void ahead_text(char *buf, size_t n);
void ahead_opened(uint64_t ns);   // a file was opened: for the log
// Something else that is waited for reads the disk (on 1, off -1): no read-ahead meanwhile and shortly after.
void ahead_disk_wanted(int on);
// Whether the disk is free: everything planned is there, and the program itself has read nothing from it for so long.
int ahead_rests(uint64_t ns);
// Whether the program or something else waits for the disk now, or may soon: the read-ahead is just in front of it.
int ahead_busy(void);
