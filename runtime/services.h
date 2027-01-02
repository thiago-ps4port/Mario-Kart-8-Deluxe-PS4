// What the files of services share. Each file has a function `IpcObject *name(const char *name)` with a table of the
// services it opens; nx2j doctor reads those tables. A command that no table or switch knows stops with its name
// (ipc_unimplemented), so a gap is a clear log line and not a made-up success.
#pragma once
#include "ipc.h"

#define OK 0u
// The system's language and region: what every service that is asked for them answers.
#define LANGUAGE (svc_language()->code)
#define REGION (svc_language()->region)
typedef struct { const char *set, *code; uint32_t region; } SvcLanguage;
const SvcLanguage *svc_language(void);                  // setting game_language, read once

// What a console that is not connected answers.
#define NIFM_NOT_CONNECTED RT_RESULT(110, 300)          // nifm: there is no current connection
#define ACC_NO_INTERNET RT_RESULT(124, 59)              // acc, friend and bcat: the SDK's own codes for a program that
#define FRIEND_NO_INTERNET RT_RESULT(121, 6)            // asks without an accepted network request
#define BCAT_NO_INTERNET RT_RESULT(122, 8)

static inline IpcObject *svc_obj(const char *name, IpcHandler h) { return ipc_object_new(name, h, NULL, NULL); }

// A service object whose commands in the list succeed with no output; anything after it is unimplemented.
static inline int svc_in_list(uint32_t cmd, const uint32_t *ok, int n) {
    for (int i = 0; i < n; i++)
        if (ok[i] == cmd) return 1;
    return 0;
}
#define OK_LIST(...) static const uint32_t ok_[] = {__VA_ARGS__}; \
    if (svc_in_list(rq->cmd, ok_, (int)(sizeof ok_ / sizeof *ok_))) return;

// One writable event per purpose, created on first use; each query hands out a new readable handle.
uint32_t svc_event(uint32_t *slot, int signaled);
static inline void svc_out_event(IpcResponse *rs, uint32_t *slot, int signaled) {
    ipc_out_copy(rs, kern_event_readable(svc_event(slot, signaled)));
}

// Copies n bytes to the request's i-th output buffer, no more than it holds; the rest of the buffer is zeroed.
void svc_out_buf(const IpcRequest *rq, int i, const void *p, uint64_t n);
uint64_t svc_language_code(const char *name);           // "en-US" as the eight bytes a LanguageCode is

// ---- library applets and launch parameters (services_applet.c)
void am_creator(IpcObject *o, const IpcRequest *rq, IpcResponse *rs);       // ILibraryAppletCreator
void am_pop_launch_parameter(const IpcRequest *rq, IpcResponse *rs);        // IApplicationFunctions 1
void am_unpop_user_channel(const IpcRequest *rq, IpcResponse *rs);          // 122
void am_clear_user_channel(void);                                           // 121
__attribute__((noreturn)) void am_execute_program(const IpcRequest *rq);    // 120
int32_t am_previous_program(void);                                          // 123: its place in the title, -1: none
void am_focus_back(void);     // the program is in front again: a library applet has closed
void am_restart_read(void);   // at the start: what this program left for itself (am_execute_program)

int hid_player(void);   // services_hid.c: the npad id of player 1's controller as the program sees it, -1: none
int hid_player_allowed(int player);   // the program takes a controller for player 0..3

// ---- the other files' services: NULL when the name is not theirs
IpcObject *services_open_font(const char *name);        // services_font.c
IpcObject *services_open_net(const char *name);         // services_net.c
IpcObject *services_open_online(const char *name);      // services_online.c
IpcObject *services_open_device(const char *name);      // services_device.c
IpcObject *services_open_more(const char *name);        // services_hid.c: hid, ssl, nvdrv, vi, audio
