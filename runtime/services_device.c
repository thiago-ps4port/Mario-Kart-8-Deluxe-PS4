// The console's devices and stores a program can ask for besides the controller: nfp:user (an amiibo reader that no
// figure is ever held to), mii:u and mii:e (no Mii was made), caps:u and caps:su (an empty album), csrng (random bytes).
//
// Commands and layouts: the clients in an SDK 7.3.2; nfp's commands and states and the results are the public ones
// (switchbrew "NFC services").
#include <stdlib.h>
#include <string.h>

#include "services.h"

// ---------------------------------------------------------------- csrng
static void csrng_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: {   // GenerateRandomBytes(B buffer)
        IpcBuffer b = ipc_out_buf(rq, 0);
        if (b.size && !plat_random(ipc_guest(b.addr, b.size), b.size)) rt_fatal("csrng: no random bytes");
        return;
    }
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- nfp:user
// The reader is in player 1's controller. A search for a figure can start and stop and finds nothing, so what reads or
// writes one is refused with the result for a device in another state.
#define NFP_NO_DEVICE RT_RESULT(115, 64)
#define NFP_WRONG_STATE RT_RESULT(115, 73)
enum { NFP_NONE, NFP_READY };                      // GetState
enum { DEVICE_IDLE, DEVICE_SEARCHING };            // GetDeviceState: these two of its five

typedef struct { int ready, searching; uint32_t activate, deactivate, availability; } Nfp;

static void nfp_close(void *p) {
    Nfp *n = p;
    uint32_t events[3] = {n->activate, n->deactivate, n->availability};
    for (int i = 0; i < 3; i++)
        if (events[i]) kern_handle_close(events[i]);
    free(n);
}

