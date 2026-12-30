// Pad shortcuts: buttons that together are the toolkit's (the frame capture, the quick menu) and one by one the game's.
//
// Nobody presses two buttons in the same 5 ms sample, and a game acts on the first sample that has a press. So the press
// of a button that is in a shortcut waits PAD_SHORTCUT_WAIT for the others; other buttons pass at once. Then
//   - the shortcut comes together: it fires once, and the game sees none of its buttons until all of them are released
//     (one that was held longer than the wait is released for the game at that moment);
//   - the button is released first (a tap): the game gets the press now, as long as it was;
//   - neither: the game gets the press when the wait is over, and the release when it happens.
// A press or a pause between two presses never reaches the game shorter than its next look at the pad can be.
#pragma once
#include <stdint.h>

#define PAD_SHORTCUT_WAIT 120000000ull   // ns; two thumbs that mean "together" are under 0.1 s apart

enum { PAD_SHORTCUT_CAPTURE, PAD_SHORTCUT_MENU, PAD_SHORTCUTS };

// The buttons (PAD_*, services_host.h) of a shortcut, 0: none. Any thread.
void pad_shortcut_set(int which, uint64_t buttons);
// One sample of the pad: `down` is what the player holds. Returns what the game may see; bit n of *fired is set when
// shortcut n came together in this sample. One thread (services_hid.c).
uint64_t pad_shortcut_step(uint64_t down, uint64_t now, unsigned *fired);
// The game does not see this sample (the quick menu has the pad): presses that wait are dropped, and what is held now
// stays hidden until it is released.
void pad_shortcut_hide(void);
