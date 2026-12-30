// A short film before the program's first picture (intro.c; [boot] intro). It plays while the program is loaded behind
// it, and the program's own first picture and sound come when it is over.
#pragma once
#include <stdint.h>

#include "services_host.h"

void intro_start(void);          // main.c, as early as there is a log. Returns at once.
// The program is about to show a picture: waits for the end of the intro, if there is one.
void intro_hold_picture(void);
// 1: these samples are no silence and the intro plays, so they have to wait.
int intro_holds_sound(const int16_t *pcm, uint64_t samples);
void intro_pads(void);           // the caller reads the controllers from now on: the intro no longer does
// ... and shows each state to the intro, which leaves in it what is the program's: nothing while it plays, and
// afterwards no button that was pressed in it before that is let go.
void intro_pad(int index, HostPad *pad);

// ---- the screen it is shown on: the PS4's VideoOut without the GPU (gfx/platform/intro_screen_ps4.c); elsewhere a clock
// that ticks 60 times a second (intro_screen.c). One thread calls these.
enum { INTRO_BUFFERS = 4 };
typedef struct {
    uint32_t *px[INTRO_BUFFERS];   // B8G8R8A8, black at first. The CPU may not cache them: write only, in one go
    uint32_t w, h, pitch;          // pixels
} IntroScreen;
int intro_screen_open(IntroScreen *s);          // 0: there is none; the log says why
int intro_screen_flip(int buffer, int64_t n);   // flip n = 1, 2, 3, ...: it comes at the refresh after flip n - 1's
int64_t intro_screen_shown(uint64_t *when);     // the one on the screen, and when it came (plat_now_ns); -1: the program's
int intro_screen_close(void);                   // 0: a buffer is still on the screen, ask again later
void *intro_memory(uint64_t *n);                // *n bytes or more, page aligned; NULL: there is none
void intro_memory_free(void *p, uint64_t n);
uint64_t intro_process_ns(void);                // since the process started
