// Who plays (runtime/players.c) with the PS4's controllers (runtime/host_input_ps4.c) on a system made here, whose users
// sign in and out and whose controllers go away and come back. tests/test_pad.py builds and runs it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "players.h"
#include "rt.h"
#include "menu_lang.h"

const char *menu_tr(const char *en) { return en; }

#define DS4_CIRCLE 0x2000
#define DS4_CROSS 0x4000
#define TICK 5000000ull
enum { ANN = 0x11, BEN = 0x22, CEM = 0x33 };

// ---- the system
static uint64_t g_now;
static struct { int32_t user; int open, connected; uint32_t buttons; } g_ds4[3] = {{ANN}, {BEN}, {CEM}};
static int32_t g_users[4] = {ANN, -1, -1, -1};
static struct { int32_t type, user; } g_events[8];
static int g_nevents, g_opened, g_closed, g_drawn, g_motion;
static float g_sensors[6];                       // the first DS4's: g upwards, rad/s, in its own axes

typedef struct { uint32_t buttons; uint8_t rest[0x100]; } PadData;
_Static_assert(sizeof(PadData) > 0x78, "ScePadData");
int32_t scePadInit(void) { return 0; }
int32_t scePadOpen(int32_t user, int32_t type, int32_t index, void *param) {
    (void)type, (void)index, (void)param;
    for (int i = 0; i < 3; i++)
        if (g_ds4[i].user == user) return g_ds4[i].open++, g_opened++, i + 100;
    return -5;
}
int32_t scePadClose(int32_t handle) { return g_ds4[handle - 100].open--, g_closed++, 0; }
int32_t scePadReadState(int32_t handle, void *data) {   // the sticks at rest; connected at 0x4c
    uint8_t *d = data;
    if (!g_ds4[handle - 100].open) return -3;
    memset(d + 4, 0x80, 4);
    memcpy(d, &g_ds4[handle - 100].buttons, 4);
    if (handle == 100) memcpy(d + 0x1c, g_sensors, sizeof g_sensors);
    d[0x4c] = (uint8_t)g_ds4[handle - 100].connected;
    return 0;
}
int32_t scePadSetMotionSensorState(int32_t handle, uint8_t on) { return g_motion += on && handle >= 100, 0; }
int32_t scePadGetControllerInformation(int32_t handle, void *info) { (void)handle, (void)info; return -1; }
int32_t sceUserServiceInitialize(void *params) { (void)params; return 0; }
int32_t sceUserServiceGetInitialUser(int32_t *user) { return *user = ANN, 0; }
int32_t sceUserServiceGetEvent(void *event) { return g_nevents ? memcpy(event, &g_events[--g_nevents], 8), 0 : -7; }
int32_t sceUserServiceGetLoginUserIdList(int32_t users[4]) { return memcpy(users, g_users, sizeof g_users), 0; }
int32_t sceUserServiceGetUserName(int32_t user, char *name, size_t n) {
    return snprintf(name, n, "%s", user == ANN ? "Ann" : user == BEN ? "Ben" : "Cem"), 0;
}
int32_t sceSystemServiceParamGetInt(int32_t id, int32_t *value) { (void)id; return *value = 1, 0; }

uint64_t plat_now_ns(void) { return g_now; }
void plat_sleep_ns(uint64_t ns) { g_now += ns; }
const char *plat_getenv(const char *name) { (void)name; return NULL; }
void plat_mutex_lock(PlatMutex *m) { if (m->s[0]++) abort(); }
void plat_mutex_unlock(PlatMutex *m) { m->s[0]--; }
void rt_log(const char *format, ...) { (void)format; }
void host_input_script(int index, HostPad *pad) { (void)index, (void)pad; }
void intro_pad(int index, HostPad *pad) { (void)index, (void)pad; }
void host_present_again(void) { g_drawn++; }

