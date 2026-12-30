// The network services of a console that is not connected: nifm (no connection, no request is ever accepted), bsd
// (every socket call fails with ENETDOWN), sfdnsres (no name resolves), nsd (the names of Nintendo's servers).
//
// Layouts: the clients in an SDK 7.3.2 and, for commands it does not send, switchbrew. The errno values are the ones
// nn::socket gives programs, which are Linux's.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "services.h"

#define SOCKET_ENETDOWN 100
#define EAI_AGAIN 2                 // GetAddrInfo: a temporary failure
#define HOST_TRY_AGAIN 2            // h_errno of GetHostByName: the same
#define NIFM_REQUEST_FAILED RT_RESULT(110, 3400)   // of a request that was not accepted: there is no network

// ---------------------------------------------------------------- nifm
static uint32_t ev_nifm[2];
static void nifm_request(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: ipc_out_u32(rs, 1); return;            // GetRequestState: 1 free, as before Submit; it is refused at once
    case 1: rs->result = NIFM_REQUEST_FAILED; return;   // GetResult
    case 2:                                        // GetSystemEventReadableHandles
        svc_out_event(rs, &ev_nifm[0], 0);
        svc_out_event(rs, &ev_nifm[1], 0);
        return;
    case 21: {   // GetAppletInfo(u32 theme, buffer) -> u32 applet, u32 mode, u32 size: the page that says why it
                 // failed. The buffer holds the storages to give it, each after its size; ~0 ends them.
        uint32_t end = ~0u, page[3] = {0x0F, 0, sizeof end};
        svc_out_buf(rq, 0, &end, sizeof end);
        ipc_out(rs, page, sizeof page);
        return;
    }
    }
    // Cancel, Submit, SetRequirement, ...Preset, SetPriority, SetNetworkProfileId, SetRejectable,
    // SetConnectionConfirmationOption, SetPersistent, SetInstant, SetSustainable, SetRawPriority, SetGreedy,
    // SetSharable, SetRequirementByRevision, SetKeptInSleep, RegisterSocketDescriptor, UnregisterSocketDescriptor
    OK_LIST(3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 23, 24, 25)
    ipc_unimplemented(o, rq, rs);
}

static void nifm_general(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 1: {                                      // GetClientId -> u32, in a buffer of its size
        uint32_t id = 1;
        if (ipc_out_buf(rq, 0).size) svc_out_buf(rq, 0, &id, sizeof id);
        else ipc_out_u32(rs, id);
        return;
    }
    case 4: ipc_out_object(rs, svc_obj("nifm>IRequest", nifm_request)); return;   // CreateRequest
    case 5: case 12: case 13: case 15: case 18: case 36:   // GetCurrentNetworkProfile, ...IpAddress,
        rs->result = NIFM_NOT_CONNECTED;   // ...AccessPoint(Old), ...IpConfigInfo, GetInternetConnectionStatus
        return;
    case 6: case 7: case 11: case 35:              // EnumerateNetworkInterfaces, ...Profiles, GetScanData(Old): none
    case 21: case 22:                              // IsAnyInternetRequestAccepted, IsAnyForegroundRequestAccepted
        ipc_out_u32(rs, 0);
        return;
    case 17: case 20: ipc_out_u32(rs, 1); return;  // IsWirelessCommunicationEnabled, IsEthernetCommunicationEnabled
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void nifm_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 4: case 5:   // CreateGeneralService(Old)
        ipc_out_object(rs, svc_obj("nifm>IGeneralService", nifm_general));
        return;
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- bsd
static void bsd_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: ipc_out_u64(rs, 0); return;   // RegisterClient(config, pid, transfer memory) -> u64 0 (recorded)
    case 1: return;                       // StartMonitoring (recorded rc 0)
    default: {
        int32_t r[2] = {-1, SOCKET_ENETDOWN};   // return value, errno; those with a length after them: 0
        rt_log("bsd command %u: no network (ENETDOWN)", rq->cmd);
        ipc_out(rs, r, 8);
        return;
    }
    }
}

