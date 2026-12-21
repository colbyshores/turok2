# devkitarm-3ds.cmake — cross toolchain for the Nintendo 3DS renderer target (T2_BUILD_3DS=ON).
#
#   cmake -S port -B <out> -G Ninja \
#         -DCMAKE_TOOLCHAIN_FILE=$PWD/port/cmake/toolchains/devkitarm-3ds.cmake -DT2_BUILD_3DS=ON
#
# The toolchain path MUST be given absolute: CMake 3.28 resolves a RELATIVE CMAKE_TOOLCHAIN_FILE
# against the BINARY directory (and CMAKE_MODULE_PATH) — not the source dir and not the invocation
# cwd — so a bare `port/cmake/toolchains/devkitarm-3ds.cmake` silently fails to load.
#
# PATH RULE: the two compiler set() lines below are the ONLY absolute devkitPro paths allowed here
# (a toolchain file is the one place a compiler absolute path is correct). Everything else —
# picasso, bin2s, -I, -L — resolves through the T2_* cache variables, so a machine installed
# elsewhere needs one `-D T2_DEVKITPRO=...` instead of a patch. `port/cmake/c3d.cmake` contains no
# devkitPro base-dir path at all and only READS these variables (single owner).
set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR arm)
set(CMAKE_C_COMPILER   /opt/devkitpro/devkitARM/bin/arm-none-eabi-gcc)
set(CMAKE_CXX_COMPILER /opt/devkitpro/devkitARM/bin/arm-none-eabi-g++)
# Item 22 compiles and archives only; it never links a 3DS image (that is the platform-runtime item),
# so CMake's compiler check must not try to link an executable.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_C_FLAGS_INIT   "-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft")
set(CMAKE_CXX_FLAGS_INIT "-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft -fno-rtti -fno-exceptions")
# --- the T2_DEVKITPRO if/else fallback below is this file's ONLY permitted devkitPro base-dir
#     default; every other path below resolves through the T2_* cache vars ---
if(NOT DEFINED ENV{DEVKITPRO})
  set(T2_DEVKITPRO "/opt/devkitpro" CACHE PATH "devkitPro base dir (DEVKITPRO)")
else()
  set(T2_DEVKITPRO "$ENV{DEVKITPRO}" CACHE PATH "devkitPro base dir (DEVKITPRO)")
endif()
set(T2_LIBCTRU   "${T2_DEVKITPRO}/libctru"        CACHE PATH "libctru prefix")
set(T2_PORTLIBS  "${T2_DEVKITPRO}/portlibs/3ds"   CACHE PATH "3DS portlibs prefix")
set(T2_DEVKITARM_BIN "${T2_DEVKITPRO}/devkitARM/bin" CACHE PATH "devkitARM bin")
set(T2_TOOLS_BIN     "${T2_DEVKITPRO}/tools/bin"     CACHE PATH "picasso/bin2s/3dsxtool")
