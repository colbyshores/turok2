# game3ds.cmake — the ARM half of the 3DS image (todo-25a).
#
# Included ONLY from port/CMakeLists.txt under T2_BUILD_3DS, after c3d.cmake (whose T2_3DS_* flag
# sets and T2_PORT_DIR it reuses) and after game.cmake (which builds `turok2_game` for ARM and owns
# the source lists, the exclusions and the module-2 split — see the parity note below).
#
# WHAT THIS FILE IS.  The archives the host link gets from port/app/CMakeLists.txt, rebuilt for
# arm-none-eabi: t2runtime, t2audio, t2asset, turok2_data (ARM-regenerated, §3 of the todo-25 plan)
# and t2placeholders. It mirrors the host target definitions field for field — same file lists, same
# per-target defines, same per-file options — because the two images must be the same program.
# The executable and its link line are NOT here: port/cmake/link3ds.cmake owns those.
#
# PARITY RULE (todo-25 plan §4.2).  `turok2_game` comes from game.cmake unchanged: same glob of
# src/us/{code,vm1,vm2} + src/port_libultra, same T2_GAME_EXCLUDE (7 entries), same
# T2_LINK_REPLACED (30) and the same module-2 predicate (0x43CC14 <= addr < 0x46A000, hi exclusive)
# from link.cmake. Nothing in this file re-implements a list; a duplicate t2os/t2sched/mips-asm
# symbol is then impossible by construction rather than by inspection.
#
# DEFINITION SPLIT (todo-25 plan §4.4) — copied exactly, because it is load-bearing:
#   · T2_RENAME_NO_LIBC is PER TARGET: on t2runtime and t2audio (the libc half of port/include/
#     t2_rename.h stays off there), NOT on turok2_game (the game's own SN64 memset/memcpy/strlen/
#     sprintf copies need the renames).
#   · `-include t2_rename.h` is PER FILE on t2os.c only. Blanket application would rename
#     `osGetTime` inside port/src/linheap_3ds.c, whose osGetTime()/1000 wants LIBCTRU's
#     millisecond clock, not the game's VI-retrace virtual clock (port/runtime/t2ultra.c:135).
#   · libctru exports `osGetTime` (libctru/include/3ds/os.h) and the game renames its own copy —
#     a collision here hung T1 before main(). `--allow-multiple-definition` stays banned.

# T2_PORT is game.cmake's absolute port dir; recompute so this file is includable on its own.
if(NOT DEFINED T2_PORT)
    set(T2_PORT "${CMAKE_CURRENT_SOURCE_DIR}")
endif()

# ══════════════════════════════ t2asset — RNC decompressor + asset index ══════════════════════════
# Mirrors port/app/CMakeLists.txt:2-22. Mandatory, not optional: port/runtime/t2boot.c calls
# Rnc_ReadHeader/Rnc_Unpack/Rnc_ErrorString (:138/:142/:144).
add_library(t2asset STATIC
    ${T2_PORT}/assets/t2asset.c
    ${T2_PORT}/assets/rnc.c
    ${T2_PORT}/third_party/miniz/miniz.c)
