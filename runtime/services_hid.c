// hid and ssl:s. hid presents each player (players.h) as a docked Pro Controller (Npad style FullKey) once the game has
// activated Npad and allows that style and npad id, else as a pair of Joy-Con or, player 1, the console's own; the state
// comes from the host input sink (services_host.h: nothing pressed by default). A host sampling thread writes the HID
// shared memory (0x40000 bytes) every 5 ms: each player's npad entry's common LIFOs (the shown style's with the
// controller state, the others empty), its six-axis LIFO (motion.c; at rest for a controller without sensors), and the
// keyboard and mouse LIFOs once activated.
//
// Shared memory layout: Horizon's HidSharedMemory as libnx's hid.h describes it (npad entries of 0x5000 bytes from
// 0x9a00). Replies follow a recorded start-up (test_ipc_conformance.c); command ids are Horizon's public ones
// (switchbrew "HID services", "SSL services").
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "intro.h"
#include "ipc.h"
#include "motion.h"
#include "quickmenu.h"
#include "diag/diag.h"
#include "pad_shortcut.h"
#include "players.h"
#include "services_host.h"
#include "settings.h"

static IpcObject *obj(const char *name, IpcHandler h) { return ipc_object_new(name, h, NULL, NULL); }

// ---------------------------------------------------------------- shared memory layout
#define HID_SHM_SIZE 0x40000
#define OFF_MOUSE 0x3400
#define OFF_KEYBOARD 0x3800
#define OFF_NPAD 0x9a00
#define NPAD_SIZE 0x5000
#define NPAD_COUNT 10                         // No1..No8, Handheld (0x20), Other (0x10)
#define NPAD_HANDHELD 8
#define NP_STYLE 0x0
#define NP_ASSIGNMENT 0x4
#define NP_FULLKEY_COLOR 0x8                  // attribute, main, sub
#define NP_JOY_COLOR 0x14                     // attribute, left main/sub, right main/sub
#define NP_LIFO(i) (0x28 + (i) * 0x350)       // full key, handheld, joy dual, joy left, joy right, palma, system ext
#define NP_SIXAXIS(i) (0x1758 + (i) * 0x708)  // full key, handheld, joy dual left/right, joy left, joy right
#define NP_DEVICE_TYPE 0x4188
#define NP_SYSTEM_PROPERTIES 0x4190
#define NP_BATTERY 0x419c                     // u32 [3]: dual, left, right
#define NP_FOOTER_TYPE 0x41ac
#define LIFO_ENTRIES 17

enum { STYLE_FULLKEY = 1, STYLE_HANDHELD = 2, STYLE_JOYDUAL = 4 };
enum { NPAD_CONNECTED = 1, NPAD_CONNECTED_HANDHELD = 0x3f };   // attributes; Handheld: both Joy-Con there and wired

typedef struct {   // HidNpadCommonState
    uint64_t sampling, buttons;
    int32_t lx, ly, rx, ry;
    uint32_t attributes, reserved;
} NpadState;
_Static_assert(sizeof(NpadState) == 0x28, "HidNpadCommonState");

typedef struct {   // HidSixAxisSensorState
    uint64_t delta_time, sampling;
    float acc[3], gyro[3], angle[3], direction[9];
    uint32_t attributes, reserved;
} SixAxisState;
_Static_assert(sizeof(SixAxisState) == 0x60, "HidSixAxisSensorState");


