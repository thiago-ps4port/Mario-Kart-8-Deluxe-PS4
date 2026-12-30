// What the runtime knows about the program it runs. nx2j writes nx_profile.h from the project's game.toml; everything
// here is the default of a value it leaves out. The names and their meaning: docs/DESIGN.md, "The profile header".
#pragma once
#if __has_include("nx_profile.h")
#include "nx_profile.h"
#endif

#define NX_BOOT_AUTO 0
#define NX_BOOT_NNSDK 1
#define NX_BOOT_ENTRY 2

#ifndef NX_ID
#define NX_ID "nx2jaguar"
#endif
#ifndef NX_NAME
#define NX_NAME "NX2Jaguar"
#endif
#ifndef NX_SHORT
#define NX_SHORT "NX2J"
#endif
#ifndef NX_ABOUT
#define NX_ABOUT "Switch version"
#endif
#ifndef NX_PROGRAM_ID
#define NX_PROGRAM_ID 0ull
#endif
#ifndef NX_DISPLAY_VERSION
#define NX_DISPLAY_VERSION ""
#endif
#ifndef NX_DEVICE_ID0
#define NX_DEVICE_ID0 0ull
#endif
#ifndef NX_DEVICE_ID1
#define NX_DEVICE_ID1 0ull
#endif
#ifndef NX_TITLE_ID
#define NX_TITLE_ID "NXJG00001"
#endif
#ifndef NX_VERSION
#define NX_VERSION "00.00"
#endif
#ifndef NX_USER_DIR
#define NX_USER_DIR "/data/" NX_TITLE_ID
#endif
#ifndef NX_GAME_DIR
#define NX_GAME_DIR NX_USER_DIR "/game"
#endif
#ifndef NX_HOST_IMAGES
#define NX_HOST_IMAGES "build/images"
#endif
#ifndef NX_HOST_EXEFS
#define NX_HOST_EXEFS "exefs"
#endif
#ifndef NX_HOST_ROMFS_INDEX
#define NX_HOST_ROMFS_INDEX "build/romfs"
#endif
#ifndef NX_HOST_ROMFS
#define NX_HOST_ROMFS "romfs"
#endif
#ifndef NX_HOST_USER_DIR
#define NX_HOST_USER_DIR "build/host/user"
#endif
#ifndef NX_HOST_INTRO
#define NX_HOST_INTRO "intro.film"
#endif
#ifndef NX_INTRO   // a film before the program's first picture (intro.c)
#define NX_INTRO 0
#endif
#ifndef NX_BOOT_MODE
#define NX_BOOT_MODE NX_BOOT_AUTO
#endif
#ifndef NX_BOOT_ENTRY_OFFSET
#define NX_BOOT_ENTRY_OFFSET 0
#endif
#ifndef NX_MAIN_PRIORITY
#define NX_MAIN_PRIORITY 44
#endif
#ifndef NX_MAIN_CORE
#define NX_MAIN_CORE 0
#endif
#ifndef NX_CORES   // 1: the threads of a guest core take turns (kernel.c)
#define NX_CORES 0
#endif
#ifndef NX_SOUND_LATE_PAUSE   // offsets of a function and of the reason it is called with (services_audio.c); 0: none
#define NX_SOUND_LATE_PAUSE 0, 0
#define NX_SOUND_LATE_PAUSE_MODULE ""
#endif
#ifndef NX_MAIN_STACK
#define NX_MAIN_STACK 0x100000
#endif
#ifndef NX_POOL_SIZE
#define NX_POOL_SIZE 0xCD500000ull
#endif
#ifndef NX_SYSTEM_RESOURCE
#define NX_SYSTEM_RESOURCE -1
#endif
#ifndef NX_SAVE_SIZE
#define NX_SAVE_SIZE -1
#endif
#ifndef NX_SAVE_JOURNAL
#define NX_SAVE_JOURNAL -1
#endif
#ifndef NX_VIDEO_DOCKED
#define NX_VIDEO_DOCKED 1
#endif
#ifndef NX_ENGINE_UE
#define NX_ENGINE_UE 0
#endif
#ifndef NX_UE_HANDHELD_PROFILE
#define NX_UE_HANDHELD_PROFILE ""
#endif
#ifndef NX_STREAM_FILE
#define NX_STREAM_FILE ""
#endif
#ifndef NX_ROMFS_CACHE_MIB
#define NX_ROMFS_CACHE_MIB 64
#endif
#ifndef NX_ROMFS_AHEAD_MIB
#define NX_ROMFS_AHEAD_MIB 256
#endif
#ifndef NX_GFX_SHADERS_IN_MEMORY
#define NX_GFX_SHADERS_IN_MEMORY 0
#endif
#ifndef NX_ROMFS_READ_AHEAD
#define NX_ROMFS_READ_AHEAD 0
#endif
#ifndef NX_ABSENT_SERVICES
#define NX_ABSENT_SERVICES ","
#endif
#ifndef NX_PRESELECTED_USER
#define NX_PRESELECTED_USER 1
#endif
#ifndef NX_SETTING_DEFAULTS
#define NX_SETTING_DEFAULTS ""
#endif
#ifndef NX_GFX_NEW_PIPELINES
#define NX_GFX_NEW_PIPELINES 0
#endif
#ifndef NX_GFX_GEOMETRY_LAYER
#define NX_GFX_GEOMETRY_LAYER 0
#endif
#ifndef NX_GFX_CLEAR_VOLUMES_MIB
#define NX_GFX_CLEAR_VOLUMES_MIB 0
#endif
#ifndef NX_GFX_VELOCITY_UE
#define NX_GFX_VELOCITY_UE 0
#endif
#ifndef NX_GFX_STRICT
#define NX_GFX_STRICT 0
#endif
// NX_BOOT_FIXES and NX_GFX_FIXES have no default: each is defined only for a project with a file of such fixes.
#ifndef NX_NVN_MAJOR
#define NX_NVN_MAJOR 55
#endif
#ifndef NX_NVN_MINOR
#define NX_NVN_MINOR 15
#endif
#ifndef NX_C2_COMB
#define NX_C2_COMB 0x20
#endif
#ifndef NX_C2_IMG
#define NX_C2_IMG 0x120
#endif
#ifndef NX_C2_TEX
#define NX_C2_TEX 0x168
#endif
#ifndef NX_C2_SAMP
#define NX_C2_SAMP 0x568
#endif
#ifndef NX_MENU_SMALL
#define NX_MENU_SMALL ""
#endif
#ifndef NX_MENU_TITLE
#define NX_MENU_TITLE "NX2JAGUAR"
#endif
#ifndef NX_MENU_EMBLEM
#define NX_MENU_EMBLEM 0
#endif
