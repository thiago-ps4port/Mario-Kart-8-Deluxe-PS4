# The runtime

The lifted program (every module of its ExeFS) runs on real host threads; the runtime answers its SVCs and IPC the way
Horizon does. OS code is only in `platform_linux.c`, `platform_ps4.c` and the `*_ps4.c` sinks, behind `platform.h` and
`services_host.h`. Attribution is at the top of each file. How a program starts, the project file and the build
folder: `docs/DESIGN.md`.

What belongs to one program is not in this code. It comes from

- the project, as `NX_` macros (`profile.h` includes the generated `nx_profile.h` and has a default for each);
- `main.npdm` in the ExeFS: program ID, main thread, cores and priorities, system resource;
- `control.nacp`, looked for in `<exefs>/../control/`, then in `<exefs>/`, or in `--control DIR`: display version, save
  sizes, add-on content base.

A value the project gives goes over the file's.

## Running

    nx_live [--images DIR] [--exefs DIR] [--control DIR] [--romfs DIR] [--romfs-root DIR] [--save DIR] [--seconds S]

`--romfs` is the folder of `romfs_index.bin`, `--romfs-root` the extracted tree. The defaults are the project's. On the
PS4 the options come from `args.txt` in the user folder.

| Exit code | |
|---|---|
| 0 | the program ended, or `--seconds` are over |
| 1 | a fatal error (the last lines of the log say which) |
| 3 | the program asked for NVN and this build has no graphics |
| 71 | a crash (`FATAL: signal ..`) |

Environment (on the PS4 `env.txt` in the user folder). The sources use the older `FF_` in place of `NX2J_`; both work.
Where both are set, `NX2J_` goes first, in `env.txt` the upper line:

| Name | |
|---|---|
| `NX2J_LOG=<file>` | a copy of the log |
| `NX2J_OPEN_FILES=128` | files the runtime may have open at once on Linux, fewer than on the PS4 (about 250); 0 leaves the PC's limit |
| `NX2J_DISK=<ms>,<MiB/s>[,<open ms>]` | on Linux, files take as long as on a console's hard disk (`disk_model.h`): `14,100,14` for a game of many files |
| `NX2J_ROMFS_ORDER=<file>` | the list of reads to follow and to write, instead of `romfs_order.bin` beside the save folder; 0: write none |
| `NX2J_ROMFS_PACK=<folder>` | the RomFS as `nx2j pack` puts it together, in place of the tree; without it, one beside `romfs_index.bin` as in a package |
| `NX2J_TRACE=svc,ipc,fs,thread,mem` or `all` | more of it |
| `NX2J_IPC_LENIENT=1` | unknown IPC commands succeed instead of stopping the run |
| `NX2J_NVN=null`, `park`, `lifted` | what `nvnBootstrapLoader` does without graphics: return NULL, hold the caller while the others go on, run the SDK's own |
| `NX2J_NVN=vulkan`, `nullgpu` | the graphics build: on a Vulkan driver, or with no GPU |
| `NX2J_AUDIO=wav`, `NX2J_AUDIO_DIR` | each audout stream and the audio renderer's sound as WAV files (default folder: the user folder); else silent |
| `NX2J_PAD=none` | no controller |
| `NX2J_PAD_LAYOUT=cross`, `circle` | which button confirms (A), instead of the console's setting; on Linux only the button pictures and the quick menu's hints follow it |
| `NX2J_BUTTONS=<file>` | another `buttons.bin` (`buttons.c`) |
| `NX2J_FONTS=<folder>` | the player's own shared fonts (`services_font.c`), instead of `fonts/` in the user folder |
| `NX2J_INPUT_SCRIPT` | scripted presses (`services_host.c`) |
| `NX2J_MOVIE_HOST=0` | leaves `movie::Decoder` to the program's library |
| `NX2J_<KEY>` | a player's setting (`settings.h`), over the settings file |

## Save data

`<save>/save<type>/` holds one save: 1 account, 3 device, 4 temporary, 5 cache. What a save's attributes name beyond
the program's and the user's own is added to the folder's name: `_<program ID>`, `_u<user>`, `_s<system save ID>`,
`_r<rank>`, `_i<index>`. Temporary storage is removed at the start.

Files are written at once and Commit does nothing. Free space is the size `control.nacp` gives, less the files there;
see the limits in `docs/DESIGN.md`.

## Service conformance test

Replays the recorded start-up exchanges of hid, vi with its binder parcels, audren and audout through the handlers, then
checks the HID sampling, audout's real-time buffer release, the vsync rate and an audio renderer:

    python3 runtime/make_ipc_vectors.py <recording>/init_layout.h conformance.bin
    NX2J_IPC_SELFTEST=conformance.bin nx_live

## The audio renderer

