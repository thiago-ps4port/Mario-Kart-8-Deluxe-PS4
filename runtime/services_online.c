// The services behind which a program looks for Nintendo's servers, as a console without a network has them: prepo
// (play reports are taken and dropped), bcat (no data was ever delivered), friend (no friends, and nothing that has to
// ask a server), ntc (the network clock).
//
// Commands and layouts: the clients in an SDK 7.3.2; later ones from switchbrew. The results a program gets where a
// network is needed are the ones those clients return themselves when no network request was accepted.
#include <stdlib.h>
#include <string.h>

#include "services.h"

// ---------------------------------------------------------------- prepo
static void prepo_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 10100: case 10101: case 10102: case 10103:   // SaveReport(WithUser), which changed its number with the
    case 10104: case 10105: case 10106: case 10107: { // arguments: X the report's name, A its MessagePack data
        static uint32_t dropped;
        IpcBuffer name = rq->nx ? rq->x[0] : ipc_in_buf(rq, 0);
        uint32_t n = __atomic_add_fetch(&dropped, 1, __ATOMIC_RELAXED);
        if (n == 1 || (rt_trace & RT_TRACE_IPC))
            rt_log("prepo: play report \"%.*s\" dropped, as all are", (int)(name.size < 64 ? name.size : 64),
                   (const char *)ipc_guest(name.addr, name.size));
        return;
    }
    case 10200: return;                               // RequestImmediateTransmission
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- bcat
#define BCAT_NOT_FOUND RT_RESULT(122, 2)
#define BCAT_NOT_OPEN RT_RESULT(122, 7)