target_include_directories(t2asset PUBLIC ${T2_PORT}/assets)
# miniz must not export zlib names (host: LUS's libzip; 3DS: newlib's own zlib-free libc, and the
# link line carries -lz from portlibs — same reason, different library).
target_compile_definitions(t2asset PRIVATE MINIZ_NO_ZLIB_COMPATIBLE_NAMES _LARGEFILE64_SOURCE)
set_source_files_properties(${T2_PORT}/third_party/miniz/miniz.c PROPERTIES COMPILE_OPTIONS "-w")
# The byte-order spec fingerprint, same generator as the host target (pure host python + JSON).
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(T2_SWAPSPEC_H ${CMAKE_CURRENT_BINARY_DIR}/gen/t2swapspec.h)
file(GLOB T2_SWAPSPEC_STRUCTS ${T2_REPO_DIR}/include/structs/*.h)
add_custom_command(OUTPUT ${T2_SWAPSPEC_H}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/gen
    COMMAND ${Python3_EXECUTABLE} ${T2_REPO_DIR}/tools/assets/swapcheck.py --fingerprint --header ${T2_SWAPSPEC_H}
    DEPENDS ${T2_REPO_DIR}/tools/assets/swap_spec.json ${T2_REPO_DIR}/tools/assets/swapcheck.py ${T2_SWAPSPEC_STRUCTS}
    COMMENT "byte-order spec fingerprint (t2swapspec.h)" VERBATIM)
target_sources(t2asset PRIVATE ${T2_SWAPSPEC_H})
target_include_directories(t2asset PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/gen)
target_compile_definitions(t2asset PRIVATE T2_HAVE_SWAPSPEC_H)

# ══════════════════════════════ t2runtime — the libultra device layer ═════════════════════════════
# Mirrors port/app/CMakeLists.txt:58-72. No Threads::Threads here: devkitARM's libpthread.a is a
# one-member stub and the real pthread surface is libsysbase's, pulled by the driver's built-in
# `*libgloss: -lsysbase` spec (todo-25 plan §2.1/§2.4 — ADOPT, do not shim, do not add -lpthread).
add_library(t2runtime STATIC
    ${T2_PORT}/runtime/t2os.c
    ${T2_PORT}/runtime/t2ultra.c
    ${T2_PORT}/runtime/t2inputscript.c
    ${T2_PORT}/runtime/t2pif.c
    ${T2_PORT}/runtime/t2boot.c
    ${T2_PORT}/runtime/t2loader.c)
target_include_directories(t2runtime PUBLIC ${T2_PORT}/runtime ${T2_PORT}/audio PRIVATE ${T2_PORT}/include)
# PLATFORM_3DS on t2runtime gates the todo-25b TLS-proof line in the t2os trampoline (plan §2.6 P3);
# the runtime TUs have no other PLATFORM_3DS consumer (measured at todo-25b).
# T2OS_STACK_SIZE: the host's 8 MiB per-thread stacks cannot come from the ~16 MB 3DS main heap —
# libctru threadCreate memaligns stack+0x21c from it (plan §2.3 H1). 512 KiB x 5 boot threads =
# 2.5 MB; the plan's starting value, to be shrunk only after a measured high-water mark.
target_compile_definitions(t2runtime PRIVATE T2_RENAME_NO_LIBC PLATFORM_3DS=1 T2OS_STACK_SIZE=524288)
set_target_properties(t2runtime PROPERTIES C_STANDARD 11)
set_source_files_properties(${T2_PORT}/runtime/t2os.c PROPERTIES
    COMPILE_OPTIONS "-include;${T2_PORT}/include/t2_rename.h")
target_link_libraries(t2runtime PUBLIC m t2asset)

# ══════════════════════════════ t2audio — the game's audio on the port ════════════════════════════
# Mirrors port/app/CMakeLists.txt:77-88. Linked because t2boot.c calls T2Audio_Enabled (:98) and
# T2Audio_FixRegion (:120); the ndsp OUTPUT device is what stays inert, not this module.
add_library(t2audio STATIC
    ${T2_PORT}/audio/t2audio_bank.c
    ${T2_PORT}/audio/t2audio_mgr.c
    ${T2_PORT}/audio/t2audio_sndp.c
    ${T2_PORT}/audio/t2audio_world.c
    ${T2_PORT}/audio/t2audio_lib.c
    ${T2_PORT}/audio/t2audio_csp.c
    ${T2_PORT}/audio/t2audio_adec.c
    ${T2_PORT}/audio/t2asp.c)
target_link_libraries(t2audio PRIVATE t2_game_flags)
target_include_directories(t2audio PUBLIC ${T2_PORT}/audio PRIVATE ${T2_PORT}/runtime)
target_compile_definitions(t2audio PRIVATE T2_RENAME_NO_LIBC)

# ══════════════════════════════ turok2_data — the ARM-regenerated data ════════════════════════════
# data.cmake is reused verbatim; only the DIRECTORY differs. The committed port/gen/ is x86-64
# layout (8-byte pointers) and the host build and the goldens depend on it, so the ARM tree lives
# beside it and is never written over it. Regenerate with:
#   tools/port/gendata.py --build <arm-build> --out port/gen-arm --host-target arm-none-eabi \
#       --nm $DEVKITARM/bin/arm-none-eabi-nm --libclang <libclang.so> \
#       --target-arg=-march=armv6k --target-arg=-mfloat-abi=hard \
#       --target-arg=--sysroot=$DEVKITARM/arm-none-eabi \
#       --target-arg=-isystem --target-arg=$DEVKITARM/arm-none-eabi/include \
#       --target-arg=-isystem --target-arg=$(clang -print-resource-dir)/include
set(T2_GEN_DIR_3DS "${T2_REPO_DIR}/port/gen-arm" CACHE PATH "gendata.py ARM output (data_*.c, relocs.c)")
if(NOT DEFINED T2_GEN_DIR)
    set(T2_GEN_DIR "${T2_GEN_DIR_3DS}" CACHE PATH "gendata.py output for THIS build (ARM layout)")
endif()
include(${CMAKE_CURRENT_LIST_DIR}/data.cmake)

# ══════════════════════════════ t2placeholders — weak fallbacks, linked LAST ═════════════════════
add_library(t2placeholders STATIC ${T2_PORT}/runtime/t2_placeholders.c)
target_compile_options(t2placeholders PRIVATE -w)

get_target_property(_t2_game_n turok2_game SOURCES)
list(LENGTH _t2_game_n _t2_game_count)
message(STATUS "t2 3ds: turok2_game ${_t2_game_count} ARM objects + t2runtime/t2audio/t2asset/"
               "t2placeholders + turok2_data from ${T2_GEN_DIR}")