static void sign(int32_t user, int in) {
    int i = 0;
    while (g_users[i] != (in ? -1 : user)) i++;
    g_users[i] = in ? user : -1;
    g_events[g_nevents].type = !in, g_events[g_nevents++].user = user;
}

// ---- the program's side
static HostPad g_pad[PLAYERS_MAX];
static int g_bad, g_answer;
static void run(int ms) {
    for (uint64_t end = g_now + (uint64_t)ms * 1000000; g_now < end; g_now += TICK) players_read(g_pad), players_screen(g_pad, g_now);
}
static void press(int k, uint32_t buttons, int ms) {
    g_ds4[k].buttons = buttons, run(ms), g_ds4[k].buttons = 0;
}
static void want(int yes, const char *what) {
    if (!yes) printf("    %s\n", what), g_bad = 1;
}
static int has(int player, const char *name) {   // whose controller the player has; NULL: none
    char line[80], owner[24];
    players_line(player, line, sizeof line);
    snprintf(owner, sizeof owner, "%s's controller", name ? name : "");
    return name ? g_pad[player].there && !strncmp(line, owner, strlen(owner)) : !g_pad[player].there;
}
static int plays(int player) { return g_pad[player].connected; }
static void done(void *ctx, int players) { want(ctx == &g_answer, "whose answer"), g_answer = players; }
static int ask(int least, int most) {
    PlayersAsk a = {.least = least, .most = most, .text = {"Cap", "Capper"}};
    g_answer = -1;
    return players_ask(&a, done, &g_answer);
}
static void says(const char *name) { printf("%s %s\n", g_bad ? "bad" : "ok", name), g_bad = 0; }

