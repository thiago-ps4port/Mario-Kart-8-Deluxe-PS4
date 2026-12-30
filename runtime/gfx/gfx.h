// Adapted from TotK Recomp runtime/gfx.h (MIT, Copyright (c) 2026 Valiantsin Dzerakh).
// Interface of the graphics layer: window, shader service, back ends and the NVN front end.
#pragma once
#include <stdint.h>
#include "host.h"
#include "nvn_obj.h"

// ---- GPU address window for CPU-invisible pools
#define RT_GPU_VA_BASE 0x8000000000ull                     // 2^39, never mapped on the host
#define RT_GPU_VA_SIZE (64ull << 30)

// ---- shader service client (gfx_shader.c)
enum { GFX_STAGE_VS, GFX_STAGE_TCS, GFX_STAGE_TES, GFX_STAGE_GS, GFX_STAGE_FS, GFX_STAGE_CS };
enum { GFX_TEX_1D = 1, GFX_TEX_1D_ARRAY, GFX_TEX_BUFFER, GFX_TEX_2D, GFX_TEX_2D_ARRAY, GFX_TEX_2D_MS,
       GFX_TEX_2D_MS_ARRAY, GFX_TEX_3D, GFX_TEX_CUBE, GFX_TEX_CUBE_ARRAY };   // gfx_shader.c tex_names order
enum { GFX_TYPE_FLOAT, GFX_TYPE_SINT, GFX_TYPE_UINT };
typedef struct {                                           // the translator's answers (Program.cs Accessor)
    uint8_t tex_type[32], img_type[32], img_format[32];    // per c2 slot; 0 = not asked; types are GFX_TEX_*,
                                                           // img_format is Ryujinx TextureFormat
    uint8_t attr_type[32], frag_out_type[8];               // GFX_TYPE_*
    uint16_t local[3]; uint32_t shared_bytes;
    uint8_t depth_minus_w;
    uint8_t mvprev;                                        // VS: also write last frame's position (patch 0015,
                                                           // vk_mvprev.c); packed as bit 7 of the depth_minus_w byte
} GfxShaderAnswers;
typedef struct GfxShader GfxShader;                        // SPIR-V words + parsed reflection; owned by the cache
const GfxShader *gfx_shader_get(int stage, const uint8_t *control, const uint8_t *code, uint64_t code_size,
                                const uint8_t *c1, const GfxShaderAnswers *a);   // blocks; NULL on failure (counted)
// Translator answers for this device (vk_caps.c): shaderFloat64, storage offset rounding, subgroup size per vs/fs/cs.
void gfx_shader_set_host(int float64, uint32_t sbuf_align, const uint32_t subgroup[3], uint32_t gather_bits, int zero_locals);
const uint8_t *gfx_shader_key(const GfxShader *s);          // the 32-byte cache key (stable while the translator is)
const uint32_t *gfx_shader_spirv(const GfxShader *s, uint64_t *words);
void gfx_shader_booted(void);                                // the boot's pipelines are made: keeps fewer words
void gfx_shader_spirv_done(const GfxShader *s);             // after each gfx_shader_spirv: the words may go
uint64_t gfx_shader_failures(void);                         // failed translations; feeds GfxStats.shader_failures
// Reflection: parsed once per shader from the translator's .res.json and the SPIR-V before it enters the cache.
enum { GFX_RES_UBO, GFX_RES_SSBO, GFX_RES_TEX, GFX_RES_IMG, GFX_RES_KINDS };
typedef struct {
    uint16_t set, binding;      // as the SPIR-V decorates them: set 0, bindings from 1 per shader (0: support buffer)
    int16_t slot;               // UBO: c[slot]; SSBO: storage buffer index; TEX: c2 combined slot (handle at 0x20 + 8 slot)
                                // or separate texture slot (0x168 + 8 slot), whichever of the handle's two offsets is one
                                // ; IMG: image slot (0x120 + 8 slot); -1: other
    uint16_t type;              // TEX/IMG: Ryujinx SamplerType: 1 1D, 2 buffer, 3 2D, 4 3D, 5 cube | 0x100 array,
                                // 0x200 multisample, 0x400 shadow
    uint8_t format;             // IMG: declared format as a GfxShaderAnswers.img_format code, 0 unknown
    uint8_t flags;              // SSBO: 1 written; TEX/IMG: Ryujinx TextureUsageFlags (4 image store, 8 coherent)
    int32_t cbuf_slot;          // TEX/IMG: constant buffer of the handle as Ryujinx packs it (texture cbuf | (sampler cbuf
                                // + 1) << 16; -1: bound texture buffer); SSBO: of its address
    uint32_t handle;            // TEX/IMG: raw packed handle (word offsets off0 | off1 << 14 | handle type << 28, Ryujinx
                                // TextureHandle; all 32 bits); SSBO: address offset in words
    uint16_t count;             // descriptors (array length)
    uint8_t separate;           // TEX: texture and sampler handles are separate
    int16_t samp_slot;          // TEX: separate sampler slot (handle at 0x568 + 8 slot), -1: the sampler comes with
                                // the texture's handle (combined); `slot` is then the texture slot (combined or separate)
} GfxShaderRes;
typedef struct { uint8_t type, comps, packed; } GfxShaderIo;   // GFX_TYPE_*, components, 1 with a Component decoration
// idle: for something that may be drawn one day, so the read shares the disk with the RomFS's read-ahead and does not stop it
const GfxShader *gfx_shader_packed(const uint8_t key[32], int idle);
void gfx_shader_warm(const uint8_t *const *keys, uint32_t n);   // reads those the pack has, many at once
void gfx_shader_ahead(int stage, const uint8_t *control, const uint8_t *code, uint32_t len);   // reads it in the background
int gfx_shader_reading(int stage, const uint8_t *control, const uint8_t *code, uint64_t code_size,
                       const GfxShaderAnswers *a);              // 1: it is being read, a draw may come back later
