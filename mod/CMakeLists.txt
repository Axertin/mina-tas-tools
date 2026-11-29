cmake_minimum_required(VERSION 3.25)

project(mina-tas LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The module is loaded into the game's process next to other mods, so its own symbols stay
# private. Weak std:: template instantiations still reach dynsym, which only a version script
# would stop.
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

if(MSVC)
    add_compile_options(/W4 /permissive-)
    # fopen and the like are used on purpose.
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
    add_compile_options(-Wall -Wextra -Wpedantic -Wshadow -Wconversion)
endif()
if(WIN32)
    # Keeps the min and max macros and winsock 1 out of every <windows.h>.
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

include(cmake/MinaModApi.cmake)

set(MINATAS_SOURCES
    src/command.cpp
    src/config.cpp
    src/entry.cpp
    src/gameaddr.cpp
    src/interp.cpp
    src/log.cpp
    src/loopfind.cpp
    src/movie.cpp
    src/overlay.cpp
    src/probes.cpp
    src/record.cpp
    src/session.cpp
    src/takeover.cpp
    src/telemetry.cpp
    src/text.cpp
    src/transport.cpp
    src/transport_breaks.cpp
    src/transport_commands.cpp
    src/transport_record.cpp
    src/transport_reload.cpp
    src/transport_report.cpp
    src/vclock.cpp
    src/verify.cpp)
if(NOT WIN32)
    list(APPEND MINATAS_SOURCES src/glibc_compat_linux.cpp)
endif()

# The entry TU sits directly in the MODULE target. Nothing inside the module references
# MinaMod_Init, so from a static library the linker drops it, and the mod links with no entry
# point.
add_library(mina_tas MODULE ${MINATAS_SOURCES})

target_include_directories(mina_tas PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(mina_tas PRIVATE minatas::minamodapi)
set_target_properties(mina_tas PROPERTIES OUTPUT_NAME "mod" PREFIX "")
set(_mod_name "mod${CMAKE_SHARED_MODULE_SUFFIX}")

if(WIN32)
    # The one dependency beyond KERNEL32 and msvcrt. ws2_32 ships with every Windows install.
    target_link_libraries(mina_tas PRIVATE ws2_32)
    set_target_properties(mina_tas PROPERTIES PDB_NAME "mod")
    if(MINGW)
        # MM_EXPORT is __declspec(dllexport) only under _MSC_VER. Every other compiler gets
        # visibility("default"), which a DLL export table does not honour, so the .def names
        # the two exported symbols. It is passed as a link library because CMake places
        # sources and link flags before the object files, where the linker ignores a .def.
        # Under MSVC the header exports both, and a .def as well would name each twice.
        target_link_libraries(mina_tas PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/packaging/mod.def")

        # The game ships no libstdc++, libgcc or libwinpthread, so they are linked into the
        # .dll.
        target_link_options(mina_tas PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
else()
    # A static C++ runtime, so no libstdc++ symbol is resolved against the Steam runtime's.
    target_link_options(mina_tas PRIVATE -static-libgcc -static-libstdc++ "LINKER:-z,now" "LINKER:--exclude-libs,ALL")
endif()

# The drop-in's files are OUTPUTs, so a deleted mods/ directory is built again. A POST_BUILD
# step is invisible to the generator, which would report "no work to do".
#
# The drop-in carries the new-game save that `loadsave new` launches, a font, because
# DebugDraw draws no text without one in the mod's own data directory, and a settings file
# that names the example movie beside it.
set(_dropin "${CMAKE_BINARY_DIR}/mods/mina-tas")
set(_packaging "${CMAKE_CURRENT_SOURCE_DIR}/packaging")
set(_font "${minamodapi_SOURCE_DIR}/examples/data/debugdraw.font.yc")
set(_dropin_files "${_dropin}/${_mod_name}" "${_dropin}/mod.yc" "${_dropin}/new-game.ycsave" "${_dropin}/data/debugdraw.font.yc"
    "${_dropin}/mina-tas.cfg" "${_dropin}/example.tas")

add_custom_command(
    OUTPUT ${_dropin_files}
    COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:mina_tas>" "${_dropin}/${_mod_name}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_packaging}/mod.yc" "${_dropin}/mod.yc"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_packaging}/new-game.ycsave" "${_dropin}/new-game.ycsave"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_font}" "${_dropin}/data/debugdraw.font.yc"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_packaging}/mina-tas.cfg" "${_dropin}/mina-tas.cfg"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_packaging}/example.tas" "${_dropin}/example.tas"
    DEPENDS mina_tas "${_packaging}/mod.yc" "${_packaging}/new-game.ycsave" "${_font}" "${_packaging}/mina-tas.cfg" "${_packaging}/example.tas"
    VERBATIM)

add_custom_target(mina_tas_dropin ALL DEPENDS ${_dropin_files})

# The dynamic loader rejects a .so that needs a newer glibc than the game resolves against,
# before any constructor runs and so with no log line.
if(UNIX AND NOT APPLE)
    add_custom_command(TARGET mina_tas POST_BUILD
        COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check-glibc-max.sh" "$<TARGET_FILE:mina_tas>"
        VERBATIM)
endif()

# A .dll with no entry point in its export table loads as nothing. The check is a bash
# script, so it runs where the .def is what exports: an MSVC build gets its exports from
# the header, and CI reads them back with dumpbin.
if(WIN32 AND NOT MSVC)
    add_custom_command(TARGET mina_tas POST_BUILD
        COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check-dll-exports.sh" "$<TARGET_FILE:mina_tas>"
        VERBATIM)
endif()

# The parts that touch nothing in the game are tested on the host. tas-lint is the parser
# with a main.
enable_testing()
add_executable(test_movie tests/test_movie.cpp src/movie.cpp src/text.cpp)
add_executable(test_interp tests/test_interp.cpp src/interp.cpp src/movie.cpp src/text.cpp)
add_executable(test_command tests/test_command.cpp src/command.cpp src/text.cpp)
add_executable(test_record tests/test_record.cpp src/record.cpp src/movie.cpp src/text.cpp)
add_executable(tas-lint tests/tas_lint.cpp src/movie.cpp src/text.cpp)
foreach(_host test_movie test_interp test_command test_record tas-lint)
    target_include_directories(${_host} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    # The tests check with assert, which a release build compiles out.
    target_compile_options(${_host} PRIVATE -UNDEBUG)
    target_link_libraries(${_host} PRIVATE minatas::minamodapi)
endforeach()
add_test(NAME movie COMMAND test_movie)
add_test(NAME interp COMMAND test_interp)
add_test(NAME command COMMAND test_command)
add_test(NAME record COMMAND test_record)

message(STATUS "drop-in assembles at ${_dropin}")
