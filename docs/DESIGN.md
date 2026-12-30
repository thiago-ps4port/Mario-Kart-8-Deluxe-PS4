# NX2Jaguar: design

NX2Jaguar turns a Switch program you own into a native PS4 app. It translates the program's ARM64 code to C ahead of
time, compiles it for the PS4's Jaguar CPU, and links it with a runtime that stands in for the Switch's system. It does
for Switch games on the PS4 what ReXGlue does for Xbox 360 games: one shared toolkit, and a small project per game.

This page is the contract between the parts. Change it first when a contract has to change.

## Rules

1. **No game in the shared code.** Nothing under `nx2jaguar/`, `lifter/`, `runtime/`, `library/`, `ps4/`, `shaders/`,
   `tools/` or `engines/` may name a game, its IDs, its paths, its shader keys or its addresses. `tests/no_game_names.py`
   checks that.
2. **A new game never edits the shared code.** It has a folder with a `game.toml` and, if needed, its own fix files.
3. **Say what is missing.** Anything the runtime doesn't support stops with a clear message or is counted and logged.
   Nothing is skipped silently.
4. **No game data in this repository.** No code, assets, shaders or keys, and nothing made from them.

## Folders

| Folder | Holds | Came from ([FF-Resonance-PS4](https://github.com/iHaiDeeZ/FF-Resonance-PS4)) |
|---|---|---|
| `nx2j`, `nx2jaguar/` | the command line tool (Python 3.11+ with `numpy` and `lz4`; `buttons/` with Pillow) | new, `port/romfs.py` |
| `lifter/` | ARM64 to C: `gen.py`, `nso.py`, `layout.py`, ... | TotK Recomp `recomp/` at a08476d1 |
| `runtime/` | the live runtime in C, with `gfx/` and `diag/` | `port/live/rt/` |
| `library/` | what is linked into `game_full.so`: entry, prelude, native routines | `port/live/full/` |
| `ps4/` | the PS4 app: CMake, glue, driver patch, loader | `port/live/ps4/`, `port/live/elf_loader.*` |
| `shaders/` | the shader translator, pack, pipeline and driver cache tools | `tools/` |
| `tools/` | helpers the command line tool calls, and diagnostics | `tools/` |
| `engines/nintendoware/` | what is known about games made with NintendoWare and agl | new |
| `games/mario-kart-8-deluxe/` | Mario Kart 8 Deluxe's project: `game.toml` and what its shaders need (a starting point) | - |
| `assets/` | films for `[boot] intro`; git ignores them | not in the repository |
| `docs/`, `tests/` | | |

## A project

A project is a folder with `game.toml`. Every path in it is relative to that folder (absolute paths work too). A
`game.local.toml` beside it, which git ignores, is merged over it, key by key: that is where a path on your own PC goes.

```toml
[game]
id = "hello"                 # a-z 0-9 -, names build folders
name = "Hello NX"            # shown to people
short = "HELLO"              # A-Z 0-9, up to 8: log tag, package name
about = "Switch version"     # the quick menu's About line
program_id = ""              # 16 hex digits; empty: from main.npdm
display_version = ""         # empty: from control.nacp, else "1.0.0"
engine = "none"              # none | nintendoware
device_id = ""               # 32 hex digits; empty: made from the program ID

[paths]
exefs = "exefs"              # the NSO files and main.npdm (npdm optional in entry mode)
romfs = "romfs"              # the extracted RomFS; empty or a missing folder: an empty one
control = "control"          # control.nacp and the icon; optional
build = "build"              # everything NX2Jaguar writes
# Optional, for trees that already exist. Defaults are below "Build folder".
# lifted, images, host_objects, library_ps4, library_host, romfs_index, romfs_order, romfs_pack, shader_pack, pipelines,
# ahead, driver_cache

[modules]                    # module = build ID. Checked before every lift.

[lift]
entries = {}                 # module = [offsets]: more function starts
words = {}                   # module = {offset = [old word, new word]}: instructions replaced before the lift
callee_saved_trust = false
allow_missing = []           # strong imports that may stay 0
fpcr = "any"                 # any | default: the floating-point modes the program may set
native = ""                  # a C file of this project with native versions of its functions (library/README.md)
jobs = 8

[boot]
mode = "auto"                # auto | nnsdk | entry
entry = 0                    # offset in the first module, entry mode
main_priority = 44           # these three only without main.npdm
main_core = 0
cores = "free"               # free | turns: the threads of one guest core run one at a time, the most urgent first
main_stack = 0x100000
intro = ""                   # a film of tools/make_film.py that plays while the program is loaded
fixes = ""                   # a C file of this project with repairs of the program's own code ("A game's own fixes")

[memory]
pool = 0xCD500000
system_resource = "npdm"     # "npdm" or a size

[save]
size = "nacp"                # "nacp" or a size (0x4000000 without a nacp)
journal = "nacp"

[video]
default = "docked"           # docked | handheld: the setting render_mode's default

[sound]
late_pause = {}              # module = [function, reason]: offsets of what pauses the sound while the picture is late

[files]
stream = ""                  # end of the RomFS path whose reads announce coming shaders
ahead_mib = 256              # memory for reading ahead; 0: a cache of cache_mib instead
cache_mib = 64
read_ahead = false

[services]
absent = []                  # services the game may ask for and not get
preselected_user = true      # tell the game its user, if control.nacp wants one chosen before the start

[ue]                         # only for games made with Unreal Engine
handheld_profile = ""        # -DeviceProfile= in handheld mode; empty: nothing added

[gfx]
enabled = true
fixes = ""                   # a C file of this project, compiled into the renderer (see "Graphics fixes")
new_pipelines = "wait"       # wait | effects | objects: the setting gfx_pipeline_skip's default
geometry = "report"          # report | layer (the target layer comes from the instance index)
clear_volumes_mib = 0        # storage volumes of this size and up start cleared; 0: never
framegen_velocity = "none"   # none | ue
c2_layout = [0x20, 0x120, 0x168, 0x568]   # combined, image, texture, sampler handle bases in c[2]
nvn_version = "auto"         # the NVN driver the runtime stands for: the sdk's own, or "major.minor"
shaders_in_memory = false    # keep the shader pack in memory: it is read once, from the start on
strict = false               # stop at the first gap instead of logging it

[shaders]
identity = "auto"            # auto: from the translator's sources; or 64 hex digits
fixes = ""                   # JSON list of shader fixes for the pack
env = {}

[ps4]
title_id = "HELO00001"       # 4 letters, 5 digits; yours, not another app's
title = ""                   # empty: game.name
label = ""                   # content label, A-Z 0-9, up to 16; empty: <short>NX2J
package = ""                 # package file name; empty: <short>
version = "00.01"
icon = ""                    # 512x512 PNG without alpha; empty: from control/, else the sample's
data = "beside"              # beside | package: all of the game is in the package
game_dir = ""                # empty: /data/<title_id>/game
user_dir = ""                # empty: /data/<title_id>
library_in_package = "auto"  # auto (below 64 MiB) | true | false
neo = false
require = ["shader_pack"]    # gfx packages stop without these; other missing files get one line
env = {}                     # more lines for the package's env.txt

[menu]
small = ""                   # small line above the title
title = ""                   # empty: game.name in capitals
emblem = "none"              # none | crystal

[settings]                   # other defaults for the player's settings (settings.c keys)
```

Unknown sections or keys are errors, with the nearest known name.

## Build folder

`<paths.build>/`:

| Path | Made by | Key that replaces it |
|---|---|---|
| `gen/nx_profile.h`, `gen/nx_env.sh`, `gen/project.json` | every command | - |
| `nx2j-project.json` (whose folder this is), `.gitignore` (everything) | every command | - |
| `lifted/` (`layout.h`, `layout.json`, `lift.json`, `<mod>/`, `unknown.txt`: the instructions the lifter does not know) | `nx2j lift` | `lifted` |
| `images/<mod>`, `images/images.json` | `nx2j images` | `images` |
| `romfs/romfs_index.bin` | `nx2j images` | `romfs_index` |
| `romfs/romfs_order.bin` | `nx2j order` | `romfs_order` |
| `romfs/pack/` | `nx2j pack`, also `package` with `ps4.data = "package"` | `romfs_pack` |
| `library/<ps4 or host>/game_full.so`, `library/hle/` | `nx2j library` | `library_ps4`, `library_host` |
| `host/obj/<mod>/*.o` | `nx2j host` (lifted code for Linux) | `host_objects` |
| `host/rt/`, `host/gfx/`, `host/nx_live`, `host/nx_live_gfx`, each with a `.json`: the settings, folder and lift it was made from | `nx2j host` | - |
| `host/user/` (`save/`, `settings.ini`, `diag/`, `frames/`) | running on Linux | - |
| `shaders/` (`cache/`, `misses/`, `harvest/`, `shaders.pack`, `pipelines.nxj`, `pipelines.nxa`, `driver-cache*`, histories) | `nx2j shaders ...` | `shader_pack`, `pipelines`, `ahead`, `driver_cache` |
| `buttons/buttons.bin`, `buttons.key` (what it was made from) | `nx2j buttons`, also `run` and `package` | - |
| `ps4/vXX.YY/`, `ps4/upload/` | `nx2j package` | - |

Two projects never share a build folder, and nothing of yours may lie in one: commands replace what has the same name.
They refuse a folder that holds the project, the toolkit or the given `exefs`, `romfs` or `control`, one inside the
RomFS, one with files nx2j did not make, and one whose `nx2j-project.json` names another project. What a replacing key
names is somebody's finished tree: commands read it and refuse to write there (`Project.output()`).

## Commands

Run in Linux or WSL: `./nx2j <command> [--game DIR]` (`nx2j.cmd` does it from Windows). `--game` defaults to the
current folder.

| Command | Does |
|---|---|
| `doctor` | checks the project without building: tools, build IDs, module names, entry, SVCs and services the runtime doesn't have, sizes |
| `lift` | ARM64 to C for every module of the ExeFS |
| `images` | relocated module images, RomFS index |
| `host [--gfx]` | the Linux build |
| `run [--gfx] [--seconds S] [-- runtime options]` | runs the Linux build |
| `library [ps4\|host]` | `game_full.so` |
| `shaders <translator\|misses\|pack\|ahead\|pipelines\|driver-cache\|check\|engine>` | shader work; `pack` with nothing recorded makes a valid empty pack |
| `order [FILE...] [--fresh]` | the list of what the program reads after what, from the sessions on the PC and the console |
| `buttons [--preview FILE.png]` | PlayStation 4 buttons for the game's pictures, from its `buttons.toml` |
| `pack [--check]` | the RomFS as a few large files, for a package with all data in it |
| `package [--variant gfx\|nogfx] [--version XX.YY] [--stage-only]` | the PS4 package and the list of files to copy |
| `profile` | only writes `gen/` |
| `all` | lift, images, host, library, package |

Every command prints what it made and where, and exits with an error if anything failed. `nx2jaguar/project.py` is the
only place that reads `game.toml`; other Python code gets a `Project`, C code gets `nx_profile.h`, shell scripts get
`nx_env.sh`.

### `Project` (nx2jaguar/project.py)

`Project.load(dir)`; `.root` (Path), `.cfg` (merged dict with every default filled in), `.id`, `.path(key)` (absolute
Path for any key of the table above or of `[paths]`, `None` for an absent optional input), `.build` (Path),
`.modules()` (list of `{name, base, size}` from layout.json), `.build_ids()` (`[modules]`), `.write_generated()`.
`TOOLKIT` is this repository's folder.

### `nx_env.sh`

`NX_ROOT` (project), `NX_TOOLKIT`, `NX_BUILD`, `NX_ID`, `NX_SHORT`, `NX_NAME`, `NX_TITLE_ID`, `NX_TITLE`, `NX_LABEL`,
`NX_PACKAGE`, `NX_VERSION`, `NX_ICON`, `NX_NEO`, `NX_GAME_DIR`, `NX_USER_DIR`, `NX_PROGRAM_ID`, `NX_EXEFS`, `NX_ROMFS`,
`NX_LIFTED`, `NX_IMAGES`, `NX_ROMFS_INDEX`, `NX_LIBRARY_PS4`, `NX_LIBRARY_HOST`, `NX_HOST_OBJECTS`, `NX_SHADER_PACK`,
`NX_PIPELINES`, `NX_AHEAD`, `NX_DRIVER_CACHE`, `NX_LIBRARY_IN_PACKAGE` (`auto`, `1`, `0`), `NX_REQUIRE` (space
separated), `NX_PS4_ENV` (lines), `NX_MODULES` (space separated, empty before a lift), `NX_GFX`, `NX_JOBS`,
`NX_GFX_FIXES` (file or empty). All quoted for the shell; an absent file is an empty string.

## The profile header

`runtime/profile.h` includes the generated `nx_profile.h` and gives every macro a default, so the runtime also builds
without one. **C code uses these names and no others:**

| Macro | Type | Default |
|---|---|---|
| `NX_ID`, `NX_NAME`, `NX_SHORT`, `NX_ABOUT` | string | `"nx2jaguar"`, `"NX2Jaguar"`, `"NX2J"`, `"Switch version"` |
| `NX_PROGRAM_ID` | u64, 0: from main.npdm | `0` |
| `NX_DISPLAY_VERSION` | string, empty: from control.nacp | `""` |
| `NX_DEVICE_ID0`, `NX_DEVICE_ID1` | u64, both 0: made from the program ID | `0` |
| `NX_TITLE_ID` | string | `"NXJG00001"` |
| `NX_VERSION` | string (the build may define it on the command line) | `"00.00"` |
| `NX_GAME_DIR`, `NX_USER_DIR` | string, console folders | `/data/<title id>/game` (`/app0` with `ps4.data = "package"`), `/data/<title id>` |
| `NX_OLD_GAME_DIR` | string, only with `ps4.data = "package"`: the folder that a version without the data in it reads | - |
| `NX_HOST_IMAGES`, `NX_HOST_EXEFS`, `NX_HOST_ROMFS_INDEX` (folder), `NX_HOST_ROMFS`, `NX_HOST_USER_DIR`, `NX_HOST_INTRO` | string, Linux defaults (absolute) | relative to `build/` |
| `NX_INTRO` | 1: there is a `[boot] intro`; on the PS4 it is `/app0/intro.film` | 0 |
| `NX_BOOT_MODE` | `NX_BOOT_AUTO` 0, `NX_BOOT_NNSDK` 1, `NX_BOOT_ENTRY` 2 | 0 |
| `NX_CORES` | `[boot] cores`: `free` 0, `turns` 1 | 0 |
| `NX_BOOT_ENTRY_OFFSET`, `NX_MAIN_PRIORITY`, `NX_MAIN_CORE`, `NX_MAIN_STACK` | integers | 0, 44, 0, 0x100000 |
| `NX_POOL_SIZE` | u64 | `0xCD500000` |
| `NX_SYSTEM_RESOURCE` | s64, -1: from main.npdm | -1 |
| `NX_SAVE_SIZE`, `NX_SAVE_JOURNAL` | s64, -1: from control.nacp | -1 |
| `NX_VIDEO_DOCKED` | 0 or 1 | 1 |
| `NX_SOUND_LATE_PAUSE`, `NX_SOUND_LATE_PAUSE_MODULE` | two offsets with a comma between them; string | `0, 0`, `""` |
| `NX_ENGINE_UE` | 0 or 1 | 0 |
| `NX_UE_HANDHELD_PROFILE` | string | `""` |
| `NX_STREAM_FILE` | string | `""` |
| `NX_ROMFS_AHEAD_MIB`, `NX_ROMFS_CACHE_MIB`, `NX_ROMFS_READ_AHEAD` | integers | 256, 64, 0 |
| `NX_ABSENT_SERVICES` | string, `,name,name,` | `","` |
| `NX_PRESELECTED_USER` | 0 or 1 | 1 |
| `NX_SETTING_DEFAULTS` | string, `key=value\n` lines | `""` |
| `NX_GFX_NEW_PIPELINES` | 0 wait, 1 effects, 2 objects | 0 |
| `NX_GFX_GEOMETRY_LAYER` | 0 or 1 | 0 |
| `NX_GFX_CLEAR_VOLUMES_MIB` | integer | 0 |
| `NX_GFX_VELOCITY_UE` | 0 or 1 | 0 |
| `NX_GFX_SHADERS_IN_MEMORY` | 0 or 1 | 0 |
| `NX_GFX_STRICT` | 0 or 1 | 0 |
| `NX_GFX_FIXES` | defined only when the project has a fixes file: its name in quotes, found on the include path | undefined |
| `NX_C2_COMB`, `NX_C2_IMG`, `NX_C2_TEX`, `NX_C2_SAMP` | integers | 0x20, 0x120, 0x168, 0x568 |
| `NX_NVN_MAJOR`, `NX_NVN_MINOR` | integers, the version of the NVN driver in the program's sdk | 55, 15 |
| `NX_MENU_SMALL`, `NX_MENU_TITLE` | string | `""`, `"NX2JAGUAR"` |
| `NX_MENU_EMBLEM` | 0 none, 1 crystal | 0 |

`runtime/` files find `nx_profile.h` and `layout.h` on the include path (`gen/` and `lifted/`).

Environment variables keep their `FF_` names. `plat_getenv("FF_X")` looks for `NX2J_X` first, so both work.
`NX2J_` is the documented prefix.

The tools read four of their own: `NX2J_TOTK` (the TotK Recomp checkout for the shader translator), `NX2J_XLATE` (another
translator), `NX2J_MESA_BUILD` (the PS4 driver's build folder) and `NX2J_FFMPEG` (libavcodec for H.264 and VP9 movies on
Linux).

## Booting

1. Settings, diagnostics, `main.npdm` (program ID, main thread, system resource, kernel capabilities) and
   `control.nacp` (version, save sizes, add-on base), memory, modules, services.
2. Hooks are installed when their symbol exists: `nnMain`, `nvnBootstrapLoader`, `movie::Decoder`. A missing one is one
   log line.
3. **nnsdk mode:** `nn::init::Start` with the loader's callbacks. It exists in two forms, and the first one a module
   exports is called: `_ZN2nn4init5StartEmmPFvvES2_S2_` with three callbacks, else `_ZN2nn4init5StartEmmPFvvES2_` with
   two (no finalizers). `DT_INIT` runs for every module in layout order.
   **entry mode:** `DT_INIT` of every module, then the first module at `entry` with `x0 = 0`, `x1` = the main thread's
   handle.
   **auto:** nnsdk when either symbol is exported, else entry. A program with `nnMain` and neither symbol stops with a
   message instead.
4. The runtime leaves with exit code 0 when the guest calls ExitProcess or `--seconds` are over, 1 on a fatal error, and
   3 at the graphics boundary of a build without graphics.

Module images carry their facts in `images/images.json`; the runtime takes segment bounds from the NSO headers and stops
when neither is there. Symbols are counted from `DT_HASH` or `DT_GNU_HASH`.

### The intro

`runtime/intro.c` plays `[boot] intro` from the first moment there is a log. It needs nothing of the program or the GPU:
libavcodec decodes the film (H.264 High 10, made to be cheap), the CPU makes the screen's picture of it, and on the PS4
`gfx/platform/intro_screen_ps4.c` shows it with VideoOut buffers of its own (12 to 15; the kit's swapchains have 0 to 11).
Loading goes on behind it, on other threads and at a lower priority. The sound is the clock.

What the program sees of it: its first `nvnQueuePresentTexture` returns when the film is over, the first sound that is no
silence waits as long (a renderer that only makes silence runs on, so loading that counts its frames is not held up), and
its controllers have nothing pressed. The film's last picture stays until the program's first flip; then the buffers are
taken back. On Linux there is no screen, and a clock of 60 refreshes a second takes its place (`NX2J_INTRO=1`;
without that a run on Linux leaves the intro out).

A build without `FF_MOVIE_AVCODEC`, a film that is missing or damaged, a decoder, memory or a screen that fails: one line
`intro: ...` in the log, and the program starts as without one.

## Threads

What runs beside each other on the PS4. The runtime ties no thread to a core: the system puts the most urgent ones on the
6 to 7 cores an application has, and threads of one priority do not take turns. Priorities go from 256 (most urgent) to
767; on Linux they are not set. Guest priorities and cores are the kernel's own matter ("Cores and priorities" below).

| Thread | Priority | What it does |
|---|---|---|
| `audio out`, one per port | 300 | hands the console 5 ms of sound at a time; hardly any work |
| `audren` | 320 | mixes a frame of 5 ms; waits up to 100 ms for the program's own effects |
| `intro sound` | 320 | while the intro plays: feeds its port, hardly any work |
| `intro` | 340 | while it plays: writes each picture for the screen, up to three refreshes ahead |
| `intro pictures`, and libavcodec's 2 | 640 | while it plays: read and decode it, up to 16 pictures ahead. Before everything that loads |
| the guest thread that feeds `audren` | 600 | after 200 updates; before the other guest threads, or its effects come late |
| all other guest threads | 700 | with `cores = "turns"` one at a time per guest core |
| `nvn-replay` | 700 | replays submissions, presents; reads the queue ahead for new pipelines |
| `nvn-record` | 700 | writes the Vulkan command buffers |
| `gfx-copy`, 2 | 700 | copies into staging memory; the replay waits for them |
| `shader reads`, 2 (3 more at the start) | 700 | shaders from the pack before a draw needs them; mostly waits for the disk |
| `romfs-ahead` | 700 | reads the program's next files (`ahead_mib`), and stands back while the program or the shader pack reads. Not 740: the program waits for the piece it is at |
| `keeps a file` | 700 | once from the start on, with `shaders_in_memory`: reads the shader pack into memory, 2 MiB at a time. Each part gives way for up to a second while the program or the read-ahead just in front of it wants the disk |
| `upscaler` | 700 | once at the start: makes the pipelines the first picture needs from it |
| `vi vsync`, `hid sampling`, `audout`, `movie N` | 700 | the display's clock, the pad, simple sound, a movie's pictures |
| `cores`, `monitor`, `gfx-monitor`, `perf-stats`, `diag ...` | 700 | wake now and then to look and to log |
| `pipelines`, 2 at the start, then up to 3 | 740 | make pipelines; 700 for as long as a draw waits for the one in work |
| `driver-ahead` | 740 | the driver's own shaders, once at the start |
| `shader misses`, `diag writer` | 740 | write to the disk what a session lacked, and frame captures |

A new thread belongs to 740 (`plat_thread_background`; `plat_thread_priority` for any other) when nothing waits for it,
and must not keep a lock there that a frame needs while it computes or reads.

The GPU gets a frame in parts. While `nvn-replay` records, finished passes go out every 1.5 ms (`gfx_early_submit`, in
microseconds; 0: all at the end), up to 18 times a frame. Passes of a few draws go sooner: they are the effects a frame
ends with, which take the replay no time and the GPU much. The run still ends with a wait for all of it, so whatever the
last part holds is time in which nobody records: the `GPU wait` of the `perf:` line.

## Direct memory

The program's memory, the images and the driver's objects come first. The rest is lent, and goes back in this order as the
largest free block shrinks:

| Who | Takes | Gives back |
|---|---|---|
| a frame capture | 2 blocks of 32 MiB, more while 448 MiB stay free, 1 GiB at most | all of it when it is written |
| the last pictures shown | 70 MiB, when 768 MiB are free | below 512 MiB, or when an allocation fails |
| the RomFS's read-ahead or cache | `ahead_mib` / `cache_mib`, 32 MiB at a time as it fills | below 224 MiB 32 MiB a present, all when an allocation fails; more again from 320 MiB on |
| the shader pack in memory | its size, with `shaders_in_memory`, at the very end, above the RomFS's | all at once, when the RomFS's is gone and it is still not enough; then shaders are read from the disk |
| images not drawn with for a second | | when less than 384 MiB are free, what the RomFS holds counted as free |
| the intro | its film, 24 pictures (150 MiB at 1920x1080) and 32 MiB for the screen, below the RomFS's place at the upper end | the pictures when it is over, the screen's when the program has shown one |
| pipelines made ahead | about 10 KiB of heap each | none are made below 96 MiB. Below 40 MiB of free heap, or past `gfx_pipeline_ahead` of them, none; with a table by files one that was never drawn goes for each that is made |
| the reserve | 24 MiB, when 128 MiB are free | last, to the driver, to staging or to a guest page |

## Limits

What a program can rely on on the console and does not get here:

- **Other stacks, and returns past the caller.** A call in guest code is a call on the host's stack, and `ret` goes back
  to that caller, whatever x30 says. So `longjmp`, thrown C++ exceptions and fibres (`nn::os::SwitchToFiber`, or the
  program's own routine that saves the registers and loads another sp) do not work. Calling a function on another stack
  does, when it returns to where it was called. The run stops with `longjmp and fibres do not work in lifted code` when
  another module calls an exported `longjmp`, `_longjmp`, `siglongjmp` or `SwitchToFiber`, at `br x30` back into a
  function, and when a function the runtime called comes back with another sp. A routine that a module calls within
  itself and that ends in `ret` is not noticed: the caller goes on with the wrong registers and mostly crashes. The
  crash report says so when sp is far outside the thread's stack.
- **Condition flags across a call.** What a called function leaves in NZCV does not reach its caller, as the calling
  convention allows. Only assembly written by hand looks there.
- **Floating-point status.** FPSR reads as 0 and what is written to it is dropped: no exception flag and no saturation
  flag (QC) is ever set.
- **Cores and priorities.** Every guest thread is a host thread. With `[boot] cores = "free"`, threads of one guest core
  run at the same time, and a thread of a higher priority does not hold a lower one back; the priority only decides who
  of those that wait goes first. Code that relies on either instead of a lock has data races there. With `"turns"` one
  thread per core runs, the most urgent first, and the holder of a lock is as urgent as who waits for it. What is left:
  a thread that a more urgent one overtakes goes on until its next system call or NVN function, since nothing can stop
  it inside lifted code. And one that keeps its core while another waits for it goes on without the core after 100 ms in
  a system call or host function, or after a second of computing. The log's `cores:` line counts both.
- **A picture in time.** On the console a cutscene's picture keeps up with its music. Here a pipeline that is made at
  its first use, or a scene that is too much for the PS4, holds the picture up while the music goes on. A program that
  compares the two may pause all its sound until they agree: every lost frame is then a sixtieth of a second of
  silence. `[sound] late_pause` names such a function, and the sound slows down instead. The log's `sound:` line,
  every 10 seconds while something plays, says how often the picture was late and how long voices were paused.
- **Effects of the program's own.** The audio renderer passes sound through rings to a thread of the program and back.
  One that is 5 frames of 5 ms late would find a ring that looks empty, and the last round would be heard twice, so the
  mixer waits for it, up to 100 ms. The `sound:` line counts that too.
- **Paused threads.** A host thread can't be held from outside. One that SetThreadActivity pauses stops at the end of the
  system call it is in or makes next, and the caller waits for that; when none comes for 5 seconds the run stops with a
  message. GetThreadContext gives the registers at that system call; the condition flags in it can be older.
- **Memory permissions and attributes.** What SetMemoryPermission, SetMemoryAttribute and CreateTransferMemory change is
  what QueryMemory reports. The pages themselves stay as they are, so a forbidden access is not caught.
- **Save data.** Files are written to host folders at once. Commit does nothing: what was not committed is still there
  at the next start, where the console drops it. The size in `control.nacp` answers the questions for free and total
  space, but a file that is larger is accepted. ExtendSaveData holds for the running program only. When `control.nacp`
  allows the save data to grow, there is no size, or the files are over it, the answers are a generous 1 GiB of 2 GiB.
- **One program.** A title's other programs do not exist: ExecuteProgram stops the run with a message when it asks for
  one. A program that starts itself again, as some do when the language changes, is started again, with what it left for
  its next start (`am_execute_program` in `runtime/services_applet.c`). On the PS4 the shell does that; if it refuses,
  the program is closed.
- **Library applets.** None of the console's exists. The software keyboard, web pages, the network settings and all others
  end at once as when the player closes them. The error page ends normally and its result is in the log. The user
  selection chooses the one user. The controller screen answers with the controllers that are there (`runtime/players.c`);
  only when the program insists on more does it wait for them, with a screen of the runtime's own.
- **Controllers.** Up to four, each a Pro Controller, a pair of Joy-Con or, for player 1, the console's own; never a
  single Joy-Con. The second and the others are not connected until the program's controller screen asks for so many
  players, and not after it asks for one: many programs let every controller there is move their only figure. So one that
  takes several without that screen has only the first. Alone, player 1 is never reported away. Vibration goes
  nowhere.
- **Motion.** The DualShock 4's accelerometer and gyroscope, turned to the Switch's axes and units; `runtime/motion.c`
  adds the angles and the direction. A pair of Joy-Con is one controller here, so both report the same. The heading has
  no reference and can drift slowly. `motion = "off"` in the settings or the quick menu keeps every controller still.
- **No network.** nifm has no connection, sockets fail with ENETDOWN, names don't resolve, play reports are dropped, and
  whatever asks a server gets the result a console without a connection gives.
- **Shared fonts** are the player's own files or Lato, which has Latin, Greek and Cyrillic letters: no Chinese, Japanese
  or Korean text and no button symbols come from it (`runtime/services_font.c`).
- **Language and region** are American English (`LANGUAGE` and `REGION` in `runtime/services.h`).

## Package and data belong together

`lifted/lift.json` says what was lifted: the build ID and SHA-256 of every module file, and an ID of those and of all
lifted files. `images.json` has the same SHA-256s, `game_full.so` the ID (`nx_lift_id`). `nx2j host`, `library`, `run`
(the images) and `package` compare what they read and name the command to run when a part is of another lift or of
another build than `[modules]`. `run` also refuses an executable made from another `game.toml`, another lift or another
folder. `package` also compares the images with `images.json` and the RomFS with its index. A
finished tree that `[paths]` names is compared as far as it carries these.

The package holds `nx2j.id`: the game's ID, and name, size and SHA-256 of the library and of every module image it was
built for. The console compares the files in the game folder with it at the start and stops with a clear message when
they belong to another game or another build; `FF_DATA_CHECK=0` only warns. `game_full.so` also exports `nx_game_id`.

With `ps4.data = "package"` there is no game folder. `/app0` holds the library and the images compressed, which are
compared with `nx2j.id` in the same way, and the RomFS as `nx2jaguar/pack.py` describes it: every file once, whole and as
it is, in the order in which sessions read them, in parts of 1 GiB. `romfs_pack.bin` says where each begins, and carries
the sum of the `romfs_index.bin` it belongs to. `runtime/fs.c` reads the parts in place of the tree; everything above
(offsets of the image, the list of reads, changed files such as the button pictures, the caches) is the same for both
forms. The read-ahead (`fs_ahead.c`) then reads whole blocks of 64 KiB, up to 1 MiB at once, with all the files in them
that the program will want next. `NX2J_ROMFS_PACK=<folder>` gives the PC the same form.

The eboot is compiled in `$PSB/build/nx2j/<id>-<variant>-<hash>`, one tree for each project folder and checkout of the
toolkit. Sources are copied there by content, and a changed one gets a new time, because ninja goes by times.

`exefs/` in the package holds the NSO headers (needed), `main.npdm` and `control.nacp`. The IPC self-test's data is
packaged when `<build>/host/ipc_ref/conformance.bin` exists.

## A game's own fixes

A project may name one C file in `boot.fixes`, with repairs of the program's own code. `runtime/boot_fixes.c` includes it
(`#include NX_BOOT_FIXES`) and gives it `fix_function`: a function of the file in the place of one of the program's, for
calls through pointers and between modules, when the instructions there are the expected ones. Its `fixes_install` runs
before any of the program's code. (For native versions of slow functions
there is `lift.native`.)

Another one in `gfx.fixes` is for the picture. `runtime/gfx/vk_backend.c` includes it (`#include NX_GFX_FIXES`), so it can
use the renderer's own state. `runtime/gfx/game_fixes.h` documents the hooks and gives each an empty default. The
renderer itself matches no shader and no guest address.

What the renderer can't do is counted by kind (`gfx_gap()`), logged the first few times, and summed up at exit.
`gfx.strict` stops at the first one.

## Draws without their pipeline

With `new_pipelines = "objects"` a draw may be left out while its pipeline is made. That is right for what is new in the
picture. For what was there a moment ago it is a hole: a game gives a model on the screen another program from one picture
to the next. So `vk_seen.h` keeps, for this present and the two before, each object's mesh (its indices) and pipeline. A
draw whose pipeline is not there

1. is drawn with the shaders the mesh had and the state it has now, when that pipeline is there and reads nothing the
   missing one does not;
2. else, if the mesh was in the picture, waits for it: 40 ms in all, which fill again within a second. The builders run at
   the replay thread's priority meanwhile and make the frame's others, the largest first;
3. else is left out, and so is what the mesh writes to depth alone, before its colours and into shadow maps, until the
   pipeline is there.

`vk: pipeline vs ... fs ... is not there for a thing that was in the picture: ...` names each such pipeline once for each
way it went, and `is there now` after how many presents; the `pipes:` line counts the draws. `gfx_seen = 0` in the
settings leaves all this out.

The table by files (`nx2j shaders ahead`) has two kinds of groups. The first are of files: the pipelines of the models and
effects in it. The second are of pipelines: what the engine plug-in says may take the place of one. They are announced
when that one is drawn with for the first time, and are made after what files announce.

## Marks of the file formats

The formats `FFZ1`, `FFSPACK1`, `FFSK`, `FFSU`, `FFSP`, `FFAHEAD1` and `NXJ1` keep the marks they got in FF-Resonance-PS4. Some are hashed into
shader keys, so a rename would throw away every existing shader pack.
