# game.toml, key by key

Every key a project can set, with its default. [DESIGN.md](DESIGN.md) says how the parts use them, [BUILDING.md](BUILDING.md)
when you need which. `tests/check_profile_doc.py` compares this page with `nx2jaguar/project.py`.

- `game.toml` holds what is true for the program. `game.local.toml` beside it holds what is true for your PC (mostly
  `[paths]`). It is merged over `game.toml`, key by key, and git ignores it.
- A path is relative to the project's folder. Absolute paths work too, also Windows ones (`E:/dumps/game`).
- Only `game.id` and `ps4.title_id` are required, and `[modules]` for `nx2j lift`. This game's `game.toml` has all three.
- An unknown section or key is an error, with the nearest known name.
- Most of it is compiled in and takes effect with the next `nx2j host` or `nx2j package`. The table "After a change" in
  [BUILDING.md](BUILDING.md#after-a-change) says which steps to repeat.

## [game]

| Key | Default | Meaning |
|---|---|---|
| `id` | `""` | Required. `a`-`z`, `0`-`9` and `-`. The library carries it, so a package never takes another project's. |
| `name` | `""` | The name shown to people. Empty: `id`. |
| `short` | `""` | 2 to 8 of `A`-`Z` and `0`-`9`, for the log and the package name. Empty: made from `id`. |
| `about` | `"Switch version"` | The line under About in the quick menu. |
| `program_id` | `""` | 16 hex digits. Empty: from `main.npdm`. |
| `display_version` | `""` | What the program is told its version is. Empty: from `control.nacp`, else `1.0.0`. |
| `engine` | `"none"` | `none` or `nintendoware`. `nintendoware` adds the shader tools in `engines/nintendoware`, for games with Nintendo's own libraries (`.szs`, `.bfsha`, `.bnsh`, `.sharcb` or `.ptcl` files); it changes nothing at run time. |
| `device_id` | `""` | 32 hex digits, the device ID the program is told. Empty: made from the program ID. Don't change it later: a game may tie its saves to it. |

## [paths]

What you give, and the folder everything made goes to:

| Key | Default | Meaning |
|---|---|---|
| `exefs` | `"exefs"` | The NSO modules and `main.npdm`, decrypted. |
| `romfs` | `"romfs"` | The extracted RomFS. Empty or a missing folder: the program gets an empty one. |
| `control` | `"control"` | `control.nacp` and the icon. Optional. |
| `dlc` | `"dlc"` | The add-on content (DLC) of your own copy: a folder `<content ID>/romfs` for each. Optional: without it the program is told there is none. |
| `build` | `"build"` | Everything NX2Jaguar makes, except the folder where `nx2j package` compiles the app: that is `~/ps4kit-build/build/nx2j/<id>-<variant>-<8 hex digits>` and may be deleted (step 7 of the guide). A folder of its own: two projects never share one, and nothing of yours lies in it. |

Each of these names something that already exists and replaces the one in the build folder. Leave them empty unless you
have such a tree:

| Key | Default | Meaning |
|---|---|---|
| `lifted` | `""` | The C code (`lifted/`). |
| `images` | `""` | The module images (`images/`). |
| `host_objects` | `""` | The compiled C code for Linux (`host/obj/`). It is taken as it is, never rebuilt. |
| `library_ps4` | `""` | `game_full.so` for the PS4. |
| `library_host` | `""` | `game_full.so` for Linux. |
| `romfs_index` | `""` | `romfs/romfs_index.bin`. |
| `romfs_order` | `""` | `romfs/romfs_order.bin`: the order in which sessions read the RomFS (`nx2j order`). |
| `romfs_pack` | `""` | `romfs/pack`: the folder with the RomFS as a few large files (`nx2j pack`), for `[ps4] data = "package"`. |
| `shader_pack` | `""` | `shaders/shaders.pack`. |
| `pipelines` | `""` | `shaders/pipelines.nxj`: the pipelines made at the start. |
| `ahead` | `""` | `shaders/pipelines.nxa`: the pipelines made while the game loads their shaders, or the models they draw. |
| `driver_cache` | `""` | `shaders/driver-cache`: the start of the names of the driver cache's files. |

## [modules]

One line per module of the ExeFS: `main = "<build ID>"`, also `subsdk0` to `subsdk9` and `sdk`. Recompiled code fits one
build of a program only, so every lift compares these first. When they are missing or wrong,
the message has the right lines.

## [lift]

| Key | Default | Meaning |
|---|---|---|
| `entries` | `{}` | Function starts the lifter can't find by itself: `{main = [0x1234]}`, offsets in the module. |
| `words` | `{}` | Instructions the lifter reads differently from the file, by module and offset: `{main = {"0x1234" = [0x1a891108, 0xd503201f]}}` puts a `nop` in place of the `csel` there. The first word must be the one in the module. |
| `callee_saved_trust` | `false` | `true` lets the lifted code rely on callees keeping registers x19 to x28, as the ABI says. Hand-written code may not, so test it well. |
| `by_convention` | `false` | `true`: registers by the calling convention (AAPCS64, `lifter/abi.py`). A function keeps every guest register in a host register or a local, hands over only the arguments and results that are read on the other side, and drops its saves of x19 to x28 and d8 to d15. Two thirds less code together with `nan` and `fma`. For programs whose compiler made all code outside the SDK's context switches: the lifter checks at each return that the registers are what they were, and lifts what does not keep to it as before. `callee_saved_trust` says nothing more then. The runtime sees guest registers x19 to x28 of callers no longer (a crash report shows old ones). |
| `allow_missing` | `[]` | Names of strong imports that no module defines and that may stay 0. Calling one stops the program: `no function at guest pc 0`. |
| `fpcr` | `"any"` | The floating-point modes the program may set. `any`: all. `default`: the program never writes a rounding mode, flush-to-zero or default NaNs to FPCR, so the library's floating-point code needs no tests for them: smaller and faster. Only `fesetround`, `fesetenv` and handwritten code write it; look for `RT_FPCR_NOTE` in the lifted code and for who calls it. The log tells when such a program does it after all. |
| `nan` | `"exact"` | `any`, together with `fpcr = "default"`: a NaN result keeps the sign and payload the processor gives it; `exact`: as on the Switch. It is a NaN in the same cases. Only a program that stores NaNs and looks at their bits can tell; without the test after each operation the code is a third smaller. |
| `fma` | `"exact"` | Fused multiply-add of floats, which the PS4 has no instruction for. `exact`: emulated, about 20 instructions. `double`: through double precision, which differs from the fused result where rounding twice does (about once in 2^29). `scalars`: that for scalars, `split` for vectors. `split`: a multiplication and an addition, as a compiler makes of the same source for a processor without the instruction; the last bit differs often, and the C library's `sinf` and `cosf` can pass 1 by one unit, which `acosf` and `sqrtf(1 - s * s)` turn into a NaN. Doubles stay exact. |
| `native` | `""` | A C file of this project with native versions of its hottest functions, found by the code they replace. `library/README.md` shows how to write and test one. The library uses it, not the Linux executable. |
| `jobs` | `8` | Lifting and compiling at the same time, 1 and up. The lifter takes fewer when the memory is short. |

## [boot]

| Key | Default | Meaning |
|---|---|---|
| `mode` | `"auto"` | `nnsdk`: through `nn::init::Start`, as every SDK game. `entry`: at an address of the first module. `auto`: `nnsdk` when that symbol is exported in one of its two known forms (with three or with two callbacks), else `entry`. |
| `entry` | `0` | The offset of the first instruction in the first module, in entry mode. |
| `main_priority` | `44` | The main thread's priority, 0 to 63, only without a `main.npdm`. |
| `main_core` | `0` | Its core, 0 to 3, only without a `main.npdm`. |
| `cores` | `"free"` | `free`: every thread of the program runs whenever the host lets it, which uses all of the host's cores. `turns`: as on the console, the threads of one guest core run one at a time, the most urgent first. Take it for a program that crashes now and then because threads of one core share data without a lock ([Limits](DESIGN.md#limits)). |
| `main_stack` | `0x100000` | Its stack size, only without a `main.npdm`. |
| `intro` | `""` | A film that plays before the program's first picture while the program is loaded behind it: your own logo, for instance. The name of a file of `tools/make_film.py` in the project, or else in the toolkit's `assets/`; `package` puts it into the package. Cross, Circle or Options end it. Empty: none. It needs libavcodec, as movies do ([Building](BUILDING.md#a-film-of-your-own-at-the-start)). |
| `fixes` | `""` | A C file of this project with repairs of the program's own code: its functions take the place of the program's. `runtime/boot_fixes.c` says how. |

## [memory]

| Key | Default | Meaning |
|---|---|---|
| `pool` | `0xCD500000` | The memory the program believes the console has for it, in bytes. |
| `system_resource` | `"npdm"` | The size of the system resource, or `"npdm"`: what `main.npdm` says. |

## [save]

| Key | Default | Meaning |
|---|---|---|
| `size` | `"nacp"` | The size of the save data in bytes, or `"nacp"`: what `control.nacp` says (without one, 64 MiB). The program is told this as its total space, and what its files leave of it as its free space. |
| `journal` | `"nacp"` | The size of its journal, or `"nacp"`: what `control.nacp` says (without one, 64 MiB). |

## [video]

| Key | Default | Meaning |
|---|---|---|
| `default` | `"docked"` | `docked` (most games: 1080p) or `handheld` (720p, much less work for the GPU). The player can change it: setting `render_mode`. |

## [sound]

| Key | Default | Meaning |
|---|---|---|
| `late_pause` | `{}` | For a program that pauses its sound while its picture is behind, as a cutscene may: `{main = [0x1234, 0x5678]}`, the offsets of the function that does it and of the text it is called with as the reason. The program must call it through a pointer, with an object, whether to pause, and the reason. The sound then goes on slower at its own pitch until the picture has caught up, instead of stopping. `NX2J_LATE_PAUSE=1` in `env.txt` leaves the program its pause. |

## [files]

| Key | Default | Meaning |
|---|---|---|
| `stream` | `""` | The end of the RomFS path of the file whose reads announce shaders to come (`[paths] ahead`). Not needed for a table that goes by whole files (`nintendoware`). |
| `ahead_mib` | `256` | Memory on the PS4 for reading ahead: files that are read bit by bit, and what earlier sessions read next at this place. Taken 32 MiB at a time when there is something to read ahead, given back when the graphics need it. For games of many files; 0: the cache below instead, which fits one big file that is read here and there. The player's setting `romfs_ahead_mib` goes over it. |
| `cache_mib` | `64` | With `ahead_mib = 0`: memory on the PS4 that keeps RomFS data which was read. |
| `read_ahead` | `false` | With `ahead_mib = 0`: at the start, read what the last session read there before the program asks for it. |

## [services]

| Key | Default | Meaning |
|---|---|---|
| `absent` | `[]` | Services the program asks for and may be refused. Without a name here, asking for an unknown service stops the program with a message. |
| `preselected_user` | `true` | On the console the player chooses a user before a program starts whose control.nacp asks for that, and the program is told. `false`: it is told of none. Don't change it later: a game may tie its saves to the user. |

## [ue]

| Key | Default | Meaning |
|---|---|---|
| `handheld_profile` | `""` | Only for games made with Unreal Engine: the device profile for handheld mode (`-DeviceProfile=`). Empty: nothing is added. |

## [gfx]

| Key | Default | Meaning |
|---|---|---|
| `enabled` | `true` | Whether `nx2j package` makes the package with graphics unless told otherwise. |
| `fixes` | `""` | A C file of this project with repairs for its picture. `runtime/gfx/game_fixes.h` lists the hooks. |
| `new_pipelines` | `"wait"` | What a draw does whose pipeline isn't compiled yet. `wait`: the frame waits. `effects`: effects appear a little later. `objects`: objects do too, and the shadows they cast where the game draws those anew in every frame. The sky, full-screen passes, menus, compute shaders and what is drawn only once are always waited for. What was in the picture a moment ago is then drawn with its former pipeline, or waited for up to 40 ms (docs/DESIGN.md, Draws without their pipeline). The player can change it: setting `gfx_pipeline_skip`. |
| `geometry` | `"report"` | Geometry shaders, which the PS4's driver lacks. `report`: the stage does not run, and the log says so. `layer`: right for the common kind that only picks a layer by the instance's number. |
| `clear_volumes_mib` | `0` | 3D images a shader writes, from this size up, start cleared. `0`: never. |
| `framegen_velocity` | `"none"` | `none`: frame generation works from optical flow alone. `ue`: the game's motion vectors are Unreal Engine's, and it uses them too. |
| `c2_layout` | `[0x20, 0x120, 0x168, 0x568]` | Where the NVN driver keeps texture handles in constant buffer 2: combined, image, texture, sampler. It depends on the game's SDK version. |
| `nvn_version` | `"auto"` | The version of the NVN driver the runtime stands for. A game may refuse to start its graphics with another major version than its own. `auto`: the one of the driver in the game's own `sdk`, read from its code; where that can't be told, 55.15 and a line that says so. Two numbers in quotes, such as `"53.311"`, set it. |
| `shaders_in_memory` | `false` | `true` keeps the package's shader pack in memory: it is read once, in the background from the start on. Each shader is otherwise read when it is first needed, which takes the console's disk 15 to 20 ms. For a game that needs dozens of new shaders in a moment and leaves enough of the 4.5 GiB of direct memory (the pack's size; given back when memory runs low). The player's setting `gfx_shaders_in_memory` goes over it. |
| `strict` | `false` | `true` stops at the first thing the renderer can't do. Good for finding it; otherwise it is counted and logged. Shaders the pack lacks don't stop the program: what they would draw is only counted. |

## [shaders]

| Key | Default | Meaning |
|---|---|---|
| `identity` | `"auto"` | Which translator the shader keys belong to: from the translator's sources, or 64 hex digits to go on using an existing pack. |
| `fixes` | `""` | A JSON list of shader fixes that go into the pack. |
| `env` | `{}` | More environment variables for Linux runs that collect shaders. Written as `[ps4] env`. |

## [ps4]

| Key | Default | Meaning |
|---|---|---|
| `title_id` | `""` | Required. 4 letters and 5 digits. Take your own: an app with the same one is replaced. |
| `title` | `""` | The title on the PS4's home screen, up to 127 bytes of UTF-8. Empty: `game.name`. |
| `label` | `""` | The end of the content ID, up to 16 of `A`-`Z` and `0`-`9`. Empty: `short` and `NX2J`. |
| `package` | `""` | The start of the package's file name. Empty: `short`. |
| `version` | `"00.01"` | The package's version, `XX.YY`. |
| `icon` | `""` | A 512x512 PNG with 24 bits a pixel and no alpha. Empty: made from the program's icon in `control`. |
| `data` | `"beside"` | Where the game's own files are. `beside`: copied to `game_dir` on the console once; the package stays small, and so does each new version of it. `package`: all of them are in the package, which is then as large as the game, and nothing has to be copied beside it. Saves, settings and logs stay in `user_dir` either way. |
| `game_dir` | `""` | Where the big files lie on the console with `data = "beside"`. Empty: `/data/<title_id>/game`. |
| `user_dir` | `""` | Saves, settings and logs on the console. Empty: `/data/<title_id>`. |
| `library_in_package` | `"auto"` | With `data = "beside"`: whether `game_full.so` goes into the package: `true`, `false`, or `"auto"`: when it is below 64 MiB. |
| `neo` | `false` | `true` marks the app for the PS4 Pro's own mode. |
| `require` | `["shader_pack"]` | Files without which no graphics package is made: `shader_pack`, `pipelines`, `ahead`, `driver_cache`. The others are left out with a line. |
| `env` | `{}` | More lines for the package's `env.txt`, such as `NX2J_TRACE = "ipc,fs"`. One-line strings or numbers; `true` and `false` become `1` and `0`. |

## [menu]

| Key | Default | Meaning |
|---|---|---|
| `small` | `""` | The small line above the quick menu's title. |
| `title` | `""` | The quick menu's title. Empty: `game.name` in capitals. |
| `emblem` | `"none"` | The drawing beside it: `none` or `crystal`. |

## [settings]

Other defaults for the player's settings: `fps_counter = "fps"`. The keys and values are listed in `runtime/settings.h`
and `runtime/quickmenu.c`; every value is a string, such as `fps_position = "bottom_left"` for a game that shows
something of its own at the top left. What the player saves wins over them. `button_icons = "switch"` keeps
the game's own button pictures where `buttons.toml` beside `game.toml` gives it others (`engines/nintendoware/README.md`, Buttons).