// ---------------------------------------------------------------- sfdnsres
static void out_text(const IpcRequest *rq, const char *what, uint32_t code) {   // a B buffer
    char text[64] = "Temporary failure in name resolution";
    if (code != EAI_AGAIN) snprintf(text, sizeof text, "%s %u", what, code);
    svc_out_buf(rq, 0, text, strlen(text) + 1);
}

static void dns_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    static uint32_t cancel;
    _Static_assert(EAI_AGAIN == HOST_TRY_AGAIN, "one answer for both kinds");
    if (rq->cmd == 2 || rq->cmd == 3 || rq->cmd == 6 || (rq->cmd >= 10 && rq->cmd <= 13))
        rt_log("sfdnsres: no network, so no answer to a name or address request");
    switch (rq->cmd) {
    case 2: case 3: case 6: {   // GetHostByName, GetHostByAddr, GetAddrInfo -> error, errno, size (switchbrew)
        uint32_t r[3] = {EAI_AGAIN, 0, 0};
        ipc_out(rs, r, sizeof r);
        return;
    }
    case 4: out_text(rq, "Resolver error", ipc_u32(rq, 0)); return;    // GetHostStringError(u32 h_errno)
    case 5: out_text(rq, "Address error", ipc_u32(rq, 0)); return;     // GetGaiStringError(u32 error)
    case 8: ipc_out_u32(rs, __atomic_add_fetch(&cancel, 1, __ATOMIC_RELAXED)); return;   // GetCancelHandle
    case 9: return;                                                    // Cancel
    case 10: case 11: {         // GetHostByNameWithOptions, GetHostByAddrWithOptions -> size, h_errno, errno
        uint32_t r[3] = {0, HOST_TRY_AGAIN, 0};
        ipc_out(rs, r, sizeof r);
        return;
    }
    case 12: {                  // GetAddrInfoWithOptions -> size, error, h_errno, errno
        uint32_t r[4] = {0, EAI_AGAIN, HOST_TRY_AGAIN, 0};
        ipc_out(rs, r, sizeof r);
        return;
    }
    case 13: {                  // GetNameInfoWithOptions -> error, h_errno, errno
        uint32_t r[3] = {EAI_AGAIN, HOST_TRY_AGAIN, 0};
        ipc_out(rs, r, sizeof r);
        return;
    }
    case 14: ipc_out_u64(rs, 0); return;                               // ResolverSetOption -> error 0, errno 0
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- nsd
// A name of a server has "%" where the console's environment goes; every console on sale is in "lp1".
static void nsd_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    static const char environment[] = "lp1";
    switch (rq->cmd) {
    case 11: svc_out_buf(rq, 0, environment, sizeof environment); return;   // GetEnvironmentIdentifier
    case 20: case 21: {   // Resolve(Ex)(name, name out) -> 21: u32 the inner result
        char out[0x100] = "", in[0x101] = "";
        IpcBuffer b = ipc_in_buf(rq, 0);
        memcpy(in, ipc_guest(b.addr, b.size), b.size < 0x100 ? b.size : 0x100);
        const char *mark = strchr(in, '%');
        int n = mark ? snprintf(out, sizeof out, "%.*s%s%s", (int)(mark - in), in, environment, mark + 1)
                     : snprintf(out, sizeof out, "%s", in);
        if (n >= (int)sizeof out) rt_fatal("nsd: Resolve of a name of %d characters", n);
        svc_out_buf(rq, 0, out, sizeof out);
        if (rq->cmd == 21) ipc_out_u32(rs, 0);
        return;
    }
    default: ipc_unimplemented(o, rq, rs);
    }
}

IpcObject *services_open_net(const char *name) {
    static const struct { const char *name; IpcHandler h; } table[] = {
        {"nifm:u", nifm_service}, {"bsd:s", bsd_service}, {"bsd:u", bsd_service}, {"sfdnsres", dns_service},
        {"nsd:u", nsd_service}, {"nsd:a", nsd_service},
    };
    for (unsigned i = 0; i < sizeof table / sizeof *table; i++)
        if (!strcmp(table[i].name, name)) return svc_obj(name, table[i].h);
    return NULL;
}
