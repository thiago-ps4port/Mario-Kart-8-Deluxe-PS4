# Building Mario Kart 8 Deluxe for PS4

> Adapted from the Super Mario Odyssey port's guide. Version 00.09 of this port was built with these tools and runs on a PS4. Nobody has yet followed the whole guide on a fresh PC, and most times and sizes are still the Odyssey port's, as a rough idea only.

This repository holds source code only. You bring your own copy of the game, and everything made from it stays on your PC and your console.

Run every command in WSL Ubuntu (or Linux) unless a step says otherwise. Steps marked **(not verified)** were worked out from the scripts, or used in a different setup, and have not been run in the form shown here.

## Overview

| Step | Makes | Takes about |
|---|---|---|
| 1. Extract the game | `exefs`, `romfs`, `control` | |
| 2. Set up the PC | compilers, ps4-kit, the PS4's graphics driver, the shader translator | once |
| 3. Name your folders | `game.local.toml` | |
| 4. Translate the code | `build/lifted`, `build/images` | 2 minutes |
| 5. Linux build | `build/host/nx_live_gfx` | 7 minutes |
| 6. Shaders | `build/shaders/shaders.pack` | 20 minutes |
| 7. Pipelines | `pipelines.nxj`, `predicted.nxj`, `pipelines.nxa`, the driver cache | a run of the game, then minutes |
| 8. Reading order | `build/romfs/romfs_order.bin` | seconds |
| 9. Package | `build/ps4/v<version>/MK8D-gfx-v<version>.pkg` | a few minutes for the library, 8 for the package |
| 10. Install and play | | |
| 11. Improve it from your own sessions | more pipelines prepared, better loading | |

`build` is `games/mario-kart-8-deluxe/build`. The times are from a 14-core desktop PC.

## Requirements

### Game

Mario Kart 8 Deluxe (`0100152000022000`): the ExeFS and RomFS as the console runs them **with the update applied**. It must be version **4.0.1**: recompiled code fits one build only, and `[modules]` of `game.toml` has the build IDs of that one.

### PC

- 16 GB of memory. With less, lower `[lift] jobs` in `game.local.toml`: each job wants about 1.3 GB.
- About 60 GB of free disk: the package is 12.7 GB, needs its size twice while it is made, and `build` holds the game's files once more.
- WSL 2 with Ubuntu, or Linux. The project was built on Ubuntu 26.04.
- clang, lld and llvm 21 (`clang-21`, `ld.lld-21` and the `llvm-*-21` tools), a host C compiler, `cmake`, `ninja`, `meson`, `readelf`, `rsync`, `git`, `curl`, `pkg-config`, `glslangValidator`, the zlib development files.
- Python 3.11 or newer with `numpy`, `lz4` and `Pillow` (`python3-numpy`, `python3-lz4`, `python3-pil`).
- The .NET 10 SDK, for the shader translator. Without one in Linux, WSL uses the one of Windows; this repository then has to lie on a Windows drive (`/mnt/c/...`).
- The OpenOrbis toolchain from PacBrew at `/opt/pacbrew/ps4/openorbis`. Set `OPENORBIS` if it is elsewhere.
- For the Linux build: a Vulkan 1.3 driver. Mesa's lavapipe works, at a few frames per second.
- For movies in the Linux build only: a static FFmpeg with the H.264 and VP8 decoders. `nx2jaguar/host.py` says how ours was configured; name its folder in `NX2J_FFMPEG`. Without it movies have no picture there. The PS4's build uses the FFmpeg of the OpenOrbis toolchain.

### Console

A jailbroken PS4 with GoldHEN and an FTP server (port 2121 is assumed), and about room for the package twice: once for the file, once for the installed app.

### Other repositories

| Repository | Folder | Revision | Used by |
|---|---|---|---|
| https://github.com/iHaiDeeZ/ps4-kit | `~/ps4-kit` | `a59130492a134443ba7ce747e56968127fe11142` | toolchain, PS4 runtime, packaging |
| the same | the same | `9c4db0d987978a6f8220df19c1b2b7f4ca25ffb1` | only while the graphics driver is built (step 2) |
| https://github.com/valentderah/totk-pc-recomp | `~/totk-pc-recomp` | `a08476d1d70f9b88148bf60b630d14201d849fcb` | the shader translator's source |

