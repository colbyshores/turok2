# Turok 2 native port (Phase 7). Host build, separate from the matching N64
# build in the top-level Makefile (which never reads this directory).
#
#   cmake -S port -B <out> -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
#         [-DT2_LUS_SOURCE_DIR=/path/to/libultraship]
#   ninja -C <out> -k 0 turok2_game     # the game C as a host static library
#   ninja -C <out> turok2               # the executable on libultraship
#
# Pieces live in port/cmake/*.cmake so they merge independently:
#   game.cmake          turok2_game (docs/port/BUILD.md)
#   libultraship.cmake  libultraship pin + app/ (docs/port/LIBULTRASHIP.md)
#   data.cmake          turok2_data, the generated game data (docs/port/DATA.md)
cmake_minimum_required(VERSION 3.24)  # libultraship needs 3.24
project(turok2_port LANGUAGES C CXX)

# The 3DS build without a build type compiled the game at -O0 (about 34 ms of logic per VI frame in
# Mandarine). Same level as the host build; -DCMAKE_BUILD_TYPE= still selects another one.
if(T2_BUILD_3DS)
    if(NOT CMAKE_BUILD_TYPE)
        set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
    endif()
    set(CMAKE_C_FLAGS_RELEASE "-O2 -ffunction-sections -fdata-sections -DNDEBUG")
    set(CMAKE_CXX_FLAGS_RELEASE "-O2 -ffunction-sections -fdata-sections -DNDEBUG")
endif()

set(T2_PORT_DIR ${CMAKE_CURRENT_SOURCE_DIR})
set(T2_REPO_DIR ${CMAKE_CURRENT_SOURCE_DIR}/..)
# tools/port/gendata.py reads each game file's compile flags from compile_commands.json;
# set before any target exists (the property is taken at target creation).
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ThinLTO (round 16 e4, MACOS.md 18): links on macOS since hostify keeps the label targets
# (`__attribute__((used))`); the whole-game det log is identical, but the run is not faster on
# an M5 (42.5-43.5 s vs 40.0-43.3 s), so it is off by default.
option(T2_LTO "ThinLTO (-flto=thin) for every target" OFF)
if(T2_LTO)
    string(APPEND CMAKE_C_FLAGS " -flto=thin")
    string(APPEND CMAKE_CXX_FLAGS " -flto=thin")
    string(APPEND CMAKE_EXE_LINKER_FLAGS " -flto=thin")
    message(STATUS "turok2: ThinLTO on")
endif()

# Options are declared here, above the host/3DS branch. An option() call only declares a cache
# variable, and both of these were already read only after their declaration, so hoisting changes
# nothing observable on the host path.
option(T2_BUILD_GAME_LIB "Build turok2_game (the game C, host static library)" ON)
option(T2_BUILD_EXE "Build the turok2 executable (links libultraship)" ON)
option(T2_BUILD_3DS "Build the 3DS (devkitARM + citro3d) renderer target" OFF)
option(T2_ASAN "Build native renderer bridge + game with AddressSanitizer (debug)" OFF)

if(T2_BUILD_3DS)
    # Cross build: renderer-only targets on devkitARM + the vendored citro3d. The host/LUS pieces are
    # NOT processed at all, so there is no find_package(SDL3/OpenGL), no libultraship FetchContent and
    # no host-only target for the ASAN block below to reference. Requires
    # -DCMAKE_TOOLCHAIN_FILE=<abs>/port/cmake/toolchains/devkitarm-3ds.cmake.
    include(cmake/c3d.cmake)
    # todo-25a: the game half. game.cmake builds turok2_game for ARM (its flag block is the only
    # thing that changes — see the T2_BUILD_3DS branch there), game3ds.cmake adds the runtime/audio/
    # asset/data archives, link3ds.cmake links the first ELF/.3dsx. libultraship and the host app/
    # stay out of this branch: the 3DS image has its own entry point (port/src/t2_main3ds.c).
    # ★ todo-25a: ENUM SIZE, applied to EVERY C TU of the cross build, not just the game library.
    # Measured on this toolchain (arm-none-eabi-gcc 15.2.0, /tmp/phase9_impl/layout/s.c):
    #   gcc  (no flag)            enum S{A,B} -> 1 byte, struct{char;enum S} -> 2
    #   gcc  -fno-short-enums     -> 4 / 8
    #   clang(no flag)            -> 4 / 8        clang(default and with the flag) -> 4 / 8
    # So devkitARM silently PACKS small enums while the libclang layout parse used by
    # tools/port/gendata.py always reads them as 4 (port/cmake/c3d.cmake:136-140 has the same
    # falsifier). Without this the data archive and the game C disagree on every struct that has an
    # enum field, and ld only says "uses 32-bit enums yet the output is to use variable-size enums".
    # C only: the C++ TUs (t2_citro3d shaders/host glue) do not get it in the reference build.
    add_compile_options($<$<COMPILE_LANGUAGE:C>:-fno-short-enums>)
    include(cmake/game.cmake)
    include(cmake/game3ds.cmake)
    include(cmake/link3ds.cmake)
else()
    if(T2_BUILD_GAME_LIB)
        include(cmake/game.cmake)
        include(cmake/data.cmake)
    endif()

    include(cmake/native.cmake)

    if(T2_BUILD_EXE)
        include(cmake/libultraship.cmake)
        add_subdirectory(app)
    endif()
endif()

if (T2_ASAN)
    # Apply only to targets that exist in THIS configuration. With the default host configuration all
    # three exist, so this is byte-identical to the previous unconditional block; with
    # T2_BUILD_GAME_LIB=OFF / T2_BUILD_EXE=OFF / T2_BUILD_3DS=ON the missing ones used to be a hard
    # configure error ("Cannot specify compile options for target \"turok2_game\" which is not built
    # by this project"). t2_native3ds never receives -fsanitize=address: devkitARM has no ASAN runtime.
    if(TARGET turok2_game)
        target_compile_options(turok2_game PRIVATE -fsanitize=address -fno-omit-frame-pointer -g)
    endif()
    if(TARGET t2_native)
        target_compile_options(t2_native PRIVATE -fsanitize=address -fno-omit-frame-pointer -g)
        target_link_options(t2_native PUBLIC -fsanitize=address)
    endif()
    if(TARGET turok2)
        target_link_options(turok2 PRIVATE -fsanitize=address)
    endif()
    if(T2_BUILD_3DS)
        message(WARNING "turok2: T2_ASAN is ignored under T2_BUILD_3DS (no ASAN runtime in devkitARM)")
    endif()
endif()
