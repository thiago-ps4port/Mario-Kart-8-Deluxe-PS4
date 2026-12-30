#include "pad_shortcut.h"

#define BUTTONS 16                  // PAD_A .. PAD_DOWN
#define PRESS_MIN 50000000ull       // ns: a game that looks 30 times a second sees it
#define PAUSE_MIN 35000000ull

static uint64_t g_combo[PAD_SHORTCUTS];
static int g_latched[PAD_SHORTCUTS];   // fired, and not all of its buttons are released yet
static struct {
    enum { UP, WAITS, GIVEN, HIDDEN } st;
    uint64_t t0;                    // when it was pressed
    uint64_t owed;                  // a press the game has not seen yet: how long it lasts at least
    int out, live;                  // what the game sees; live: as long as the button is held
    uint64_t until, off_t;          // the earliest end of what it sees; when that ended
} g_btn[BUTTONS];

void pad_shortcut_set(int which, uint64_t buttons) {
    if (which >= 0 && which < PAD_SHORTCUTS) __atomic_store_n(&g_combo[which], buttons & 0xffff, __ATOMIC_RELAXED);
}

static void hide(int i, int down) {
    g_btn[i].st = down ? HIDDEN : UP;
    g_btn[i].owed = g_btn[i].until = 0;
    g_btn[i].live = 0;
}

void pad_shortcut_hide(void) {
    for (int i = 0; i < BUTTONS; i++) hide(i, g_btn[i].st != UP);
}

uint64_t pad_shortcut_step(uint64_t down, uint64_t now, unsigned *fired) {
    uint64_t in_combo = 0, taken = 0, game = down & ~0xffffull;
    *fired = 0;
    for (int s = 0; s < PAD_SHORTCUTS; s++) {
        uint64_t c = __atomic_load_n(&g_combo[s], __ATOMIC_RELAXED);
        if (!(down & c)) g_latched[s] = 0;
        else if (!g_latched[s] && (down & c) == c) g_latched[s] = 1, *fired |= 1u << s;
        in_combo |= c;
        if (g_latched[s]) taken |= c;
    }
    for (int i = 0; i < BUTTONS; i++) {
        const uint64_t bit = 1ull << i;
        const int d = (down & bit) != 0;
        if (taken & bit) hide(i, d);
        switch (g_btn[i].st) {
        case UP:
            if (!d) break;
            g_btn[i].t0 = now;
            g_btn[i].st = in_combo & bit ? WAITS : GIVEN;
            if (g_btn[i].st == GIVEN) g_btn[i].owed = 1;   // not in a shortcut: as the player presses it
            break;
        case WAITS:
            if (!d) {
                uint64_t n = now - g_btn[i].t0;
                g_btn[i].owed = n > PRESS_MIN ? n : PRESS_MIN;
                g_btn[i].st = UP;
            } else if (now - g_btn[i].t0 >= PAD_SHORTCUT_WAIT) {
                g_btn[i].owed = PRESS_MIN;
                g_btn[i].st = GIVEN;
            }
            break;
        default:
            if (!d) g_btn[i].st = UP;
        }
        if (g_btn[i].out && now >= g_btn[i].until && !(g_btn[i].live && g_btn[i].st == GIVEN))
            g_btn[i].out = g_btn[i].live = 0, g_btn[i].off_t = now;
        if (!g_btn[i].out && g_btn[i].owed && (g_btn[i].owed == 1 || now - g_btn[i].off_t >= PAUSE_MIN)) {
            g_btn[i].out = 1;
            g_btn[i].live = g_btn[i].st == GIVEN;
            g_btn[i].until = now + g_btn[i].owed;
            g_btn[i].owed = 0;
        }
        if (g_btn[i].out) game |= bit;
    }
    return game;
}