static void nfp_user(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    Nfp *n = o->state;
    int player = hid_player();
    switch (rq->cmd) {
    case 0: n->ready = 1; return;                                       // Initialize
    case 1: n->ready = n->searching = 0; return;                        // Finalize
    case 2: {                                                           // ListDevices(buffer of handles) -> count
        uint32_t handle[2] = {(uint32_t)player, 0};                     // its npad id
        int there = player >= 0 && ipc_out_buf(rq, 0).size >= sizeof handle;
        if (there) svc_out_buf(rq, 0, handle, sizeof handle);
        ipc_out_u32(rs, there);
        return;
    }
    case 19: ipc_out_u32(rs, n->ready ? NFP_READY : NFP_NONE); return;  // GetState
    case 23: svc_out_event(rs, &n->availability, 0); return;            // AttachAvailabilityChangeEvent
    }
    if (rq->cmd >= 3 && rq->cmd <= 24 && (player < 0 || ipc_u32(rq, 0) != (uint32_t)player)) {   // these name a device
        rs->result = NFP_NO_DEVICE;
        return;
    }
    switch (rq->cmd) {
    case 3: case 4:                                                     // StartDetection, StopDetection
        if (!n->ready || n->searching == (rq->cmd == 3)) rs->result = NFP_WRONG_STATE;
        else n->searching = rq->cmd == 3;
        return;
    case 5: case 6: case 7: case 8: case 9: case 10: case 11: case 12:
    case 13: case 14: case 15: case 16: case 24:   // Mount ... GetModelInfo, RecreateApplicationArea
        rs->result = NFP_WRONG_STATE;
        return;
    case 17: svc_out_event(rs, &n->activate, 0); return;                // AttachActivateEvent
    case 18: svc_out_event(rs, &n->deactivate, 0); return;              // AttachDeactivateEvent
    case 20: ipc_out_u32(rs, n->searching ? DEVICE_SEARCHING : DEVICE_IDLE); return;   // GetDeviceState
    case 21: ipc_out_u32(rs, ipc_u32(rq, 0)); return;                   // GetNpadId
    case 22: ipc_out_u32(rs, 0xD8); return;                             // GetApplicationAreaSize
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void nfp_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: {   // CreateUserInterface
        Nfp *n = calloc(1, sizeof *n);
        if (!n) rt_fatal("nfp: allocation");
        ipc_out_object(rs, ipc_object_new("nfp>IUser", nfp_user, n, nfp_close));
        return;
    }
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- mii:u, mii:e
// The built-in ones here are plain faces of this runtime's own: the console's are Nintendo's data.

// A CharInfo: a UUID, the name (10 letters and the end), then one byte a feature, in the order of nn::mii's accessors.
#define MII_CHAR 0x58
#define MII_DEFAULT 2                                      // the source flag of the built-in ones
#define MII_DEFAULTS 6
#define MII_NOT_UPDATED RT_RESULT(126, 3)
#define MII_NOT_FOUND RT_RESULT(126, 4)

static void mii_uuid(uint8_t *id) {
    if (!plat_random(id, 16)) rt_fatal("mii: no random bytes");
    id[6] = (uint8_t)((id[6] & 0x0F) | 0x40), id[8] = (uint8_t)((id[8] & 0x3F) | 0x80);
}

// A plain face with values from the middle of every range.
static void mii_plain(uint8_t *m, int woman, int colour) {
    static const uint8_t face[0x58 - 0x26] = {
        0, 0, 0, 64, 64, 0, 0,                             // font region, favourite colour, gender, height, build, type, region
        0, 0, 0, 0,                                        // faceline: type, colour, wrinkle, make
        33, 1, 0,                                          // hair: type, colour, flip
        2, 8, 4, 3, 4, 2, 12,                              // eyes: type, colour, scale, aspect, rotation, x, y
        6, 1, 4, 3, 6, 2, 10,                              // eyebrows, the same
        1, 4, 9,                                           // nose: type, scale, y
        23, 19, 4, 3, 13,                                  // mouth: type, colour, scale, aspect, y
        8, 0, 0, 4, 10,                                    // beard: colour, type; moustache: type, scale, y
        0, 8, 4, 10,                                       // glasses: type, colour, scale, y
        0, 4, 2, 20, 0,                                    // mole: type, scale, x, y; reserved
    };
    memset(m, 0, 0x26);
    static const char name[] = "Player";
    for (int i = 0; name[i]; i++) m[0x10 + 2 * i] = (uint8_t)name[i];
    memcpy(m + 0x26, face, sizeof face);
    m[0x27] = (uint8_t)colour, m[0x28] = (uint8_t)woman;
    if (woman) m[0x31] = 12, m[0x34] = 4, m[0x38] = 3, m[0x3B] = 0;
}

static void mii_default(uint8_t *m, uint32_t index) {
    static const uint8_t colour[MII_DEFAULTS] = {4, 5, 0, 2, 6, 7};
    mii_plain(m, (int)(index & 1), colour[index]);
    static const uint8_t id[15] = {0x4D, 0x69, 0x69, 0x20, 0x44, 0x65, 0x46, 0x61, 0x95, 0x6C, 0x74, 0x20, 0x4D, 0x69, 0x69};
    memcpy(m, id, sizeof id), m[15] = (uint8_t)index;      // always the same one, and a valid UUID
}

static void mii_random(uint8_t *m, uint32_t gender) {
    uint8_t r[8];
    if (!plat_random(r, sizeof r)) rt_fatal("mii: no random bytes");
    mii_plain(m, gender < 2 ? (int)gender : r[0] & 1, r[1] % 12);
    mii_uuid(m);
    m[0x2E] = r[2] % 6;                                    // skin
    m[0x31] = (uint8_t)(m[0x28] ? 12 + r[3] % 12 : 30 + r[3] % 12);      // hair
    m[0x32] = r[4] % 8, m[0x3C] = m[0x32];
    m[0x35] = (uint8_t)(8 + r[5] % 6);                     // eyes
    m[0x42] = r[6] % 12;                                   // nose
}

// No Mii was made on this console, so its database is empty; the built-in ones are there.
static void mii_database(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    uint8_t mii[MII_CHAR];
    switch (rq->cmd) {
    case 0: case 1: case 20: ipc_out_u32(rs, 0); return;   // IsUpdated, IsFullDatabase, IsBrokenDatabaseWithClearFlag
    case 2:                                                // GetCount(u32 sources)
        ipc_out_u32(rs, ipc_u32(rq, 0) & MII_DEFAULT ? MII_DEFAULTS : 0);
        return;
    case 3: case 4: {                                      // Get, Get1(buffer, sources): CharInfo, with its source in Get
        uint32_t each = rq->cmd == 3 ? MII_CHAR + 4 : MII_CHAR, n = 0;
        IpcBuffer b = ipc_out_buf(rq, 0);
        if (ipc_u32(rq, 0) & MII_DEFAULT)
            for (; n < MII_DEFAULTS && (uint64_t)(n + 1) * each <= b.size; n++) {
                uint8_t *to = ipc_guest(b.addr + (uint64_t)n * each, each);
                static const uint32_t source = 1;          // Source: 0 the database, 1 built in
                mii_default(mii, n);
                memcpy(to, mii, MII_CHAR);
                if (rq->cmd == 3) memcpy(to + MII_CHAR, &source, 4);
            }
        ipc_out_u32(rs, n);
        return;
    }
    case 8: case 9:                                        // Get2, Get3: the stored form, only of made ones
        if (ipc_u32(rq, 0) & MII_DEFAULT) ipc_unimplemented(o, rq, rs);
        else ipc_out_u32(rs, 0);
        return;
    case 5:                                                // UpdateLatest(CharInfo, sources): what is not stored or built
        rs->result = MII_NOT_FOUND;                        // in is not found, and what is built in never changes
        if (ipc_u32(rq, MII_CHAR) & MII_DEFAULT)
            for (uint32_t i = 0; i < MII_DEFAULTS; i++) {
                mii_default(mii, i);
                if (!memcmp(mii, ipc_arg(rq, 0, 16), 16)) rs->result = MII_NOT_UPDATED;
            }
        return;
    case 6: mii_random(mii, ipc_u32(rq, 4)); IPC_OUT(rs, mii); return;   // BuildRandom(age, gender, race)
    case 7: {                                              // BuildDefault(u32 index)
        uint32_t i = ipc_u32(rq, 0);
        if (i >= MII_DEFAULTS) {
            rs->result = RT_RESULT(126, 1);                // an invalid argument
            return;
        }
        mii_default(mii, i);
        IPC_OUT(rs, mii);
        return;
    }
    case 11: ipc_out_u32(rs, 0xFFFFFFFF); return;          // FindIndex(CreateId, bool) -> -1
    case 21: rs->result = MII_NOT_FOUND; return;           // GetIndex(CharInfo)
    case 22: return;                                       // SetInterfaceVersion
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void mii_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: ipc_out_object(rs, svc_obj("mii>IDatabaseService", mii_database)); return;   // GetDatabaseService(u32 key)
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- caps:u, caps:su
static void album_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 32: return;                                       // SetShimLibraryVersion
    case 102: case 140: case 141: case 142: case 143:      // GetAlbumFileList... -> u64 0 entries
        ipc_out_u64(rs, 0);
        return;
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void screenshot_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 32: return;                                       // SetShimLibraryVersion
    default: ipc_unimplemented(o, rq, rs);                 // (SaveScreenShot...: there is no album to put one in)
    }
}

IpcObject *services_open_device(const char *name) {
    static const struct { const char *name; IpcHandler h; } table[] = {
        {"csrng", csrng_service}, {"nfp:user", nfp_service}, {"mii:u", mii_service}, {"mii:e", mii_service}, {"caps:u", album_service},
        {"caps:su", screenshot_service},
    };
    for (unsigned i = 0; i < sizeof table / sizeof *table; i++)
        if (!strcmp(table[i].name, name)) return svc_obj(name, table[i].h);
    return NULL;
}
