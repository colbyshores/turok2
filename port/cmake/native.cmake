# t2_native: the Turok 1 state-driven renderer (API, recipe data, GL backend, frame glue)
# plus the Turok 2 host-side bridge, built alongside the legacy GBI path.
set(T2_PORT ${CMAKE_CURRENT_LIST_DIR}/..)
add_library(t2_native STATIC
    ${T2_PORT}/src/tgfx_common.c
    ${T2_PORT}/src/tgfx_gl.c
    ${T2_PORT}/src/tgfx_frame.c
    ${T2_PORT}/src/tgfx_resid.c
    ${T2_PORT}/src/turok_env.c
    ${T2_PORT}/src/turok_statetrace.c
    ${T2_PORT}/src/t2_cc_selectors.c
    ${T2_PORT}/native/t2_render_globals.c
    ${T2_PORT}/native/t2native_app.c
    ${T2_PORT}/fast3d/glad/glad.c
    ${T2_PORT}/fast3d/gfx_opengl.cpp
    ${T2_PORT}/fast3d/t2_window_sdl2.cpp
)
target_include_directories(t2_native PUBLIC
    ${T2_PORT}/include
    ${T2_PORT}/src
    ${T2_PORT}/fast3d
)
target_compile_definitions(t2_native PUBLIC PLATFORM_PORT=1 TUROK_GBI_DL=0)
target_compile_options(t2_native PRIVATE
    -Wno-everything -Wdouble-promotion
)
target_include_directories(t2_native PRIVATE /usr/local/include)
target_link_libraries(t2_native PUBLIC m)

# todo 16 (PLAN §5C): the synthetic split-screen vp/sc harness. A standalone proof of the renderer
# seam (per-record viewport/scissor + the screen-space classification) — it links t2_native + SDL3
# + GL and NOT turok2_game (T2NativeApp_Init and the game-lib selftests stay unreferenced; the
# harness stubs the two game-lib env hooks gl/05_material.inc reads). Built with the default
# target set, never installed. Run: DISPLAY=:601 t2_vp_harness [horiz|vert] [out.ppm].
option(T2_BUILD_VP_HARNESS "Build the todo-16 split-screen staging/replay harness" ON)
if(T2_BUILD_VP_HARNESS)
    find_package(SDL3 REQUIRED CONFIG)
    find_package(OpenGL REQUIRED)
    add_executable(t2_vp_harness ${T2_PORT}/tests/t2_vp_harness.c)
    set_target_properties(t2_vp_harness PROPERTIES C_STANDARD 11)
    target_link_libraries(t2_vp_harness PRIVATE t2_native SDL3::SDL3 OpenGL::GL)
endif()
