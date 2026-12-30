# Shaders

A Switch game brings its shaders as Maxwell code. The PS4 cannot translate them, so this is done on a PC beforehand: the
package carries a shader pack (SPIR-V), a list of pipelines, and those pipelines as the PS4's driver compiles them.

What a translation gives depends on what the game has bound when it draws: the type of each texture, the format of each
image, the kinds of the vertex attributes and colour outputs, the shared memory of a compute shader. Only a running game
knows that. A shader the pack lacks is therefore recorded, with these answers, as a **miss record**, and the draw goes
without it. The next build has it.

## The round trip

```
nx2j shaders translator                 once: builds the translator (below)
nx2j shaders pack                       with nothing recorded this makes an empty, valid pack for the first package
        play on the PS4, or on Linux with nx2j run --gfx
nx2j shaders misses --ps4 HOST          fetches the console's records and pipeline histories, translates what is new
nx2j shaders pack                       packs everything translated so far
nx2j shaders pipelines                  merges the pipelines of all sessions into the list made at the start
nx2j shaders driver-cache               compiles them with the PS4's driver, so that the console only reads them
nx2j shaders check                      counts which records the pack answers
nx2j package
```

`--ps4` needs an FTP server on the console (GoldHEN's, port 2121). Without one, copy `<ps4.user_dir>/shader-miss` to
`<build>/shaders/misses`, and the two `pipeline*.history` files beside it into the same folder. On Linux the translator
runs at once and fills the same cache; set `FF_SHADER_HARVEST=<build>/shaders/harvest` to also record shaders the game
loads and does not draw with yet.

`nx2j shaders pack --add` puts the shaders of the cache into the pack that is there and keeps all others: for a project
whose cache was cleared since, or never had them all.

Below `<build>/shaders/`:

| | |
|---|---|
| `misses/`, `harvest/`, `records/` | miss records: the console's, Linux harvests, those an engine plug-in derived |
| `cache/` | translated shaders under their keys, as the translator wrote them |
| `shaders.pack` | what the package carries; `nx2j shaders pipelines` and `driver-cache` move the shaders of the start to its front |
| `pipelines.nxj`, `predicted.nxj` | pipeline recipes made at the start; those nobody has seen yet, from an engine plug-in |
| `pipelines.nxa` | which pipelines the game is about to need when it reads a file, or a part of one (`nx2j shaders ahead`); from an engine plug-in also those that may take the place of one that was drawn |
| `driver-cache.foz`, `-more.foz`, `.txt` | compiled pipelines, and what they were made from |
| `driver-cache-own.db`, `.idx` | the shaders the driver makes copies, clears and blits with, compiled (`runtime/gfx/vk_meta.h`) |

Records are never used up. Folders may hold those of every session; what the cache already has is only counted.

## The translator

Its shader compiler is Ryujinx's, in the version [TotK Recomp](https://github.com/valentderah/totk-pc-recomp) vendors
and patches. This repository does not contain that source. Give the build a TotK Recomp checkout in one of these ways:

1. `nx2j shaders translator --totk DIR`
2. the environment variable `NX2J_TOTK`
3. a clone, or a link to one, at `references/totk` in the toolkit's folder

`build_xlate.py` copies `tools/vendor/ryujinx`, applies the patches of `tools/xlate/patches` and then those of
`shaders/xlate/patches`, and compiles them with `shaders/xlate/Program.cs`. The checkout itself is not changed. Three of
its patches tune one game's shadows and are left out (`SKIP`).

You need the .NET 10 SDK. In WSL the Windows SDK is used when there is none in Linux; the translator is then a Windows
program, and toolkit and project have to lie on a Windows drive (`/mnt/c/...`). The result is
`build/xlate/publish/totk_xlate`; `NX2J_XLATE` names another one.

## Identity and keys

Every key contains the translator's **identity**, so that shaders of different translators never mix:

- `identity = "auto"`: the hash of everything the translator is made from (its source, patches, project file).
- 64 hex digits in `[shaders] identity`: that value, whatever the translator. For a project that has shipped with a pack
  and wants to keep it, although the translator's sources have changed in ways that do not matter for its shaders.
- A `gfx.c2_layout` that is not the default is an input of the translation too. The identity in the keys is then
  `sha256(identity, "c2", four little-endian u32)`.

A control section that says it is shorter than the usual 0x880 bytes, as older compilers make them, is hashed as if zeros
followed it: what does follow in the game's memory belongs to something else and may differ in every run.

When the identity changes, `misses` and `pack` stop at the old cache: rename the folder, and the records are translated
again. Records do not belong to an identity. One written by a build with another one, or with none, gets the project's.

`keys.py` has the formulas and `pack.py` the pack's layout. The runtime (`runtime/gfx/gfx_shader.c`) has the same; the
marks `FFSK`, `FFSU`, `FFSP`, `FFSPACK1` and `NXJ1` are parts of files and hashes that exist and stay as they are.

## Fixes

Some translated shaders need a repair for one game. `[shaders] fixes` names a JSON file for them, and `pack` applies it.
The cache keeps the translator's output.

```json
{"fixes": [{
  "name": "particle texel buffers",
  "why": "what was wrong on the screen",
  "apply": "bound_texel_buffers",
  "keys": ["0123456789abcdef"]
}]}
```

| Key | |
|---|---|
| `name`, `why` | for the messages, and for whoever reads the file next |
| `keys` | the first 16 or more hex digits of the pack keys it is for |
| `spirv_sha256` | or the SHA-256 of the translator's output, when it is one special module |
| `apply` | the repair, below |

| Repair | Does |
|---|---|
| `bound_texel_buffers` | a fetch outside a texel buffer gives zeros; takes out sampler arrays bound beside such buffers |
| `texture_as_3d` | makes the texture at `binding` 3D; only for one whose size is all the shader asks for |

A fix that finds none of its shaders stops `pack` and is named: either they are not recorded yet (`--partial` packs
without them), or the translator's output has changed and the fix has to follow. Repairs are functions in `fixes.py`,
which also adds a missing image format capability to every shader without being asked.

## Engine plug-ins

With `[game] engine` set, shaders can be had before anyone has seen them, from the game's files:
`"nintendoware"` (`engines/nintendoware/README.md`), and pipelines as well. They come as
miss records and recipes, so everything above works on them too. With `engine = "none"` nothing of `engines/` is loaded.

## Files

| | |
|---|---|
| `keys.py` | keys, answers, miss records |
| `misses.py` | records into the cache; what a pack covers |
| `pack.py`, `fixes.py` | the pack |
| `recipes.py`, `pipelines.py` | pipeline recipes and the list for the start |
| `ahead.py` | the table that announces pipelines while the game loads |
| `spirv.py`, `guard_check.py` | reading modules; the diagnostics' NaN guard run over a pack |
| `driver_pc/` | the PS4's driver as a Linux library, and the cache made with it; with `PS4DRV_RUN=1` a game runs on it (no picture) |
| `build_xlate.py`, `xlate/` | the translator |

Compressed packs need `python-lz4`. The driver cache needs the Mesa build the package links (`NX2J_MESA_BUILD`,
else `~/nx2j-mesa/build`, else the kit's own) and the Linux build with graphics (`nx2j host --gfx`).
`python3 -m unittest tests/test_shaders.py` checks all of it but the last two, `tests/test_nintendoware.py` the plug-in
of that name.
