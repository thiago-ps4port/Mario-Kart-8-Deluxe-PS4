// Host sinks behind the services: what the game's controllers, sound and frames connect to on the host. The services
// (players.c, services_audio.c, services_vi.c) call these; services_host.c has portable defaults (one docked
// Pro Controller with nothing pressed, a null or WAV audio sink, no display). A platform port overrides any of them
// by defining the same function (the defaults are weak symbols): the PS4 build gives scePad input and sceAudioOut
// output, the gfx layer a presenter. Every function may be called from any host or guest thread.
#pragma once
#include <stddef.h>
#include <stdint.h>

// ---- input. Button bits are Horizon's HidNpadButton (A=bit0 ... Down=bit15, StickL/R directions bits 16-23).
enum {
    PAD_A = 1u << 0, PAD_B = 1u << 1, PAD_X = 1u << 2, PAD_Y = 1u << 3, PAD_STICK_L = 1u << 4, PAD_STICK_R = 1u << 5,
    PAD_L = 1u << 6, PAD_R = 1u << 7, PAD_ZL = 1u << 8, PAD_ZR = 1u << 9, PAD_PLUS = 1u << 10, PAD_MINUS = 1u << 11,
    PAD_LEFT = 1u << 12, PAD_UP = 1u << 13, PAD_RIGHT = 1u << 14, PAD_DOWN = 1u << 15,
};
// Host-only bits above the npad's (services_hid.c passes only the low 16 to the game): the quick menu's own controls
// (quickmenu.c), pressed by FF_INPUT_SCRIPT's MENU, MENU_UP, ... names.
#define PAD_MENU_TOGGLE (1ull << 40)
#define PAD_MENU_UP (1ull << 41)
#define PAD_MENU_DOWN (1ull << 42)
#define PAD_MENU_LEFT (1ull << 43)
#define PAD_MENU_RIGHT (1ull << 44)
#define PAD_MENU_OK (1ull << 45)
#define PAD_MENU_BACK (1ull << 46)
#define PAD_MENU_L1 (1ull << 47)   // previous tab
#define PAD_MENU_R1 (1ull << 48)   // next tab
#define PAD_MENU_ALL (0x1ffull << 40)
typedef struct {
    int connected;            // 0: the npad reads as disconnected
    int there;                // somebody can play with it: the first one also reads as connected while it is away
    uint64_t buttons;         // PAD_* bits
    int32_t lx, ly, rx, ry;   // sticks, -32767..32767 (up and right positive)
    int moves;                // it has motion sensors, and they say:
    float acc[3], gyro[3];    // (axes and units: motion.h)
} HostPad;
// The state of controller `index` (0 to 3) now; the first belongs to the user who started the program. Called from the
// hid sampling thread every tick (players.c, which decides who is which player).
void host_input_pad(int index, HostPad *out);
void host_input_who(int index, char *name, size_t n);   // the user it belongs to, "" when that is not known (any thread)
// Scripted input (services_host.c, every platform): adds the presses FF_INPUT_SCRIPT holds now to controller `index`.
// The hid sampling thread calls it after host_input_pad. FF_INPUT_SCRIPT is either the script itself or a file
// ("@path", or a path that exists), which is read again when its size changes: a test can go on by what it sees.
// Entries are separated by ',', ';' or newlines; '#' starts a comment:
//   <t>:<buttons>[:<hold>]                    press at t seconds after process start, for hold s (default 0.15)
//   <t>-<end>/<period>:<buttons>[:<hold>]     press every period s from t to end
// buttons: names joined by '+': A B X Y L R ZL ZR PLUS(START) MINUS(SELECT) UP DOWN LEFT RIGHT LS RS (stick clicks),
// LUP LDOWN LLEFT LRIGHT RUP RDOWN RLEFT RRIGHT (full stick deflection), and the quick menu's own MENU (open / close)
// MENU_UP MENU_DOWN MENU_LEFT MENU_RIGHT MENU_OK MENU_BACK MENU_L1 MENU_R1 (rt/quickmenu.c; the game never sees them).
// SHAKE, TURNL, TURNR: the controller is shaken up and down, or turned left or right on the table by 45 degrees a second,
// for as long as the entry holds.
// P2, P3 or P4 among the names: the entry is for that controller (FF_PADS=n: the PC has so many, by default one), and
// OFF: it is away for as long as the entry holds.
// Example: "50:A:0.2,60-120/4:A,70:DOWN,80:MENU,81:MENU_DOWN,90:P2+LUP:2,95:P2+OFF:5".
void host_input_script(int index, HostPad *pad);
// Which DS4 button is A (the quick menu's hints): 1 Circle, 0 Cross, -1 no DS4 (the weak default: Switch names).
int host_input_confirm_is_circle(void);

// ---- audio. Interleaved signed 16-bit PCM at `rate` Hz with `channels` channels (2 or 6).
typedef struct HostAudio HostAudio;
HostAudio *host_audio_open(const char *who, uint32_t rate, uint32_t channels);   // NULL: nothing to play to
void host_audio_write(HostAudio *a, const int16_t *pcm, uint32_t frames);         // a frame = `channels` samples
void host_audio_close(HostAudio *a);
// For a writer that makes its sound when the device wants it: 0 when the next `frames` are due, else nanoseconds to
// wait; -1: no device whose clock could say, the writer keeps time itself.
int64_t host_audio_pace(HostAudio *a, uint32_t frames);
void host_audio_thread(void);   // the calling thread makes sound: it goes before the game's threads
void host_audio_feeder(void);   // the calling guest thread feeds what makes sound: it goes before the others
// What became of a stream's sound since the last call, in frames. 0: it goes to no device.
typedef struct {
    uint32_t low, queue;        // that waited when the device took some: the fewest, and as many as are aimed at
    uint32_t holes, longest;    // times the device got silence within the sound, and the longest one
    uint64_t silent, dropped;   // all of that silence; what was thrown away for coming too early
} HostAudioStats;
int host_audio_stats(HostAudio *a, HostAudioStats *s);
uint32_t host_audio_queued(HostAudio *a);   // frames written that are not heard yet, a few ms more or less; 0: no device

// ---- display. A frame the game queued to its layer; buffer is the GraphicBuffer the game registered for the slot
// (SetPreallocatedBuffer), nvmap_handle and offset locate its pixels in nvdrv's memory (services_nv.c).
typedef struct {
    uint32_t slot, width, height, stride, format;
    uint32_t nvmap_handle;
    uint32_t fence_count;                  // NvMultiFence the GPU signals when the frame is rendered
    struct { uint32_t id, value; } fences[4];
    uint64_t frame;                        // 1, 2, ... per layer
    const uint8_t *graphic_buffer;         // 0x16c bytes, Android GraphicBuffer as flattened by the SDK
} HostFrame;
// Called from the vsync thread when a queued frame reaches the screen. The buffer goes back to the game at the next
// vsync, so the presenter must have read (or copied) it by then.
void host_present(const HostFrame *f);
// The last picture once more, with what the runtime draws over it now: for a screen of the runtime's own while the
// program waits for its end and shows nothing (players.c). Nothing while the program shows pictures itself.
void host_present_again(void);
