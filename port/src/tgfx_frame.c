/* tgfx_frame.c -- frame glue: window and rendering-API init, the per-frame target bind + clear +
 * native frame-clear wash, and the present, through the window manager and rendering API that
 * turok_gfx.c selects (gfx_3ds + gfx_citro3d on 3DS, an SDL2/EGL/OSMesa window + gfx_opengl on PC).
 * The game emits no display list and turokGfxRun walks none, so this is the whole frame lifecycle. */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfx_api.h"
#include "turok_gfx.h"
#include "turok_statetrace.h"

extern int   g_turok_internal_w, g_turok_internal_h;   /* config.c */
extern float g_turok_aspect;                           /* published for camera.c */
extern int32_t gScreenWidth, gScreenHeight;            /* Turok 2 game-space resolution (480x360 in mode 0) */

struct GfxDimensions gfx_current_window_dimensions;
struct GfxDimensions gfx_current_dimensions;

int g_turok_proj_is_2d = 0;   /* 2D-ortho projection classification (tgfx_common feeds it) */
static int32_t s_window_pos_x, s_window_pos_y;
static struct GfxWindowManagerAPI *s_wapi;
static struct GfxRenderingAPI     *s_rapi;
static int s_using_internal_res;
static int s_frame_open_done;

static int s_live;
int gfx_is_live(void) { return s_live; }

void gfx_init(const struct GfxInitSettings *settings)
{
    s_wapi = settings->wapi;
    s_rapi = settings->rapi;
    s_wapi->init(&settings->window_settings);
    s_rapi->init();
    s_rapi->update_framebuffer_parameters(0, settings->window_settings.width,
                                          settings->window_settings.height, 1, false, true, true, true);
    gfx_current_dimensions.internal_mul = 1;
    gfx_current_dimensions.width  = settings->window_settings.width;
    gfx_current_dimensions.height = settings->window_settings.height;
    gfx_current_dimensions.aspect_ratio =
        (float) gfx_current_dimensions.width / (float) gfx_current_dimensions.height;
    gfx_current_window_dimensions.aspect_ratio = gfx_current_dimensions.aspect_ratio;
    s_live = 1;
}

void gfx_start_frame(void)
{
    tgfx_statetrace_frame_advance();
    s_wapi->handle_events();
    s_wapi->get_dimensions(&gfx_current_window_dimensions.width, &gfx_current_window_dimensions.height,
                           &s_window_pos_x, &s_window_pos_y);
    if (gfx_current_window_dimensions.height == 0) gfx_current_window_dimensions.height = 1;
    gfx_current_window_dimensions.aspect_ratio =
        (float) gfx_current_window_dimensions.width / (float) gfx_current_window_dimensions.height;
    gfx_current_dimensions = gfx_current_window_dimensions;
    if (gfx_current_dimensions.aspect_ratio > 0.1f) g_turok_aspect = gfx_current_dimensions.aspect_ratio;
    s_using_internal_res = (g_turok_internal_w > 0 && g_turok_internal_h > 0 &&
        ((uint32_t) g_turok_internal_w  != gfx_current_window_dimensions.width ||
         (uint32_t) g_turok_internal_h != gfx_current_window_dimensions.height));
    if (s_using_internal_res) {
        gfx_current_dimensions.width  = (uint32_t) g_turok_internal_w;
        gfx_current_dimensions.height = (uint32_t) g_turok_internal_h;
        gfx_current_dimensions.aspect_ratio = (float) g_turok_internal_w / (float) g_turok_internal_h;
        g_turok_aspect = gfx_current_dimensions.aspect_ratio;
    }
    s_frame_open_done = 0;
}

/* The frame-open act: target bind, clear and the native frame-clear wash, called from
 * turokGfxRun. */
