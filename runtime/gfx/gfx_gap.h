// What a program asks of NVN that this layer leaves out or draws differently, so that the picture is wrong. gfx_gap()
// counts it by kind and logs the first three different ones of each kind with the shaders in use; the counts are logged
// again when the back end's counters are, and every 5 s while they grow (gfx_compat.c). [gfx] strict in game.toml
// (NX_GFX_STRICT) or FF_GFX_STRICT=1 ends the program at the first one, FF_GFX_STRICT=0 never does.
// Draws and dispatches left out because their shader is missing are only counted (gfx_gap_count): gfx_shader.c logs
// and records the shaders, for the next pack.
//
// Call it behind the test for the case: a program that asks for nothing special pays for that test only.
#pragma once
#include "gfx.h"

#define GFX_GAPS(X)                                                                                                  \
    X(DEPTH_MODE, "depth mode") X(POOL, "second descriptor pool")                                                    \
    X(VIEWPORT, "more viewports, scissors or depth ranges") X(STAGE, "geometry or tessellation stage")               \
    X(LAYER, "layered drawing") X(COUNTER, "counter") X(HANDLE, "resource handle") X(BUFFER, "storage buffer")       \
    X(VIRTUAL, "virtual memory pool") X(ALPHA_TEST, "alpha test") X(LOGIC_OP, "logic operation")                     \
    X(VIEW, "texture view") X(FORMAT, "format") X(SAMPLER, "sampler") X(RASTER, "rasteriser state")                  \
    X(VERTEX, "vertex input") X(CLEAR, "partial clear") X(COPY, "copy") X(DRAW, "draw left out") X(PROC, "NVN function")  \
    X(SHADER, "draw or dispatch without its shader")

enum GfxGap {
#define X(id, text) GAP_##id,
    GFX_GAPS(X)
#undef X
    GAP_COUNT
};

void gfx_gap(enum GfxGap kind, const char *detail, ...) __attribute__((cold, format(printf, 2, 3)));
void gfx_gap_count(enum GfxGap kind);   // for the totals alone
void gfx_gap_totals(void);   // logs the counts when they changed since the last call

// The shaders of the draw (vertex, fragment) or dispatch (compute, NULL) this thread is replaying, for the log lines
extern _Thread_local const GfxShader *gfx_gap_shaders[2];
