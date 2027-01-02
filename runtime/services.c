// The services a program reaches through sm: when it starts: lm, apm, appletOE, aoc:u, ectx:aw, pctl*, time:u, set,
// set:sys and acc:u0; and which file has which (services_open). Reply values follow the recorded Switch replies of one
// program's start and the clients in an SDK 7.3.2; the interfaces and command ids are Horizon's public ones
// (switchbrew).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ff_cfg.h"
#include "menu_lang.h"
#include "services.h"
#include "settings.h"

#define AM_NO_MESSAGE RT_RESULT(128, 3)      // 0x680
#define SET_BAD_LANGUAGE RT_RESULT(105, 625)
const uint64_t rt_user_id[2] = {0x00000019c0de9500ull, 0};   // a made-up acc:u0 uid

// The game's language (setting game_language: auto, en, pt or es; auto: the console's). A game keeps its texts by region:
// Portuguese is Europe's (region 2), English and Spanish are those of the Americas (1).
const SvcLanguage *svc_language(void) {
    static const SvcLanguage known[] = {{"en", "en-US", 1}, {"pt", "pt", 2}, {"es", "es-419", 1}};
    static const SvcLanguage *volatile now;
    if (!now) {
        const char *v = settings_get("game_language", "auto");
        const SvcLanguage *l = NULL;
        for (int i = 0; i < 3; i++) if (!strcmp(v, known[i].set)) l = &known[i];
        if (!l) {
            const int host = host_language();
            l = &known[host == 1 || host == 2 ? host : 0];
        }
        rt_log("set: the game's language is %s, region %u (game_language=%s)", l->code, l->region, v);
        now = l;
    }
    return now;
}

uint64_t svc_language_code(const char *name) {
    uint64_t code = 0;
    memcpy(&code, name, strlen(name));
    return code;
}

static void log_cmd(IpcObject *o, const IpcRequest *rq, const char *what) {
    if (rt_trace & RT_TRACE_IPC) rt_log("svc %s: %s", o->name, what);
    (void)rq;
}

static IpcObject *obj(const char *name, IpcHandler h) { return svc_obj(name, h); }

