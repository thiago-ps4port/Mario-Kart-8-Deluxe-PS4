# Credits

[← README](README.md)

The Mario Kart 8 Deluxe port is by [Thiago](https://github.com/thiagobertoldo14-ux). It is adapted from [Super-Mario-Odyssey-PS4](https://github.com/iHaiDeeZ/Super-Mario-Odyssey-PS4). That port, and NX2Jaguar, the toolkit both are built with, are by **ShiroKlein** (MIT, [LICENSE](LICENSE)). They stand on the work below. The copyright notices and licence texts of the code in this repository are in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## The recompilation

| Project | By | Used for | Licence |
| :--- | :--- | :--- | :--- |
| [TotK Recomp](https://github.com/valentderah/totk-pc-recomp) | Valiantsin Dzerakh | The recompiler that turns the program's ARM64 code into C (`lifter/`); the base of much of the runtime and of the NVN front end | MIT |
| [LAS Recomp](https://github.com/peiikai/LASRecomp) | Peiikai | The origin of TotK Recomp's lifter; the CPU state and the FP / SIMD lowering (`cpu.h`, `simd.h`, `simd_fp.h`) | MIT |
| [musl](https://git.musl-libc.org/cgit/musl) | Rich Felker and contributors | The slow path of the fused multiply-add, through TotK Recomp's `fma.c` (`library/fma_slow.c`) | MIT |
| [Unicorn](https://www.unicorn-engine.org) | The Unicorn project | Runs ARM64 code on the PC in some tools and tests; never part of the game (not in this repository) | GPL 2.0 |

## The runtime

| Project | By | Used for | Licence |
| :--- | :--- | :--- | :--- |
| [TotK Recomp](https://github.com/valentderah/totk-pc-recomp) | Valiantsin Dzerakh | Boot, dispatch, threads, memory, IPC, system calls, audio renderer and movie player, adapted | MIT |
| [MacNativeGames](https://github.com/ly05010419/MacNativeGames) | MacNativeGames contributors | Where much of that runtime comes from | MIT |
| [LAS Recomp](https://github.com/peiikai/LASRecomp) | Peiikai | Parts of the boot, host functions, threads and memory | MIT |
| [d2r-mobile](https://github.com/jhaizhou-ops/d2r-mobile) | jhaizhou | The origin of the thread layer | MIT |
| [Ryujinx](https://ryujinx.app) | Ryujinx Team and contributors | The lifetime of audio voices and the audio effects | MIT |

The switchbrew wiki, libnx and the Android sources were read for the layouts of Horizon's services.

## Graphics

| Project | By | Used for | Licence |
| :--- | :--- | :--- | :--- |
| NVN front end, from [d2r-mobile](https://github.com/jhaizhou-ops/d2r-mobile) through [MacNativeGames](https://github.com/ly05010419/MacNativeGames) and TotK Recomp | jhaizhou | The game's graphics API: objects, command buffers, texture copies | MIT |
| [nxnative](https://github.com/seedds/nxnative) | jhaizhou | Later additions to that front end | MIT |
| `nvn.h` | h1k421 | The NVN type definitions | MIT |
| [deko3d](https://github.com/devkitPro/deko3d) | fincs | The block-linear texture layout | zlib |
| [LAS Recomp](https://github.com/peiikai/LASRecomp) | Peiikai | The ASTC decoder and the texture format table | MIT |
| [Ryujinx](https://ryujinx.app) shader translator | Ryujinx Team and contributors | Translates the game's shaders to SPIR-V on the PC; used from TotK Recomp's checkout, with one more patch from here (not in this repository) | MIT |
| [Ryujinx](https://ryujinx.app) shader decoder | Ryujinx Team and contributors | The encodings of the texture and attribute instructions in `engines/nintendoware/maxwell.py` | MIT |
| `totk_xlate` | jhaizhou, Valiantsin Dzerakh | The tool around that translator (`shaders/xlate`) | MIT |
| [FidelityFX Super Resolution 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR) | AMD | The upscaler and sharpening | MIT |
| [FidelityFX SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) (FSR 3.1) | AMD | The optical flow of the frame generation, and the model for its interpolation | MIT |
| [ps5-fgng](https://github.com/Swordpdf/ps5-fgng) | Swordpdf | The GLSL versions of those optical flow passes; only files marked MIT there (the project itself is GPL 3.0 or later) | MIT (those files) |
| [Vulkan headers](https://github.com/KhronosGroup) | The Khronos Group | `runtime/gfx/third_party` | Apache 2.0 |

## The PS4 side

None of these are in this repository, apart from a patch for the driver.

| Project | By | Used for | Licence |
| :--- | :--- | :--- | :--- |
| [ps4-kit](https://github.com/iHaiDeeZ/ps4-kit) | ShiroKlein | Toolchain setup, PS4 runtime, the screen output for Vulkan, packaging | MIT |
| [Mesa](https://mesa3d.org) (RADV) | The Mesa contributors | The Vulkan driver, through ps4-kit; `ps4/driver.patch` changes it | MIT |
| [OpenOrbis toolchain](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain) | OpenOrbis | PS4 headers, C library and system libraries | GPL 3.0 (the toolchain), its libraries as stated there |
| [PacBrew](https://github.com/PacBrew) | PacBrew | The PS4 toolchain packages, FFmpeg among them | As stated there |
| LLVM: Clang, LLD and [libc++](https://libcxx.llvm.org) | The LLVM project | The compiler, the linker and the C++ library | Apache 2.0 with LLVM exceptions |
| [LibOrbisPkg](https://github.com/maxton/LibOrbisPkg) | maxton | PkgTool, which makes the package | LGPL 3.0 |

## In the package

This repository holds source only, no package. A package you build yourself also contains:

| Project | By | Used for | Licence |
| :--- | :--- | :--- | :--- |
| [Lato](http://www.latofonts.com) Regular and Black | Łukasz Dziedzic (tyPoland) | The letters of the quick menu and the frame counter; stands in for the console's shared fonts | SIL Open Font License 1.1 |
| [PromptFont](https://github.com/shinmera/promptfont) | Yukari Hafner, after Severin Meyer's Xolonium | The PlayStation 4 buttons that take the place of the Switch's in the game's menus (`nx2jaguar/buttons`) | SIL Open Font License 1.1 |
| FFmpeg (libavcodec, libavutil) | The FFmpeg project | Decodes H.264 and VP9 movies | As stated by FFmpeg, by how the library was built |
| Mesa RADV, the OpenOrbis libraries, libc++ | see above | Linked into the program | see above |

## The game

*Mario Kart 8 Deluxe* is by Nintendo and belongs to Nintendo. No game code, art, shaders or keys are in this repository: you bring your own copy.
