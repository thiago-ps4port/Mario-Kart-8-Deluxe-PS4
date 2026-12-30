// Which pipelines the game is about to need (pipe_ahead.c), seconds before their first draw. The table made by nx2j is of
// one of two kinds. UE reads the shader code of a material from its container (NX_STREAM_FILE) when the material is
// loaded: the table says which shaders each part of that file holds and which pipelines they make up. A game that has all
// its shaders from the start loads models: the table says which pipelines the contents of each file are drawn with.
#pragma once
#include <stdint.h>

typedef struct {
    const uint8_t *vs, *fs;      // shader pack keys; a compute pipeline: vs, with state NULL; fs NULL: none
    const uint8_t *state;        // the fixed-width state (vk_backend.c PipelineRecipe.state)
    uint32_t id;                 // of the record
} AheadPipe;
enum { AHEAD_MADE = 1, AHEAD_LOADED = 3, AHEAD_ALL };   // classes of announcements, the first ones: see ahead_next

int ahead_init(uint32_t state_size);                      // 1: a table is there, 2: by files (reads it once, any thread)
void ahead_rom_read(uint64_t off, uint64_t n);            // fs.c: the game reads these bytes of NX_STREAM_FILE
void ahead_rom_file(const char *path);                    // fs.c: the game reads this file of the RomFS (again)
void ahead_drawn(uint64_t recipe);                        // a pipeline's first draw, by hash64 of its recipe (table by files)
// The game made a program of this code (gfx_shader_note's hash): what it makes up goes first. key: receives the pack key
// of the shader when the table has it (1), else 0. (Always 0 with a table by files: such a game makes all its programs
// at once.)
int ahead_program(const uint8_t code[32], uint8_t key[32]);
// The pipelines this console has drawn before: those the table has (there: which) go first as well when they are announced
void ahead_own(const AheadPipe *p, uint32_t n, uint8_t *there);
// The next pipeline to make: 1, else 0. Taken once. upto: AHEAD_MADE only those of programs the game has made and those
// this console has drawn before, AHEAD_LOADED also those of what it has loaded, AHEAD_ALL also what may follow on
// something it has drawn
int ahead_next(AheadPipe *p, int upto);
int ahead_waits(int upto);                                // whether one of these waits
void ahead_dropped(uint32_t id);                          // a pipeline is gone again: the next announcement counts
void ahead_stats(uint32_t v[6]);                          // groups or files, those read, pipelines, announced, taken, waiting
