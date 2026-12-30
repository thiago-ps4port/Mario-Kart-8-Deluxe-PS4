// Where a program's SDK puts the handles of the bound textures in the uniform buffer c[2] (8 bytes each): combined
// texture and sampler handles from C2_COMB, images from C2_IMG, separate textures from C2_TEX, separate samplers from
// C2_SAMP ([gfx] c2_layout in game.toml). Each table ends where the next one begins.
#pragma once
#include "../profile.h"

enum {
    C2_BYTES = 0x800,
    C2_COMB = NX_C2_COMB, C2_IMG = NX_C2_IMG, C2_TEX = NX_C2_TEX, C2_SAMP = NX_C2_SAMP,
    C2_COMBS = (C2_IMG - C2_COMB) / 8 < 32 ? (C2_IMG - C2_COMB) / 8 : 32,
    C2_IMGS = (C2_TEX - C2_IMG) / 8 < 16 ? (C2_TEX - C2_IMG) / 8 : 16,
    C2_TEXS = (C2_SAMP - C2_TEX) / 8 < 128 ? (C2_SAMP - C2_TEX) / 8 : 128,
    C2_SAMPS = (C2_BYTES - C2_SAMP) / 8 < 32 ? (C2_BYTES - C2_SAMP) / 8 : 32,
    C2_DEFAULT = C2_COMB == 0x20 && C2_IMG == 0x120 && C2_TEX == 0x168 && C2_SAMP == 0x568,
};
_Static_assert(C2_COMB < C2_IMG && C2_IMG < C2_TEX && C2_TEX < C2_SAMP && C2_SAMP < C2_BYTES,
               "[gfx] c2_layout: ascending offsets below 0x800");
