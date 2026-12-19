// Minimal SDL3 window manager for the Turok 2 native renderer (PC backend).
#include <SDL3/SDL.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cmath>
#include "gfx_window_manager_api.h"

static SDL_Window *s_win;
static SDL_GLContext s_ctx;
static int s_w = 640, s_h = 480;

unsigned t2_native_buttons = 0;
int      t2_native_quit = 0;
int      t2_native_mouse_dx = 0, t2_native_mouse_dy = 0;

extern "C" void *t2_gl_get_proc(const char *name)
{
    return (void *) SDL_GL_GetProcAddress(name);
}

extern "C" void t2_gl_make_current_here(void)
{
    if (s_win && s_ctx) SDL_GL_MakeCurrent(s_win, s_ctx);
}

extern "C" void t2_gl_release_current(void)
{
    if (s_win) SDL_GL_MakeCurrent(s_win, nullptr);
}

static void wm_init(const struct GfxWindowInitSettings *set)
{
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        fprintf(stderr, "t2_window: SDL_Init(%s)\n", SDL_GetError());
        exit(1);
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    s_w = set && set->width ? (int) set->width : 640;
    s_h = set && set->height ? (int) set->height : 480;
    SDL_WindowFlags flags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    s_win = SDL_CreateWindow((set && set->title) ? set->title : "Turok 2", s_w, s_h, flags);
    if (!s_win) {
        fprintf(stderr, "t2_window: SDL_CreateWindow: %s\n", SDL_GetError());
        exit(1);
    }
    {
        const char *px = getenv("T2_WINDOW_X"), *py = getenv("T2_WINDOW_Y");
        if (px && py) SDL_SetWindowPosition(s_win, atoi(px), atoi(py));
    }
    s_ctx = SDL_GL_CreateContext(s_win);
    if (!s_ctx) {
        fprintf(stderr, "t2_window: SDL_GL_CreateContext: %s\n", SDL_GetError());
        exit(1);
    }
    SDL_GL_MakeCurrent(s_win, s_ctx);
    SDL_GL_SetSwapInterval(0);
}

static void wm_close(void)
{
    if (s_ctx) SDL_GL_DestroyContext(s_ctx);
    if (s_win) SDL_DestroyWindow(s_win);
    s_ctx = nullptr; s_win = nullptr;
}

static void wm_handle_events(void)
{
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_EVENT_QUIT) { t2_native_quit = 1; continue; }
        if (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) {
            unsigned bit = 0;
            switch (e.key.scancode) {
            case SDL_SCANCODE_W: bit = 1u << 0; break;
            case SDL_SCANCODE_S: bit = 1u << 1; break;
            case SDL_SCANCODE_A: bit = 1u << 2; break;
            case SDL_SCANCODE_D: bit = 1u << 3; break;
            case SDL_SCANCODE_J: bit = 1u << 4; break;
            case SDL_SCANCODE_K: bit = 1u << 5; break;
            case SDL_SCANCODE_LSHIFT: bit = 1u << 6; break;
            case SDL_SCANCODE_SPACE: bit = 1u << 7; break;
            case SDL_SCANCODE_RETURN: bit = 1u << 8; break;
            case SDL_SCANCODE_LEFT: bit = 1u << 9; break;
            case SDL_SCANCODE_RIGHT: bit = 1u << 10; break;
            case SDL_SCANCODE_UP: bit = 1u << 11; break;
            case SDL_SCANCODE_DOWN: bit = 1u << 12; break;
            case SDL_SCANCODE_ESCAPE: t2_native_quit = 1; break;
            default: break;
            }
            if (bit) {
                if (e.type == SDL_EVENT_KEY_DOWN) t2_native_buttons |= bit;
                else t2_native_buttons &= ~bit;
            }
        }
        if (e.type == SDL_EVENT_MOUSE_MOTION) {
            if (SDL_GetWindowRelativeMouseMode(s_win)) {
                t2_native_mouse_dx += e.motion.xrel;
                t2_native_mouse_dy += e.motion.yrel;
            }
        }
    }
}

