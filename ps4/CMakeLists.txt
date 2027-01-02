# The live runtime of one project as a PS4 eboot. Configured and built by build.sh (WSL), which copies the sources into
# the kit's build tree first (the kit's flags break on a space in the project's path):
#   src/runtime/   runtime/ (with gfx/ and diag/)      src/gen/     the project's nx_profile.h
#   src/ps4/       this folder                         src/lifted/  the lift's layout.h
#   src/game/      boot/ and gfx/: the project's fixes for its code and for its picture
# Sources: runtime/*.c except *_linux.c (platform_ps4.c and the other *_ps4.c sinks included), runtime/diag/*.c and
# ps4/*.c except *_linux.c. NX_GFX=ON adds runtime/gfx/*.c and runtime/gfx/platform/*_ps4.c with FF_GFX and links RADV;
# OFF is the variant without graphics, which stops where the program sets NVN up.
cmake_minimum_required(VERSION 3.20)
project(nx_live C CXX ASM)
include($ENV{HOME}/ps4-kit/ps4-kit.cmake)

option(NX_GFX "Link the graphics layer (runtime/gfx) and RADV" OFF)
set(NX_VERSION "00.00" CACHE STRING "Version in the log (profile.h NX_VERSION)")
get_filename_component(S ${CMAKE_CURRENT_SOURCE_DIR}/.. ABSOLUTE)
set(RT ${S}/runtime)

