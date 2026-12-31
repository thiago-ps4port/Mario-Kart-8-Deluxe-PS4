// The library applets of appletOE (the software keyboard, the error and web pages, the controller screen ...) and the
// storages a program gives them, gets from them and finds as its launch parameters.
//
// None of the console's applets exists here. One that is started has ended when Start returns, the way it ends when
// the player closes it at once: "canceled", which every caller of the SDK has to handle. The error page ends normally, as
// after the player's A button, and so does the controller screen when enough controllers are there; otherwise the
// runtime shows a small one of its own (players.h), and the applet ends when that does. What the SDK sends and expects
// was read from an SDK 7.3.2's nn::applet, nn::la, nn::hid and nn::account; the applets' numbers are Horizon's public
// ones (switchbrew "Applet Manager services").
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "players.h"
#include "services.h"

#define AM_NO_DATA RT_RESULT(128, 2)             // nothing in the channel
#define AM_CANCELED RT_RESULT(128, 22)           // GetResult of an applet that was closed; success is a normal exit
#define AM_OUT_OF_STORAGE RT_RESULT(128, 503)    // an access past the end of a storage
#define MAX_STORAGE (64ull << 20)                // one a program makes; larger data goes through transfer memory
#define CHANNEL_MAX 32

// For the channels that belong to the whole program and what an applet gives back; what it gets is used by the thread
// that starts it.
static int g_busy;
static void lock_applets(void) {
    while (__atomic_exchange_n(&g_busy, 1, __ATOMIC_ACQUIRE)) plat_yield();
}
static void unlock_applets(void) { __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE); }

// ---------------------------------------------------------------- storages
typedef struct {
    int refs;
    uint64_t size;
    uint8_t *data;      // its own bytes, or the program's memory (transfer memory: `shared`)
    int shared, read_only;
    int of_handle;      // CreateHandleStorage's, for an applet to open: nothing of it is kept
} Storage;

static Storage *storage_new(uint64_t size) {
    Storage *s = calloc(1, sizeof *s);
    if (!s || !(s->data = calloc(1, size ? size : 1))) rt_fatal("appletOE: no memory for a storage of %llu bytes",
                                                               (unsigned long long)size);
    s->size = size;
    return s;
}

static Storage *storage_ref(Storage *s) {
    __atomic_add_fetch(&s->refs, 1, __ATOMIC_ACQ_REL);
    return s;
}

static void storage_unref(void *p) {
    Storage *s = p;
    if (__atomic_sub_fetch(&s->refs, 1, __ATOMIC_ACQ_REL)) return;
    if (!s->shared) free(s->data);
    free(s);
}

