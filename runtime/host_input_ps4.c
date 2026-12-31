// PS4 controller sink (services_host.h host_input_pad): the DualShock 4 of up to four signed-in users through libScePad,
// each as a docked Pro Controller. The first is the initial user's, who started the program; the others are numbered as
// they sign in. Replaces the weak default in services_host.c; FF_INPUT_SCRIPT presses still add on top
// (players.c calls host_input_script after this and decides who is which player).
//
// Face buttons (FF_PAD_LAYOUT):
//   system (default)  follow the console's "Enter button" setting (Settings > System; Japanese consoles: Circle)
//   cross             Cross = A (confirm), Circle = B (back), Triangle = X, Square = Y   (Western PS4 habit)
//   circle            Circle = A, Cross = B, Triangle = X, Square = Y   (the Switch's own positions: A is east)
// Other buttons: L1 = L, R1 = R, L2 = ZL, R2 = ZR (digital, or the trigger past FF_PAD_TRIGGER, default 64 of 255),
// L3 = left stick click, R3 = right stick click, Options = Plus, touchpad click = Minus (the left half of the pad)
// or Plus (the right half) with FF_PAD_TOUCH=split; libScePad does not report Share to games (the system owns it).
// L3+R3 together (setting menu_combo) open the quick menu (quickmenu.c, called by services_hid.c after this): while
// it is open the game sees nothing pressed; Cross / Circle there follow the same layout (confirm = A).
// Motion: its accelerometer and gyroscope, turned to the Switch's axes and units (motion.c makes the rest of them).
// Sticks: radial dead zone of FF_PAD_DEADZONE percent (default the pad's own, else 10), rescaled to -32767..32767
// with up and right positive.
//
// The system gives every DS4 to a signed-in user (the PS button asks which), so another player is another user. Who is
// signed in is asked for on the first call (from the hid sampling thread), when the system tells of a sign-in or a
// sign-out, and every second; pads are opened and closed after that. A pad that is switched off or out of reach keeps its
// handle and says that it is not connected; the first one then still reads as connected with nothing pressed.
// Libraries: libScePad, libSceUserService, libSceSystemService (and libkernel).
// Compiled only by the PS4 build (FreeBSD target); empty on the Linux host, whose build takes every *.c.
#if defined(__PS4__) || defined(__ORBIS__) || defined(__FreeBSD__)
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rt.h"
#include "services_host.h"

// ---- libScePad / libSceUserService / libSceSystemService (OpenOrbis orbis/Pad.h, UserService.h, SystemService.h)
typedef struct {
    uint16_t x, y;
    uint8_t finger;
    uint8_t pad[3];
} PadTouch;
typedef struct {
    uint32_t buttons;
    uint8_t lx, ly, rx, ry;
    uint8_t l2, r2;
    uint16_t padding;
    float quat[4], acc[3], vel[3];   // vel: angular, rad/s
    struct {
        uint8_t fingers;
        uint8_t pad1[3];
        uint32_t pad2;
        PadTouch touch[2];
    } touch;
    uint8_t connected;
    uint64_t timestamp;
    uint8_t ext[16];
    uint8_t count;
    uint8_t unknown[15];
} PadData;   // OrbisPadData / ScePadData
typedef struct {
    float touchpad_density;
    uint16_t touch_w, touch_h;
    uint8_t deadzone_l, deadzone_r;
    uint8_t connection_type, count;
    int32_t connected, device_class;
    uint8_t unknown[8];
} PadInfo;   // OrbisPadInformation / ScePadControllerInformation

int32_t scePadInit(void);
int32_t scePadOpen(int32_t user, int32_t type, int32_t index, void *param);
int32_t scePadClose(int32_t handle);
int32_t scePadReadState(int32_t handle, PadData *data);
int32_t scePadGetControllerInformation(int32_t handle, PadInfo *info);
int32_t scePadSetMotionSensorState(int32_t handle, uint8_t on);
int32_t sceUserServiceInitialize(void *params);
int32_t sceUserServiceGetInitialUser(int32_t *user);
typedef struct { int32_t type, user; } UserEvent;           // type 0: signed in, 1: signed out
int32_t sceUserServiceGetEvent(UserEvent *event);           // an error when there is none
int32_t sceUserServiceGetLoginUserIdList(int32_t users[4]); // -1: an empty place
int32_t sceUserServiceGetUserName(int32_t user, char *name, size_t n);
int32_t sceSystemServiceParamGetInt(int32_t id, int32_t *value);