## 1. Extract the game

Extract your own copy with a tool of your choice and the keys of your own console. No script here does this, and there are no keys here. You need three folders:

```text
exefs/     main, main.npdm, rtld, sdk, subsdk0
romfs/     the RomFS tree
control/   control.nacp and the icon
```

## 2. Set up the PC

**ps4-kit.** Keep it at `~/ps4-kit`, because its flags break on paths with spaces. Its build tree is `~/ps4kit-build`.

```sh
git clone https://github.com/iHaiDeeZ/ps4-kit.git ~/ps4-kit
git -C ~/ps4-kit checkout 9c4db0d987978a6f8220df19c1b2b7f4ca25ffb1
bash ~/ps4-kit/toolchain/build-libcxx.sh       # makes the sysroot; downloads LLVM's sources   (not verified)
bash ~/ps4-kit/scripts/seed-build-tree.sh      # the rest of ~/ps4kit-build                    (not verified)
```

**The graphics driver**, with this port's changes. The patch fits the driver of the revision above, not that of newer ones, so the kit goes to its newer revision only afterwards. Run this in this repository's folder:

```sh
bash ~/ps4-kit/gpu/build-mesa.sh                                   # clones and builds the driver (RADV)
git -C ~/ps4kit-build/src/mesa apply "$PWD/ps4/driver.patch"
bash ~/ps4-kit/gpu/build-mesa.sh                                   # again, with the patch       (not verified)
git -C ~/ps4-kit checkout a59130492a134443ba7ce747e56968127fe11142
export NX2J_MESA_BUILD=~/ps4kit-build/build/mesa                   # also for the steps below
```

**The shader translator.** Its compiler is Ryujinx's, in the version that TotK Recomp vendors and patches. That source is not in this repository.

```sh
git clone https://github.com/valentderah/totk-pc-recomp.git ~/totk-pc-recomp
git -C ~/totk-pc-recomp checkout a08476d1d70f9b88148bf60b630d14201d849fcb
cd games/mario-kart-8-deluxe
../../nx2j shaders translator --totk ~/totk-pc-recomp
```

`games/mario-kart-8-deluxe` is the folder for all commands from here on. From Windows, `nx2j.cmd` does the same through WSL.

## 3. Name your folders

Make the file `games/mario-kart-8-deluxe/game.local.toml`. Git ignores it:

```toml
[paths]
exefs = "/path/to/your/exefs"
romfs = "/path/to/your/romfs"
control = "/path/to/your/control"
```

Then ask whether all is right:

```sh
../../nx2j doctor
```

It must end with `0 problems`. Read its notes too: each names something that may be missing at run time.

## 4. Translate the code

```sh
../../nx2j lift        # ARM64 to C
../../nx2j images      # the modules as they lie in memory, and the RomFS index
```

It should count 98,597 functions and report no unsupported instruction. If it stops at `[modules]`, your copy is not version 4.0.1.

## 5. Linux build

It runs the game on the PC, slowly, and makes the pipelines and the driver cache of step 7.

```sh
../../nx2j host --gfx
```

## 6. Shaders

The console never translates shaders. All of them come out of the game's files:

```sh
../../nx2j shaders engine index       # reads the RomFS
../../nx2j shaders engine records     # what has to be translated
../../nx2j shaders misses             # translates it: the longest part
../../nx2j shaders pack               # build/shaders/shaders.pack, about 305 MB
```

## 7. Pipelines (optional for now)

The package can be made without this step: `game.toml` only requires the shader pack. `engine recipes` and `ahead` do not work for this game yet, because `nintendoware.toml` does not describe its passes; leave them out here and in step 11.

A pipeline that is compiled in the middle of the game is a hitch. The game's files tell those of models and effects; for menus and the filters over the whole picture, one session has to show how they are drawn. So run the game once on the PC, through the title screen into the first level:

```sh
NX2J_INPUT_SCRIPT="20-600/2:A:0.1" ../../nx2j run --gfx --seconds 600
```

