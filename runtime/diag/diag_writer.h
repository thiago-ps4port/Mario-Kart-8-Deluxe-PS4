// The frame capture's files, written while the game goes on (diag_writer.c). A capture only copies what it needs into
// memory; compressing it and the slow disk are the work of a thread of its own, which takes jobs in the order they come:
// chunks of capture.ffcap, pictures as PNG, texts. A job may name memory it does not own: a counter tells when the last
// job that reads it is done, so the memory can be used again.
#pragma once
#include <stdint.h>

typedef struct DwJob DwJob;
typedef struct {
    uint64_t bytes, raw;     // capture.ffcap on disk; its contents before compression
    int failed;              // something could not be written (disk full)
} DwResult;

void dw_folder(const char *path);                    // makes it (after dw_open)
int dw_open(const char *path);                       // the file the chunks go into, and its folder (NULL: none); 0: no thread
DwJob *dw_chunk(const char tag[4], int lz4);         // a chunk (vk_diag.inc has the format); its data: dw_add
DwJob *dw_raw(void);                                 // bytes as they are
DwJob *dw_text(const char *path, char *heap, uint64_t n);   // a whole file; frees heap
enum { DW_RGBX, DW_DEPTH };                          // 4 bytes a pixel; floats, shown as grey over the range at `range`
DwJob *dw_picture(const char *path, const void *px, uint32_t w, uint32_t h, uint64_t stride, int kind);
void dw_range(DwJob *j, const uint32_t *range);      // (lowest and highest depth between 0 and 1, as float bits)
void dw_add(DwJob *j, const void *p, uint64_t n);
void dw_size(DwJob *j, uint64_t bytes);              // of all of a chunk that dw_rest may cut
DwJob *dw_rest(DwJob *j);                            // j holds enough memory: a job for the rest of its chunk, to put after it
void dw_holds(DwJob *j, uint32_t *count);            // counts up now, down when the job is done
void dw_owns(DwJob *j, void *heap, uint64_t n);      // freed when the job is done
void dw_put(DwJob *j);                               // from here on the job is the writer's
// After all of the above is on the disk: done(arg, result) on the writer's thread
void dw_finish(void (*done)(void *arg, const DwResult *r), void *arg);

void dw_wait(const uint32_t *count);                 // until no job holds it
void dw_heap_room(uint64_t n);                       // before a malloc of n for a job: waits while much of the heap waits here
uint64_t dw_left(void);                              // bytes still to be worked on