void gfx_shader_ahead_stats(uint64_t *ahead, uint64_t *none);   // read ahead; not in the pack under the usual answers
// A program stage the game made (hashed ahead of its first draw), and a look-up that never translates or records a miss
int gfx_shader_note(int stage, const uint8_t *control, const uint8_t *code, uint64_t code_size, uint8_t h[32]);
const GfxShader *gfx_shader_peek(int stage, const uint8_t *control, const uint8_t *code, uint64_t code_size,
                                 const GfxShaderAnswers *a);
// 1 when gfx_shader_get noted a miss since the last call, with the name (as a key) of its miss record; else 0
int gfx_shader_missed(uint8_t name[32]);
// 1: the last gfx_shader_get gave NULL only because its pack entry could not be read just now (not to be remembered)
int gfx_shader_unread(void);
int gfx_shader_stage(const GfxShader *s);                   // GFX_STAGE_VS, GFX_STAGE_FS or GFX_STAGE_CS
int gfx_shader_resources(const GfxShader *s, int kind, const GfxShaderRes **res);   // count of GFX_RES_* kind; array in *res
uint32_t gfx_shader_slot_mask(const GfxShader *s);                    // texture/image slots whose type its translation read
uint32_t gfx_shader_inputs(const GfxShader *s, GfxShaderIo io[32]);    // Input Locations (VS attributes, FS varyings) as a mask
uint32_t gfx_shader_outputs(const GfxShader *s, GfxShaderIo io[32]);   // Output Locations (VS varyings, FS colour targets)
void gfx_shader_local_size(const GfxShader *s, uint32_t local[3]);     // CS: the LocalSize execution mode; 1, 1, 1 otherwise
void gfx_shader_stats(uint64_t *ok, uint64_t *failed, uint64_t *disk_hits, uint64_t *translated);   // Counts so far
void gfx_shader_pack_stats(uint64_t *from_pack, uint64_t *misses);   // Entries read from the shader pack, misses
// FF_SHADER_HARVEST=<dir>: program stages the game sets (nvnProgramSetShaders) that the pack / cache lack under
// default answers go to <dir> as miss records (nx2j shaders misses). code_size: the readable bytes at code.
int gfx_shader_harvesting(void);
void gfx_shader_harvest(int stage, const uint8_t *control, const uint8_t *code, uint64_t code_size);

// ---- back end (gfx_null.c, vk_*.c). Called by the NVN front end (nvn_api_*.c, nvn_ext.c) on guest threads.
typedef struct {
    const char *name;
    int  (*pool_init)(pool_t *p);                          // 0 fails MemoryPoolInitialize
    void (*pool_fini)(pool_t *p);
    int  (*pool_map_virtual)(pool_t *v, int n, const void *requests);   // NVNmappingRequest[n], 0x28 bytes each
    void (*texture_register)(int id, const tex_t *t, const view_t *v);
    void (*sampler_register)(int id, const samp_par *s);
    void (*texture_release)(const tex_t *t);
    void (*program_release)(const prog_t *p);
    void (*program_set)(const prog_t *p);                  // The game made a program (may be NULL)
    void (*program_bound)(const prog_t *p);                // ... and binds it for the first time (may be NULL)
    uint64_t (*submit)(const uint64_t *handles, int n);    // replays; returns this submission's fence value
    int  (*fence_wait)(uint64_t value, uint64_t timeout_ns);   // 1 reached; caller has given its core up
    uint64_t (*fence_done)(void);                          // highest value whose side effects are written
    // Queues the present and returns at once; the host present goes out at at_ns (kern_now_ns clock), at once when that
    // has passed or at_ns is 0.
    void (*present)(const tex_t *t, const int crop[4], uint64_t at_ns);
    void (*finish)(void);
    void (*read_texels)(const tex_t *t, const view_t *v, const NVNcopyRegion *r, uint8_t *dst, uint64_t row, uint64_t img);
    void (*write_texels)(const tex_t *t, const view_t *v, const NVNcopyRegion *r, const uint8_t *src, uint64_t row, uint64_t img);
    void (*guest_written)(uint64_t addr, uint64_t size);   // host wrote pool storage (3.2)
    void (*guest_read)(uint64_t addr, uint64_t size);      // the CPU reads pool storage: GPU-written texels go there first
    // The CPU waited for fence: small render targets written by work up to it go to their storage (vk_texture.c
    // vk_texture_write_back_small).
    void (*cpu_synced)(uint64_t fence);
} GfxBackend;
extern const GfxBackend gfx_null_backend, gfx_vulkan_backend;
const GfxBackend *gfx_backend(void);                       // FF_GPU=null|vulkan (default vulkan)

// ---- NVN front end (nvn_procs.c)
void nvn_procs_register(void);                             // hostfn_register every proc; before hostfn_seal
uint64_t nvn_proc_address(const char *name);               // synthetic host address of a proc, 0 for an unknown name

// ---- statistics and frames (nvn_api_*.c, vk_*.c; boot.c prints them)
typedef struct { uint64_t frames, nvn_calls, nvn_distinct, unimplemented, validation_errors, shader_failures,
                 draws_skipped; } GfxStats;
GfxStats gfx_stats(void);
void rt_frame_presented(const tex_t *t, uint64_t n);       // gfx_compat.c: after every present; FF_FRAMES=n ends the run
