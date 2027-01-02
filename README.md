# Mario Kart 8 Deluxe on PS4

An unofficial, work-in-progress port of **Mario Kart 8 Deluxe 4.0.1** that runs natively on a jailbroken PS4. It is not an
emulator: your PC translates the game's code ahead of time, and the PS4 runs the result.

**Port:** Thiago. **Original project and NX2Jaguar toolkit:** [ShiroKlein's Super Mario Odyssey port](https://github.com/iHaiDeeZ/Super-Mario-Odyssey-PS4).

> **There is no game and no ready-made PKG here.** This is source code only. You need your own copy of the game, and you
> build the package on your own PC. Please don't ask for or share PKG files, game files or keys.

## Does it work?

Yes, on a standard PS4 and on a PS4 Pro. The current version is **00.09**.

| Works | Doesn't work yet |
|---|---|
| Title screen, menus, characters, karts and cups | Online play, and play between two consoles (wireless or LAN) |
| Races, sound and the PS4 controller | Mii faces |
| **Local multiplayer: 2 players on one console (split screen)** | Some objects appear a moment late the first time you see them |
| Local multiplayer with 3 players (frame rate on a standard PS4 not measured yet) | |
| Local multiplayer with 4 players on a **PS4 Pro**: 1080p with no frame drops noticed | |
| Booster Course Pass tracks, from your own copy | |
| Saving replays at the end of a race | |
| Preview videos in the menus | |
| PS4 button icons, quick menu (L3 + R3) and FPS counter | |
| The game in Brazilian Portuguese, English or Spanish | |

**Not tested yet:** mods on a console (only on a PC so far), 4 players on a standard PS4, battle mode, all the tracks, and
PS4 Slim.

### Performance (standard PS4, 1080p)

| | 00.08, one player | 00.09, two players |
|---|---|---|
| Length of the session | 51 min | 43 min |
| Median FPS | 60 | 60 |
| Stops longer than 0.1 s | 43, 28.7 s in all | **39, 15.5 s in all** |
| Longest stop | **2.8 s** | 3.3 s |
| First picture after the start | 70 s | **35 s** |

There is no two-player measurement of 00.08, and the tracks were not the same, so read this as a guide. Most of what is left
happens when a track loads for the first time. With two players, the busiest scenes run at 49 to 55 FPS: the processor is the
limit there.

These packages also had graphics pipelines recorded in earlier test runs. Your first build won't have them, so expect more
stutter until you add them ([build guide](docs/BUILDING.md), step 11).

### What's new in 00.09

- **Faster start and fewer stops.** The port reads its list of pipelines faster, and the package can hold more of them.
- **Game language.** Brazilian Portuguese, English or Spanish, in the quick menu. "Auto" takes the console's language.
- **Missing letters fixed.** Some notices, such as the one for a new vehicle part, were shown with letters missing.
- **Notifications.** The short notes in the corner can be hidden.
- **Rest mode.** A crash after the console came back from rest mode should be gone. Not confirmed on a console yet.

### Experimental

These three need more testing. If something goes wrong, turn them off first.

- **Mods.** Files in `/data/MKDX15200/mods/` take the place of the game's. Put them as in the RomFS (`mods/Course/...`) or
  each mod in its own folder (`mods/<name>/romfs/...`). Only tried on a PC so far. Code mods, new files and DLC files are not
  supported. To turn them off: quick menu, "Mods".
- **Boost Mode on a PS4 Pro.** It is a setting of the console (Settings > System) that runs the processor at 2.13 GHz instead
  of 1.6. The port works with it, and a note says when it is off. The gain has not been measured yet.
- **More processor cores.** Quick menu, "Game threads", "All cores": the game's threads may all run at once. It may be faster
  with several players, and it may crash. It is off by default.

### What's still missing

- Online play, and play between two consoles
- Mii faces
- A steady 60 FPS in the busiest scenes with two or more players
- Fewer stops the first time a track loads

### What came between 00.04 and 00.08

- **Local multiplayer (00.05).** The controllers no longer stop answering at the character screen. The port did not tell the
  game that the controller screen had closed.
- **DLC (00.06).** The Booster Course Pass tracks work if you add the files of your own copy.
- **Metal and trophies (00.07).** Reflections were missing, so the trophy of a cup looked black. The port now supports
  drawing into compressed textures, which the game uses for them.
- **Quick menu in three languages (00.07).** English, Portuguese and Spanish.
- **PS4 buttons (00.08).** Menus and texts show the PS4's buttons, and "Accelerate" in the pause menu points to the Cross
  button. "Button icons" in the quick menu brings the Switch's icons back.

## What you need

- **A PS4** with GoldHEN
- **Your own copy of the game**, already extracted (`exefs`, `romfs` and `control`), with update **4.0.1** applied. Other
  versions don't work.
- **A PC** with Windows (WSL) or Linux, 16 GB of memory and about 60 GB of free disk space
- Some experience with the Linux command line

This project does not extract games and does not provide keys.

## How to build it

**1. Install the tools.** Follow steps 1 and 2 of the [build guide](docs/BUILDING.md). This is the longest part, and you only
do it once.

**2. Tell it where your game is.** In `games/mario-kart-8-deluxe`, copy `game.local.toml.example` to `game.local.toml` and
write your folders in it. If you own the DLC, `dlc` is the folder for it.

**3. Check your setup.** Run this inside `games/mario-kart-8-deluxe`. It must end with `0 problems`:

```sh
bash ../../nx2j doctor
```

**4. Translate the game.**

```sh
bash ../../nx2j lift
bash ../../nx2j images
bash ../../nx2j host --gfx
```

**5. Translate the shaders.**

```sh
bash ../../nx2j shaders engine index
bash ../../nx2j shaders engine records
bash ../../nx2j shaders misses
bash ../../nx2j shaders pack
```

**6. Make the package.** It is about 12.7 GB. Packages this large need the corrected PkgTool; the
[build guide](docs/BUILDING.md#9-package) shows how to make it.

```sh
bash ../../nx2j library ps4
bash ../../nx2j package
```

The result is in `build/ps4/v00.09/`.

**7. Install it.** Copy the `.pkg` to an exFAT USB drive and install it with GoldHEN's **Package Installer**.

Nobody has followed the whole guide on a fresh PC yet. If a step fails, please open an issue with the command and the full
error message.

## Help by testing

Open an **issue** and include:

- your PS4 model and firmware version
- the tracks and modes you tried, and the FPS you saw
- what went wrong, and what you were doing
- the file `/data/MKDX15200/live.log`, copied right after the problem

## What changed from the Odyssey port

- **Game profile:** new settings for Mario Kart 8 Deluxe, with a fix for a crash caused by Miis.
- **Lifter:** functions that are only called through a pointer keep their results.
- **System services:** accounts, Mii data, friends and local network calls that this game makes.
- **Videos:** VP8, and the way this game opens its videos.
- **File formats:** the older shader and model formats this game uses.
- **DLC:** the add-on content service, and its files in the package.
- **Graphics:** drawing into compressed textures.
- **PS4 buttons:** icons inside packed archives, and the pause menu's controller.
- **Quick menu:** English, Portuguese and Spanish, the game's language, and notifications.
- **Mods:** files of your own in place of the game's.
- **Removed:** everything that only applied to Super Mario Odyssey.

## More

- [Build guide](docs/BUILDING.md): every step in detail
- [Profile reference](docs/PROFILE.md): all settings of `game.toml`
- [Design](docs/DESIGN.md): how it works inside

## License and credits

MIT, as the original project: see [LICENSE](LICENSE), [CREDITS.md](CREDITS.md) and
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

This is a fan project. It is not affiliated with or endorsed by Nintendo or Sony. Never share your `build/` folder or your
package: both contain parts of the game.