file(GLOB SOURCES CONFIGURE_DEPENDS ${RT}/*.c ${RT}/diag/*.c ${S}/ps4/*.c)
if (NX_GFX)
    file(GLOB GFX_SOURCES CONFIGURE_DEPENDS ${RT}/gfx/*.c ${RT}/gfx/platform/*_ps4.c ${RT}/gfx/framegen/*.c)
    list(APPEND SOURCES ${GFX_SOURCES})
endif ()
list(FILTER SOURCES EXCLUDE REGEX "_linux\\.c$")

add_executable(nx_live ${SOURCES})
set_target_properties(nx_live PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_include_directories(nx_live PRIVATE ${RT} ${S}/ps4 ${S}/gen ${S}/lifted)
set_source_files_properties(${RT}/boot_fixes.c PROPERTIES INCLUDE_DIRECTORIES ${S}/game/boot)
target_compile_definitions(nx_live PRIVATE FF_PS4=1 FF_FULL_LIBRARY=1 NX_VERSION="${NX_VERSION}")
target_compile_options(nx_live PRIVATE $<$<COMPILE_LANGUAGE:C>:-O2 -g -fno-strict-aliasing -Wall -Wno-unused-function
    -Wno-unused-parameter -Wno-unused-variable -Wno-unused-but-set-variable -Wno-missing-braces -Wno-psabi>)
if (NX_PROFILE)                      # (build.sh)
    target_compile_options(nx_live PRIVATE $<$<COMPILE_LANGUAGE:C>:-fprofile-instr-use=${NX_PROFILE}
        -Wno-profile-instr-out-of-date -Wno-profile-instr-unprofiled -Wno-backend-plugin>)
    set_property(TARGET nx_live APPEND PROPERTY LINK_DEPENDS ${NX_PROFILE})
    set_source_files_properties(${SOURCES} PROPERTIES OBJECT_DEPENDS ${NX_PROFILE})
endif ()
if (NX_GFX)
    target_include_directories(nx_live PRIVATE ${RT}/gfx ${RT}/gfx/third_party ${RT}/gfx/platform ${S}/game/gfx)
    target_compile_definitions(nx_live PRIVATE FF_GFX=1)
    ps4_kit_link_mesa(nx_live)
    # (driver.patch adds these two; the kit's own driver is without them)
    foreach (SYMBOL_IN ac_ps4_release_quarantine:src/amd/common/libamd_common.a
                       disk_cache_ps4_stats:src/util/libmesa_util.a)
        string(REPLACE ":" ";" SYMBOL_IN ${SYMBOL_IN})
        list(GET SYMBOL_IN 0 SYMBOL)
        list(GET SYMBOL_IN 1 LIBRARY)
        file(STRINGS ${PS4_MESA_BUILD}/${LIBRARY} FOUND REGEX ${SYMBOL} LIMIT_COUNT 1)
        if (NOT FOUND)
            list(APPEND ABSENT ${SYMBOL})
        endif ()
    endforeach ()
else ()
    set(ABSENT ahead_rom_read ahead_rom_file ac_ps4_get_stats gfx_gap_totals)
endif ()
# Weak references of the runtime, tested before use, that this eboot has no definition for: 0, because the FSELF tool
# refuses an undefined one.
foreach (SYMBOL ${ABSENT})
    target_link_options(nx_live PRIVATE --defsym=${SYMBOL}=0)
endforeach ()
# The movie decoder (runtime/movie.c): libavcodec's H.264, VP8 and VP9 decoders from the OpenOrbis pacbrew FFmpeg
# (static, FFmpeg 5.0 with its x86 SIMD): 4.1 MiB of the eboot, 1.7 of them for H.264. movie.c defines the codec-list
# functions of allcodecs.o so that the other codecs of that full build stay out (+19 MiB otherwise); libswresample and zlib are
# listed for the day they come back in.
# Without the library movie.c is a stub and movies stay black; runtime/intro.c leaves the intro out.
set(NX_FFMPEG "${OPENORBIS}/usr" CACHE PATH "FFmpeg prefix with lib/libavcodec.a and lib/libavutil.a")
if (EXISTS "${NX_FFMPEG}/lib/libavcodec.a" AND EXISTS "${NX_FFMPEG}/lib/libavutil.a")
    set_source_files_properties(${RT}/movie.c ${RT}/intro.c PROPERTIES COMPILE_DEFINITIONS FF_MOVIE_AVCODEC=1
        COMPILE_OPTIONS "-isystem;${NX_FFMPEG}/include")
    set(NX_ZLIB "$ENV{PS4_SYSROOT}/lib/libz.a")
    if (NOT EXISTS "${NX_ZLIB}")
        set(NX_ZLIB "${NX_FFMPEG}/lib/libz.a")
    endif ()
    target_link_libraries(nx_live PRIVATE "${NX_FFMPEG}/lib/libavcodec.a" "${NX_FFMPEG}/lib/libswresample.a"
        "${NX_FFMPEG}/lib/libavutil.a" "${NX_ZLIB}")
    message(STATUS "movie: libavcodec from ${NX_FFMPEG}")
else ()
    message(STATUS "movie: no libavcodec at ${NX_FFMPEG}: movies without picture")
endif ()
# The controller and audio sinks (runtime/host_input_ps4.c, runtime/host_audio_ps4.c) and the kit's own needs.
target_link_libraries(nx_live PRIVATE -lScePad -lSceUserService -lSceAudioOut -lSceSystemService)
# The kit's step from the ELF to eboot.bin, with names relative to the build folder: create-fself writes the name of its
# input into the eboot, and a full path would tell the builder's folders and user name to everybody who gets it.
function(ps4_kit_add_eboot target)
    set(dir ${target}_eboot)
    add_custom_command(OUTPUT ${dir}/eboot.bin
        COMMAND ${CMAKE_COMMAND} -E make_directory ${dir}
        COMMAND ${CMAKE_COMMAND} -E env OO_PS4_TOOLCHAIN=${OPENORBIS} ${OPENORBIS}/bin/create-fself
            -in=$<TARGET_FILE_NAME:${target}> -out=${dir}/${target}.oelf --eboot ${dir}/eboot.bin
            --paid ${PS4_PAID} --authinfo ${PS4_AUTH_INFO}
        COMMAND ${CMAKE_COMMAND} -DOELF=${dir}/${target}.oelf -P ${PS4_KIT_DIR}/toolchain/check-oelf.cmake
        DEPENDS ${target} WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR} VERBATIM)
    add_custom_target(${target}_eboot ALL DEPENDS ${dir}/eboot.bin)
endfunction()
ps4_kit_app(nx_live)
# ps4_kit_app wraps statvfs/fstatvfs; load the C library's definitions so no __real_ import is left.
target_link_options(nx_live PRIVATE --undefined=statvfs --undefined=fstatvfs)
