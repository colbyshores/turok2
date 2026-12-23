/* t2_glctx_3ds.c — 3DS definitions for the two GL-context hooks of the native renderer bridge.
 *
 * WHY THIS FILE EXISTS.  `port/game/t2native_render.c` calls the two context hooks unconditionally
 * (`t2_gl_make_current_here()` at :441, `t2_gl_release_current()` at :475) because on the host the
 * renderer runs against a real GL context that belongs to the window thread. Their only host
 * definitions live in `port/fast3d/t2_window_sdl2.cpp`, which is EXCLUDED from the 3DS image
 * (port/cmake/c3d.cmake:78-79 — no SDL, no GL on this target), so both names are undefined at link
 * without a 3DS provider.
 *
 * WHY NO-OP IS CORRECT HERE, NOT A PLACEHOLDER.  The 3DS backend has no current-context concept at
 * all: `tgfx_c3d.c` submits to citro3d's command buffer, which is not thread-local state, and the
 * HAL frame lifecycle (`tgfx_frame.c`) owns ordering. There is nothing to make current and nothing
 * to release, so the honest implementation is empty — it is not a stub standing in for missing work.
 *
 * SIGNATURE: `void`, not `int`. The declarations are `extern void t2_gl_make_current_here(void)` /
 * `extern void t2_gl_release_current(void)` (t2native_render.c:407-408, t2native_app.c:17-18); an
 * `int` stub would mismatch the prototype in the caller's TU.
 *
 * STATUS: compile-and-link provider. NOT_TESTED on device (todo-25b/c own boot and capture).
 */

void t2_gl_make_current_here(void) { }

void t2_gl_release_current(void) { }