void tgfx_native_frame_open(void)
{
    int first = !s_frame_open_done;
    if (first) {
        /* The window manager's frame begin (binds or creates the render target on headless backends). */
        if (!s_wapi->start_frame()) return;
        s_rapi->update_framebuffer_parameters(0, gfx_current_window_dimensions.width,
                                              gfx_current_window_dimensions.height, 1, false, true, true,
                                              true);
        s_rapi->start_frame();
    }
    if (s_using_internal_res) {
        s_rapi->internal_res_bind(gfx_current_dimensions.width, gfx_current_dimensions.height);
    } else {
        s_rapi->start_draw_to_framebuffer(0, (float) gfx_current_dimensions.height / 240.0f);
    }
    s_rapi->clear_framebuffer(first ? true : false, true);
    if (first) tgfx_frame_clear_apply((int) gfx_current_dimensions.width, (int) gfx_current_dimensions.height);
    s_frame_open_done = 1;
}

void gfx_end_frame(void)
{
    if (s_using_internal_res && s_rapi->internal_res_present) {
        int win_w = (int) gfx_current_window_dimensions.width;
        int win_h = (int) gfx_current_window_dimensions.height;
        float internal_aspect = gfx_current_dimensions.aspect_ratio;
        float window_aspect = win_h > 0 ? (float) win_w / (float) win_h : internal_aspect;
        int dst_w, dst_h, dst_x, dst_y;
        if (internal_aspect > window_aspect) {
            dst_w = win_w; dst_h = (int) (win_w / internal_aspect + 0.5f);
            dst_x = 0;     dst_y = (win_h - dst_h) / 2;
        } else {
            dst_h = win_h; dst_w = (int) (win_h * internal_aspect + 0.5f);
            dst_y = 0;     dst_x = (win_w - dst_w) / 2;
        }
        { uint32_t screen_fb = s_wapi->get_screen_framebuffer ? s_wapi->get_screen_framebuffer() : 0;
          s_rapi->internal_res_present(screen_fb, dst_x, dst_y, dst_w, dst_h); }
    }
    s_rapi->end_frame();
    s_wapi->swap_buffers_begin();
    s_wapi->swap_buffers_end();
    s_rapi->finish_render();
}

/* Viewport/scissor conversion: game space (gScreenWidth x gScreenHeight, currently 480x360)
 * scaled to the current GL dimensions (gfx_current_dimensions, 640x480) with a Y flip.
 *
 * Mirror the Fast3D oracle exactly. AdjustVIewportOrScissor (interpreter.cpp) multiplies the
 * float x/y/width/height by RATIO_X/RATIO_Y independently, then the GL SetViewport/SetScissor
 * truncates each toward zero. So each edge is trunc(coord*ratio) and each extent is
 * trunc(extent*ratio) -- NOT ceil(right)-floor(left). The old +0.999f ceiling on the right/bottom
 * made the rect 1px too wide whenever the scaled extent had a fraction: the main-camera scissor
 * 479*640/480 = 638.67 became 639, but the oracle truncates to 638. */
static void tgfx_adjust_rect(int *x, int *y, int *w, int *h)
{
    float sw = gScreenWidth > 0 ? (float) gScreenWidth : 320.0f;
    float sh = gScreenHeight > 0 ? (float) gScreenHeight : 240.0f;
    float rx = (float) gfx_current_dimensions.width / sw;
    float ry = (float) gfx_current_dimensions.height / sh;
    int x1 = (int) ((float) (*x) * rx);
    int y1 = (int) ((sh - (float) (*y)) * ry);
    int w1 = (int) ((float) (*w) * rx);
    int h1 = (int) ((float) (*h) * ry);
    *x = x1; *y = y1; *w = w1; *h = h1;
}
void turok_gfx_viewport_rect(const short vscale[4], const short vtrans[4], int out[4])
{
    float width = 2.0f * vscale[0] / 4.0f;
    float height = 2.0f * vscale[1] / 4.0f;
    out[0] = (int) ((vtrans[0] / 4.0f) - width / 2.0f);
    out[1] = (int) ((vtrans[1] / 4.0f) + height / 2.0f);
    out[2] = (int) width; out[3] = (int) height;
    tgfx_adjust_rect(&out[0], &out[1], &out[2], &out[3]);
}
void turok_gfx_scissor_rect(int ulx, int uly, int lrx, int lry, int out[4])
{
    out[0] = ulx; out[1] = lry; out[2] = lrx - ulx; out[3] = lry - uly;
    tgfx_adjust_rect(&out[0], &out[1], &out[2], &out[3]);
}
