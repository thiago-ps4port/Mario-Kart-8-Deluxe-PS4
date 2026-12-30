// The last pictures shown (shown.c). A fault that lasts a few pictures is gone before anyone can press the capture's
// shortcut, so every diag_shown-th picture is also scaled down into a ring in GPU memory, and a frame capture saves what
// the ring holds (diag/vk_diag.inc). It is the game's own picture: before the upscaler, the quick menu and the frame
// counter, and without generated frames. Only with a window. Everything on the presenting thread.
#pragma once
#include <stdint.h>

#include "overlay.h"

#define SHOWN_W 640
#define SHOWN_H 360
#define SHOWN_N 80   // 2.7 s at 60 pictures a second when every second one is kept; 70 MiB

typedef struct { uint64_t present, at_ns; } ShownAt;

void shown_next(uint64_t present, uint64_t now_ns, int every);   // before the window gets this picture (every 0: off)
void shown_record(VkCommandBuffer cb, const OvSource *s);        // the window records it (outside a render pass)
VkImage shown_image(int *n);                                     // the ring, in GENERAL, and how many pictures it holds
uint32_t shown_layer(int i, ShownAt *at);                        // where the i-th of them is, 0 the oldest
int shown_free(void);                                            // gives its memory back: 1 when it had any
