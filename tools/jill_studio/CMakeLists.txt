cmake_minimum_required(VERSION 3.18)
project(jill_studio LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Reuse the engine core and the in-engine level editor from port/src.  As with
# the demo studio, the platform audio/display translation units are excluded:
# this tool owns its own window and uses the Framebuffer directly.
set(JILL_SRC "${CMAKE_CURRENT_SOURCE_DIR}/../../port/src")

add_executable(jill_studio
    src/main.cpp
    src/studio.cpp
    src/assets.cpp
    src/resources.cpp
    src/canvas.cpp
    src/png.cpp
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
    ${JILL_SRC}/external.cpp
    ${JILL_SRC}/third_party/miniz.c
    ${JILL_SRC}/third_party/miniz_tinfl.c
    ${JILL_SRC}/third_party/miniz_tdef.c
    ${JILL_SRC}/third_party/miniz_zip.c
)

target_include_directories(jill_studio PRIVATE
    ${JILL_SRC}
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

find_package(SDL2 CONFIG REQUIRED)
target_link_libraries(jill_studio PRIVATE SDL2::SDL2)

if(WIN32)
    target_link_libraries(jill_studio PRIVATE winmm)
endif()

target_compile_definitions(jill_studio PRIVATE SDL_MAIN_HANDLED)
if(MSVC)
    target_compile_definitions(jill_studio PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
    target_compile_options(jill_studio PRIVATE /W3)
else()
    target_compile_options(jill_studio PRIVATE -Wall -Wextra)
endif()

set_target_properties(jill_studio PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${CMAKE_BINARY_DIR}"
)
