// PNG files of pictures (diag_png.c): small enough for a slow disk, made fast enough for the PS4's CPU.
#pragma once
#include <stdint.h>

// The file of a w x h picture whose rows lie `stride` bytes apart, 4 bytes a pixel (R, G, B and one that is left out);
// *n is its size. Free it. NULL when there is no memory. Any thread.
uint8_t *png_make(const uint8_t *rgbx, uint32_t w, uint32_t h, uint64_t stride, uint64_t *n);