enum {
    DS4_L3 = 0x0002, DS4_R3 = 0x0004, DS4_OPTIONS = 0x0008, DS4_UP = 0x0010, DS4_RIGHT = 0x0020, DS4_DOWN = 0x0040,
    DS4_LEFT = 0x0080, DS4_L2 = 0x0100, DS4_R2 = 0x0200, DS4_L1 = 0x0400, DS4_R1 = 0x0800, DS4_TRIANGLE = 0x1000,
    DS4_CIRCLE = 0x2000, DS4_CROSS = 0x4000, DS4_SQUARE = 0x8000, DS4_TOUCHPAD = 0x100000,
};
#define SYSTEM_PARAM_LANG 1
#define SYSTEM_PARAM_ENTER_BUTTON_ASSIGN 1000   // 0: Circle, 1: Cross
#define PAD_TYPE_STANDARD 0

#define NO_USER -1

static struct {
    int circle_confirms;    // 1: Circle = A
    int touch_split;
    int dz_percent;         // < 0: the pad's own
    int trigger;
    int none;               // FF_PAD=none
} g_cfg;
static struct {
    int32_t user;           // NO_USER: the place is free
    int32_t handle;         // < 0: not open
    int32_t refused;        // scePadOpen's last error
    float dz_l, dz_r;       // dead zones as a fraction of full deflection
    uint16_t touch_w;
    int8_t connected;       // -1: not known yet
    int8_t moves;           // the log has its first motion
} g_pad[4] = {[0 ... 3] = {.user = NO_USER, .handle = -1}};

static int env_int(const char *name, int def) {
    const char *e = plat_getenv(name);
    return e && *e ? atoi(e) : def;
}

static void pad_config(void) {
    const char *layout = plat_getenv("FF_PAD_LAYOUT");
    if (layout && !strcmp(layout, "circle")) g_cfg.circle_confirms = 1;
    else if (layout && !strcmp(layout, "cross")) g_cfg.circle_confirms = 0;
    else {
        int32_t v = 1;
        int32_t r = sceSystemServiceParamGetInt(SYSTEM_PARAM_ENTER_BUTTON_ASSIGN, &v);
        g_cfg.circle_confirms = r == 0 && v == 0;
        rt_log("pad: console enter button %s (%#x)", r ? "unknown" : v == 0 ? "Circle" : "Cross", (unsigned)r);
    }
    const char *touch = plat_getenv("FF_PAD_TOUCH");
    g_cfg.touch_split = touch && !strcmp(touch, "split");
    g_cfg.dz_percent = env_int("FF_PAD_DEADZONE", -1);
    g_cfg.trigger = env_int("FF_PAD_TRIGGER", 64);
    const char *none = plat_getenv("FF_PAD");
    g_cfg.none = none && !strcmp(none, "none");
    rt_log("pad: DS4 layout %s confirms (A), dead zone %s, triggers at %d, touchpad %s", g_cfg.circle_confirms ?
           "Circle" : "Cross", g_cfg.dz_percent >= 0 ? "set" : "the pad's", g_cfg.trigger,
           g_cfg.touch_split ? "split Minus/Plus" : "Minus");
}