uint32_t svc_event(uint32_t *slot, int signaled) {
    uint32_t have = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (have) return have;
    uint32_t made = kern_event_new();
    if (signaled) kern_event_signal(made);
    if (__atomic_compare_exchange_n(slot, &have, made, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return made;
    kern_handle_close(made);   // another thread was first
    return have;
}
static uint32_t event_w(uint32_t *slot, int signaled) { return svc_event(slot, signaled); }

void svc_out_buf(const IpcRequest *rq, int i, const void *p, uint64_t n) {
    IpcBuffer b = ipc_out_buf(rq, i);
    if (!b.size) return;
    uint8_t *to = ipc_guest(b.addr, b.size);
    if (n > b.size) n = b.size;
    memcpy(to, p, n);
    memset(to + n, 0, b.size - n);
}

// ---------------------------------------------------------------- lm
static void lm_logger(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: {   // Log(A buffer: LogPacket header 0x18 bytes, then TLV fields; field 2 is the message text)
        IpcBuffer b = ipc_in_buf(rq, 0);
        if (b.size > 0x18 && b.size < 0x10000) {
            const uint8_t *p = ipc_guest(b.addr, b.size), *e = p + b.size;
            p += 0x18;
            while (p + 2 <= e) {
                uint8_t key = p[0];
                uint32_t len = 0;
                int shift = 0, i = 1;
                while (p + i < e) {   // ULEB128 length
                    len |= (uint32_t)(p[i] & 0x7f) << shift;
                    shift += 7;
                    if (!(p[i++] & 0x80)) break;
                }
                p += i;
                if (p + len > e) break;
                if (key == 2 && len) rt_logf("[lm] %.*s%s", (int)len, (const char *)p, p[len - 1] == '\n' ? "" : "\n");
                p += len;
            }
        }
        return;
    }
    case 1: return;   // SetDestination
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void lm_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: ipc_out_object(rs, obj("lm>ILogger", lm_logger)); return;   // OpenLogger(pid)
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- apm
static uint32_t apm_configuration[2] = {0x00020004, 0x00010001};   // of the normal and the boost mode, as recorded

static void apm_session(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0:   // SetPerformanceConfiguration(u32 mode, u32 config)
        rt_log("apm: SetPerformanceConfiguration(%u, %#x)", ipc_u32(rq, 0), ipc_u32(rq, 4));
        __atomic_store_n(&apm_configuration[ipc_u32(rq, 0) != 0], ipc_u32(rq, 4), __ATOMIC_RELAXED);
        return;
    case 1:   // GetPerformanceConfiguration(u32 mode)
        ipc_out_u32(rs, __atomic_load_n(&apm_configuration[ipc_u32(rq, 0) != 0], __ATOMIC_RELAXED));
        return;
    case 2: return;                                                                  // SetCpuOverclockEnabled
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void apm_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: ipc_out_object(rs, obj("apm>ISession", apm_session)); return;   // OpenSession
    case 1: ipc_out_u32(rs, !ff_handheld()); return;                          // GetPerformanceMode: boost (docked)
    case 6: ipc_out_u32(rs, 0); return;                                       // IsCpuOverclockEnabled
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- appletOE
static PlatMutex g_am_lock;
static uint32_t g_am_msgs[16], g_am_nmsgs;
static uint32_t ev_am_message, ev_am_suspend, ev_am_gpu_error, ev_am_210, ev_am_launchable, ev_am_resolution,
    ev_am_friend, ev_am_notify, ev_am_hdcp;
static uint32_t g_vr_mode, g_idle_extension;   // what the program has set, for the commands that ask for it

static void am_push(uint32_t msg) {
    plat_mutex_lock(&g_am_lock);
    if (g_am_nmsgs < 16) g_am_msgs[g_am_nmsgs++] = msg;
    kern_event_signal(event_w(&ev_am_message, 0));
    plat_mutex_unlock(&g_am_lock);
}

// FocusStateChanged once a library applet has closed: the program is in front again (GetCurrentFocusState says so). One
// that ignores its controllers while the applet is open can wait for this message before it reads them again.
void am_focus_back(void) { am_push(15); }

static void am_common(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: ipc_out_copy(rs, kern_event_readable(event_w(&ev_am_message, 0))); return;   // GetEventHandle
    case 1: {   // ReceiveMessage
        plat_mutex_lock(&g_am_lock);
        if (!g_am_nmsgs) {
            rs->result = AM_NO_MESSAGE;
            kern_event_clear(event_w(&ev_am_message, 0));
        } else {
            uint32_t m = g_am_msgs[0];
            memmove(g_am_msgs, g_am_msgs + 1, --g_am_nmsgs * 4);
            if (!g_am_nmsgs) kern_event_clear(event_w(&ev_am_message, 0));
            ipc_out_u32(rs, m);
            rt_log("appletOE: ReceiveMessage -> %u", m);
        }
        plat_mutex_unlock(&g_am_lock);
        return;
    }
    case 5: ipc_out_u32(rs, !ff_handheld()); return;   // GetOperationMode: console (docked) as recorded; render_mode=handheld 0
    case 6: ipc_out_u32(rs, !ff_handheld()); return;   // GetPerformanceMode: boost as recorded; handheld normal
    case 8: ipc_out_u32(rs, 0); return;   // GetBootMode
    case 9: ipc_out_u32(rs, 1); return;   // GetCurrentFocusState: in focus, as recorded
    case 50: ipc_out_u32(rs, g_vr_mode); return;   // IsVrModeEnabled: the program draws both eyes itself
    case 51: g_vr_mode = ipc_u32(rq, 0) & 0xff; return;   // SetVrModeEnabled(u8)
    case 52: return;                      // SetLcdBacklightOffEnabled
    case 53: case 54: g_vr_mode = rq->cmd == 53; return;   // BeginVrModeEx, EndVrModeEx
    case 55: ipc_out_u32(rs, 0); return;  // IsInControllerFirmwareUpdateSection
    case 60: {                            // GetDefaultDisplayResolution
        int dw, dh;
        ff_display_size(&dw, &dh);
        int32_t wh[2] = {dw, dh};
        ipc_out(rs, wh, 8);
        return;
    }
    case 61: ipc_out_copy(rs, kern_event_readable(event_w(&ev_am_resolution, 0))); return;
    case 62: ipc_out_u32(rs, 0); return;  // GetHdcpAuthenticationState
    case 63: ipc_out_copy(rs, kern_event_readable(event_w(&ev_am_hdcp, 0))); return;
    case 66: return;                      // SetCpuBoostMode
    case 90: return;                      // SetPerformanceConfigurationChangedNotification
    case 91:                              // GetCurrentPerformanceConfiguration
        ipc_out_u32(rs, __atomic_load_n(&apm_configuration[!ff_handheld()], __ATOMIC_RELAXED));
        return;
    case 300: ipc_out_u32(rs, 1); return; // GetSettingsPlatformRegion: global
    case 900: return;                     // SetRequestExitToLibraryAppletAtExecuteNextProgramEnabled
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void am_self(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 9: ipc_out_copy(rs, kern_event_readable(event_w(&ev_am_launchable, 1))); return;
    case 40: ipc_out_u64(rs, 1); return;   // CreateManagedDisplayLayer
    case 44: ipc_out_u64(rs, 2); return;   // CreateManagedDisplaySeparableLayer: recorded one u64, 2
    case 62: g_idle_extension = ipc_u32(rq, 0); return;   // SetIdleTimeDetectionExtension
    case 63: ipc_out_u32(rs, g_idle_extension); return;
    case 67: case 69: ipc_out_u32(rs, 0); return;   // IsIlluminanceAvailable, IsAutoSleepDisabled
    case 71: ipc_out_u64(rs, 0); return;   // GetCurrentIlluminanceEx -> u8 above its range, f32 at 4: no sensor, 0 lux
    case 90: ipc_out_u64(rs, 0); return;   // GetAccumulatedSuspendedTickValue: the program is never suspended
    case 91: ipc_out_copy(rs, kern_event_readable(event_w(&ev_am_suspend, 0))); return;   // accumulated suspend event
    case 13:
        log_cmd(o, rq, "SetFocusHandlingMode");
        return;
    }
    // Lock/UnlockExit, Enter/LeaveFatalSection, screenshot/notification/focus settings, the keyboard layout, idle-time,
    // input source and auto-sleep switches, album options
    OK_LIST(1, 2, 3, 4, 10, 11, 12, 14, 15, 16, 18, 19, 20, 50, 51, 60, 61, 64, 65, 68, 72, 80, 100, 110, 120)
    ipc_unimplemented(o, rq, rs);
}

static void am_window(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 1: ipc_out_u64(rs, 1); return;   // GetAppletResourceUserId (recorded 1)
    // AcquireForegroundRights, Release..., RejectToChangeIntoBackground, SetAppletWindowVisibility,
    // SetAppletGpuTimeSlice
    case 10: case 11: case 12: case 20: case 21: return;
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void am_audio(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    float one = 1.0f;
    switch (rq->cmd) {
    case 0: case 3: case 4: return;          // SetExpectedMasterVolume, ChangeMainAppletMasterVolume, SetTransparentVolumeRate
    case 1: case 2: IPC_OUT(rs, one); return;   // Get{Main,Library}AppletExpectedMasterVolume
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void am_display(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) { ipc_unimplemented(o, rq, rs); }
static void am_debug(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) { ipc_unimplemented(o, rq, rs); }
static void am_winding(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) { ipc_unimplemented(o, rq, rs); }

static void am_functions(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 1: am_pop_launch_parameter(rq, rs); return;   // PopLaunchParameter(kind)
    case 20: ipc_out_u64(rs, 0); return;   // EnsureSaveData(uid) -> required size 0
    case 21: ipc_out_u64(rs, svc_language_code(LANGUAGE)); return;   // GetDesiredLanguage
    case 22: return;                       // SetTerminateResult
    case 23: {                             // GetDisplayVersion
        ipc_out(rs, rt_nacp.version, 16);
        return;
    }
    case 25: {                             // ExtendSaveData(u8 type, uid, s64 size, s64 journal) -> required size
        const uint8_t *a = ipc_arg(rq, 0, 0x28);
        struct RtSaveSize *s = a[0] == 3 ? &rt_nacp.device_save : &rt_nacp.save;
        uint64_t size = ipc_u64(rq, 0x18), journal = ipc_u64(rq, 0x20);
        if (size >= s->size) s->size = size, s->known = 1;
        if (journal > s->journal) s->journal = journal;
        rt_log("appletOE: ExtendSaveData type %u: %#llx + %#llx", a[0], (unsigned long long)size,
               (unsigned long long)journal);
        ipc_out_u64(rs, 0);
        return;
    }
    case 26: {                             // GetSaveDataSize(u8 type, uid) -> size, journal size
        int device = ((const uint8_t *)ipc_arg(rq, 0, 1))[0] == 3;
        uint64_t s[2] = {device ? rt_nacp.device_save.size : rt_nacp.save.size,
                         device ? rt_nacp.device_save.journal : rt_nacp.save.journal};
        ipc_out(rs, s, 16);
        return;
    }
    case 40: ipc_out_u32(rs, 0); return;   // NotifyRunning -> u8
    case 65: ipc_out_u32(rs, 0); return;   // IsGamePlayRecordingSupported
    case 110: case 111: ipc_out_u32(rs, 0); return;   // QueryApplicationPlayStatistics(ByUid) -> 0 entries
    case 50: {                             // GetPseudoDeviceId
        uint64_t id[2] = {NX_DEVICE_ID0, NX_DEVICE_ID1};
        if (!id[0] && !id[1]) {            // one per program, as on the console (which mixes in the console's own)
            id[0] = (rt_npdm.program_id ^ 0x9e3779b97f4a7c15ull) * 0xbf58476d1ce4e5b9ull;
            id[1] = (id[0] ^ id[0] >> 27) * 0x94d049bb133111ebull;
        }
        ipc_out(rs, id, 16);
        return;
    }
    case 120: am_execute_program(rq);      // ExecuteProgram(u32 kind, u64 value)
    case 121: am_clear_user_channel(); return;
    case 122: am_unpop_user_channel(rq, rs); return;
    case 123: ipc_out_u32(rs, (uint32_t)am_previous_program()); return;   // GetPreviousProgramIndex
    case 130: ipc_out_copy(rs, kern_event_readable(event_w(&ev_am_gpu_error, 0))); return;   // GPU error event
    case 210: ipc_out_copy(rs, kern_event_readable(event_w(&ev_am_210, 0))); return;   // event (recorded P13)
    case 140: ipc_out_copy(rs, kern_event_readable(event_w(&ev_am_friend, 0))); return;   // friend invitation event
    case 150: ipc_out_copy(rs, kern_event_readable(event_w(&ev_am_notify, 0))); return;
    case 1001: case 1002: return;
    }
    // Begin- and EndBlockingHomeButton(ShortAndLongPressed), SetMediaPlaybackStateForApplication,
    // InitializeGamePlayRecording, SetGamePlayRecordingState, EnableApplicationCrashReport, copyright frame buffer,
    // EnableApplicationAllThreadDumpOnCrash
    OK_LIST(30, 31, 32, 33, 60, 66, 67, 68, 90, 100, 101, 102, 124)
    ipc_unimplemented(o, rq, rs);
}

static void am_proxy(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: ipc_out_object(rs, obj("appletOE>ICommonStateGetter", am_common)); return;
    case 1: ipc_out_object(rs, obj("appletOE>ISelfController", am_self)); return;
    case 2: ipc_out_object(rs, obj("appletOE>IWindowController", am_window)); return;
    case 3: ipc_out_object(rs, obj("appletOE>IAudioController", am_audio)); return;
    case 4: ipc_out_object(rs, obj("appletOE>IDisplayController", am_display)); return;
    case 10: ipc_out_object(rs, obj("appletOE>IProcessWindingController", am_winding)); return;
    case 11: ipc_out_object(rs, obj("appletOE>ILibraryAppletCreator", am_creator)); return;
    case 20: ipc_out_object(rs, obj("appletOE>IApplicationFunctions", am_functions)); return;
    case 1000: ipc_out_object(rs, obj("appletOE>IDebugFunctions", am_debug)); return;
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void am_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0:   // OpenApplicationProxy(pid, copy current process)
        ipc_out_object(rs, obj("appletOE>IApplicationProxy", am_proxy));
        return;
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- aoc:u
static uint32_t ev_aoc, ev_aoc_bought;
static void aoc_purchases(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: case 1: return;                       // SetDefaultDeliveryTarget, SetDeliveryTarget
    case 2: ipc_out_copy(rs, kern_event_readable(event_w(&ev_aoc_bought, 0))); return;   // purchased event: never
    default: ipc_unimplemented(o, rq, rs);
    }
}
static void aoc_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: case 2: ipc_out_u32(rs, (uint32_t)fs_add_ons(NULL, 0)); return;   // CountAddOnContent(ByApplicationId)
    case 1: case 3: {                             // ListAddOnContent(ByApplicationId)(u32 first, u32 most; B u32 indices)
        uint32_t index[256], first = ipc_u32(rq, 0), most = ipc_u32(rq, 4);
        int n = fs_add_ons(index, 256);
        if (n > 256) n = 256;
        n = first < (uint32_t)n ? n - (int)first : 0;
        if ((uint32_t)n > most) n = (int)most;
        if (n) svc_out_buf(rq, 0, index + first, (uint64_t)n * 4);
        rt_log("aoc: ListAddOnContent from %u: %d", first, n);
        ipc_out_u32(rs, (uint32_t)n);
        return;
    }
    case 5: ipc_out_u64(rs, rt_nacp.add_on_base); return;   // GetAddOnContentBaseId
    case 7: return;                               // PrepareAddOnContent
    case 8: case 10: ipc_out_copy(rs, kern_event_readable(event_w(&ev_aoc, 0))); return;   // list changed event
    case 50: return;                              // CheckAddOnContentMountStatus
    case 100: ipc_out_object(rs, obj("aoc>IPurchaseEventManager", aoc_purchases)); return;   // CreateEcPurchased...
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- ectx:aw
static void ectx_registrar(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: return;   // Complete
    default: ipc_unimplemented(o, rq, rs);
    }
}
static void ectx_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: ipc_out_object(rs, obj("ectx:aw>IContextRegistrar", ectx_registrar)); return;   // CreateContextRegistrar
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- pctl
// Parental controls are off: everything is allowed.
static uint32_t ev_pctl, ev_pctl_suspend, ev_pctl_unlinked, g_no_stereo_vision;
static void pctl_parental(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 1: return;                      // Initialize
    case 1001: case 1002: case 1003: case 1004: case 1005: case 1007: case 1008: case 1009: case 1011: case 1013:
    case 1014: case 1015: case 1016: case 1061: case 1064: return;   // Check*/Confirm* permissions: allowed
    case 1006: case 1010: case 1031: ipc_out_u32(rs, 0); return;   // IsRestrictionTemporaryUnlocked,
                                         // IsRestrictedSystemSettingsEntered, IsRestrictionEnabled
    case 1012: ipc_out_u32(rs, 0); return;   // GetRestrictedFeatures
    case 1032: ipc_out_u32(rs, 0); return;   // GetSafetyLevel
    case 1035: ipc_out_u32(rs, 0); return;   // GetCurrentSettings
    case 1039: ipc_out_u32(rs, 0); return;   // GetFreeCommunicationApplicationListCount
    case 1403: ipc_out_u32(rs, 0); return;   // IsPairingActive
    case 1432: ipc_out_copy(rs, kern_event_readable(event_w(&ev_pctl, 0))); return;   // GetSynchronizationEvent
    case 1062: ipc_out_u32(rs, g_no_stereo_vision); return;   // GetStereoVisionRestriction
    case 1063: g_no_stereo_vision = ipc_u32(rq, 0) & 0xff; return;
    case 1065: ipc_out_u32(rs, !g_no_stereo_vision); return;   // IsStereoVisionPermitted
    case 1451: case 1452: return;            // StartPlayTimer, StopPlayTimer
    case 1453: case 1454: case 1455: case 1458:   // IsPlayTimerEnabled, GetPlayTimerRemainingTime (s64),
        ipc_out_u64(rs, 0);                  // IsRestrictedByPlayTimer, IsPlayTimerAlarmDisabled
        return;
    case 1456: {                             // GetPlayTimerSettings
        uint8_t none[52] = {0};
        ipc_out(rs, none, sizeof none);
        return;
    }
    case 1457: ipc_out_copy(rs, kern_event_readable(event_w(&ev_pctl_suspend, 0))); return;   // to suspend at its end
    case 1473: ipc_out_copy(rs, kern_event_readable(event_w(&ev_pctl_unlinked, 0))); return;   // GetUnlinkedEvent
    default: ipc_unimplemented(o, rq, rs);
    }
}
static void pctl_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: case 1: ipc_out_object(rs, obj("pctl>IParentalControlService", pctl_parental)); return;
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- time:u
// Shared memory (0x1000): the steady clock context at 0x00, the local and network system clock contexts at 0x38 and
// 0x80, each a lock-free pair {u32 counter; pad; value[2]}. The recorded page holds
// the system clock offset 1704067200 with source id 1 at both; here the offset is the host's wall clock.
static RtShmem g_time_shm = {0x1000, NULL, 0, "time", NULL};
static const uint64_t TIME_SOURCE[2] = {1, 0};

static int64_t steady_seconds(void) { return (int64_t)(plat_now_ns() / 1000000000ull); }
static int64_t g_time_offset;   // posix seconds - steady seconds

static void time_init(void) {
    if (g_time_shm.staging) return;
    g_time_shm.staging = calloc(1, 0x1000);
    g_time_offset = (int64_t)plat_wall_s() - steady_seconds();
    uint8_t *p = g_time_shm.staging;
    // steady clock context: internal offset 0 (ns), source id
    memcpy(p + 0x08 + 8, TIME_SOURCE, 16);
    memcpy(p + 0x20 + 8, TIME_SOURCE, 16);
    for (int k = 0; k < 2; k++) {
        uint64_t base = k ? 0x88 : 0x40;
        for (int v = 0; v < 2; v++) {
            uint8_t *c = p + base + 0x20 * v;
            memcpy(c, &g_time_offset, 8);      // SystemClockContext.offset
            memset(c + 8, 0, 8);               // time point 0 on the steady clock
            memcpy(c + 16, TIME_SOURCE, 16);
        }
    }
}

static void write_clock_context(IpcResponse *rs) {
    uint8_t c[0x20] = {0};
    memcpy(c, &g_time_offset, 8);
    memcpy(c + 16, TIME_SOURCE, 16);
    ipc_out(rs, c, 0x20);
}

static void time_system_clock(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: ipc_out_u64(rs, (uint64_t)(g_time_offset + steady_seconds())); return;   // GetCurrentTime
    case 2: write_clock_context(rs); return;                                        // GetSystemClockContext
    case 1: case 3: return;                                                         // SetCurrentTime, SetContext
    case 4: ipc_out_u32(rs, 1); return;                                             // GetOperationEventReadableHandle
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void time_steady_clock(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: {   // GetCurrentTimePoint
        uint8_t t[0x18];
        int64_t s = steady_seconds();
        memcpy(t, &s, 8);
        memcpy(t + 8, TIME_SOURCE, 16);
        ipc_out(rs, t, 0x18);
        return;
    }
    case 2: case 200: ipc_out_u64(rs, 0); return;   // GetTestOffset, GetInternalOffset
    case 100: ipc_out_u64(rs, (uint64_t)(g_time_offset + steady_seconds())); return;   // GetRtcValue
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void calendar(int64_t t, uint8_t out[0x20]) {
    time_t tt = (time_t)t;
    struct tm tm;
    gmtime_r(&tt, &tm);
    memset(out, 0, 0x20);
    uint16_t year = (uint16_t)(tm.tm_year + 1900);
    memcpy(out, &year, 2);
    out[2] = (uint8_t)(tm.tm_mon + 1);
    out[3] = (uint8_t)tm.tm_mday;
    out[4] = (uint8_t)tm.tm_hour;
    out[5] = (uint8_t)tm.tm_min;
    out[6] = (uint8_t)tm.tm_sec;
    uint32_t wday = (uint32_t)tm.tm_wday, yday = (uint32_t)tm.tm_yday;
    memcpy(out + 8, &wday, 4);
    memcpy(out + 12, &yday, 4);
    memcpy(out + 16, "UTC", 4);
}

static void time_zone(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: {   // GetDeviceLocationName -> LocationName (0x24)
        char n[0x24] = "UTC";
        ipc_out(rs, n, sizeof n);
        return;
    }
    case 1: return;                         // SetDeviceLocationName
    case 2: ipc_out_u32(rs, 1); return;     // GetTotalLocationNameCount
    case 3: {                               // LoadLocationNameList(u32 index, C buffer) -> count
        IpcBuffer b = ipc_out_buf(rq, 0);
        if (b.size >= 0x24) memcpy(ipc_guest(b.addr, 0x24), "UTC", 4);
        ipc_out_u32(rs, b.size >= 0x24 ? 1 : 0);
        return;
    }
    case 4: {                               // LoadTimeZoneRule(LocationName, B buffer 0x4000): UTC, no transitions
        IpcBuffer b = ipc_out_buf(rq, 0);
        if (b.size) memset(ipc_guest(b.addr, b.size), 0, b.size);
        return;
    }
    case 5: {                               // GetTimeZoneRuleVersion
        char v[0x10] = "2023c";
        ipc_out(rs, v, sizeof v);
        return;
    }
    case 100: case 101: {                   // ToCalendarTime(WithMyRule)(u64 posix) -> CalendarTime + additional info
        uint8_t out[0x20];
        calendar((int64_t)ipc_u64(rq, 0), out);
        ipc_out(rs, out, sizeof out);
        return;
    }
    case 201: case 202: {                   // ToPosixTime(WithMyRule)(CalendarTime, C buffer of s64) -> count
        const uint8_t *ct = ipc_arg(rq, 0, 8);
        struct tm tm = {0};
        uint16_t year;
        memcpy(&year, ct, 2);
        tm.tm_year = year - 1900;
        tm.tm_mon = ct[2] - 1;
        tm.tm_mday = ct[3];
        tm.tm_hour = ct[4];
        tm.tm_min = ct[5];
        tm.tm_sec = ct[6];
        int64_t t = (int64_t)timegm(&tm);
        IpcBuffer b = ipc_out_buf(rq, 0);
        if (b.size >= 8) memcpy(ipc_guest(b.addr, 8), &t, 8);
        ipc_out_u32(rs, b.size >= 8 ? 1 : 0);
        return;
    }
    default: ipc_unimplemented(o, rq, rs);
    }
}

static uint32_t ev_time_net;
static void time_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    time_init();
    switch (rq->cmd) {
    case 0: ipc_out_object(rs, obj("time>ISystemClock(user)", time_system_clock)); return;
    case 1: ipc_out_object(rs, obj("time>ISystemClock(network)", time_system_clock)); return;
    case 2: ipc_out_object(rs, obj("time>ISteadyClock", time_steady_clock)); return;
    case 3: ipc_out_object(rs, obj("time>ITimeZoneService", time_zone)); return;
    case 4: ipc_out_object(rs, obj("time>ISystemClock(local)", time_system_clock)); return;
    case 5: ipc_out_object(rs, obj("time>ISystemClock(ephemeral)", time_system_clock)); return;
    case 20: ipc_out_copy(rs, kern_shmem_new(&g_time_shm)); return;   // GetSharedMemoryNativeHandle
    case 30: ipc_out_copy(rs, kern_event_readable(event_w(&ev_time_net, 0))); return;
    case 100: ipc_out_u32(rs, 0); return;   // IsStandardUserSystemClockAutomaticCorrectionEnabled
    case 300: ipc_out_u64(rs, (uint64_t)g_time_offset); return;   // CalculateMonotonicSystemClockBaseTimePoint
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- set, set:sys
// In the order of the system's language numbers. The first commands knew 15; the ones with a 2 return them all.
static const char *const languages[] = {"ja", "en-US", "fr", "de", "it", "es", "zh-CN", "ko", "nl", "pt", "ru", "zh-TW",
                                        "en-GB", "fr-CA", "es-419", "zh-Hans", "zh-Hant", "pt-BR"};
enum { LANGUAGES = sizeof languages / sizeof *languages, OLD_LANGUAGES = 15 };

static void set_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: ipc_out_u64(rs, svc_language_code(LANGUAGE)); return;   // GetLanguageCode
    case 1: case 5: {                                 // GetAvailableLanguageCodes(2)(C/B buffer) -> count
        IpcBuffer b = ipc_out_buf(rq, 0);
        uint32_t n = rq->cmd == 1 ? OLD_LANGUAGES : LANGUAGES;
        if (n > b.size / 8) n = (uint32_t)(b.size / 8);
        uint64_t *out = n ? ipc_guest(b.addr, n * 8) : NULL;
        for (uint32_t i = 0; i < n; i++) out[i] = svc_language_code(languages[i]);
        ipc_out_u32(rs, n);
        return;
    }
    case 2: {                                         // MakeLanguageCode(u32 language)
        uint32_t i = ipc_u32(rq, 0);
        if (i < LANGUAGES) ipc_out_u64(rs, svc_language_code(languages[i]));
        else rs->result = SET_BAD_LANGUAGE;
        return;
    }
    case 3: ipc_out_u32(rs, OLD_LANGUAGES); return;   // GetAvailableLanguageCodeCount
    case 4: ipc_out_u32(rs, REGION); return;          // GetRegionCode
    case 6: ipc_out_u32(rs, LANGUAGES); return;       // GetAvailableLanguageCodeCount2
    case 8: ipc_out_u32(rs, 0); return;               // GetQuestFlag
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void set_sys_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 3: case 4: {   // GetFirmwareVersion(2)(C buffer 0x100)
        IpcBuffer b = ipc_out_buf(rq, 0);
        if (b.size >= 0x100) {
            uint8_t *v = ipc_guest(b.addr, 0x100);
            memset(v, 0, 0x100);
            v[0] = 18, v[1] = 0, v[2] = 0;   // 18.0.0
            strcpy((char *)v + 0x68, "18.0.0");
            strcpy((char *)v + 0x80, "18.0.0-1.0");
        }
        return;
    }
    case 23: ipc_out_u32(rs, 0); return;   // GetColorSetId
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- acc:u0
static void acc_profile(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: case 1: {   // Get(B UserData 0x80) / GetBase -> ProfileBase {uid, u64 timestamp, nickname[0x21]}
        uint8_t base[0x38] = {0};
        memcpy(base, rt_user_id, 16);
        strcpy((char *)base + 0x18, "Player");
        ipc_out(rs, base, sizeof base);
        if (rq->cmd == 0) {
            IpcBuffer b = ipc_out_buf(rq, 0);
            if (b.size) memset(ipc_guest(b.addr, b.size), 0, b.size);
        }
        return;
    }
    case 10: ipc_out_u32(rs, 0); return;   // GetImageSize
    case 11: ipc_out_u32(rs, 0); return;   // LoadImage
    default: ipc_unimplemented(o, rq, rs);
    }
}

// What needs the network: it has failed when it is asked for.
static uint32_t ev_acc_async;
static void acc_async(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: ipc_out_copy(rs, kern_event_readable(event_w(&ev_acc_async, 1))); return;   // GetSystemEvent
    case 1: return;                                   // Cancel
    case 2: ipc_out_u32(rs, 1); return;               // HasDone
    case 3: rs->result = ACC_NO_INTERNET; return;     // GetResult
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void acc_manager(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: return;                                   // CheckAvailability
    case 1: ipc_out_u64(rs, rt_user_id[0]); return;      // GetAccountId
    case 2: case 170: ipc_out_object(rs, obj("acc>IAsyncContext", acc_async)); return;   // EnsureIdTokenCacheAsync,
                                                      // EnsureIdTokenCacheForOnlinePlayAsync
    case 3: rs->result = ACC_NO_INTERNET; return;     // LoadIdTokenCache: none was ever fetched
    case 130: {   // GetNintendoAccountUserResourceCacheForApplication(C user base, B work buffer) -> u64 account ID
        // Nothing was ever fetched about the account, so every field of it is empty.
        if (rq->nc && rq->c[0].size) memset(ipc_guest(rq->c[0].addr, rq->c[0].size), 0, rq->c[0].size);
        if (rq->nb && rq->b[0].size) memset(ipc_guest(rq->b[0].addr, rq->b[0].size), 0, rq->b[0].size);
        ipc_out_u64(rs, rt_user_id[0]);
        return;
    }
    case 160: return;                                 // StoreOpenContext
    default: ipc_unimplemented(o, rq, rs);
    }
}

static void acc_service(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) {
    switch (rq->cmd) {
    case 0: ipc_out_u32(rs, 1); return;   // GetUserCount
    case 1: ipc_out_u32(rs, 1); return;   // GetUserExistence (recorded 1)
    case 2: case 3: {                     // ListAllUsers / ListOpenUsers (C buffer of uids)
        IpcBuffer b = ipc_out_buf(rq, 0);
        if (b.size >= 16) {
            memset(ipc_guest(b.addr, b.size), 0, b.size);
            memcpy(ipc_guest(b.addr, 16), rt_user_id, 16);
        }
        return;
    }
    case 4: case 51: ipc_out(rs, rt_user_id, 16); return;   // GetLastOpenedUser, TrySelectUserWithoutInteraction
    case 5: ipc_out_object(rs, obj("acc>IProfile", acc_profile)); return;
    case 50: ipc_out_u32(rs, 0); return;  // IsUserRegistrationRequestPermitted
    case 100: case 140: case 160: return; // InitializeApplicationInfo(V0/V2) (recorded ok)
    case 110: case 111: return;           // StoreSaveDataThumbnail, ClearSaveDataThumbnail
    case 102: case 103:                   // AuthenticateApplicationAsync, CheckNetworkServiceAvailabilityAsync
        ipc_out_object(rs, obj("acc>IAsyncContext", acc_async));
        return;
    case 101: case 130:                   // GetBaasAccountManagerForApplication(uid), LoadOpenContext(uid)
        ipc_out_object(rs, obj("acc>IManagerForApplication", acc_manager));
        return;
    case 131: case 141: {                 // ListOpenContextStoredUsers, ListQualifiedUsers (C buffer)
        IpcBuffer b = ipc_out_buf(rq, 0);
        if (b.size >= 16) {
            memset(ipc_guest(b.addr, b.size), 0, b.size);
            memcpy(ipc_guest(b.addr, 16), rt_user_id, 16);
        }
        return;
    }
    case 150: ipc_out_u32(rs, 0); return; // IsUserAccountSwitchLocked (recorded 0)
    default: ipc_unimplemented(o, rq, rs);
    }
}

// ---------------------------------------------------------------- sm: name table

void services_init(void) {
    void services_more_init(void);
    void ipc_selftest(const char *vectors);
    plat_mutex_init(&g_am_lock);
    am_push(15);   // FocusStateChanged: the first message the recorded ReceiveMessage returned
    time_init();
    void fs_init(void);
    fs_init();              // fs.c: last session's temporary storage
    am_restart_read();
    services_more_init();   // hid, vi, audio (services_hid.c)
    const char *t = plat_getenv("FF_IPC_SELFTEST");   // replay the recorded startup IPC and exit (test_ipc_conformance.c)
    if (t && *t) ipc_selftest(t);
}

IpcObject *services_open(const char *name) {
    static const struct { const char *name; IpcHandler h; } table[] = {
        {"lm", lm_service}, {"apm", apm_service}, {"apm:am", apm_service}, {"apm:sys", apm_service},
        {"appletOE", am_service}, {"aoc:u", aoc_service}, {"ectx:aw", ectx_service}, {"pctl", pctl_service},
        {"pctl:s", pctl_service}, {"pctl:a", pctl_service}, {"pctl:r", pctl_service}, {"time:u", time_service},
        {"time:a", time_service}, {"time:s", time_service}, {"set", set_service}, {"set:sys", set_sys_service},
        {"acc:u0", acc_service},
    };
    for (unsigned i = 0; i < sizeof table / sizeof *table; i++)
        if (!strcmp(table[i].name, name)) return ipc_object_new(table[i].name, table[i].h, NULL, NULL);
    if (!strcmp(name, "fsp-srv")) return fs_open_service();
    IpcObject *(*const others[])(const char *) = {services_open_net, services_open_font, services_open_online,
                                                  services_open_device, services_open_more};
    for (unsigned i = 0; i < sizeof others / sizeof *others; i++) {
        IpcObject *o = others[i](name);
        if (o) return o;
    }
    return NULL;
}