static void am_accessor(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    Storage *s = o->state;
    switch (rq->cmd) {
    case 0: ipc_out_u64(rs, s->size); return;   // GetSize
    case 10: case 11: {                         // Write, Read(u64 offset, buffer)
        IpcBuffer b = rq->cmd == 10 ? ipc_in_buf(rq, 0) : ipc_out_buf(rq, 0);
        uint64_t at = ipc_u64(rq, 0);
        if (at > s->size || b.size > s->size - at) {
            rs->result = AM_OUT_OF_STORAGE;
            return;
        }
        if (!b.size) return;
        void *p = ipc_guest(b.addr, b.size);
        if (rq->cmd == 11) memcpy(p, s->data + at, b.size);
        else if (!s->read_only) memcpy(s->data + at, p, b.size);
        else ipc_unimplemented(o, rq, rs);      // (a read-only transfer memory: what the console answers is not known)
        return;
    }
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void am_storage(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    Storage *s = o->state;
    if (rq->cmd == 0 && !s->of_handle)          // Open
        ipc_out_object(rs, ipc_object_new("appletOE>IStorageAccessor", am_accessor, storage_ref(s), storage_unref));
    else ipc_unimplemented(o, rq, rs);          // (OpenTransferStorage: the program has closed the handle by now)
}

static void out_storage(IpcResponse *rs, Storage *s) {
    ipc_out_object(rs, ipc_object_new("appletOE>IStorage", am_storage, storage_ref(s), storage_unref));
}

// The storage a command brings.
static Storage *in_storage(IpcObject *o, const IpcRequest *rq, const IpcResponse *rs) {
    IpcObject *in = ipc_in_object(rq, rs, 0);
    if (!in || in->handler != am_storage) rt_fatal("appletOE: %s command %u without a storage", o->name, rq->cmd);
    return in->state;
}

// ---- a channel: storages in the order they came
typedef struct { Storage *s[CHANNEL_MAX]; int n; } Channel;

static void channel_push(Channel *c, Storage *s) {
    if (c->n == CHANNEL_MAX) rt_fatal("appletOE: more than %d storages in a channel", CHANNEL_MAX);
    c->s[c->n++] = storage_ref(s);
}

static void channel_pop(Channel *c, IpcResponse *rs) {
    if (!c->n) {
        rs->result = AM_NO_DATA;
        return;
    }
    out_storage(rs, c->s[0]);
    storage_unref(c->s[0]);
    memmove(c->s, c->s + 1, (size_t)--c->n * sizeof *c->s);
}

static void channel_clear(Channel *c) {
    while (c->n) storage_unref(c->s[--c->n]);
}

// ---------------------------------------------------------------- the applets
typedef struct Applet {
    uint32_t id, mode, result;
    int ended, front;   // front: it was in front of the program, which is told when it has gone
    Channel in, out, interactive_out;
    uint32_t ev_state, ev_out, ev_interactive;
} Applet;

static const char *applet_name(uint32_t id) {
    static const char *const names[] = {"parental controls' PIN", "amiibo settings", "controllers", "data erase",
        "error", "network connection", "user selection", "software keyboard", "Mii editor", "web page", "shop", "album",
        "", "offline web page", "login page", "Wi-Fi login page", "user page"};
    return id >= 0x0A && id - 0x0A < sizeof names / sizeof *names ? names[id - 0x0A] : "";
}

// The error page. First storage: the common arguments; second: {u8 type; ...}, for type 0 the result at 0x10.
static void run_error(Applet *a) {
    const Storage *s = a->in.n > 1 ? a->in.s[1] : NULL;
    uint32_t r = 0;
    if (s && s->size >= 0x14 && !s->data[0]) memcpy(&r, s->data + 0x10, 4);
    if (r) rt_log("appletOE: the program shows an error page: %u-%04u (result %#x)", 2000 + (r & 0x1ff),
                  r >> 9 & 0x1fff, r);
    else rt_log("appletOE: the program shows an error page of type %u", s && s->size ? s->data[0] : 255);
    a->result = 0;
}

static void applet_end(Applet *a) {
    __atomic_store_n(&a->ended, 1, __ATOMIC_RELEASE);
    kern_event_signal(svc_event(&a->ev_state, 0));
    if (a->out.n) kern_event_signal(svc_event(&a->ev_out, 0));
}

// The controller screen. Third storage: the caller's arguments, {s8 least, most players; u8; u8; u8 a pair of Joy-Con for
// one player is allowed; u8 one player only; ...} and the words for each player: for four in the first version of it, for
// eight in the one of SDK 8. Second: at 0xA which of its pages, at 0xC the styles the program takes. Answer: {u8 players;
// u32 id of player 1; u32 result}.
static void controllers_answer(void *ctx, int players) {   // (0: closed by the player)
    Applet *a = ctx;
    if (players) {
        uint32_t answer[3] = {(uint32_t)players, (uint32_t)hid_player(), 0};
        Storage *s = storage_new(sizeof answer);
        memcpy(s->data, answer, sizeof answer);
        lock_applets();
        channel_push(&a->out, s);
        unlock_applets();
        a->result = 0;
    }
    rt_log("appletOE: the controller screen ends with %d players", players);
    applet_end(a);
}

// 0: it does not begin
static int run_controllers(Applet *a) {
    const Storage *page = a->in.n > 1 ? a->in.s[1] : NULL, *arg = a->in.n > 2 ? a->in.s[2] : NULL;
    if (!page || page->size < 0xB || page->data[0xA]) return 0;
    PlayersAsk ask = {.least = 1, .most = 1};
    uint32_t styles = 0;
    int single = 0;
    if (page->size >= 0x10) memcpy(&styles, page->data + 0xC, 4);
    if (arg && arg->size >= 0x21C) {
        const uint8_t *p = arg->data, *words = p + (arg->size >= 0x430 ? 0x27 : 0x17);
        ask.least = (int8_t)p[0], ask.most = (int8_t)p[1], single = p[5];
        for (int i = 0; i < PLAYERS_MAX && *words; i++)
            snprintf(ask.text[i], sizeof ask.text[i], "%s", words + 1 + i * 0x81);
    }
    rt_log("appletOE: the controller screen asks for %d to %d players%s, styles %#x", ask.least, ask.most,
           single ? ", one controller" : "", styles);
    a->front = 1;
    const int players = players_ask(&ask, controllers_answer, a);
    if (players < 0) return 1;
    if (hid_player() < 0) return 0;   // (it takes nothing that player 1 can have, or NX2J_PAD=none)
    controllers_answer(a, players);
    return 1;
}

// The user selection. Second storage: {u32 page; ...}, 0: choose one. Answer: {u32 result; u32 0; Uid}.
static void run_users(Applet *a) {
    const Storage *arg = a->in.n > 1 ? a->in.s[1] : NULL;
    if (!arg || arg->size < 4 || arg->data[0]) return;
    Storage *s = storage_new(0x18);
    memcpy(s->data + 8, rt_user_id, 16);
    channel_push(&a->out, s);
    a->result = 0;
}

static void applet_start(Applet *a) {
    a->result = AM_CANCELED;
    if (a->id == 0x0C && run_controllers(a)) return;
    if (a->id == 0x0E) run_error(a);
    else if (a->id == 0x10) run_users(a);
    rt_log("appletOE: library applet %#x (%s): there is none here; it ends %s", a->id, applet_name(a->id),
           a->result ? "as closed by the player" : "normally");
    applet_end(a);
}

static void am_applet(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    Applet *a = o->state;
    switch (rq->cmd) {
    case 0: svc_out_event(rs, &a->ev_state, 0); return;           // GetAppletStateChangedEvent
    case 1: ipc_out_u32(rs, (uint32_t)__atomic_load_n(&a->ended, __ATOMIC_ACQUIRE)); return;   // IsCompleted
    case 10: applet_start(a); return;                              // Start
    case 20: case 25:                                              // RequestExit, Terminate: most have ended already
        if (players_ask_end(a)) applet_end(a);
        return;
    case 50: case 60: case 150: return;                            // SetOutOfFocusApplicationSuspendingEnabled, ...
    case 30: rs->result = __atomic_load_n(&a->ended, __ATOMIC_ACQUIRE) ? a->result : AM_NO_DATA; return;   // GetResult
    case 100: channel_push(&a->in, in_storage(o, rq, rs)); return;     // PushInData
    case 101:                                                      // PopOutData
        lock_applets();
        channel_pop(&a->out, rs);
        if (!a->out.n) kern_event_clear(svc_event(&a->ev_out, 0));
        unlock_applets();
        return;
    case 102: case 103: (void)in_storage(o, rq, rs); return;       // PushExtraStorage, PushInteractiveInData
    case 104: channel_pop(&a->interactive_out, rs); return;        // PopInteractiveOutData
    case 105: svc_out_event(rs, &a->ev_out, 0); return;            // GetPopOutDataEvent
    case 106: svc_out_event(rs, &a->ev_interactive, 0); return;    // GetPopInteractiveOutDataEvent
    case 110: ipc_out_u32(rs, 0); return;                          // NeedsToExitProcess
    case 120: ipc_out_u32(rs, a->id), ipc_out_u32(rs, a->mode); return;   // GetLibraryAppletInfo
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void applet_close(void *p) {
    Applet *a = p;
    players_ask_end(a);
    channel_clear(&a->in), channel_clear(&a->out), channel_clear(&a->interactive_out);
    if (a->ev_state) kern_handle_close(a->ev_state);
    if (a->ev_out) kern_handle_close(a->ev_out);
    if (a->ev_interactive) kern_handle_close(a->ev_interactive);
    if (a->front) am_focus_back();   // (not when it ends: by now the program has taken the answer)
    free(a);
}

void am_creator(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: {   // CreateLibraryApplet(u32 id, u32 mode)
        Applet *a = calloc(1, sizeof *a);
        if (!a) rt_fatal("appletOE: library applet allocation");
        a->id = ipc_u32(rq, 0), a->mode = ipc_u32(rq, 4);
        ipc_out_object(rs, ipc_object_new("appletOE>ILibraryAppletAccessor", am_applet, a, applet_close));
        return;
    }
    case 1: return;                              // TerminateAllLibraryApplets: none runs
    case 2: ipc_out_u32(rs, 0); return;          // AreAnyLibraryAppletsLeft
    case 10: {                                   // CreateStorage(s64 size)
        uint64_t n = ipc_u64(rq, 0);
        if (n > MAX_STORAGE) rt_fatal("appletOE: CreateStorage of %#llx bytes", (unsigned long long)n);
        out_storage(rs, storage_new(n));
        return;
    }
    case 11: {                                   // CreateTransferMemoryStorage(u8 writable, s64 size, copy handle)
        uint64_t n = ipc_u64(rq, 8);
        const IpcTransferMemory *t = rq->ncopy ? kern_handle_get(rq->copy[0], KERN_TMEM) : NULL;
        if (!t || n > t->size)
            rt_fatal("appletOE: CreateTransferMemoryStorage without a transfer memory of %#llx bytes",
                     (unsigned long long)n);
        Storage *s = calloc(1, sizeof *s);
        if (!s) rt_fatal("appletOE: storage allocation");
        *s = (Storage){.size = n, .data = ipc_guest(t->addr, n), .shared = 1,
                       .read_only = !((const uint8_t *)ipc_arg(rq, 0, 1))[0]};
        out_storage(rs, s);
        return;
    }
    case 12: {                                   // CreateHandleStorage(s64 size, copy handle)
        Storage *s = storage_new(0);
        s->of_handle = 1;
        if (!rq->ncopy) rt_fatal("appletOE: CreateHandleStorage without a handle");
        out_storage(rs, s);
        return;
    }
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- launch parameters
enum { LAUNCH_USER_CHANNEL = 1, LAUNCH_PRESELECTED_USER = 2 };
static Channel g_user_channel;

// PopLaunchParameter(u32 kind). The preselected user is the one the player chose in the HOME menu before the start of a
// program whose control.nacp asks for that: once, 0x88 bytes {u32 magic; u8 1; u8 0[3]; Uid; ...}. For any other
// program, or with the project's [services] preselected_user = false, there is none.
void am_pop_launch_parameter(const IpcRequest *rq, IpcResponse *rs) {
    static int given;
    uint32_t kind = ipc_u32(rq, 0);
    lock_applets();
    if (kind == LAUNCH_USER_CHANNEL) channel_pop(&g_user_channel, rs);
    else if (kind == LAUNCH_PRESELECTED_USER && NX_PRESELECTED_USER && rt_nacp.startup_user && !given) {
        given = 1;
        Storage *s = storage_new(0x88);
        uint32_t head[2] = {0xC79497CA, 1};
        memcpy(s->data, head, 8);
        memcpy(s->data + 8, rt_user_id, 16);
        out_storage(rs, s);
        rt_log("appletOE: the program starts with its user chosen (control.nacp asks for one)");
    } else rs->result = AM_NO_DATA;
    unlock_applets();
}

void am_unpop_user_channel(const IpcRequest *rq, IpcResponse *rs) {
    IpcObject *in = ipc_in_object(rq, rs, 0);
    if (!in || in->handler != am_storage) rt_fatal("appletOE: UnpopToUserChannel without a storage");
    lock_applets();
    channel_push(&g_user_channel, in->state);
    memmove(g_user_channel.s + 1, g_user_channel.s, (size_t)(g_user_channel.n - 1) * sizeof *g_user_channel.s);
    g_user_channel.s[0] = in->state;
    unlock_applets();
}

void am_clear_user_channel(void) {
    lock_applets();
    channel_clear(&g_user_channel);
    unlock_applets();
}

// ---------------------------------------------------------------- the program starts itself again
// ExecuteProgram(u32 kind, u64 value) ends this program and starts another one of its title, or itself again: some do
// that when the player changes the language. The user channel goes with it, as the next start's launch parameter. Here it
// goes through restart.bin in the save folder: {magic, how many storages}, then {u64 bytes, the bytes} of each. That
// start takes the file away, so that a normal one after it finds nothing.
enum { EXECUTE_INDEX = 0, EXECUTE_RESTART = 2 };   // kind. value: the program's place in the title; nothing
#define RESTART_MAGIC 0x3152584Eu                  // "NXR1"
static int g_restarted;

static const char *restart_path(void) {
    static char path[1200];
    snprintf(path, sizeof path, "%s/restart.bin", rt_config()->save);
    return path;
}

void am_restart_read(void) {
    PlatFile *f = plat_open(restart_path(), 0);
    if (!f) return;
    uint32_t head[2] = {0, 0};
    uint64_t at = 8, n, bytes = 0;
    int whole = plat_pread(f, head, 8, 0) == 8 && head[0] == RESTART_MAGIC && head[1] <= CHANNEL_MAX;
    for (uint32_t i = 0; whole && i < head[1]; i++) {
        whole = plat_pread(f, &n, 8, at) == 8 && n <= MAX_STORAGE;
        if (!whole) break;
        Storage *s = storage_new(n);
        channel_push(&g_user_channel, s);
        whole = plat_pread(f, s->data, n, at + 8) == (int64_t)n;
        at += 8 + n, bytes += n;
    }
    plat_close(f);
    plat_remove(restart_path());
    if (!whole) channel_clear(&g_user_channel);
    g_restarted = whole;
    rt_log("restart: started again by the program itself, %llu bytes passed on%s", (unsigned long long)bytes,
           whole ? "" : ": the file with them is damaged, they are left out");
}

static int restart_write(void) {
    const Channel *c = &g_user_channel;
    PlatFile *f = plat_open(restart_path(), 1);
    if (!f) return 0;
    uint32_t head[2] = {RESTART_MAGIC, (uint32_t)c->n};
    uint64_t at = 8;
    int ok = !plat_truncate(f, 0) && plat_pwrite(f, head, 8, 0) == 8;
    for (int i = 0; ok && i < c->n; i++) {
        const Storage *s = c->s[i];
        ok = plat_pwrite(f, &s->size, 8, at) == 8 &&
             (!s->size || plat_pwrite(f, s->data, s->size, at + 8) == (int64_t)s->size);
        at += 8 + s->size;
    }
    plat_close(f);
    if (!ok) plat_remove(restart_path());
    return ok;
}

static uint32_t own_index(void) { return (uint32_t)(rt_npdm.program_id & 0xFF); }

void am_execute_program(const IpcRequest *rq) {
    const uint32_t kind = ipc_u32(rq, 0);
    const uint64_t value = ipc_u64(rq, 8);
    if (kind != EXECUTE_RESTART && !(kind == EXECUTE_INDEX && value == own_index()))
        rt_fatal("appletOE: ExecuteProgram (kind %u, value %llu): the program wants to end and start another one of its "
                 "title; there is only this one (docs/DESIGN.md, Limits)", kind, (unsigned long long)value);
    lock_applets();   // (for good: nothing changes the channel any more)
    const int written = restart_write();
    rt_log("restart: the program starts itself again, %d launch parameters%s", g_user_channel.n,
           written ? "" : ": they cannot be written and are lost");
    plat_restart();
    // The program waits for its end, and what it wanted a new start for is saved: closing it is what is left.
    rt_log("restart: the system did not start it again: closing. Start it by hand");
    plat_exit(0);
}

int32_t am_previous_program(void) { return g_restarted ? (int32_t)own_index() : -1; }