`NX2J_INPUT_SCRIPT` presses buttons for you: here A every 2 seconds from second 20 on. `NX2J_GFX_DUMP_EVERY=300` with `NX2J_GFX_DUMP_DIR=<folder>` writes a picture now and then, to see where it is. Then, in this order:

```sh
../../nx2j shaders pipelines          # what the run recorded
../../nx2j shaders engine recipes     # those of all models and effects
../../nx2j shaders ahead              # which file announces which
../../nx2j shaders driver-cache       # compiles them with the PS4's driver
```

These files belong together: after a change to the pack, make all of them again.

To try a package without them first, put this into `game.local.toml`. It will stutter:

```toml
[ps4]
require = ["shader_pack"]
```

## 8. Reading order

With this list the console reads files ahead in the order your sessions read them:

```sh
../../nx2j order       # adds what your own sessions read
```

## 9. Package

The whole game is in the package, about 12.7 GB. The usual PkgTool stops at about 4 GB, so build the corrected one once:

```sh
bash ~/ps4-kit/scripts/build-pkgtool.sh
```

Then:

```sh
../../nx2j library ps4
../../nx2j package
```

The first `nx2j package` also puts the RomFS together as a few large files and draws the PS4's buttons. The result is `build/ps4/v00.09/MK8D-gfx-v00.09.pkg`, title ID `MKDX15200`. (`buttons.toml` says which pictures show buttons; "Button icons" in the quick menu brings the Switch's back.)

A check that needs no console is worth its minutes:

```sh
bash ../../ps4/check_full_linux.sh build/gen/nx_env.sh             # the start of the game from the PS4's library
```

It must end with `full library check: PASS`.

## 10. Install and play

Copy the package to `/data/pkg` on the console over FTP and install it with GoldHEN's **Package Installer**. For a USB drive, format it as exFAT.

Saves, settings and logs are in `/data/MKDX15200/`. `live.log` there tells how a session went; its `perf:` lines have the frame rate, the time of the game's thread and that of its drawing, once a second.

## 11. Improve it from your own sessions

```sh
../../nx2j shaders misses --ps4 <console-ip>     # fetches what the console recorded, and translates it
../../nx2j shaders pack
../../nx2j shaders pipelines
../../nx2j shaders engine recipes
../../nx2j shaders ahead
../../nx2j shaders driver-cache
../../nx2j order
../../nx2j package --version 00.10
```

Install the new package over the old one. Without FTP, copy `/data/MKDX15200/shader-miss` to `build/shaders/misses`, and the `pipeline-*.history` files and `romfs_order.bin` beside it into the same folder.

## After a change

`nx2j` refuses parts that don't belong together and names the command that is missing. What to repeat:

| You changed | For the PC | For the PS4 as well |
|---|---|---|
| `[lift]` in `game.toml`, or `lifter/` | `lift`, `host --gfx` | `library ps4`, `package` |
| `native.c` | `library host --check` | `library ps4`, `package` |
| other lines of `game.toml` | `host --gfx` | `package` |
| `buttons.toml` | nothing | `package` |
| `nintendoware.toml` | nothing | step 7 from `engine recipes` on, `package` |
| `runtime/` | `host --gfx` | `library ps4`, `package` |
| `ps4/` | nothing | `package` |
| the shader pack | nothing | step 7 from `pipelines` on, `package` |

[PROFILE.md](PROFILE.md) has every key of `game.toml`.

## A film of your own at the start

`[boot] intro` names a film that plays while the game loads, for instance your own logo. Make it from numbered PNG files (up to 1920x1080, best 60 a second) and a WAV file:

```sh
python3 tools/make_film.py frames/ logo.wav mine.film
```

It needs a libx264, which your Linux may have and OBS Studio on Windows brings along; the script finds either. Put the film into `games/mario-kart-8-deluxe` and write `intro = "mine.film"`. The game loads behind it, so a film that is shorter than the game's own start costs no time.

## Tests

From this repository's folder:

```sh
python3 tests/no_game_names.py                         # the shared code names no game
for t in tests/test_*.py; do python3 -m unittest $t; done
```

They need no game: the programs, textures and files they work on are made by the tests themselves.

## Before you share it

Share source only. Never share `build/`, the package, a shader pack or a frame capture: all of them contain the game or something made from it.
