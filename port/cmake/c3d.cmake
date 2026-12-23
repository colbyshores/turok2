# c3d.cmake — the Nintendo 3DS renderer target (T2_BUILD_3DS=ON): vendored citro3d, the PICA shader
# pipeline, and the imported C3D/PICA backend, compiled for ARM. Included ONLY from port/CMakeLists.txt
# under `if(T2_BUILD_3DS)`, which is the branch that skips game.cmake / data.cmake / native.cmake /
# libultraship.cmake / app/ entirely — so this file must never call find_package(SDL3/OpenGL) and must
# never add an executable.
#
# SCOPE OF ITEM 22 — COMPILE AND ARCHIVE ONLY. There is deliberately NO link rule and NO executable
# target here. The link-time contract belongs to the platform-runtime item and is recorded below
# (§ LINK-TIME CONTRACT) so it does not read as forgotten:
#   -specs=${T2_3DSX_SPECS}   supplies the 9 startup symbols (3dsx_crt0.o: __apt_appid,
#       __service_ptr, __system_runflags, __system_arglist; the linker script: __tdata_align,
#       __tdata_lma, __tdata_lma_end, __tls_start, __tls_end) — a STATIC library needs none of them.
#       ★ todo-25a: the provider is the PROJECT specs file port/cmake/3ds/t2_3dsx.specs.in, configured
#       into the build tree by port/cmake/link3ds.cmake, NOT devkitPro's arm-none-eabi/lib/3dsx.specs
#       (provenance only). Two reasons, both measured: devkitPro's *link: hardcodes `-T 3dsx.ld%s`,
#       and ld CONCATENATES -T scripts, so the project script (which adds __executable_start and
#       etext — see port/cmake/3ds/t2_3ds.ld) can only take charge by replacing that *link: line.
#   --gc-sections -Map          ·  --wrap=linearAlloc --wrap=linearMemAlign --wrap=linearFree
#       (the __real_linear* aliases are LINKER-generated, not library members: 0 hits in libctru.a)
#   LIBS  -L<T2_LIBCTRU>/lib -L<T2_PORTLIBS>/lib <T2_BUILD>/libcitro3d.a -lctru -lz -lm
#   3dsxtool to produce the .3dsx
#   NO --allow-multiple-definition, ever: a duplicate symbol must stay a hard error (past boot-hang).
#
# PATH RULE — the configure is `cmake -S port`, so the SOURCE DIRECTORY IS `port` itself. A relative
# name in target_sources / set_source_files_properties resolves against the current source dir, i.e.
# `port/src/x.c` would silently mean `port/port/src/x.c` and apply to nothing. Every path below is
# absolute via T2_PORT_DIR / T2_C3D_DIR.
#
# DEVKITPRO PATH RULE — T2_DEVKITPRO / T2_LIBCTRU / T2_PORTLIBS / T2_DEVKITARM_BIN / T2_TOOLS_BIN have
# exactly ONE owner: the committed toolchain file (port/cmake/toolchains/devkitarm-3ds.cmake), which
# is always loaded under T2_BUILD_3DS=ON. This file only READS them — it must NOT re-declare them and
# must NOT repeat the toolchain fallback (single owner; the toolchain file's fallback block is the only
# permitted devkitPro base-dir default, so no devkitPro base-dir path is written in this file).