// Appends one entry to a LIFO: header {timestamp, total entries 17, tail, count}, then 17 x {u64 sampling, state}.
// The state's own sampling number is its first u64 (six-axis: second); readers compare it with the storage's.
static void lifo_push(uint8_t *lifo, const void *state, uint32_t state_size, uint64_t sampling, uint64_t now) {
    uint64_t *h = (uint64_t *)lifo;
    uint64_t tail = __atomic_load_n(&h[2], __ATOMIC_RELAXED), count = h[3];
    tail = h[1] == LIFO_ENTRIES ? (tail + 1) % LIFO_ENTRIES : 0;
    uint8_t *e = lifo + 0x20 + tail * (8 + state_size);
    // The SDK's LIFO readers treat the first word of an entry as a sequence lock: an odd
    // value means "being written" and the read is retried. Odd while writing, even when complete.
    __atomic_store_n((uint64_t *)e, 2 * sampling + 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    memcpy(e + 8, state, state_size);
    __atomic_store_n((uint64_t *)e, 2 * sampling + 2, __ATOMIC_RELEASE);
    h[0] = now;
    h[1] = LIFO_ENTRIES;
    if (count < LIFO_ENTRIES - 1) h[3] = count + 1;
    __atomic_store_n(&h[2], tail, __ATOMIC_RELEASE);
}

// ---------------------------------------------------------------- npad state
static struct {
    PlatMutex lock;
    uint32_t supported_styles;      // SetSupportedNpadStyleSet
    uint32_t ids[NPAD_COUNT];       // SetSupportedNpadIdType; nids 0: not set (all allowed)
    int nids;
    int npad_active, keyboard_active, mouse_active;
    int connected[PLAYERS_MAX];     // the players' controllers, at the last tick
    Motion motion[PLAYERS_MAX];
    uint64_t sampled;               // when that was, ns
    uint32_t told;                  // the sensors the log has named
    uint64_t hold_type;
    uint32_t ev_style[NPAD_COUNT];  // writable; AcquireNpadStyleSetUpdateEventHandle
    uint32_t style[NPAD_COUNT];     // what the shared memory shows now
    uint64_t sampling, ticks;
    PlatThread *thread;
} g_hid = {.supported_styles = 0x1f, .hold_type = 1};
static RtShmem g_hid_shm = {HID_SHM_SIZE, NULL, 0, "hid", &g_hid.lock};

static int npad_index(uint32_t id) { return id < 8 ? (int)id : id == 0x20 ? 8 : id == 0x10 ? 9 : -1; }

static int id_supported(uint32_t id) {
    if (!g_hid.nids) return 1;
    for (int i = 0; i < g_hid.nids; i++)
        if (g_hid.ids[i] == id) return 1;
    return 0;
}

// Under g_hid.lock: the style entry `index` shows given the game's settings and the players' controllers. A game that
// accepts none for player 1 but the console's own (Handheld) gets it as that.
static uint32_t wanted_style(int index) {
    const int player = index == NPAD_HANDHELD ? 0 : index;
    if (!g_hid.npad_active || player >= PLAYERS_MAX || !g_hid.connected[player]) return 0;
    uint32_t own = id_supported((uint32_t)player) ? g_hid.supported_styles & (STYLE_FULLKEY | STYLE_JOYDUAL) : 0;
    if (index != NPAD_HANDHELD) return own & STYLE_FULLKEY ? STYLE_FULLKEY : own;   // JoyDual: a docked pair of Joy-Con
    return !own && id_supported(0x20) ? g_hid.supported_styles & STYLE_HANDHELD : 0;
}

int hid_player(void) {
    plat_mutex_lock(&g_hid.lock);
    while (g_hid.thread && !g_hid.ticks) {   // the sampling thread has just started and has not read the pad yet
        plat_mutex_unlock(&g_hid.lock);
        plat_sleep_ns(1000000);
        plat_mutex_lock(&g_hid.lock);
    }
    int id = wanted_style(0) ? 0 : wanted_style(NPAD_HANDHELD) ? 0x20 : -1;
    plat_mutex_unlock(&g_hid.lock);
    return id;
}

int hid_player_allowed(int player) {
    plat_mutex_lock(&g_hid.lock);
    const int yes = g_hid.npad_active && id_supported((uint32_t)player);
    plat_mutex_unlock(&g_hid.lock);
    return yes;
}

static void npad_set_style(uint8_t *np, int index, uint32_t style) {
    uint32_t zero[0x28 / 4] = {0};
    memcpy(np + NP_STYLE, zero, 0x28);
    memcpy(np + NP_DEVICE_TYPE, zero, 0x28);
    if (style) {
        uint32_t fk_color[3] = {0, 0xff323232, 0xffe6e6e6};   // Ok, body, buttons
        uint32_t joy_color[5] = {style == STYLE_FULLKEY ? 2u : 0u, 0xff828282, 0xff0f0f0f, 0xff828282, 0xff0f0f0f};
        uint32_t battery[3] = {4, 4, 4};
        // FullKey: device type FullKey, vertical, + and - and the d-pad; the others: Joy-Con left and right
        uint32_t device = style == STYLE_FULLKEY    ? 1u
                          : style == STYLE_HANDHELD ? (1u << 2) | (1u << 3)
                                                    : (1u << 4) | (1u << 5);
        uint64_t props = (1u << 11) | (1u << 13) | (1u << 14) | (1u << 15) | (1u << 3);
        // SwitchProController, HandheldJoyConLeftJoyConRight, JoyDual
        uint8_t footer = style == STYLE_FULLKEY ? 12 : style == STYLE_HANDHELD ? 4 : 5;
        memcpy(np + NP_ASSIGNMENT, zero, 4);                 // Dual
        memcpy(np + NP_FULLKEY_COLOR, fk_color, sizeof fk_color);
        memcpy(np + NP_JOY_COLOR, joy_color, sizeof joy_color);
        memcpy(np + NP_DEVICE_TYPE, &device, 4);
        memcpy(np + NP_SYSTEM_PROPERTIES, &props, 8);
        memcpy(np + NP_BATTERY, battery, sizeof battery);
        np[NP_FOOTER_TYPE] = footer;
    }
    __atomic_store_n((uint32_t *)(np + NP_STYLE), style, __ATOMIC_RELEASE);
    rt_log("hid: npad %d %s", index, style == STYLE_FULLKEY ? "connected: Pro Controller (FullKey)"
                                     : style == STYLE_JOYDUAL ? "connected: Joy-Con pair (JoyDual)"
                                     : style == STYLE_HANDHELD ? "connected: the console's own Joy-Con (Handheld)"
                                                               : "disconnected");
}

static uint64_t stick_buttons(const HostPad *p) {
    const int32_t t = 16384;   // half deflection
    uint64_t b = 0;
    b |= (p->lx < -t) ? 1ull << 16 : 0;
    b |= (p->ly > t) ? 1ull << 17 : 0;
    b |= (p->lx > t) ? 1ull << 18 : 0;
    b |= (p->ly < -t) ? 1ull << 19 : 0;
    b |= (p->rx < -t) ? 1ull << 20 : 0;
    b |= (p->ry > t) ? 1ull << 21 : 0;
    b |= (p->rx > t) ? 1ull << 22 : 0;
    b |= (p->ry < -t) ? 1ull << 23 : 0;
    return b;
}

static int motion_on(void) {   // setting motion, live
    static int on;
    static uint32_t gen = ~0u;
    const uint32_t g = settings_generation();
    if (g != gen) on = strcmp(settings_get("motion", "on"), "off") != 0, gen = g;
    return on;
}

static void hid_tick(uint64_t now) {
    HostPad pads[PLAYERS_MAX], *own = &pads[0];   // the shortcuts and the quick menu are player 1's
    players_read(pads);
    unsigned fired;               // the shortcuts' buttons are the game's only one by one (pad_shortcut.h)
    uint64_t game = pad_shortcut_step(own->buttons, now, &fired);
    if (fired & 1u << PAD_SHORTCUT_CAPTURE) own->buttons |= PAD_DIAG_CAPTURE;
    if (fired & 1u << PAD_SHORTCUT_MENU) own->buttons |= PAD_MENU_TOGGLE;
    diag_pad(own);                // diag: starts a capture
    const int menu = quickmenu_filter(own), moves = motion_on();
    if (menu) pad_shortcut_hide();   // the quick menu has the pad: a neutral one for the game
    else own->buttons = game & 0xffff;
    players_screen(pads, now);
    plat_mutex_lock(&g_hid.lock);
    uint8_t *shm = kern_shmem_ptr(&g_hid_shm);   // (under the lock: MapSharedMemory moves the contents with it held)
    uint64_t n = ++g_hid.sampling;
    g_hid.ticks++;
    const uint64_t since = g_hid.sampled ? now - g_hid.sampled : 5000000;
    g_hid.sampled = now;
    MotionState motion[PLAYERS_MAX];
    for (int i = 0; i < PLAYERS_MAX; i++) {
        g_hid.connected[i] = pads[i].connected;
        if (moves && pads[i].moves)
            motion_step(&g_hid.motion[i], pads[i].acc, pads[i].gyro, (float)since / 1e9f, menu && !i, &motion[i]);
        else motion_none(&g_hid.motion[i], &motion[i]);
    }
    for (int i = 0; i < NPAD_COUNT; i++) {
        uint8_t *np = shm + OFF_NPAD + i * NPAD_SIZE;
        uint32_t style = wanted_style(i), was = g_hid.style[i];
        if (style != was) {
            npad_set_style(np, i, style);
            g_hid.style[i] = style;
            if (g_hid.ev_style[i]) kern_event_signal(g_hid.ev_style[i]);
        }
        if (!style && !was) continue;   // (one that goes leaves a last state with nothing pressed)
        const HostPad pad = pads[i == NPAD_HANDHELD ? 0 : i];
        NpadState on = {n, (pad.buttons & 0xffff) | stick_buttons(&pad), pad.lx, pad.ly, pad.rx, pad.ry,
                        style == STYLE_HANDHELD ? NPAD_CONNECTED_HANDHELD : NPAD_CONNECTED, 0};
        NpadState off = {n, 0, 0, 0, 0, 0, 0, 0};
        int active = !style ? -1 : style == STYLE_FULLKEY ? 0 : style == STYLE_HANDHELD ? 1 : 2;
        for (int l = 0; l < 7; l++) lifo_push(np + NP_LIFO(l), l == active ? &on : &off, sizeof on, n, now);
        SixAxisState s = {since, n, {0}, {0}, {0}, {0}, 1, 0};
        SixAxisState s0 = {since, n, {0}, {0}, {0}, {0}, 0, 0};
        _Static_assert(sizeof(MotionState) == offsetof(SixAxisState, attributes) - offsetof(SixAxisState, acc), "MotionState");
        memcpy(s.acc, &motion[i < PLAYERS_MAX ? i : 0], sizeof(MotionState));
        for (int l = 0; l < 6; l++) {
            int live = style == STYLE_JOYDUAL ? l == 2 || l == 3 : l == active;
            lifo_push(np + NP_SIXAXIS(l), live ? &s : &s0, sizeof s, n, now);
        }
    }
    if (g_hid.mouse_active) {   // HidMouseState: no mouse connected
        uint64_t m[5] = {n, 0, 0, 0, 0};
        lifo_push(shm + OFF_MOUSE, m, sizeof m, n, now);
    }
    if (g_hid.keyboard_active) {   // HidKeyboardState: no keys
        uint64_t k[6] = {n, 0, 0, 0, 0, 0};
        lifo_push(shm + OFF_KEYBOARD, k, sizeof k, n, now);
    }
    plat_mutex_unlock(&g_hid.lock);
}

static void hid_thread(void *arg) {
    (void)arg;
    plat_thread_name("hid sampling");
    intro_pads();
    const uint64_t period = 5000000ull;
    uint64_t next = plat_now_ns() + period;
    for (;;) {
        uint64_t now = plat_now_ns();
        if (next > now) plat_sleep_ns(next - now);
        else if (now - next > 100000000ull) next = now;
        next += period;
        hid_tick(plat_now_ns());
    }
}

static void hid_start(void) {
    plat_mutex_lock(&g_hid.lock);
    if (!g_hid_shm.staging) g_hid_shm.staging = calloc(1, g_hid_shm.size);
    if (!g_hid_shm.staging) rt_fatal("hid: shared memory allocation");
    if (!g_hid.thread) {
        g_hid.thread = plat_thread_start(hid_thread, NULL, "hid", 1 << 20);   // (host_present_again may draw on it)
        if (!g_hid.thread) rt_fatal("hid: cannot start the sampling thread");
    }
    plat_mutex_unlock(&g_hid.lock);
}

uint64_t hid_sampling_count(void) { return __atomic_load_n(&g_hid.sampling, __ATOMIC_RELAXED); }

// ---------------------------------------------------------------- hid IPC
static void hid_applet_resource(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0:   // GetSharedMemoryHandle
        hid_start();
        ipc_out_copy(rs, kern_shmem_new(&g_hid_shm));
        return;
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void hid_vibration_list(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: return;   // ActivateVibrationDevice(handle)
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void set_flag(int *flag) {
    plat_mutex_lock(&g_hid.lock);
    *flag = 1;
    plat_mutex_unlock(&g_hid.lock);
}

static void hid_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0:   // CreateAppletResource(aruid)
        hid_start();
        ipc_out_object(rs, obj("hid>IAppletResource", hid_applet_resource));
        return;
    case 21: set_flag(&g_hid.mouse_active); return;      // ActivateMouse
    case 31: set_flag(&g_hid.keyboard_active); return;   // ActivateKeyboard
    case 66: {   // StartSixAxisSensor(sensor {u8 style, npad id, which of its sensors, 0}, aruid; pid)
        const uint32_t h = ipc_u32(rq, 0), id = h >> 8 & 0xff;
        const int i = npad_index(id);
        plat_mutex_lock(&g_hid.lock);
        const int news = i >= 0 && !(g_hid.told >> i & 1);
        if (news) g_hid.told |= 1u << i;
        plat_mutex_unlock(&g_hid.lock);
        if (news) rt_log("hid: the program reads the motion of npad %d (style %u)%s", i, h & 0xff,
                         motion_on() ? "" : ", which the setting motion = off keeps still");
        return;
    }
    case 82: {   // IsSixAxisSensorAtRest(sensor, aruid; pid)
        const int i = npad_index(ipc_u32(rq, 0) >> 8 & 0xff), p = i < 0 || i >= PLAYERS_MAX ? 0 : i;
        plat_mutex_lock(&g_hid.lock);
        const int still = motion_still(&g_hid.motion[p]);
        plat_mutex_unlock(&g_hid.lock);
        ipc_out_u32(rs, (uint32_t)still);
        return;
    }
    case 68: case 83: case 85: ipc_out_u32(rs, 0); return;   // IsSixAxisSensorFusionEnabled, ...
    case 71: case 74: { float v[2] = {0.03f, 0.4f}; ipc_out(rs, v, 8); return; }   // Get*Parameters
    case 77: ipc_out_u32(rs, 0); return;   // GetAccelerometerPlayMode
    case 80: ipc_out_u32(rs, 1); return;   // GetGyroscopeZeroDriftMode: standard
    case 100:   // SetSupportedNpadStyleSet(style set, aruid; pid)
        plat_mutex_lock(&g_hid.lock);
        g_hid.supported_styles = ipc_u32(rq, 0);
        plat_mutex_unlock(&g_hid.lock);
        rt_log("hid: supported npad styles %#x", ipc_u32(rq, 0));
        return;
    case 101: ipc_out_u32(rs, g_hid.supported_styles); return;   // GetSupportedNpadStyleSet
    case 102: {   // SetSupportedNpadIdType(aruid; X u32 ids)
        IpcBuffer b = ipc_in_buf(rq, 0);
        uint32_t ids[NPAD_COUNT] = {0}, n = (uint32_t)(b.size / 4);
        if (n > NPAD_COUNT) n = NPAD_COUNT;
        if (n) memcpy(ids, ipc_guest(b.addr, n * 4ull), n * 4ull);
        plat_mutex_lock(&g_hid.lock);
        memcpy(g_hid.ids, ids, sizeof ids);
        g_hid.nids = (int)n;
        plat_mutex_unlock(&g_hid.lock);
        rt_log("hid: supported npad ids: %u (first %#x)", n, ids[0]);
        return;
    }
    case 103: case 109:   // ActivateNpad(aruid), ActivateNpadWithRevision(revision, aruid)
        set_flag(&g_hid.npad_active);
        return;
    case 104:   // DeactivateNpad
        plat_mutex_lock(&g_hid.lock);
        g_hid.npad_active = 0;
        plat_mutex_unlock(&g_hid.lock);
        return;
    case 106: {   // AcquireNpadStyleSetUpdateEventHandle(npad id, aruid, u64 event ptr): signalled on (dis)connect
        int i = npad_index(ipc_u32(rq, 0));
        if (i < 0) {
            rs->result = RT_RESULT(202, 601);   // invalid npad id
            return;
        }
        plat_mutex_lock(&g_hid.lock);
        if (!g_hid.ev_style[i]) g_hid.ev_style[i] = kern_event_new();
        uint32_t ev = g_hid.ev_style[i];
        plat_mutex_unlock(&g_hid.lock);
        kern_event_signal(ev);   // the current style is news to a new listener
        ipc_out_copy(rs, kern_event_readable(ev));
        return;
    }
    case 108: {   // GetPlayerLedPattern(npad id)
        uint32_t id = ipc_u32(rq, 0);
        static const uint64_t led[8] = {1, 3, 7, 15, 9, 5, 13, 6};
        ipc_out_u64(rs, id < 8 ? led[id] : 0);
        return;
    }
    case 120:   // SetNpadJoyHoldType(aruid, hold type)
        g_hid.hold_type = ipc_u64(rq, 8);
        return;
    case 121: ipc_out_u64(rs, g_hid.hold_type); return;   // GetNpadJoyHoldType
    case 129: ipc_out_u64(rs, 0); return;   // GetNpadHandheldActivationMode
    case 131: ipc_out_u32(rs, 0); return;   // IsUnintendedHomeButtonInputProtectionEnabled
    case 200: {   // GetVibrationDeviceInfo(handle) -> {u32 type 1 linear resonant, u32 position}; recorded
        uint32_t h = ipc_u32(rq, 0), info[2] = {1, ((h >> 16) & 0xff) ? 2u : 1u};
        ipc_out(rs, info, 8);
        return;
    }
    case 202: {   // GetActualVibrationValue -> amplitude/frequency low, high: at rest
        float v[4] = {0.f, 160.f, 0.f, 320.f};
        ipc_out(rs, v, 16);
        return;
    }
    case 203: ipc_out_object(rs, obj("hid>IActiveVibrationDeviceList", hid_vibration_list)); return;
    case 205: case 211: ipc_out_u32(rs, 1); return;   // IsVibrationPermitted, IsVibrationDeviceMounted
    case 208: ipc_out_u64(rs, 0); return;             // GetActualVibrationGcErmCommand
    case 309: { float v = 0.f; IPC_OUT(rs, v); return; }   // GetSevenSixAxisSensorFusionStrength
    case 400: case 402: case 403: ipc_out_u32(rs, 0); return;   // USB full key controller, HasBattery
    case 404: ipc_out_u32(rs, 0); return;   // HasLeftRightBattery -> 2 bools
    case 405: ipc_out_u32(rs, 1); return;   // GetNpadInterfaceType: Bluetooth
    case 406: ipc_out_u32(rs, 0x0101); return;   // GetNpadLeftRightInterfaceType
    case 1001: ipc_out_u64(rs, 0); return;  // GetNpadCommunicationMode
    case 1003: ipc_out_u32(rs, 0); return;  // IsFirmwareUpdateNeededForNotification
    }
    // Commands with no output: Activate* (debug pad 1, touch screen 11, xpad 51, joy xpad 56, six-axis 60/61/63/64,
    // gesture 91, 41 ReleaseXpadIdEventHandle, console six-axis 300-308, 310), StopSixAxisSensor 67, fusion and accelerometer settings
    // 69,70,72,73,75,76,78, gyroscope zero drift 79/81, 84, 86, 89, 107 DisconnectNpad, Npad assignment and modes
    // 122-128, 130, 132, 134-136, vibration 201, 204, 206, 207, 209, 210, 212, 401, 1000, 1002, 1004.
    static const uint32_t ok[] = {1, 11, 26, 32, 41, 51, 56, 60, 61, 63, 64, 67, 69, 70, 72, 73, 75, 76, 78, 79, 81, 84,
                                  86, 89, 91, 107, 122, 123, 124, 125, 126, 127, 128, 130, 132, 134, 135, 136, 201,
                                  204, 206, 207, 209, 210, 212, 300, 301, 302, 303, 304, 305, 306, 307, 308, 310, 401,
                                  1000, 1002, 1004};
    for (unsigned i = 0; i < sizeof ok / sizeof *ok; i++)
        if (ok[i] == rq->cmd) {
            if (rt_trace & RT_TRACE_IPC) rt_log("hid: command %u accepted", rq->cmd);
            return;
        }
    ipc_unimplemented(o, rq, rs);
}

// ---------------------------------------------------------------- ssl:s
static void ssl_context(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: return;                         // SetOption
    case 1: ipc_out_u32(rs, 0); return;     // GetOption
    case 3: ipc_out_u32(rs, 0); return;     // GetConnectionCount
    case 4: ipc_out_u64(rs, 1); return;     // ImportServerPki(format, certificate) -> its id; nothing ever connects
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void ssl_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: ipc_out_object(rs, obj("ssl>ISslContext", ssl_context)); return;   // CreateContext(version, pid)
    case 1: ipc_out_u32(rs, 0); return;     // GetContextCount
    case 3: ipc_out_u32(rs, 0); return;     // GetCertificateBufSize
    case 5: case 6: case 7: case 9: case 11: return;   // SetInterfaceVersion, FlushSessionCache, SetDebugOption, ...
    case 8: ipc_out_u32(rs, 0); return;     // GetDebugOption
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- the services of the files after services.c
IpcObject *nvdrv_open(void);
IpcObject *vi_open(const char *name);
IpcObject *audio_open(const char *name);
void vi_init(void);
void audio_init(void);

void services_more_init(void) {
    plat_mutex_init(&g_hid.lock);
    vi_init();
    audio_init();
}

IpcObject *services_open_more(const char *name) {
    if (!strncmp(name, "nvdrv", 5)) return nvdrv_open();
    if (!strcmp(name, "hid")) return ipc_object_new("hid", hid_service, NULL, NULL);
    if (!strcmp(name, "ssl") || !strcmp(name, "ssl:s")) return ipc_object_new(name, ssl_service, NULL, NULL);
    IpcObject *o = vi_open(name);
    if (!o) o = audio_open(name);
    return o;
}