static int wm_get_display_mode(int modenum, int *w, int *h) { (void)modenum; if (w) *w = s_w; if (h) *h = s_h; return 1; }
static int wm_get_current_display_mode(int *w, int *h) { if (w) *w = s_w; if (h) *h = s_h; return 1; }
static int wm_get_num_display_modes(void) { return 1; }
static int32_t wm_get_fullscreen_state(void) { return 0; }
static void wm_set_fullscreen_changed_callback(void (*cb)(bool)) { (void)cb; }
static void wm_set_fullscreen(bool enable) { (void)enable; }
static void wm_set_fullscreen_exclusive(bool exc) { (void)exc; }
static void wm_set_fullscreen_flag(int32_t mode) { (void)mode; }
static int32_t wm_get_fullscreen_flag_mode(void) { return 0; }
static int32_t wm_get_maximized_state(void) { return 0; }
static void wm_set_maximize(bool enable) { if (s_win) { if (enable) SDL_MaximizeWindow(s_win); else SDL_RestoreWindow(s_win); } }
static void wm_get_active_window_refresh_rate(uint32_t *r) { if (r) *r = 30; }
static void wm_set_cursor_visibility(bool visible) { (void) visible; }
static void wm_set_closest_resolution(int32_t width, int32_t height, bool center) { (void)width; (void)height; (void)center; }
static void wm_set_dimensions(uint32_t width, uint32_t height, int32_t x, int32_t y)
{
    if (s_win) { SDL_SetWindowSize(s_win, (int)width, (int)height); SDL_SetWindowPosition(s_win, x, y); }
}
static void wm_get_dimensions(uint32_t *width, uint32_t *height, int32_t *x, int32_t *y)
{
    if (!s_win) { if (width) *width = 0; if (height) *height = 0; return; }
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(s_win, &w, &h);
    if (width) *width = (uint32_t)w; if (height) *height = (uint32_t)h;
    if (x) *x = 0; if (y) *y = 0;
}
static void wm_get_centered_positions(int32_t width, int32_t height, int32_t *x, int32_t *y) { (void)width; (void)height; if (x) *x = 0; if (y) *y = 0; }
static bool wm_start_frame(void) { return true; }
static void wm_swap_begin(void) { if (s_win) SDL_GL_SwapWindow(s_win); }
static void wm_swap_end(void) {}
static double wm_get_time(void) { return (double)SDL_GetTicks() / 1000.0; }
static int32_t wm_get_target_fps(void) { return 30; }
static void wm_set_target_fps(int fps) { (void)fps; }
static bool wm_can_disable_vsync(void) { return true; }
static void *wm_get_window_handle(void) { return s_win; }
static void wm_set_window_title(const char *t) { if (s_win) SDL_SetWindowTitle(s_win, t); }
static int wm_get_swap_interval(void) { return 0; }
static bool wm_set_swap_interval(int i) { (void)i; return true; }
static uint32_t wm_get_screen_framebuffer(void) { return 0; }

extern "C" struct GfxWindowManagerAPI gfx_sdl2_wm = {
    wm_init, wm_close,
    wm_get_display_mode, wm_get_current_display_mode, wm_get_num_display_modes, wm_get_fullscreen_state,
    wm_set_fullscreen_changed_callback, wm_set_fullscreen, wm_set_fullscreen_exclusive,
    wm_set_fullscreen_flag, wm_get_fullscreen_flag_mode, wm_get_maximized_state, wm_set_maximize,
    wm_get_active_window_refresh_rate, wm_set_cursor_visibility, wm_set_closest_resolution,
    wm_set_dimensions, wm_get_dimensions, wm_get_centered_positions, wm_handle_events,
    wm_start_frame, wm_swap_begin, wm_swap_end, wm_get_time, wm_get_target_fps,
    wm_set_target_fps, wm_can_disable_vsync, wm_get_window_handle, wm_set_window_title,
    wm_get_swap_interval, wm_set_swap_interval, wm_get_screen_framebuffer,
};
