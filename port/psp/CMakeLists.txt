# Jill-EX for PSP (PSPSDK + SDL2).
#
# Cross-compiles the shared port/src tree with the PSP toolchain.  Build with
# build_psp.sh from WSL (or build_psp.cmd from Windows), which also stages the
# companion data and packs EBOOT.PBP.

cmake_minimum_required(VERSION 3.18)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    if(DEFINED ENV{PSPDEV})
        set(CMAKE_TOOLCHAIN_FILE "$ENV{PSPDEV}/psp/share/pspdev.cmake"
            CACHE PATH "PSPSDK toolchain")
    else()
        message(FATAL_ERROR
            "PSPDEV is not set. Run build_psp.sh or set PSPDEV to the SDK root.")
    endif()
endif()

project(jill_psp LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)  # gnu++17: newlib needs the POSIX declarations
set(CMAKE_C_STANDARD 11)

set(JILL_SRC "${CMAKE_CURRENT_SOURCE_DIR}/../src")

add_executable(jill
    ${JILL_SRC}/main.cpp
    ${JILL_SRC}/app.cpp
    ${JILL_SRC}/engine.cpp
    ${JILL_SRC}/editor.cpp
    ${JILL_SRC}/textkey.cpp
    ${JILL_SRC}/macro.cpp
    ${JILL_SRC}/player.cpp
    ${JILL_SRC}/board.cpp
    ${JILL_SRC}/tiles.cpp
    ${JILL_SRC}/shapes.cpp
    ${JILL_SRC}/framebuffer.cpp
    ${JILL_SRC}/profile.cpp
    ${JILL_SRC}/game.cpp
    ${JILL_SRC}/textpages.cpp
    ${JILL_SRC}/config.cpp
    ${JILL_SRC}/platform_paths.cpp
    ${JILL_SRC}/screen_sdl.cpp
    ${JILL_SRC}/cmf.cpp
    ${JILL_SRC}/nuked_opl.cpp
    ${JILL_SRC}/fmopl_opl.cpp
    ${JILL_SRC}/music.cpp
    ${JILL_SRC}/midi.cpp
    ${JILL_SRC}/sfx.cpp
    ${JILL_SRC}/audio.cpp
    ${JILL_SRC}/extaudio.cpp
    ${JILL_SRC}/external.cpp
    psp_main.cpp
    psp_pad.cpp
    screen_psp.cpp
    ${JILL_SRC}/third_party/stb_vorbis.c
    ${JILL_SRC}/third_party/opl3.c
    ${JILL_SRC}/third_party/fmopl.c
    ${JILL_SRC}/third_party/miniz.c
    ${JILL_SRC}/third_party/miniz_tinfl.c
    ${JILL_SRC}/third_party/miniz_tdef.c
    ${JILL_SRC}/third_party/miniz_zip.c
)

target_include_directories(jill PRIVATE
    ${JILL_SRC}
    ${CMAKE_CURRENT_SOURCE_DIR}
    "$ENV{PSPDEV}/psp/include/SDL2"
)

target_compile_definitions(jill PRIVATE
    JILL_PSP=1
    JILL_HAVE_SDL=1
    SDL_MAIN_HANDLED
)

target_compile_options(jill PRIVATE
    -O2
    -ffunction-sections
    -fdata-sections
    -Wall
    -Wextra
    -Wno-unused-parameter
)
# Do not use --gc-sections here: it drops the .rodata.sceNid section that
# psp-fixup-imports needs, and the EBOOT then fails to load on the console.

# libSDL2's PSP drivers call into the GU, VRAM allocator, display, audio,
# controller and remote-control libraries directly; the toolchain file does not
# add them automatically.
target_link_libraries(jill PRIVATE
    SDL2 SDL2main
    GL
    pspgu pspvram pspdisplay pspaudio psphprm pspctrl pspge pspvfpu psppower
)

## Homebrew package -----------------------------------------------------------
# PSPSDK's CreatePBP.cmake strips the ELF, fixes its imports, writes PARAM.SFO
# and packs the lot into an installable EBOOT.PBP.
set(PSP_EBOOT_TITLE "Jill-EX")
# MEMSIZE 1 exposes the full 32 MiB on real PSP hardware.  Vita's PSPemu needs
# 2; pass -DPSP_VITA_COMPAT=ON when building for that target.
option(PSP_VITA_COMPAT "Use the PSPemu-friendly PARAM.SFO memory setting" OFF)
set(PSP_EBOOT_MEMSIZE 1)
if(PSP_VITA_COMPAT)
    set(PSP_EBOOT_MEMSIZE 2)
endif()
create_pbp_file(
    TARGET jill
    TITLE "${PSP_EBOOT_TITLE}"
    ICON_PATH "${CMAKE_CURRENT_SOURCE_DIR}/sce_sys/ICON0.PNG"
    VERSION "01.00"
    MEMSIZE ${PSP_EBOOT_MEMSIZE}
)
