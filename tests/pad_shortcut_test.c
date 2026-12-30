// runtime/pad_shortcut.c with a scripted pad, sampled every 5 ms as services_hid.c does (test_pad.py runs it). A script is
// a list of presses "button from-to" in ms; what the game sees of a button is given back the same way.
#include <stdio.h>
#include <string.h>

#include "pad_shortcut.h"
#include "services_host.h"

#define MS 1000000ull
#define END 1500
typedef struct { uint64_t button; int from, to; } Press;
#define T PAD_MINUS     // the touchpad
#define S PAD_STICK_R

static int bad;
static struct { int n, from[8], to[8]; } seen[16];
static int fires[PAD_SHORTCUTS], fired_at[PAD_SHORTCUTS];

static void run(const Press *p, int n, int hide_from, int hide_to) {
    static uint64_t t0 = 1000 * MS;
    memset(seen, 0, sizeof seen), memset(fires, 0, sizeof fires);
    uint64_t last = 0;
    for (int ms = 0; ms < END; ms += 5) {
        uint64_t down = 0;
        for (int i = 0; i < n; i++)
            if (ms >= p[i].from && ms < p[i].to) down |= p[i].button;
        unsigned fired;
        uint64_t game = pad_shortcut_step(down, t0 + (uint64_t)ms * MS, &fired);
        for (int s = 0; s < PAD_SHORTCUTS; s++)
            if (fired & 1u << s) fires[s]++, fired_at[s] = ms;
        if (ms >= hide_from && ms < hide_to) pad_shortcut_hide(), game = 0;   // the menu has the pad
        for (int b = 0; b < 16; b++) {
            int on = game >> b & 1, was = last >> b & 1;
            if (on && !was) seen[b].from[seen[b].n & 7] = ms;
            if (!on && was) seen[b].to[seen[b].n++ & 7] = ms;
        }
        last = game;
    }
    t0 += END * MS;
}

static void want(int ok, const char *what) {
    if (ok) return;
    bad = 1;
    printf("FAILED %s:", what);
    for (int b = 0; b < 16; b++)
        for (int i = 0; i < seen[b].n && i < 8; i++) printf(" button %d %d-%d", b, seen[b].from[i], seen[b].to[i]);
    printf("; capture %d at %d, menu %d at %d\n", fires[0], fired_at[0], fires[1], fired_at[1]);
}
static int none(void) {
    for (int b = 0; b < 16; b++)
        if (seen[b].n) return 0;
    return 1;
}
static int bit(uint64_t button) { return __builtin_ctzll(button); }
static int once(uint64_t button, int from, int to) {
    int b = bit(button);
    return seen[b].n == 1 && seen[b].from[0] == from && seen[b].to[0] == to;
}
static void done(const char *name) {
    printf("%s %s\n", bad ? "bad" : "ok", name);
    bad = 0;
}
#define RUN(...) run((Press[]){__VA_ARGS__}, sizeof((Press[]){__VA_ARGS__}) / sizeof(Press), 0, 0)

int main(void) {
    pad_shortcut_set(PAD_SHORTCUT_CAPTURE, T | S);
    pad_shortcut_set(PAD_SHORTCUT_MENU, PAD_STICK_L | PAD_STICK_R);
    int wait = (int)(PAD_SHORTCUT_WAIT / MS);

    for (int gap = 0; gap < wait; gap += 5)       // in either order, up to the wait apart, released in either order
        for (int k = 0; k < 4; k++) {
            RUN({k & 1 ? T : S, 100, 400 + (k & 2 ? 0 : 200)}, {k & 1 ? S : T, 100 + gap, 500});
            want(none() && fires[0] == 1 && fired_at[0] == 100 + gap && !fires[1], "together");
        }
    RUN({T, 100, 130}, {S, 110, 140});            // a very short one
    want(none() && fires[0] == 1, "short");
    RUN({PAD_STICK_L, 100, 300}, {S, 150, 320});
    want(none() && fires[1] == 1 && !fires[0], "the other shortcut");
    done("shortcut");

    RUN({S, 100, 600}, {T, 300, 350}, {T, 400, 450});   // held first: the game saw it, and it ends for the game too
    want(once(S, 100 + wait, 300) && !seen[bit(T)].n && fires[0] == 1, "held, then the other one twice");
    RUN({S, 100, 300}, {T, 200, 300}, {S, 400, 700}, {T, 410, 700});
    want(none() && fires[0] == 2, "twice");
    done("held");

    RUN({T, 100, 105});                           // taps: one and two samples, a usual one, just before the wait ends
    want(once(T, 105, 155) && !fires[0], "one sample");
    RUN({T, 100, 110});
    want(once(T, 110, 160), "two samples");
    RUN({T, 100, 190});
    want(once(T, 190, 280), "a tap as long as it was");
    RUN({T, 100, 100 + wait - 5});
    want(seen[bit(T)].n == 1 && seen[bit(T)].from[0] == 100 + wait - 5, "just under the wait");
    RUN({T, 100, 100 + wait + 5});
    want(once(T, 100 + wait, 150 + wait), "just over the wait");
    RUN({S, 100, 700});
    want(once(S, 100 + wait, 700), "held alone");
    RUN({T, 100, 130}, {T, 200, 230}, {T, 300, 330});   // fast taps stay apart
    want(seen[bit(T)].n == 3 && !fires[0], "three taps");
    for (int i = 0; i < 2; i++) want(seen[bit(T)].from[i + 1] - seen[bit(T)].to[i] >= 35, "the pause between taps");
    RUN({T, 100, 180}, {S, 200, 280});            // one after the other is no shortcut
    want(once(T, 180, 260) && once(S, 280, 360) && !fires[0], "one after the other");
    done("alone");

    RUN({PAD_A, 100, 105}, {PAD_A, 110, 300}, {PAD_L, 200, 205});   // buttons of no shortcut are not touched
    want(seen[0].n == 2 && seen[0].from[0] == 100 && seen[0].to[0] == 105 && seen[0].from[1] == 110 &&
         seen[0].to[1] == 300 && once(PAD_L, 200, 205), "other buttons");
    done("others");

    // the menu: what is pressed in it stays there, a button held when it closes too, and its own shortcut closes it
    run((Press[]){{T, 200, 240}, {S, 480, 700}, {PAD_A, 450, 650}, {PAD_B, 800, 900}}, 4, 100, 500);
    want(!seen[bit(T)].n && !seen[bit(S)].n && !seen[0].n && once(PAD_B, 800, 900), "in the menu");
    run((Press[]){{PAD_STICK_L, 300, 400}, {PAD_STICK_R, 340, 420}}, 2, 100, 500);
    want(none() && fires[1] == 1, "closes the menu");
    done("menu");

    pad_shortcut_set(PAD_SHORTCUT_CAPTURE, 0);    // off: the touchpad passes at once again
    RUN({T, 100, 105}, {S, 100, 300});
    want(once(T, 100, 105) && once(S, 100 + wait, 300) && !fires[0], "off");
    pad_shortcut_set(PAD_SHORTCUT_CAPTURE, PAD_L | PAD_R | PAD_STICK_R);
    RUN({PAD_L, 100, 500}, {PAD_R, 160, 480}, {S, 210, 400});
    want(none() && fires[0] == 1 && fired_at[0] == 210, "three buttons");
    done("settings");
    return 0;
}