static void bcat_file(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: rs->result = BCAT_NOT_FOUND; return;                     // Open(directory, file)
    case 1: case 2: case 3: rs->result = BCAT_NOT_OPEN; return;      // Read, GetSize, GetDigest
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void bcat_directory(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: rs->result = BCAT_NOT_FOUND; return;             // Open(directory)
    case 1: case 2: rs->result = BCAT_NOT_OPEN; return;      // Read, GetCount
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void bcat_storage(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: ipc_out_object(rs, svc_obj("bcat>IDeliveryCacheFileService", bcat_file)); return;
    case 1: ipc_out_object(rs, svc_obj("bcat>IDeliveryCacheDirectoryService", bcat_directory)); return;
    case 10: ipc_out_u32(rs, 0); return;                     // EnumerateDeliveryCacheDirectory -> 0 names
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void bcat_delivery(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 10100: case 10101:                                  // RequestSyncDeliveryCache(WithDirectoryName)
        rs->result = BCAT_NO_INTERNET;
        return;
    case 10200: return;                                      // CancelSyncDeliveryCacheRequest
    case 30100: return;                                      // SetPassphrase
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void bcat_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: ipc_out_object(rs, svc_obj("bcat>IBcatService", bcat_delivery)); return;
    case 1: case 2:                                          // CreateDeliveryCacheStorageService(WithApplicationId)
        ipc_out_object(rs, svc_obj("bcat>IDeliveryCacheStorageService", bcat_storage));
        return;
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- friend
#define FRIEND_NO_NOTIFICATION RT_RESULT(121, 15)

typedef struct { uint32_t event; } Friends;
static void friend_close(void *p) {
    Friends *f = p;
    if (f->event) kern_handle_close(f->event);
    free(f);
}

static void friend_user(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    Friends *f = o->state;
    switch (rq->cmd) {
    case 0: svc_out_event(rs, &f->event, 0); return;         // GetCompletionEvent
    case 10100: case 10101:                                  // GetFriendListIds, GetFriendList -> 0 entries
    case 10400:                                              // GetBlockedUserListIds
    case 20100: case 20101:                                  // GetFriendCount, GetNewlyFriendCount
        ipc_out_u32(rs, 0);
        return;
    case 10120: ipc_out_u32(rs, 1); return;                  // IsFriendListCacheAvailable
    case 10102: case 10110: case 10500: case 11000:          // UpdateFriendInfo, GetFriendProfileImage, GetProfileList,
    case 10700:                                              // GetProfileImageUrl, GetPlayHistoryRegistrationKey
        rs->result = FRIEND_NO_INTERNET;
        return;
    }
    // Cancel, EnsureFriendListAvailable, DeclareOpenOnlinePlaySession, DeclareClose..., UpdateUserPresence,
    // AddPlayHistory
    OK_LIST(1, 10121, 10600, 10601, 10610, 10702)
    ipc_unimplemented(o, rq, rs);
}

static void friend_notification(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    Friends *f = o->state;
    switch (rq->cmd) {
    case 0: svc_out_event(rs, &f->event, 0); return;         // GetEvent
    case 1: return;                                          // Clear
    case 2: rs->result = FRIEND_NO_NOTIFICATION; return;     // Pop
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void friend_suspend(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) { ipc_unimplemented(o, rq, rs); }

static IpcObject *friend_new(const char *name, IpcHandler h) {
    Friends *f = calloc(1, sizeof *f);
    if (!f) rt_fatal("friend: allocation");
    return ipc_object_new(name, h, f, friend_close);
}

static void friend_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: ipc_out_object(rs, friend_new("friend>IFriendService", friend_user)); return;
    case 1: ipc_out_object(rs, friend_new("friend>INotificationService", friend_notification)); return;
    case 2: ipc_out_object(rs, svc_obj("friend>IDaemonSuspendSessionService", friend_suspend)); return;
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- ntc: whether the network clock has the right time
static uint32_t ev_ntc;
static void ntc_ensure(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: kern_event_signal(svc_event(&ev_ntc, 0)); return;   // StartTask: it has failed at once
    case 1: svc_out_event(rs, &ev_ntc, 0); return;              // GetFinishNotificationEvent
    case 2: rs->result = NIFM_NOT_CONNECTED; return;            // GetResult
    case 3: return;                                             // Cancel
    case 4: ipc_out_u32(rs, 0); return;                         // IsProcessing
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void ntc_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: ipc_out_object(rs, svc_obj("ntc>IEnsureNetworkClockAvailabilityService", ntc_ensure)); return;
    case 100: case 101: return;   // Suspend-, ResumeAutonomicTimeCorrection
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- ldn:u
// Play with consoles nearby. This one's wireless is off: it cannot be started, and nothing else works before it is.
#define LDN_OFF RT_RESULT(203, 22)
#define LDN_NOT_STARTED RT_RESULT(203, 37)
static uint32_t ev_ldn_state;

static void ldn_user(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: case 3: ipc_out_u32(rs, 0); return;              // GetState, GetDisconnectReason: none
    case 100: svc_out_event(rs, &ev_ldn_state, 0); return;   // AttachStateChangeEvent
    case 400: case 402: rs->result = LDN_OFF; return;        // Initialize, InitializeWithVersion
    case 401: return;                                        // Finalize
    case 1: case 2: case 4: case 5: case 101: case 102: case 103:        // GetNetworkInfo, addresses, security, Scan ...
    case 200: case 201: case 202: case 203: case 204: case 205: case 206: case 207: case 208: case 209:   // access point
    case 300: case 301: case 302: case 303: case 304:                    // station
        rs->result = LDN_NOT_STARTED;
        return;
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void ldn_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: ipc_out_object(rs, svc_obj("ldn>IUserLocalCommunicationService", ldn_user)); return;
    default: ipc_unimplemented(o, rq, rs);
    }
}

IpcObject *services_open_online(const char *name) {
    static const struct { const char *name; IpcHandler h; } table[] = {
        {"prepo:u", prepo_service}, {"bcat:u", bcat_service}, {"friend:u", friend_service}, {"ntc", ntc_service},
        {"ldn:u", ldn_service},
    };
    for (unsigned i = 0; i < sizeof table / sizeof *table; i++)
        if (!strcmp(table[i].name, name)) return svc_obj(name, table[i].h);
    return NULL;
}
