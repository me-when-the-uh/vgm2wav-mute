# vgm2wav-mute - render VGM/VGZ (and other libvgm formats) to WAV, with support
# for muting channels on a *specific instance* of a chip (e.g. the second YM2612).
#
# libvgm is referenced as a git submodule (see .gitmodules). We do NOT modify
# libvgm itself; this CMakeLists only consumes its built libraries.

cmake_minimum_required(VERSION 3.6)
project(vgm2wav-mute LANGUAGES C CXX)

# Only build the libraries we actually link against. Skip the sample
# applications and the audio-output backend to keep the build minimal.
set(BUILD_VGM2WAV   OFF CACHE BOOL "" FORCE)
set(BUILD_PLAYER    OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS     OFF CACHE BOOL "" FORCE)
set(BUILD_LIBAUDIO  OFF CACHE BOOL "" FORCE)

# Pull in libvgm (submodule) and build vgm-player, vgm-emu, vgm-utils.
add_subdirectory(libvgm)

add_executable(vgm2wav-mute vgm2wav-mute.cpp)

# libvgm's libraries already expose their include dirs publicly, but add the
# libvgm root explicitly so vgm2wav-mute.cpp's "player/...", "emu/...",
# "utils/..." includes resolve regardless of generator-expression scoping.
target_include_directories(vgm2wav-mute PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/libvgm
    ${CMAKE_CURRENT_SOURCE_DIR}/libvgm/libs/include)

target_link_libraries(vgm2wav-mute PRIVATE vgm-player vgm-emu vgm-utils)

if(MSVC)
    add_definitions("-D_CRT_SECURE_NO_WARNINGS")
endif()