// Once, by the hid thread or by whoever asks first which button confirms (buttons.c, while the RomFS is loaded).
static void pad_config_once(void) {
    static int state;   // 1: being read, 2: known
    int none = 0;
    if (__atomic_compare_exchange_n(&state, &none, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        pad_config();
        __atomic_store_n(&state, 2, __ATOMIC_RELEASE);
    }
    while (__atomic_load_n(&state, __ATOMIC_ACQUIRE) != 2) plat_sleep_ns(100000);
}

// What the pad says of itself: once it is open, and again when another one may be behind the handle.
static void pad_info(int i) {
    PadInfo info;
    memset(&info, 0, sizeof info);
    const int known = !scePadGetControllerInformation(g_pad[i].handle, &info), own = known && g_cfg.dz_percent < 0;
    g_pad[i].dz_l = g_pad[i].dz_r = (g_cfg.dz_percent >= 0 ? g_cfg.dz_percent : 10) / 100.f;
    if (own && info.deadzone_l) g_pad[i].dz_l = info.deadzone_l / 128.f;
    if (own && info.deadzone_r) g_pad[i].dz_r = info.deadzone_r / 128.f;
    g_pad[i].touch_w = known && info.touch_w ? info.touch_w : 1920;
}

static void pad_open(int i) {
    const int32_t h = scePadOpen(g_pad[i].user, PAD_TYPE_STANDARD, 0, NULL);
    if (h < 0) {
        if (h != g_pad[i].refused)
            rt_log("pad: controller %d: scePadOpen(user %#x) failed (%#x); retrying every second", i + 1,
                   (unsigned)g_pad[i].user, (unsigned)h);
        g_pad[i].refused = h;
        return;
    }
    g_pad[i].handle = h, g_pad[i].refused = 0, g_pad[i].connected = -1, g_pad[i].moves = 0;
    pad_info(i);
    const int32_t motion = scePadSetMotionSensorState(h, 1);
    if (motion) rt_log("pad: controller %d: scePadSetMotionSensorState: %#x", i + 1, (unsigned)motion);
    rt_log("pad: controller %d: DS4 open for user %#x (handle %d, dead zones %.0f%%/%.0f%%, touchpad %u wide)", i + 1,
           (unsigned)g_pad[i].user, h, g_pad[i].dz_l * 100, g_pad[i].dz_r * 100, g_pad[i].touch_w);
}

static int listed(const int32_t users[4], int32_t user) {
    for (int i = 0; i < 4; i++)
        if (users[i] == user) return 1;
    return 0;
}

// The pads of the users who are signed in now.
static void pad_users(uint64_t now) {
    static uint64_t next_events, next_list;
    static int inited;
    if (now < next_events) return;
    next_events = now + 100000000ull;
    if (!inited) {
        int32_t r = sceUserServiceInitialize(NULL);   // an error if the eboot did it already: harmless
        int32_t p = scePadInit();
        rt_log("pad: sceUserServiceInitialize %#x, scePadInit %#x", (unsigned)r, (unsigned)p);
        inited = 1;
    }
    UserEvent e;
    for (int i = 0; i < 16 && !sceUserServiceGetEvent(&e); i++) {
        rt_log("pad: user %#x signed %s", (unsigned)e.user, e.type ? "out" : "in");
        next_list = 0;
    }
    if (now < next_list) return;
    next_list = now + 1000000000ull;
    int32_t users[4] = {NO_USER, NO_USER, NO_USER, NO_USER}, first = NO_USER, r;
    if (g_pad[0].user == NO_USER) {
        if ((r = sceUserServiceGetInitialUser(&first))) {
            rt_log("pad: sceUserServiceGetInitialUser failed (%#x)", (unsigned)r);
            return;
        }
        __atomic_store_n(&g_pad[0].user, first, __ATOMIC_RELAXED);
    }
    if (g_pad[0].handle < 0) pad_open(0);   // (whatever the list says: the program ends when this user leaves)
    static int32_t said;
    r = sceUserServiceGetLoginUserIdList(users);
    if (r != said) rt_log("pad: sceUserServiceGetLoginUserIdList: %#x", (unsigned)r);
    said = r;
    if (r) return;
    for (int i = 1; i < 4; i++) {
        if (g_pad[i].user == NO_USER || listed(users, g_pad[i].user)) continue;
        if (g_pad[i].handle >= 0) scePadClose(g_pad[i].handle);
        rt_log("pad: controller %d: user %#x is gone", i + 1, (unsigned)g_pad[i].user);
        g_pad[i].handle = -1, g_pad[i].refused = 0;
        __atomic_store_n(&g_pad[i].user, NO_USER, __ATOMIC_RELAXED);
    }
    for (int k = 0; k < 4; k++) {
        int at = 4;
        for (int i = 4; i-- && users[k] != NO_USER;) {
            if (g_pad[i].user == users[k]) { at = 4; break; }
            if (g_pad[i].user == NO_USER) at = i;
        }
        if (at < 4) __atomic_store_n(&g_pad[at].user, users[k], __ATOMIC_RELAXED);
    }
    for (int i = 1; i < 4; i++)
        if (g_pad[i].user != NO_USER && g_pad[i].handle < 0) pad_open(i);
}

void host_input_who(int index, char *name, size_t n) {
    char s[17] = "";
    const int32_t user = __atomic_load_n(&g_pad[index].user, __ATOMIC_RELAXED);
    if (user == NO_USER || sceUserServiceGetUserName(user, s, sizeof s)) s[0] = 0;
    snprintf(name, n, "%s", s);
}

// Which DS4 button confirms: the quick menu's hints (quickmenu.c) and the game's button pictures (buttons.c).
int host_language(void) {   // (menu_lang.h) the system's numbers: 7 and 17 Portuguese, 3 and 20 Spanish
    static int lang = -1;
    if (lang < 0) {
        int32_t v = 1;
        if (sceSystemServiceParamGetInt(SYSTEM_PARAM_LANG, &v)) v = 1;
        lang = v == 7 || v == 17 ? 1 : v == 3 || v == 20 ? 2 : 0;
    }
    return lang;
}
int host_input_confirm_is_circle(void) {
    pad_config_once();
    return g_cfg.circle_confirms;
}

// One stick: 0..255 with 128 at rest and y down -> -32767..32767, y up, radial dead zone, rescaled past it.
static void stick(uint8_t x8, uint8_t y8, float dz, int32_t *ox, int32_t *oy) {
    float x = (x8 - 127.5f) / 127.5f, y = (127.5f - y8) / 127.5f;
    float m2 = x * x + y * y;
    if (m2 <= dz * dz) {
        *ox = *oy = 0;
        return;
    }
    float m = __builtin_sqrtf(m2);
    float s = (m > 1.f ? 1.f : (m - dz) / (1.f - dz)) / m;
    x *= s;
    y *= s;
    x = x > 1.f ? 1.f : x < -1.f ? -1.f : x;
    y = y > 1.f ? 1.f : y < -1.f ? -1.f : y;
    *ox = (int32_t)(x * 32767.f);
    *oy = (int32_t)(y * 32767.f);
}

// The DS4's axes are x to the right, y out of its face, z towards the player, and its accelerometer says 1 g upwards while
// it lies flat; motion.h has the program's. A controller without sensors says 0 g.
static void motion(int i, const PadData *d, HostPad *out) {
    if (!d->acc[0] && !d->acc[1] && !d->acc[2]) return;
    const float turns = 1 / 6.28318530718f;
    out->moves = 1;
    out->acc[0] = -d->acc[0], out->acc[1] = d->acc[2], out->acc[2] = -d->acc[1];
    out->gyro[0] = d->vel[0] * turns, out->gyro[1] = -d->vel[2] * turns, out->gyro[2] = d->vel[1] * turns;
    if (g_pad[i].moves) return;
    g_pad[i].moves = 1;
    rt_log("pad: controller %d: motion: %.3f %.3f %.3f g (flat: 0 1 0), %.3f %.3f %.3f rad/s", i + 1, d->acc[0], d->acc[1],
           d->acc[2], d->vel[0], d->vel[1], d->vel[2]);
}

void host_input_pad(int index, HostPad *out) {
    memset(out, 0, sizeof *out);
    pad_config_once();
    if (g_cfg.none) return;
    if (!index) pad_users(plat_now_ns());
    out->connected = !index;
    if (g_pad[index].handle < 0) return;
    PadData d;
    memset(&d, 0, sizeof d);
    const int32_t r = scePadReadState(g_pad[index].handle, &d);
    const int there = !r && d.connected;
    if (there != g_pad[index].connected) {
        if (there) pad_info(index);
        rt_log("pad: controller %d: DS4 %sconnected (%#x)", index + 1, there ? "" : "not ", (unsigned)r);
        g_pad[index].connected = (int8_t)there;
    }
    if (!there) return;
    out->connected = out->there = 1;
    uint32_t b = d.buttons;
    uint64_t o = 0;
    const uint64_t confirm = g_cfg.circle_confirms ? DS4_CIRCLE : DS4_CROSS, back = confirm ^ DS4_CIRCLE ^ DS4_CROSS;
    if (b & confirm) o |= PAD_A;
    if (b & back) o |= PAD_B;
    if (b & DS4_TRIANGLE) o |= PAD_X;
    if (b & DS4_SQUARE) o |= PAD_Y;
    if (b & DS4_L1) o |= PAD_L;
    if (b & DS4_R1) o |= PAD_R;
    if ((b & DS4_L2) || d.l2 >= g_cfg.trigger) o |= PAD_ZL;
    if ((b & DS4_R2) || d.r2 >= g_cfg.trigger) o |= PAD_ZR;
    if (b & DS4_L3) o |= PAD_STICK_L;
    if (b & DS4_R3) o |= PAD_STICK_R;
    if (b & DS4_OPTIONS) o |= PAD_PLUS;
    if (b & DS4_TOUCHPAD) {
        int right = g_cfg.touch_split && d.touch.fingers && d.touch.touch[0].x >= g_pad[index].touch_w / 2;
        o |= right ? PAD_PLUS : PAD_MINUS;
    }
    if (b & DS4_UP) o |= PAD_UP;
    if (b & DS4_DOWN) o |= PAD_DOWN;
    if (b & DS4_LEFT) o |= PAD_LEFT;
    if (b & DS4_RIGHT) o |= PAD_RIGHT;
    out->buttons = o;
    stick(d.lx, d.ly, g_pad[index].dz_l, &out->lx, &out->ly);
    stick(d.rx, d.ry, g_pad[index].dz_r, &out->rx, &out->ry);
    motion(index, &d, out);
}
#endif   // PS4