int main(void) {
    run(20);                                     // nobody has a controller: player 1 is there and presses nothing
    want(plays(0) && has(0, NULL) && !plays(1), "none");
    g_ds4[0].connected = 1, press(0, DS4_CROSS, 20);
    want(has(0, "Ann") && g_pad[0].buttons == PAD_A, "one");
    g_ds4[1].connected = 1, sign(BEN, 1), run(200);
    want(has(1, "Ben") && plays(0) && !plays(1), "the second one signs in, and does not disturb the first");
    says("users");

    g_ds4[0].connected = 0, run(20);             // player 1's battery is empty: the other one goes on
    want(plays(0) && has(0, NULL) && has(1, "Ben"), "gone");
    press(1, DS4_CROSS, 20);
    want(has(0, "Ben") && has(1, NULL) && !g_pad[0].buttons, "takes the place, and the press is not the game's");
    run(10), press(1, DS4_CROSS, 20);
    want(g_pad[0].buttons == PAD_A, "the next one is");
    g_ds4[0].connected = 1, run(20);
    want(has(0, "Ann") && has(1, "Ben"), "and gives it back");
    says("one player");

    want(ask(0, 1) == 1 && ask(2, 2) == 2, "enough are there");
    run(10);
    want(plays(0) && plays(1) && !plays(2), "both play");
    g_ds4[1].buttons = DS4_CROSS, run(10);
    want(g_pad[1].buttons == PAD_A && !g_pad[0].buttons, "each has buttons of its own");
    g_ds4[1].buttons = 0, run(10);
    ask(0, 1), run(10);
    want(plays(0) && !plays(1), "one again");
    ask(2, 2), run(10);
    g_ds4[0].connected = 0, run(20);             // with two players each keeps the place
    press(1, DS4_CROSS, 20);
    want(!plays(0) && has(1, "Ben") && plays(1), "player 1 is away");
    want(ask(1, 4) == -1 && players_ask_end(&g_answer), "one of up to four needs a controller too");
    want(ask(0, 1) == 1 && (run(10), plays(0)) && !plays(1), "a single one goes on");
    ask(0, 2), run(10);
    want(!plays(0) && plays(1), "and two again");
    want(ask(2, 2) == -1, "the screen");
    PlayersView v;
    run(300);
    want(players_view(&v) && v.alpha == 1 && v.ask.least == 2 && !v.there[0] && v.there[1] && !strcmp(v.who[1], "Ben") &&
         !strcmp(v.ask.text[1], "Capper") && !v.confirm_circle && g_drawn >= 15, "what it shows");
    g_ds4[1].buttons = DS4_CROSS, run(50);
    want(!g_pad[1].buttons && g_answer == -1, "the program sees nothing of it");
    g_ds4[0].connected = 1, run(300);
    want(g_answer == -1, "it shows that all are there");
    run(400);
    want(g_answer == 2 && has(0, "Ann") && has(1, "Ben") && !g_pad[1].buttons, "and goes by itself");
    g_ds4[1].buttons = 0, run(200);
    want(!players_view(&v), "it is gone");
    press(1, DS4_CROSS, 10);
    want(g_pad[1].buttons == PAD_A, "the program has the buttons again");
    says("two players");

    sign(BEN, 0), run(200);                      // the user leaves, another comes
    want(has(1, NULL) && !plays(1) && g_closed == 1, "signed out");
    press(0, DS4_CIRCLE, 10);
    want(ask(2, 2) == -1, "the screen again");
    g_ds4[0].buttons = DS4_CIRCLE, run(50);
    want(g_answer == -1, "a button that was held before does not close it");
    g_ds4[0].buttons = 0, run(10), g_ds4[0].buttons = DS4_CIRCLE, run(10);
    want(!g_answer && !g_pad[0].buttons, "canceled");
    run(20);
    want(!g_pad[0].buttons, "the program does not see that button");
    g_ds4[0].buttons = 0, run(20);
    want(ask(2, 2) == -1, "and again");
    g_ds4[2].connected = 1, sign(CEM, 1), run(900);
    want(g_answer == 2 && has(1, "Cem"), "a third one");
    want(ask(2, 4) == 2 && ask(3, 4) == -1, "three");
    want(players_ask_end(&g_answer) && !players_ask_end(&g_answer), "the program closes it");
    run(20);
    want(g_answer == -1, "without an answer");
    says("sign out");

    g_ds4[0].connected = 0, ask(0, 1), run(20);  // the user who started the program has none: any other may play
    press(2, DS4_CROSS, 20), run(20);
    want(has(0, "Cem") && has(1, NULL), "alone");
    want(ask(2, 2) == -1, "two of the others");
    g_ds4[1].connected = 1, sign(BEN, 1), run(900);
    want(g_answer == 2 && has(0, "Cem") && has(1, "Ben") && plays(0) && plays(1), "both play");
    g_ds4[0].connected = 1, run(50);
    want(has(0, "Cem") && has(1, "Ben") && has(2, "Ann") && !plays(2), "the first one comes back");
    ask(0, 1), run(20);
    want(has(0, "Ann"), "and is player 1 when one plays");
    want(g_opened == 4 && g_closed == 1, "opened once each");
    says("no first one");

    want(g_motion == g_opened && !g_pad[0].moves, "the sensors are asked for; one that says nothing has none");
    memcpy(g_sensors, (float[]){0, 1, 0, 0, 0, 0}, sizeof g_sensors), run(10);
    want(g_pad[0].moves && g_pad[0].acc[2] == -1 && !g_pad[0].acc[1] && !g_pad[0].gyro[0] && !g_pad[1].moves, "flat");
    memcpy(g_sensors, (float[]){.5f, 0, -.8f, 6.2831853f, 12.5663706f, 18.849556f}, sizeof g_sensors), run(10);
    const HostPad *p = &g_pad[0];                // its front up and its left side down; every axis to its place
    want(p->acc[0] == -.5f && p->acc[1] == -.8f && !p->acc[2], "gravity pulls to the back and to the left");
    want(p->gyro[0] > .999f && p->gyro[0] < 1.001f && p->gyro[1] < -2.999f && p->gyro[1] > -3.001f && p->gyro[2] > 1.999f &&
         p->gyro[2] < 2.001f, "turns a second");
    says("motion");
    return 0;
}
