# Mario Kart 8 Deluxe on PS4

An unofficial, work-in-progress port of **Mario Kart 8 Deluxe 4.0.1** that runs natively on a jailbroken PS4. It is not an
emulator: your PC translates the game's code ahead of time, and the PS4 runs the result.

**Port:** Thiago. **Original project and NX2Jaguar toolkit:** [ShiroKlein's Super Mario Odyssey port](https://github.com/iHaiDeeZ/Super-Mario-Odyssey-PS4).

> **There is no game and no ready-made PKG here.** This is source code only. You need your own copy of the game, and you
> build the package on your own PC. Please don't ask for or share PKG files, game files or keys.

## Does it work?

Yes, on a standard PS4 (not Pro). The first recorded session lasted almost 30 minutes over 8 tracks without a crash.

| Works | Doesn't work yet |
|---|---|
| Title screen, menus, characters, karts and cups | Online play and local wireless |
| Races, sound and the PS4 controller | Mii faces |
| Preview videos in the menus | Smooth loading: up to 6 seconds of freeze when a track loads |
| Quick menu (L3 + R3) and FPS counter | Stutter the first time an effect appears |

**Not tested yet:** battle mode, split screen, the other tracks, PS4 Slim and PS4 Pro.

### Performance (version 00.02, standard PS4, 1080p)

| | |
|---|---|
| Average FPS | **54** |
| Median FPS | **57** |
| Time below 50 FPS | 17% |
| Time below 30 FPS | 3%, mostly while loading |

The processor is the limit for now; the graphics chip has time to spare.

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
write your folders in it.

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

The result is in `build/ps4/v00.02/`.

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
- **System services:** accounts, Mii data, friends and local network calls that this game makes.
- **Videos:** VP8, and the way this game opens its videos.
- **File formats:** the older shader and model formats this game uses.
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
