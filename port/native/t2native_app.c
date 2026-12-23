/* PC host integration for the Turok-native renderer (window + frame lifecycle). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfx_api.h"
#include "turok_gfx.h"
#include "turok_env.h"
#include "t2native.h"
#include "t2native_app.h"
#include "glad/glad.h"

extern struct GfxWindowManagerAPI gfx_sdl2_wm;
extern struct GfxRenderingAPI gfx_opengl_api;

extern void t2_window_host_events(bool on);
extern bool t2_window_create(const struct GfxWindowInitSettings *set);
extern void t2_gl_make_current_here(void);
extern void t2_gl_release_current(void);
static int s_ready = 0;

int T2NativeApp_Init(const struct T2NativeAppWindow *win)
{
    struct GfxInitSettings settings;
    if (s_ready) return 1;
    memset(&settings, 0, sizeof settings);
    settings.wapi = &gfx_sdl2_wm;
    settings.rapi = &gfx_opengl_api;
    settings.window_settings.title = "Turok 2: Seeds of Evil";
    settings.window_settings.width = (uint32_t) win->width;
    settings.window_settings.height = (uint32_t) win->height;
    settings.window_settings.x = win->x;
    settings.window_settings.y = win->y;
    settings.window_settings.centered = !win->positioned;
    settings.window_settings.allow_hidpi = true;
    t2_window_host_events(win->hostEvents != 0);
    if (!t2_window_create(&settings.window_settings)) return 0;
    tgfx_native_init();
    gfx_init(&settings);
    tgfx_init();
    /* The PD-revision 4 ownership self-test needs a live GL context (created by gfx_init, proven
     * current by tgfx_init compiling its shaders) AND a clean resource ledger, so it runs here -
     * after the backend is up but before the first frame and before the game stages any draws.
     * clip/frame run earlier inside tgfx_native_init (pure math, no backend). */
    if (turokEnvHasWord(TENV_SELFTEST, "owner"))
        tgfx_owner_selftest();
    /* The render-mode selftest needs no GL (pure word composition through the game's emit path),
     * but runs here with the others: after the backend is up, before the first frame. It lives in
     * the game bridge TU (t2native_render.c) because it drives Render_SetRenderModeId (game lib)
     * and reads the HAL's last render-mode word. */
    if (turokEnvHasWord(TENV_SELFTEST, "rendermodes"))
        T2R_RenderModesSelftest();
    /* The texture selftest (todo-13) is pure too (clamp dims + env table + HUD mask decode); it
     * lives in the game bridge TU beside the render-mode test because it drives t2_hud_decode and
     * the CI4+IA16 clamp helpers in t2native_render.c. */
    if (turokEnvHasWord(TENV_SELFTEST, "tex"))
        T2R_TextureSelftest();
    /* The decoder selftest (todo-18) is pure (synthetic packed streams through the unified decode
     * core -- no GL, no capture); it lives in the game bridge TU beside the others because it drives
     * the static t2_packed_decode / scanner helpers in t2native_render.c. */
    if (turokEnvHasWord(TENV_SELFTEST, "decoder"))
        T2R_DecoderSelftest();
    /* The skinmesh selftest (todo-19) needs the GL backend live (retained float mesh create/
     * update/AABB) but stages NO draws: it runs here, after tgfx_init, before the first frame. */
    if (turokEnvHasWord(TENV_SELFTEST, "skinmesh"))
        T2R_SkinMeshSelftest();
    /* The todo-20 CPU-lighting / TEXGEN selftest is pure (shade-rounding and texgen-grid vectors
     * through the static helpers in the game bridge TU) and needs no GL. The TUROK_NATIVE_LITZERO
     * half of the same `lit` word runs earlier, inside tgfx_native_init, where the HAL's static
     * light state lives. */
    if (turokEnvHasWord(TENV_SELFTEST, "lit"))
        T2R_LightSelftest();
    /* The combine-selector selftest (todo-21) is pure (raw-word re-decode + pinned invariants on the
     * generated table) and needs no GL, so it runs with the other table tests before the first frame. */
    if (turokEnvHasWord(TENV_SELFTEST, "recipes"))
        T2R_CcSelectorsSelftest();
    gfx_start_frame();
    s_ready = 1;
    return 1;
}

void *T2NativeApp_Window(void)
{
    return gfx_sdl2_wm.get_window_handle();
}

void T2NativeApp_FrameStart(void)
{
    if (!s_ready) return;
    t2_gl_make_current_here();
    gfx_start_frame();
}

void T2NativeApp_FrameDraw(void)
{
    if (!s_ready) return;
    t2_gl_make_current_here();
    tgfx_native_frame_open();
    tgfx_native_replay_all();
}

static int t2_write_ppm(const char *path, int w, int h, bool internal)
{
    unsigned char *rgb = (unsigned char *) malloc((size_t) w * (size_t) h * 3);
    FILE *fp;
    int y;
    if (rgb == NULL) return 0;
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadBuffer(internal ? GL_COLOR_ATTACHMENT0 : GL_BACK);
    glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, rgb);
    fp = fopen(path, "wb");
    if (fp == NULL) { free(rgb); return 0; }
    fprintf(fp, "P6\n%d %d\n255\n", w, h);
    for (y = h - 1; y >= 0; y--) fwrite(rgb + (size_t) y * (size_t) w * 3, 1, (size_t) w * 3, fp);
    fclose(fp);
    free(rgb);
    return 1;
}

void T2NativeApp_FrameEnd(const char *shot_path)
{
    if (!s_ready) return;
    t2_gl_make_current_here();
    if (shot_path != NULL && *shot_path) {
        /* The game frame before gfx_end_frame scales it to the window: the back buffer, or the
         * internal target when the two sizes differ (tgfx_frame.c leaves it bound). */
        int w = (int) gfx_current_dimensions.width;
        int h = (int) gfx_current_dimensions.height;
        GLint fbo = 0;
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &fbo);
        if (w > 0 && h > 0) {
            glFinish();
            t2_write_ppm(shot_path, w, h, fbo != 0);
        }
    }
    if (getenv("T2_NO_SWAP") != NULL) {
        tgfx_native_end_frame();
        return;
    }
    gfx_end_frame();
    tgfx_native_end_frame();
}

void T2NativeApp_StageEnable(int on)
{
    tgfx_native_stage_enable(on);
}

void T2NativeApp_FrameSkip(void)
{
    if (!s_ready || tgfx_native_staged_count() == 0) return;
    t2_gl_make_current_here();
    tgfx_native_end_frame();
}

void T2NativeApp_ReleaseGL(void)
{
    if (s_ready) t2_gl_release_current();
}

void T2NativeApp_Shutdown(void)
{
    if (!s_ready) return;
    gfx_sdl2_wm.close();
    s_ready = 0;
}
