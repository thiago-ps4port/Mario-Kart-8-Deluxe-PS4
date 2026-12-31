// Who plays, and the screen that asks for a missing controller: players.h.
#include <stdio.h>
#include <string.h>

#include "intro.h"
#include "menu_lang.h"
#include "players.h"
#include "rt.h"

#define FADE_NS 150000000ull
#define FULL_NS 600000000ull    // all are there: the screen says so for a moment
#define DRAW_NS 16000000ull

static PlatMutex g_lock;        // zeroed: valid on both platforms
static struct {
    int seat[PLAYERS_MAX];      // the controller each player has
    int n;                      // players at most, by the program's last controller screen
    uint8_t there[PLAYERS_MAX]; // by player, at the last tick
    uint8_t held[PLAYERS_MAX];  // hidden from the program until every button is released
    uint32_t gen;
    // the screen: open while there is a done
    void (*done)(void *ctx, int players);
    void *ctx;
    PlayersAsk ask;
    int back_free;              // the back button was up since it opened
    uint64_t opened, closed, full, drawn;
} P = {.seat = {0, 1, 2, 3}, .n = 1};

static void swap_seats(int a, int b) {
    int c = P.seat[a];
    P.seat[a] = P.seat[b], P.seat[b] = c;
    P.held[a] = P.held[b] = 1;   // (the press that asked for the place is not one for the game)
    rt_log("players: player %d has controller %d now", a + 1, P.seat[a] + 1);
}

void players_read(HostPad pad[PLAYERS_MAX]) {
    HostPad c[PLAYERS_MAX];
    for (int i = 0; i < PLAYERS_MAX; i++) {
        host_input_pad(i, &c[i]);
        host_input_script(i, &c[i]);   // FF_INPUT_SCRIPT presses on top
        intro_pad(i, &c[i]);
    }
    plat_mutex_lock(&g_lock);
    const int n = P.done ? P.ask.least : P.n;
    for (int q = 1; q < PLAYERS_MAX && n == 1 && c[0].there; q++)
        if (!P.seat[q]) swap_seats(0, q);
    for (int p = 0; p < n; p++)
        for (int q = n; q < PLAYERS_MAX && !c[P.seat[p]].there; q++)
            if (c[P.seat[q]].there && (P.done || c[P.seat[q]].buttons)) swap_seats(p, q);
    for (int p = 0; p < PLAYERS_MAX; p++) {
        pad[p] = c[P.seat[p]];
        // a single player's controller only has nothing pressed while it is away: no program stops for it
        pad[p].connected = p < P.n || (P.done && p < P.ask.most) ? pad[p].there || (P.n == 1 && !p && c[0].connected) : 0;
        if (pad[p].there == P.there[p]) continue;
        P.there[p] = (uint8_t)pad[p].there;
        P.gen++;
        rt_log("players: player %d: controller %d is %s", p + 1, P.seat[p] + 1, pad[p].there ? "there" : "gone");
    }
    plat_mutex_unlock(&g_lock);
}

static int enough(void) {
    for (int p = 0; p < P.ask.least; p++)
        if (!P.there[p]) return 0;
    return 1;
}

static int answer(void) {   // the number of players
    int n = 0;
    for (int p = 0; p < P.ask.most; p++) n += P.there[p];
    P.n = P.ask.most > 1 ? P.ask.most : 1;
    P.gen++;
    return n > 1 ? n : 1;
}

static void close_screen(uint64_t now) {
    P.done = NULL, P.ctx = NULL;
    P.closed = now;
    P.gen++;
}

int players_ask(const PlayersAsk *ask, void (*done)(void *, int), void *ctx) {
    plat_mutex_lock(&g_lock);
    P.ask = *ask;
    if (P.ask.most > PLAYERS_MAX) P.ask.most = PLAYERS_MAX;
    if (P.ask.least > P.ask.most) P.ask.least = P.ask.most;
    int n = -1;
    const int before = P.n;
    if (P.ask.most <= 1 || enough()) n = answer();   // (one player goes on without: players_read)
    else {
        P.done = done, P.ctx = ctx;
        P.opened = plat_now_ns(), P.full = 0, P.back_free = 0;
        P.gen++;
        rt_log("players: the screen asks for %d controllers", P.ask.least);
    }
    const int other = P.n != before;
    plat_mutex_unlock(&g_lock);
    if (other) plat_sleep_ns(20000000);   // (the program sees them by the answer: the sampling thread comes every 5 ms)
    return n;
}

