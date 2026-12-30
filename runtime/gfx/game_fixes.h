// Repairs of one game's picture. A project names a C file in game.toml ([gfx] fixes); the profile header carries it as
// NX_GFX_FIXES and vk_backend.c includes it here, in the middle of its own code. So a fix may use all of the renderer's
// state (S: what is bound; tex_reg: registered textures; cpu_src, guest_src: guest memory; ff_cfg_on: a setting), and
// the renderer itself names no game's shader and no guest address.
//
// The file names its repairs for the start log and defines the hooks it needs, each `static` with the parameters below
// and announced by a macro of the same name:
//
//     #define FIX_NAMES "texture pool", "sorted sprites"
//     #define fix_present fix_present
//     static void fix_present(void) { ... }
//
// A hook the file does not define is the empty one below and costs nothing. All of them run on the replay thread with
// the renderer's lock held, but fix_batched_vs: any thread that makes a pipeline calls that one.
//
// Shaders are told apart by gfx_shader_key(): the hash of the program, the translator's identity and the bound state's
// answers. A new translator identity gives new keys, and a fix that compares them stops matching without a message.
#pragma once

// The indexed draw command being replayed and the ones a fix draws along with it (fix_run)
typedef struct {
    const op_hdr *first;   // the command; NULL: a draw that cannot take others along
    const op_hdr *last;    // the last one taken along: the replay goes on behind it
    int sections;          // > 0: so many index ranges follow the first one's in memory, and the count covers them all
    int batched;           // > 0: the commands are drawn as so many instances of the first
    int drawn;             // the merged draw is recorded
} DrawRun;
static DrawRun g_run;

// The contents one texel buffer has for one draw, instead of the guest's (fix_draw)
typedef struct { uint32_t id, n; const uint32_t *words; } DrawTexels;   // texture ID; n words of R32_UINT, 0: none

#ifdef NX_GFX_FIXES
#include NX_GFX_FIXES
#ifndef FIX_NAMES
#error "The graphics fixes file does not name its repairs (FIX_NAMES, see game_fixes.h)"
#endif
#endif

// Before the pipeline of an indexed draw is chosen. Returns the instances to draw: `instances`, fewer (the first ones),
// or 0 to leave the draw out. It may fill `t`: words must stay as they are until the draw is recorded.
#ifndef fix_draw
static inline int fix_draw(const GfxShader *vs, const GfxShader *fs, int count, int base_instance, int instances,
                           DrawTexels *t) {
    (void)vs, (void)fs, (void)count, (void)base_instance, (void)t;
    return instances;
}
#endif

// After the pipeline key k of an indexed draw command (g_run.first) is made: may merge the commands behind it into this
// draw. Sets g_run.last with either sections (and *count to all their indices) or batched; returns whether it did. A
// batched draw gets fix_batched_vs' vertex shader; without a pipeline for that the first command is drawn alone.
#ifndef fix_run
static inline int fix_run(const GKey *k, int *count) { (void)k, (void)count; return 0; }
#endif

// The merged draw is recorded: the bound state must be made what the last command of the run would have left.
#ifndef fix_run_drawn
static inline void fix_run_drawn(void) {}
#endif

// The vertex shader (SPIR-V words) of a batched draw, malloc'd: NULL when w is not the module the fix knows.
#ifndef fix_batched_vs
static inline uint32_t *fix_batched_vs(const uint32_t *w, uint64_t n, uint64_t *out_words) {
    (void)w, (void)n, (void)out_words;
    return NULL;
}
#endif

// The uniform buffer behind c[slot] of the vertex stage of a batched draw: 1 with *out filled, 0 for the bound one.
#ifndef fix_batched_ubo
static inline int fix_batched_ubo(int slot, VkDescriptorBufferInfo *out) { (void)slot, (void)out; return 0; }
#endif

// Whether a draw with a depth target writes depth; `write` is what the game asks for.
#ifndef fix_depth_write
static inline int fix_depth_write(const GfxShader *vs, const GfxShader *fs, int indexed, int count, int write) {
    (void)vs, (void)fs, (void)indexed, (void)count;
    return write;
}
#endif

// Once per present, before the frame's leftovers are cleaned up. For values in guest memory.
#ifndef fix_present
static inline void fix_present(void) {}
#endif