`tests/test_audio.py` builds it alone and drives it through its wire format, on voices made there. `tests/test_audio.py
bench` prints what a frame costs. A frame is 5 ms. 64 ADPCM voices, resampled and mixed into 24 buffers each, take about
0.1 ms of it on a desktop processor and, counted for the PS4's Jaguar with llvm-mca, about 0.4 ms without cache misses.

- Its frames follow the audio device where that has a clock (the PS4), else a timer.
- A voice whose memory cannot be read is silent and goes on; the log says so once, and how often when it closes.
- A wave buffer too small for its samples is refused, as on the console: it is never played nor given back.
- Not there: rendering on the program's own call (command 11 stops with its name), details in performance frames, voices
  dropped for lack of time.

## Files

| File | Role |
|---|---|
| `main.c` | options, logging, fatal errors, crash report, progress monitor |
| `boot.c` | module list, the two ways to start a program, `nnMain` and `nvnBootstrapLoader` hooks |
| `npdm.c`, `npdm.h` | `main.npdm` and `control.nacp` |
| `profile.h` | the project's values and their defaults |
| `loader.c` | relocated images at their layout bases, build IDs, MOD0 and dynamic section, symbols |
| `ffz.c`, `ffz.h` | FFZ1 reader: LZ4-block-compressed images and `game_full.so` (`tools/ffz_pack.py`), decoded on several threads |
| `memory.c` | guest address map, heap, MapMemory stacks, alias region, QueryMemory, dynamic maps |
| `kernel.c` | threads (one host thread each), locks, condition variables, address arbiter, events, handles |
| `svc.c` | SVC entry, GetInfo, shared memory, Break, OutputDebugString, ticks |
| `ipc.c`, `ipc.h` | HIPC, CMIF and TIPC framing, domains, control requests, `sm:` |
| `services.c`, `services.h` | lm, apm, appletOE, aoc:u, ectx:aw, pctl, time:u, set, set:sys, acc:u0; which file opens which service |
| `services_applet.c` | the library applets of appletOE, which end at once, their storages, the launch parameters |
| `services_font.c` | pl:u: the six shared fonts, from the player's files or Lato |
| `services_net.c` | nifm:u, bsd, sfdnsres, nsd:u: a console that is not connected |
| `services_online.c` | prepo:u, bcat:u, friend:u, ntc: nothing sent, nothing delivered, no friends |
| `services_device.c` | nfp:user (an amiibo reader that finds nothing), mii:u, mii:e, caps:u, caps:su, csrng |
| `services_hid.c` | hid: one controller (Pro Controller, Joy-Con pair or Handheld, as the program accepts), a 5 ms sampling thread that writes the shared memory; ssl:s |
| `services_vi.c` | vi: displays, layers, the binder driver with an Android BufferQueue per layer, a 60 Hz vsync thread |
| `services_audio.c` | audout:u (real-time 48 kHz streams), audren:u (updates, voices, the render thread, performance frames), IAudioDevice |
| `audio_mixer.c`, `audio_render.h` | a frame of the audio renderer: voices, splitters, submixes, effects, sinks |
| `audio_source.c` | the voices' PCM and DSP-ADPCM data, wave buffers and loops, the resampler |
| `audio_effects.c`, `audio_reverb.c`, `audio_effects.h` | delay, reverb, 3D reverb, limiter, compressor |
| `services_nv.c` | nvdrv with no GPU behind it |
| `services_host.c`, `services_host.h` | host sinks: pad input, audio output, frame presenter; weak defaults a platform overrides |
| `fs.c` | fsp-srv: the RomFS from its index and the extracted tree, at most 32 of its files open; save data in host folders. For one big file, a block cache |
| `fs_ahead.c`, `fs_ahead.h` | reading the RomFS ahead by the order of earlier sessions, and its log line `files:` every 10 s |
| `fs_keep.c`, `fs_keep.h` | a file of the package kept in memory: the shader pack |
| `movie.c` | `movie::Decoder` for H.264, VP8 and VP9 on the host, with libavcodec |
| `settings.c`, `ff_cfg.c`, `quickmenu.c` | the player's settings, switches by key, the in-game menu |
| `pad_shortcut.c` | buttons pressed together that are the toolkit's (frame capture, quick menu), kept from the game |
| `hle_ctl.c`, `hle_abi.h` | switches the lifted library's native sites (`library/hle`) |
| `dispatch.c`, `hostfn.c`, `cpu.h`, `simd*.h` | indirect-branch table, host functions with guest addresses, CPU state |
| `diag/` | frame capture, CPU profile, thread reports, freeze watchdog |
| `gfx/` | the graphics layer: the host NVN front end and its Vulkan back end |
| `test_ipc_conformance.c`, `make_ipc_vectors.py` | the conformance test above |