set(T2_PORT_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
set(T2_C3D_DIR  "${CMAKE_CURRENT_SOURCE_DIR}/../lib/citro3d")   # T2's vendored citro3d
set(T2_GEN      "${CMAKE_BINARY_DIR}/gen/shaders")

# One string, NOT a CMake list: it is interpolated into the `sh -c` script in the shader rule below,
# and a list serialises with ';' and breaks the command. Value = the reference Makefile.3ds ARCH line.
set(T2_ARCH "-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft")

# ── flag sets from the reference Makefile.3ds WARN/OPT/MATH lines, split by language where the
#    reference's single line is C-only (see the condition-4 note under T2_3DS_WARN) ──────────────────
set(T2_3DS_OPT  -O2 -ffunction-sections -fdata-sections -mword-relocations)
# ★ item-22 review condition 4 — SIX of the eight WARN options are C/OBJC-ONLY, and cc1plus says so
# once per option for this target's single C++ TU:
#   cc1plus: warning: command-line option '-Wno-implicit-int' is valid for C/ObjC but not for C++
# Measured on the clean cross build (devkitARM gcc/g++ 15.2.0): exactly 6 such lines, all from
# gfx_citro3d.cpp.obj, for -Wno-implicit-int, -Wno-implicit-function-declaration, -Wno-int-conversion,
# -Wno-incompatible-pointer-types, -Wno-return-mismatch, -Wno-declaration-missing-parameter-type.
# `-Wno-builtin-declaration-mismatch` is NOT in that list (cc1plus accepts it), and `-w` is
# language-neutral, so those two stay common and the six move behind a language generator expression.
# The C compile still receives all eight — the split removes a diagnostic about the FLAGS, it does not
# remove a flag from the language that needs it.
set(T2_3DS_WARN   -w -Wno-builtin-declaration-mismatch)
set(T2_3DS_WARN_C -Wno-implicit-int -Wno-implicit-function-declaration -Wno-int-conversion
                  -Wno-incompatible-pointer-types -Wno-return-mismatch
                  -Wno-declaration-missing-parameter-type)
set(T2_3DS_MATH -fno-math-errno)
# ARCH itself comes from CMAKE_{C,CXX}_FLAGS_INIT in the toolchain file, so it is not repeated here.

# ══════════════════════════════ 1. t2_citro3d — the vendored library ══════════════════════════════
# Compiled with citro3d's OWN flags, mirroring devkitPro's prebuilt libcitro3d.a producer, and linked
# as an ARCHIVE (not loose objects): base.c has weak light-env / proctex / gas hooks and loose objects
# let the strong lightenv.c versions win, pulling dead code in. Deliberately absent from C3D_CFLAGS:
# no -I<portlibs>, no -I<gdx>, no -DPLATFORM_*, and NO -fno-short-enums — the library uses the
# toolchain's default (packed) enums and its internal structs hold enum fields.
file(GLOB T2_C3D_SRC CONFIGURE_DEPENDS "${T2_C3D_DIR}/source/*.c")
file(GLOB T2_C3D_MATH CONFIGURE_DEPENDS "${T2_C3D_DIR}/source/maths/*.c")
add_library(t2_citro3d STATIC ${T2_C3D_SRC} ${T2_C3D_MATH})
target_compile_options(t2_citro3d PRIVATE
    -marm -mword-relocations -g -O2 -ffunction-sections -fdata-sections -fomit-frame-pointer
    -fno-math-errno -std=gnu17 -Wall -Wno-sizeof-array-div)
target_compile_definitions(t2_citro3d PRIVATE NDEBUG=1 __3DS__ CITRO3D_BUILD)
target_include_directories(t2_citro3d PUBLIC  "${T2_C3D_DIR}/include")
target_include_directories(t2_citro3d PRIVATE "${T2_C3D_DIR}/gdx" "${T2_LIBCTRU}/include")
# Do NOT add ${T2_C3D_DIR}/source to this target's interface either: citro3d's private headers
# (internal.h, gdx_submit.h) stay out of the game-side include path. The one game TU that needs
# internal.h gets it per-source, below.

# ══════════════════════════════ 2. t2_native3ds — the backend ═════════════════════════════════════
# HAL core + the imported C3D backend. The GL-only pieces (tgfx_gl.c, glad, gfx_opengl.cpp,
# t2_window_sdl2.cpp) are NOT here. No executable target in item 22.
add_library(t2_native3ds STATIC
    # shared HAL core (3DS-aware via PLATFORM_3DS)
    "${T2_PORT_DIR}/src/tgfx_common.c"
    "${T2_PORT_DIR}/src/tgfx_frame.c"
    "${T2_PORT_DIR}/src/tgfx_resid.c"
    "${T2_PORT_DIR}/src/turok_env.c"
    "${T2_PORT_DIR}/src/turok_statetrace.c"
    "${T2_PORT_DIR}/src/t2_cc_selectors.c"
    "${T2_PORT_DIR}/native/t2_render_globals.c"
    # the imported 3DS backend
    "${T2_PORT_DIR}/src/tgfx_c3d.c"
    "${T2_PORT_DIR}/src/c3d_ctx_3ds.c"
    "${T2_PORT_DIR}/src/linheap_3ds.c"
    "${T2_PORT_DIR}/fast3d/gfx_3ds.c"
    "${T2_PORT_DIR}/fast3d/gfx_citro3d.cpp"
    # T2-owned link ledger (todo-22; rows retired by todo-25b — see the file header): the rows whose
    # real owners arrived were DELETED there, never shadowed (plan §5.3 F4).
    "${T2_PORT_DIR}/src/t2_plat3ds_stub.c"
    # todo-25b platform runtime (owners of the retired ledger rows):
    #   t2_config_3ds.c — the config port: the 10 g_cfg_* knobs with the reference defaults restored,
    #                     a small sdmc cfg loader, and the runtime knobs (rom/arena/frames/capture).
    #   t2_sys3ds.c     — boot log (gated + unconditional channels, LightLock-serialised), heap
    #                     probes, input3dsScan, the real turokGfxRenderFrame ordinal, __stacksize__.
    "${T2_PORT_DIR}/src/t2_config_3ds.c"
    "${T2_PORT_DIR}/src/t2_sys3ds.c"
    # T2-owned todo-24 runtime pieces (COMPILE-AND-ARCHIVE only; the link that makes them live is todo-25):
    #   t2_heapsplit_3ds.c — adaptive __system_allocateHeaps + the real g_heap* telemetry (moved out of
    #                          the stub); pure split arithmetic lives in include/t2_heap_split_model.h.
    #   t2_capture_3ds.c   — frame-locked framebuffer→PPM capture writer (frame trigger wired at todo-25).
    "${T2_PORT_DIR}/src/t2_heapsplit_3ds.c"
    "${T2_PORT_DIR}/src/t2_capture_3ds.c"
    # todo-25a link providers (the two names the GL-only half of the bridge leaves undefined on this
    # target): the VOID context hooks whose host definitions live in the excluded
    # fast3d/t2_window_sdl2.cpp, and the retained FLOAT mesh creators, which exist only in the GL
    # backend (port/src/gl/04_resources.inc) while C3D builds fmt 0 only. Both files state the
    # behavioural consequence (T2_SKIN_MESH must stay OFF on 3DS) — read them before changing this.
    "${T2_PORT_DIR}/src/t2_glctx_3ds.c"
    "${T2_PORT_DIR}/src/tgfx_mesh_f_3ds.c"
    # T2-owned header, listed so it is tracked with the target (no object is produced for it)
    "${T2_PORT_DIR}/include/tgfx_cc_mux.h")

target_compile_definitions(t2_native3ds PUBLIC
    PLATFORM_PORT=1 PLATFORM_3DS=1 __3DS__ _3DS TUROK_GBI_DL=0)

# Include order matters: ${T2_GEN} FIRST so the generated *_shbin.h win over the committed copies in
# fast3d/shaders (the reference regenerates in-tree; T2 must not write into the source tree).
# tgfx_pica_tile.h lives in port/include, NOT in fast3d/shaders.
target_include_directories(t2_native3ds PUBLIC
    "${T2_GEN}"                          # 1 generated shader headers (win)
    "${T2_PORT_DIR}/include"             # 2 HAL headers + tgfx_pica_tile.h
    "${T2_PORT_DIR}/src"                 # 3 tgfx_matreg.h (included by tgfx_c3d.c)
    "${T2_PORT_DIR}/fast3d"              # 4 gfx_rendering_api.h & co.
    "${T2_PORT_DIR}/fast3d/shaders"      # 5 committed *.v.pica + committed *_shbin.h
    "${T2_C3D_DIR}/include"              # 6 public citro3d (c3d.h, gpu/*.h)
    "${T2_C3D_DIR}/gdx"                  # 7 c3d_gdx.h, c3d_gdx_scan.h
    "${T2_LIBCTRU}/include"              # 8 libctru
    "${T2_PORTLIBS}/include")            # 9 portlibs (citro3d itself does not need it)
target_link_libraries(t2_native3ds PUBLIC t2_citro3d)

# ENUM-SIZE SPLIT — the trap with a measured falsifier.
# Game C TUs need -fno-short-enums (devkitARM defaults to PACKED enums, which breaks the game's -1
# enum sentinels and mis-lays every struct with an enum field). C++ does NOT get it (the reference
# CXXBASE omits it), and neither does citro3d. A target-wide flag would hit gfx_citro3d.cpp too, so
# this is a generator expression on the language, not a plain flag.
target_compile_options(t2_native3ds PRIVATE
    ${T2_3DS_OPT} ${T2_3DS_WARN} ${T2_3DS_MATH}
    $<$<COMPILE_LANGUAGE:C>:-std=gnu11;-fcommon;-fno-strict-aliasing;-fwrapv;-fno-short-enums>
    $<$<COMPILE_LANGUAGE:C>:${T2_3DS_WARN_C}>
    $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++20;-fno-rtti;-fno-exceptions>)

# The ONE C TU that must be back on packed enums, plus citro3d's private include, per-source. GCC is
# last-flag-wins, so appending -fshort-enums after the target flag is enough; a per-source
# INCLUDE_DIRECTORIES lands BEFORE the target's -I. This TU reads citro3d's private context, whose
# layout depends on the library's enum size — it is a game-side file built with the library's flags.
# The matching falsifier is the _Static_assert(sizeof(C3D_Context) == 0x2d0) inside the file: the
# c3d_ctx.h asserts on C3D_Tex/C3D_TexEnv pass under BOTH flags and catch nothing.
set_source_files_properties("${T2_PORT_DIR}/src/c3d_ctx_3ds.c" PROPERTIES
    COMPILE_OPTIONS     "-fshort-enums"
    INCLUDE_DIRECTORIES "${T2_C3D_DIR}/source")

# ══════════════════════════════ 3. t2_c3d_shaders — picasso + bin2s ══════════════════════════════
# Both generated headers are real OUTPUTs of the command that writes them (not merely OBJECT_DEPENDS:
# OBJECT_DEPENDS states a requirement but not a producer, so a cold ninja hard-errors on the missing
# header and, when the file happens to exist, silently stops rebuilding the consumer when the shader
# changes). Both generated .o are real target sources. The .o are produced by the same command, so
# nothing can link before they exist.
file(MAKE_DIRECTORY ${T2_GEN})
foreach(SRC tgfx_native gfx_citro3d)
    add_custom_command(
        OUTPUT  ${T2_GEN}/${SRC}.shbin ${T2_GEN}/${SRC}_shbin.h ${T2_GEN}/${SRC}_shbin.o
        COMMAND ${T2_TOOLS_BIN}/picasso -o ${T2_GEN}/${SRC}.shbin
                ${T2_PORT_DIR}/fast3d/shaders/${SRC}.v.pica
        # VERBATIM IS REQUIRED: without it CMake/Ninja escapes the quoted pipeline so /bin/sh receives
        # it split, and the cold build dies with `…/arm-none-eabi-gcc … -x assembler -c - -o …_shbin.o:
        # not found`. bin2s prints a benign `end of file in comment; newline inserted` and still
        # exits 0 — expected, do not "fix" the pipeline over it.
        COMMAND sh -c "${T2_TOOLS_BIN}/bin2s -a 4 -H ${T2_GEN}/${SRC}_shbin.h ${T2_GEN}/${SRC}.shbin | ${T2_DEVKITARM_BIN}/arm-none-eabi-gcc ${T2_ARCH} -x assembler -c - -o ${T2_GEN}/${SRC}_shbin.o"
        VERBATIM
        DEPENDS ${T2_PORT_DIR}/fast3d/shaders/${SRC}.v.pica
        COMMENT "picasso+bin2s ${SRC}")
    list(APPEND T2_SHADER_GEN_OUT ${T2_GEN}/${SRC}.shbin ${T2_GEN}/${SRC}_shbin.h)
    list(APPEND T2_SHADER_GEN_O   ${T2_GEN}/${SRC}_shbin.o)
endforeach()
add_custom_target(t2_c3d_shaders DEPENDS ${T2_SHADER_GEN_OUT} ${T2_SHADER_GEN_O})
set_source_files_properties(${T2_SHADER_GEN_O} PROPERTIES GENERATED TRUE)
target_sources(t2_native3ds PRIVATE ${T2_SHADER_GEN_O})
add_dependencies(t2_native3ds t2_c3d_shaders)
# …and OBJECT_DEPENDS in addition, so the two consumers re-scan the header they #include. Never the
# only mechanism (that is the reproduced cold-build failure above).
set_source_files_properties("${T2_PORT_DIR}/src/tgfx_c3d.c"
    PROPERTIES OBJECT_DEPENDS ${T2_GEN}/tgfx_native_shbin.h)
set_source_files_properties("${T2_PORT_DIR}/fast3d/gfx_citro3d.cpp"
    PROPERTIES OBJECT_DEPENDS ${T2_GEN}/gfx_citro3d_shbin.h)