int players_ask_end(void *ctx) {
    plat_mutex_lock(&g_lock);
    const int open = P.done && P.ctx == ctx;
    if (open) close_screen(plat_now_ns());
    plat_mutex_unlock(&g_lock);
    return open;
}

void players_screen(HostPad pad[PLAYERS_MAX], uint64_t now) {
    int draw = 0;
    plat_mutex_lock(&g_lock);
    if (P.done) {
        int back = 0;
        for (int p = 0; p < PLAYERS_MAX; p++) back |= (pad[p].buttons & PAD_B) != 0, P.held[p] = 1;
        P.back_free |= !back;
        if (!enough()) P.full = 0;
        else if (!P.full) P.full = now;
        const int full = P.full && now - P.full >= FULL_NS;
        if (full || (back && P.back_free)) {
            void (*done)(void *, int) = P.done;
            void *ctx = P.ctx;
            const int n = full ? answer() : 0;
            rt_log("players: the screen closes: %s", full ? "all are there" : "canceled");
            close_screen(now);
            done(ctx, n);
        } else if (now - P.drawn >= DRAW_NS) draw = 1, P.drawn = now;
    }
    for (int p = 0; p < PLAYERS_MAX; p++) {
        if (!P.held[p]) continue;
        if (!P.done && !pad[p].buttons) P.held[p] = 0;
        else pad[p].buttons = 0, pad[p].lx = pad[p].ly = pad[p].rx = pad[p].ry = 0;
    }
    plat_mutex_unlock(&g_lock);
    if (draw) host_present_again();
}

static float alpha_now(uint64_t now) {
    if (P.done) return now - P.opened < FADE_NS ? (float)(now - P.opened) / FADE_NS : 1.f;
    return P.closed && now - P.closed < FADE_NS ? 1.f - (float)(now - P.closed) / FADE_NS : 0.f;
}

int players_view(PlayersView *v) {
    memset(v, 0, sizeof *v);
    int seat[PLAYERS_MAX];
    plat_mutex_lock(&g_lock);
    v->alpha = alpha_now(plat_now_ns());
    v->ask = P.ask;
    memcpy(v->there, P.there, sizeof v->there);
    memcpy(seat, P.seat, sizeof seat);
    plat_mutex_unlock(&g_lock);
    if (v->alpha <= 0.f) return 0;
    for (int p = 0; p < v->ask.least; p++) host_input_who(seat[p], v->who[p], sizeof v->who[p]);
    v->confirm_circle = host_input_confirm_is_circle();
    return 1;
}

int players_moving(void) {
    plat_mutex_lock(&g_lock);
    const float a = alpha_now(plat_now_ns());
    plat_mutex_unlock(&g_lock);
    return a > 0.f && a < 1.f;
}

uint32_t players_generation(void) { return __atomic_load_n(&P.gen, __ATOMIC_RELAXED); }

void players_line(int player, char *out, size_t n) {
    plat_mutex_lock(&g_lock);
    const int there = P.there[player], seat = P.seat[player], plays = player < P.n;
    plat_mutex_unlock(&g_lock);
    char who[24];
    host_input_who(seat, who, sizeof who);
    const char *more = plays ? "" : menu_tr(" \xc2\xb7 waits for a game of two");
    if (!there) snprintf(out, n, "%s", menu_tr(player ? "None \xc2\xb7 press a second controller's PS button" : "No controller"));
    else if (who[0]) snprintf(out, n, menu_tr("%s's controller%s"), who, more);
    else snprintf(out, n, menu_tr("Controller %d%s"), seat + 1, more);
}
