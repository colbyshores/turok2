/* t2_vp_harness.c — todo 16 §5C: the SYNTHETIC split-screen staging/replay harness.
 *
 * Proves the RENDERER SEAM ONLY (per-record viewport/scissor + the screen-space classification),
 * not game-side 2P correctness: no env/arg forces a live 2-camera list in the game (PLAN §7 F-1/F-2
 * stay open follow-ups), so this harness stages two "views" directly through the staging API and
 * pixel-checks the replay. It links t2_native + SDL3 + GL and does NOT link turok2_game.
 *
 * Manual init (PLAN §5C.1): tgfx_native_init -> gfx_init(gfx_sdl2_wm, gfx_opengl_api) -> tgfx_init
 * -> gfx_start_frame. T2NativeApp_Init is NOT used: it references the game-lib selftests
 * (T2R_RenderModesSelftest/T2R_TextureSelftest), unresolved on a t2_native-only link. The same
 * holds for t2_native_env_f3pt/t2_native_env_point (defined in the game bridge TU, referenced by
 * gl/05_material.inc) — stubbed off here — and for gScreenWidth/gScreenHeight (game Video.c).
 *
 * gfx_sdl2_wm ALWAYS creates a real window (no offscreen mode): run under DISPLAY=:601 (NEVER :1).
 *
 * Usage: t2_vp_harness [horiz|vert|ndc|degen|zerovp|cull|ctrldegen] [out.ppm]
 *   horiz/vert   split layouts, fixed or control arm (env TUROK_NATIVE_VPSCGLOBAL=1)
 *   ndc          viewport != scissor: NDC fill -> full target, 3D -> record vp (exact counts)
 *   degen        degenerate record scissor -> CLIP-ALL (red draws nothing)
 *   zerovp       zero record viewport -> full-target fallback (red covers the target)
 *   cull         GL_CULL_FACE restored after QUADS_NDC/LINES draws
 *   ctrldegen    control arm + degenerate globals -> pre-fix carry (skip glViewport, scissor off)
 * Every mode defines expectations for BOTH arms (edge modes: the control arm substitutes the final
 * build-time globals — ndc red=left half, degen scissor-disabled red=full, zerovp skip-glViewport
 * into the injected 320x240 = 76800, cull coincides). ctrldegen is control-only and exits rc=2
 * with a clear message when the env is not armed. Control detection uses
 * turokEnvHasWord(..., "1") — TUROK_NATIVE_VPSCGLOBAL=0 runs FIXED expectations (matching the
 * renderer's parse). Exit 0 = all pixel assertions PASS.
 *
 * Deviations from PLAN §5C.3 (documented, harness-only, needed for falsifiable assertions):
 *  - the NDC fill uses a DISTINCT prim colour (green) and a depth-OFF draw state, staged BEFORE
 *    the 3D draw in each view. With the plan's "same material/drawstate" (opaque red, depth on)
 *    the NDC fill would cover the 3D draw in the same colour inside the scissor, and the plan's
 *    own assertions ("view A's 3D appears only in A's rect", "the NDC quad covers exactly the
 *    scissored half regardless of the full-target viewport") could not be measured.
 *  - the plan's unresolved-symbol list omitted t2_native_env_f3pt/point; stubbed here (0 = off).
 *    todo-20 added three more of the same kind (t2_native_env_qlit/qfog/texgentrunc), also stubbed
 *    0 = off, so the harness keeps exercising the un-armed default.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfx_api.h"
#include "turok_gfx.h"
#include "turok_env.h"
#include "t2native.h"
#include "glad/glad.h"

extern struct GfxWindowManagerAPI gfx_sdl2_wm;
extern struct GfxRenderingAPI gfx_opengl_api;

/* Game-side globals the renderer references; the game lib is NOT linked here. */
int32_t gScreenWidth = 480, gScreenHeight = 360;
int t2_native_env_f3pt(void) { return 0; }
int t2_native_env_point(void) { return 0; }
/* todo-20: the GL material-bind path also reads the CPU-lighting / TEXGEN A/B accessors, which live
 * in the game bridge TU that is NOT linked here. Stubbed OFF, which is their default: the harness
 * asserts the un-armed renderer behaviour, exactly as the f3pt/point stubs above do. */
int t2_native_env_qlit(void) { return 0; }
int t2_native_env_qfog(void) { return 0; }
int t2_native_env_texgentrunc(void) { return 0; }

#define TW 640
#define TH 480

/* The staging matrix flags are PRIVATE macros in tgfx_common.c (TUROK_G_MTX_PROJECTION 0x01,
 * TUROK_G_MTX_LOAD 0x02): the harness passes the numbers. The STAGING stack (s_nmtx_*) is what
 * the record's MP is captured from — the GL backend's tgfx_set_projection/tgfx_load_matrix are
 * NOT used by replay. Identity MP => the NDC-space verts below land directly on the viewport. */
#define FLAG_PROJ_LOAD 0x03
#define FLAG_MV_LOAD   0x02

static void ident(float m[16])
{
    memset(m, 0, 16 * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

/* Copy of the static t2_write_ppm body from t2native_app.c:73-89 (static there, not exported).
 * Split here: read_back() keeps the pixels for the assertions, write_ppm() writes them. */
static unsigned char *read_back(int w, int h)
{
    unsigned char *rgb = (unsigned char *) malloc((size_t) w * (size_t) h * 3);
    if (!rgb) return NULL;
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadBuffer(GL_BACK);
    glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, rgb);
    return rgb;
}

static int write_ppm(const char *path, int w, int h, const unsigned char *rgb)
{
    FILE *fp = fopen(path, "wb");
    int y;
    if (!fp) return 0;
    fprintf(fp, "P6\n%d %d\n255\n", w, h);
    for (y = h - 1; y >= 0; y--) fwrite(rgb + (size_t) y * (size_t) w * 3, 1, (size_t) w * 3, fp);
    fclose(fp);
    return 1;
}

/* Count red / green pixels in the GL-orientation rect [x0,x1) x [y0,y1) (row 0 = bottom). */
static long count_kind(const unsigned char *rgb, int w, int red, int x0, int y0, int x1, int y1)
{
    long n = 0;
    int x, y;
    for (y = y0; y < y1; y++) {
        for (x = x0; x < x1; x++) {
            const unsigned char *p = rgb + ((size_t) y * (size_t) w + (size_t) x) * 3;
            if (red) { if (p[0] > 128 && p[1] < 64 && p[2] < 64) n++; }
            else     { if (p[1] > 128 && p[0] < 64 && p[2] < 64) n++; }
        }
    }
    return n;
}

static long count_kind_outside(const unsigned char *rgb, int w, int red,
                               const int ra[4], const int rb[4])
{
    long n = 0;
    int x, y;
    for (y = 0; y < TH; y++) {
        for (x = 0; x < TW; x++) {
            const unsigned char *p = rgb + ((size_t) y * (size_t) w + (size_t) x) * 3;
            int in = (x >= ra[0] && x < ra[0] + ra[2] && y >= ra[1] && y < ra[1] + ra[3]) ||
                     (x >= rb[0] && x < rb[0] + rb[2] && y >= rb[1] && y < rb[1] + rb[3]);
            int hit = red ? (p[0] > 128 && p[1] < 64 && p[2] < 64)
                          : (p[1] > 128 && p[0] < 64 && p[2] < 64);
            if (hit && !in) n++;
        }
    }
    return n;
}

int main(int argc, char **argv)
{
    const char *mode = (argc > 1) ? argv[1] : "horiz";
    const char *out  = (argc > 2) ? argv[2] : "/tmp/t2out/vp_harness.ppm";
    const int vert = (strcmp(mode, "vert") == 0);
    const int split = (strcmp(mode, "horiz") == 0 || vert);
    /* C4 (deepseek): detection MUST match the renderer's parse — turokEnvHasWord(...,"1") — so
     * TUROK_NATIVE_VPSCGLOBAL=0 (or any other value) runs the FIXED expectations, not the control
     * ones (a bare getenv() != NULL made "=0" a false FAIL). */
    const int control = turokEnvHasWord(TENV_NATIVE_VPSCGLOBAL, "1");
    struct GfxInitSettings settings;
    float idm[16];
    TGfxMaterial mat, matg;
    TGfxDrawState st3d, stndc;
    TGfxVtxDyn ndc[4];
    TGfxVtxDyn tri[6];
    int va[4], vb[4];          /* view A / view B rects (GL bottom-up), per CCameraPool__Advance */
    int a3d[4], b3d[4];        /* where the 3D draws must land in the FIXED arm */
    unsigned char *rgb;
    long redA, redB, redOut, grnA, grnB, grnOut;
    int fails = 0, i;

    /* Settings.unk1B==0 -> horizontal split (top/bottom); ==1 -> vertical split (left/right). */
    if (vert) { va[0] = 0;   va[1] = 0; va[2] = 320; va[3] = 480;
                vb[0] = 320; vb[1] = 0; vb[2] = 320; vb[3] = 480; }
    else      { va[0] = 0;   va[1] = 240; va[2] = 640; va[3] = 240;
                vb[0] = 0;   vb[1] = 0;   vb[2] = 640; vb[3] = 240; }
    /* Fixed arm: view A's 3D (NDC x -1..0) under A's viewport, view B's (x 0..1) under B's. */
    if (vert) { a3d[0] = 0;   a3d[1] = 0;   a3d[2] = 160; a3d[3] = 480;
                b3d[0] = 480; b3d[1] = 0;   b3d[2] = 160; b3d[3] = 480; }
    else      { a3d[0] = 0;   a3d[1] = 240; a3d[2] = 320; a3d[3] = 240;
                b3d[0] = 320; b3d[1] = 0;   b3d[2] = 320; b3d[3] = 240; }

    memset(&settings, 0, sizeof settings);
    settings.wapi = &gfx_sdl2_wm;
    settings.rapi = &gfx_opengl_api;
    settings.window_settings.title = "t2_vp_harness";
    settings.window_settings.width = TW;
    settings.window_settings.height = TH;
    settings.window_settings.centered = false;
    settings.window_settings.allow_hidpi = false;
    tgfx_native_init();
    gfx_init(&settings);
    tgfx_init();
    gfx_start_frame();          /* populates gfx_current_dimensions — MUST precede frame_open */

    /* Material per PLAN §5C.3: opaque primitive red, no texture. */
    memset(&mat, 0, sizeof mat);
    mat.key.combine = (uint16_t) TGFX_CC_PRIMITIVE;
    mat.key.render  = (uint16_t) TGFX_RM_FOG_SHADE_A_OPA_SURF_AA;   /* OPAQUE (not the XLU id 0) */
    mat.key.flags   = 0;
    mat.tex = TGFX_NULL; mat.tex1 = TGFX_NULL;
    mat.prim[0] = 255; mat.prim[1] = 0; mat.prim[2] = 0; mat.prim[3] = 255;
    mat.env[0] = mat.env[1] = mat.env[2] = mat.env[3] = 0;
    /* NDC fill: same everything, distinct colour (green) — see the deviation note up top. */
    matg = mat; matg.prim[0] = 0; matg.prim[1] = 255;

    /* Draw state per PLAN §5C.3: the X-aspect triple must be the identity with asc != 0 (asc==0
     * collapses x=(ao*w+x)*asc/arat to 0 and the visible test would fail); opaque depth for the
     * 3D draws; the NDC fill stages depth-off so it paints over the cleared target. */
    memset(&st3d, 0, sizeof st3d);
    st3d.fog[3] = 255;
    st3d.ao = 0.0f; st3d.asc = 1.0f; st3d.arat = 1.0f; st3d.afb = 0;
    st3d.dt = 1; st3d.du = 1; st3d.dc = 1; st3d.dsp = 0; st3d.zm = 0;   /* ZMODE_OPA */
    st3d.gf = 0; st3d.df = 0; st3d.cy2 = 0;
    if (st3d.asc == 0.0f) { fprintf(stderr, "[vpharness] PRECONDITION st.asc != 0 violated\n"); return 2; }
    stndc = st3d; stndc.dt = 0; stndc.du = 0; stndc.dc = 0;

    /* NDC quad corners: ul, ll, ur, lr — the strip order tgfx_draw_dyn_mvp's QUADS_NDC branch
     * expects (same as tgfx_native_stage_tint_state). */
    for (i = 0; i < 4; i++) {
        ndc[i].x = (i == 0 || i == 1) ? -1.0f : 1.0f;
        ndc[i].y = (i == 0 || i == 2) ? -1.0f : 1.0f;
        ndc[i].z = 0.0f; ndc[i].u = 0.0f; ndc[i].v = 0.0f;
        ndc[i].rgba[0] = 0; ndc[i].rgba[1] = 255; ndc[i].rgba[2] = 0; ndc[i].rgba[3] = 255;
    }

    /* A full-target NDC fill (green) and a full-NDC 3D rect (red), reused by the edge modes. */
    static const float yy[6] = { -1.0f, -1.0f, 1.0f, -1.0f, 1.0f, 1.0f };
    static const float xx[6] = { 0, 1, 1, 0, 1, 0 };
    TGfxVtxDyn lin[2];
    for (int k = 0; k < 6; k++) {
        tri[k].x = xx[k] ? 1.0f : -1.0f;
        tri[k].y = yy[k];
        tri[k].z = 0.0f; tri[k].u = 0.0f; tri[k].v = 0.0f;
        tri[k].rgba[0] = 255; tri[k].rgba[1] = 0; tri[k].rgba[2] = 0; tri[k].rgba[3] = 255;
    }
    lin[0].x = -0.5f; lin[0].y = -0.5f; lin[1].x = 0.5f; lin[1].y = 0.5f;
    for (int k = 0; k < 2; k++) {
        lin[k].z = 0.0f; lin[k].u = 0.0f; lin[k].v = 0.0f;
        lin[k].rgba[0] = 0; lin[k].rgba[1] = 255; lin[k].rgba[2] = 0; lin[k].rgba[3] = 255;
    }
    if (split) {
        for (i = 0; i < 2; i++) {
            const int *v = i ? vb : va;
            const float x0n = i ? 0.0f : -1.0f, x1n = i ? 1.0f : 0.0f;
            tgfx_set_viewport(v[0], v[1], v[2], v[3]);
            tgfx_set_scissor(v[0], v[1], v[2], v[3]);
            ident(idm);
            turok_native_walk_matrix(FLAG_PROJ_LOAD, idm);
            turok_native_walk_matrix(FLAG_MV_LOAD, idm);
            /* NDC fill first (see deviation note): full-target effective vp, clipped by this view's
             * scissor ONLY. */
            tgfx_native_stage_dyn_state(ndc, 4, &matg, TGFX_PRIM_QUADS_NDC, &stndc);
            /* 3D draw: view A covers NDC x -1..0, view B 0..1 (identity MP), under this view's
             * viewport. */
            for (int k = 0; k < 6; k++) {
                tri[k].x = xx[k] ? x1n : x0n;
                tri[k].y = yy[k];
            }
            tgfx_native_stage_dyn_state(tri, 6, &mat, TGFX_PRIM_TRIS, &st3d);
        }
    } else if (strcmp(mode, "ndc") == 0) {
        /* C3: viewport != scissor. Record vp = LEFT half (a camera rect), scissor = FULL target.
         * The NDC fill must take the FULL target (only the record scissor clips); a buggy replay
         * that used the record vp would fill only the left half. The 3D draw under the SAME rects
         * must take the record vp (left half) — the two classifications in one frame. */
        tgfx_set_viewport(0, 0, 320, 480);
        tgfx_set_scissor(0, 0, TW, TH);
        ident(idm);
        turok_native_walk_matrix(FLAG_PROJ_LOAD, idm);
        turok_native_walk_matrix(FLAG_MV_LOAD, idm);
        tgfx_native_stage_dyn_state(ndc, 4, &matg, TGFX_PRIM_QUADS_NDC, &stndc);
        tgfx_native_stage_dyn_state(tri, 6, &mat, TGFX_PRIM_TRIS, &st3d);
    } else if (strcmp(mode, "degen") == 0) {
        /* C3: executor degenerate-scissor CLIP-ALL. A valid green NDC fill first (proves the frame
         * is not blank), then a full-target 3D draw staged under a ZERO scissor -> draws NOTHING
         * (pre-fix a collapsed scissor left s_sc stale; the record now clips all). */
        tgfx_set_viewport(0, 0, TW, TH);
        tgfx_set_scissor(0, 0, TW, TH);
        ident(idm);
        turok_native_walk_matrix(FLAG_PROJ_LOAD, idm);
        turok_native_walk_matrix(FLAG_MV_LOAD, idm);
        tgfx_native_stage_dyn_state(ndc, 4, &matg, TGFX_PRIM_QUADS_NDC, &stndc);
        tgfx_set_scissor(0, 0, 0, 0);
        tgfx_native_stage_dyn_state(tri, 6, &mat, TGFX_PRIM_TRIS, &st3d);
    } else if (strcmp(mode, "zerovp") == 0) {
        /* C3: zero-viewport fallback. A 3D draw staged under a ZERO record vp + full scissor must
         * fall back to the FULL target (invisible-3D-trap note), not vanish and not shrink. */
        tgfx_set_viewport(0, 0, 0, 0);
        tgfx_set_scissor(0, 0, TW, TH);
        ident(idm);
        turok_native_walk_matrix(FLAG_PROJ_LOAD, idm);
        turok_native_walk_matrix(FLAG_MV_LOAD, idm);
        tgfx_native_stage_dyn_state(tri, 6, &mat, TGFX_PRIM_TRIS, &st3d);
    } else if (strcmp(mode, "cull") == 0) {
        /* C2: the QUADS_NDC/LINES branches disable culling for their draw; the state must be
         * RESTORED so a following mesh/draw keeps the cull state it had. Enable cull here, draw an
         * NDC quad + a LINES pair (both cull-disabled during their draw), then assert cull is still
         * enabled after the replay (and the draws actually rendered). */
        tgfx_set_viewport(0, 0, TW, TH);
        tgfx_set_scissor(0, 0, TW, TH);
        ident(idm);
        turok_native_walk_matrix(FLAG_PROJ_LOAD, idm);
        turok_native_walk_matrix(FLAG_MV_LOAD, idm);
        tgfx_native_stage_dyn_state(ndc, 4, &matg, TGFX_PRIM_QUADS_NDC, &stndc);
        tgfx_native_stage_dyn_state(lin, 2, &matg, TGFX_PRIM_LINES, &stndc);
        glEnable(GL_CULL_FACE);
    } else if (strcmp(mode, "ctrldegen") == 0) {
        /* C5: control arm with DEGENERATE final globals reproduces the PRE-FIX executor: a
         * degenerate global SKIPPED glViewport (draws land at the pre-frame full-target viewport)
         * and a degenerate scissor DISABLED the scissor test. Staging is the ndc mode's; the
         * globals are collapsed AFTER staging so the control snapshot is {0,0,0,0}/{0,0,0,0}.
         * Without the carry the control arm would clip-all and paint NOTHING. */
        if (!control) {
            fprintf(stderr, "[vpharness] ctrldegen must run with TUROK_NATIVE_VPSCGLOBAL=1\n");
            return 2;
        }
        tgfx_set_viewport(0, 0, 320, 480);
        tgfx_set_scissor(0, 0, TW, TH);
        ident(idm);
        turok_native_walk_matrix(FLAG_PROJ_LOAD, idm);
        turok_native_walk_matrix(FLAG_MV_LOAD, idm);
        tgfx_native_stage_dyn_state(ndc, 4, &matg, TGFX_PRIM_QUADS_NDC, &stndc);
        tgfx_native_stage_dyn_state(tri, 6, &mat, TGFX_PRIM_TRIS, &st3d);
        tgfx_set_viewport(0, 0, 0, 0);
        tgfx_set_scissor(0, 0, 0, 0);
    } else {
        fprintf(stderr, "[vpharness] usage: %s [horiz|vert|ndc|degen|zerovp|cull|ctrldegen] [out.ppm]\n", argv[0]);
        return 2;
    }

    tgfx_native_frame_open();
    /* zerovp hardening (deepseek final cond. 2): leave a NON-full GL viewport active when replay
     * starts. With the zero-vp fallback in native_effective_clip the executor receives the full
     * target and paints 307200; if the fallback (or its wiring) were removed, the zero evp would
     * reach the executor's control-carry skip branch and the draw would land in the injected
     * 320x240 viewport (76800) — the assertion below then FAILs instead of passing vacuously.
     * The control arm deliberately takes that skip path, so its expected count is 76800. */
    const int zinject = (strcmp(mode, "zerovp") == 0);
    if (zinject) glViewport(0, 0, 320, 240);
    tgfx_native_replay_all();
    if (zinject) glViewport(0, 0, TW, TH);   /* tidy: readback is viewport-independent anyway */
    glFinish();

    rgb = read_back(TW, TH);
    if (!rgb) { fprintf(stderr, "[vpharness] readback failed\n"); return 2; }
    if (!write_ppm(out, TW, TH, rgb)) { fprintf(stderr, "[vpharness] ppm write failed\n"); return 2; }

    if (!split) {
        /* ---- edge modes: exact pixel-count assertions ---- */
        /* Edge modes carry EXPLICIT expectations for BOTH arms (deepseek final cond. 2): the
         * control arm substitutes the final build-time globals (ndc: vp=left/sc=full; degen:
         * vp=full/sc=degenerate -> carry disables the scissor; zerovp: vp=degenerate -> carry
         * skips glViewport into the injected 320x240; cull: globals are the full target, so the
         * arms coincide). No edge mode runs fixed expectations blind under control. */
        if (strcmp(mode, "ndc") == 0) {
            long redL = count_kind(rgb, TW, 1, 0, 0, 320, TH);
            long redR = count_kind(rgb, TW, 1, 320, 0, TW, TH);
            long grnL = count_kind(rgb, TW, 0, 0, 0, 320, TH);
            long grnR = count_kind(rgb, TW, 0, 320, 0, TW, TH);
            fprintf(stderr, "[vpharness] mode=ndc arm=%s redL=%ld redR=%ld greenL=%ld greenR=%ld\n",
                    control ? "control" : "fixed", redL, redR, grnL, grnR);
            if (!control) {
                /* NDC fill -> FULL target (right half stays green); 3D -> record vp (left half,
                 * drawn over the green). A replay using the record vp for the NDC fill: greenR=0. */
                if (redL != 153600 || redR != 0 || grnR != 153600 || grnL != 0) {
                    fprintf(stderr, "[vpharness] FAIL: NDC classification (want red=left half 153600, "
                                    "green=right half 153600)\n"); fails++;
                }
            } else {
                /* control: BOTH draws clip to vp=left half -> green fills the left half, the red
                 * 3D (full NDC) covers it entirely. */
                if (redL != 153600 || redR != 0 || grnL != 0 || grnR != 0) {
                    fprintf(stderr, "[vpharness] FAIL: control ndc (want red=left half 153600, "
                                    "green=0)\n"); fails++;
                }
            }
        } else if (strcmp(mode, "degen") == 0) {
            long red = count_kind(rgb, TW, 1, 0, 0, TW, TH);
            long grn = count_kind(rgb, TW, 0, 0, 0, TW, TH);
            fprintf(stderr, "[vpharness] mode=degen arm=%s red=%ld green=%ld\n",
                    control ? "control" : "fixed", red, grn);
            if (!control) {
                if (red != 0) { fprintf(stderr, "[vpharness] FAIL: degenerate scissor must clip ALL\n"); fails++; }
                if (grn != 307200) { fprintf(stderr, "[vpharness] FAIL: valid NDC fill must cover the target\n"); fails++; }
            } else {
                /* control: final globals vp=full (valid), sc=DEGENERATE -> the carry DISABLES the
                 * scissor test (pre-fix), so the red 3D draws everywhere over the green fill. */
                if (red != 307200 || grn != 0) {
                    fprintf(stderr, "[vpharness] FAIL: control degen (want red=307200 green=0 — "
                                    "degenerate global disables the scissor)\n"); fails++;
                }
            }
        } else if (strcmp(mode, "zerovp") == 0) {
            long red = count_kind(rgb, TW, 1, 0, 0, TW, TH);
            fprintf(stderr, "[vpharness] mode=zerovp arm=%s red=%ld\n",
                    control ? "control" : "fixed", red);
            if (!control) {
                if (red != 307200) { fprintf(stderr, "[vpharness] FAIL: zero record vp must fall back to the "
                                                "full target (307200, not the injected 320x240)\n"); fails++; }
            } else {
                /* control: degenerate global vp -> carry SKIPS glViewport -> the draw lands in the
                 * injected 320x240 viewport (76800). This is the pre-fix behaviour the arm exists
                 * to reproduce; it also proves the injection is live (a reset viewport would give
                 * 307200). */
                if (red != 76800) { fprintf(stderr, "[vpharness] FAIL: control zerovp (want 76800 in the "
                                        "injected viewport — pre-fix skip-glViewport carry)\n"); fails++; }
            }
        } else if (strcmp(mode, "cull") == 0) {
            long grn = count_kind(rgb, TW, 0, 0, 0, TW, TH);
            int cull_after = glIsEnabled(GL_CULL_FACE);
            fprintf(stderr, "[vpharness] mode=cull arm=%s green=%ld cull_after_replay=%d\n",
                    control ? "control" : "fixed", grn, cull_after);
            /* cull mode's final globals are the full target (valid vp+sc), so the control arm
             * substitutes the same rects — expectations coincide with the fixed arm. */
            if (grn <= 0) { fprintf(stderr, "[vpharness] FAIL: NDC/line draws must render (cull off during them)\n"); fails++; }
            if (!cull_after) { fprintf(stderr, "[vpharness] FAIL: GL_CULL_FACE not restored by the dyn executor\n"); fails++; }
        } else if (strcmp(mode, "ctrldegen") == 0) {
            long red = count_kind(rgb, TW, 1, 0, 0, TW, TH);
            long grn = count_kind(rgb, TW, 0, 0, 0, TW, TH);
            fprintf(stderr, "[vpharness] mode=ctrldegen arm=control red=%ld green=%ld\n", red, grn);
            /* Pre-fix carry: degenerate globals -> no viewport change (full target), scissor test
             * OFF -> the green NDC fill covers the target, then the full-NDC red 3D covers it all.
             * Without the carry (clip-all/zero-vp applied) NOTHING would be painted. */
            if (red != 307200 || grn != 0) {
                fprintf(stderr, "[vpharness] FAIL: control arm must reproduce pre-fix degenerate-global "
                                "handling (want red=307200 green=0)\n"); fails++;
            }
        }
    } else if (!control) {
        /* FIXED arm: each view's 3D lands only in its own rect; each NDC fill spans the full
         * target but is clipped to its scissor, so green covers exactly the two halves. */
        redA   = count_kind(rgb, TW, 1, a3d[0], a3d[1], a3d[0] + a3d[2], a3d[1] + a3d[3]);
        redB   = count_kind(rgb, TW, 1, b3d[0], b3d[1], b3d[0] + b3d[2], b3d[1] + b3d[3]);
        redOut = count_kind_outside(rgb, TW, 1, a3d, b3d);
        grnA   = count_kind(rgb, TW, 0, va[0], va[1], va[0] + va[2], va[1] + va[3]);
        grnB   = count_kind(rgb, TW, 0, vb[0], vb[1], vb[0] + vb[2], vb[1] + vb[3]);
        grnOut = count_kind_outside(rgb, TW, 0, va, vb);
        fprintf(stderr, "[vpharness] mode=%s arm=fixed redA=%ld redB=%ld redOut=%ld greenA=%ld greenB=%ld greenOut=%ld\n",
                mode, redA, redB, redOut, grnA, grnB, grnOut);
        if (redA <= 0) { fprintf(stderr, "[vpharness] FAIL: view A 3D not visible in its rect\n"); fails++; }
        if (redB <= 0) { fprintf(stderr, "[vpharness] FAIL: view B 3D not visible in its rect\n"); fails++; }
        if (redOut != 0) { fprintf(stderr, "[vpharness] FAIL: red outside the two 3D rects (viewport leak)\n"); fails++; }
        if (grnA <= 0 || grnB <= 0) { fprintf(stderr, "[vpharness] FAIL: NDC fill missing in a view half\n"); fails++; }
        if (grnOut != 0) { fprintf(stderr, "[vpharness] FAIL: green outside the scissored halves (scissor leak)\n"); fails++; }
    } else {
        /* CONTROL arm (TUROK_NATIVE_VPSCGLOBAL=1): every draw replays at the LAST build-time rect
         * (view B's) — the pre-fix behaviour. View A's half must stay unpainted. */
        long paintA = count_kind(rgb, TW, 1, va[0], va[1], va[0] + va[2], va[1] + va[3]) +
                      count_kind(rgb, TW, 0, va[0], va[1], va[0] + va[2], va[1] + va[3]);
        long paintB = count_kind(rgb, TW, 1, vb[0], vb[1], vb[0] + vb[2], vb[1] + vb[3]) +
                      count_kind(rgb, TW, 0, vb[0], vb[1], vb[0] + vb[2], vb[1] + vb[3]);
        long paintOut = count_kind_outside(rgb, TW, 1, vb, vb) + count_kind_outside(rgb, TW, 0, vb, vb);
        fprintf(stderr, "[vpharness] mode=%s arm=control paintA=%ld paintB=%ld paintOutB=%ld\n",
                mode, paintA, paintB, paintOut);
        if (paintA != 0) { fprintf(stderr, "[vpharness] FAIL: control arm painted view A (expected the last-rect bug)\n"); fails++; }
        if (paintB <= 0) { fprintf(stderr, "[vpharness] FAIL: control arm painted nothing in view B\n"); fails++; }
        if (paintOut != 0) { fprintf(stderr, "[vpharness] FAIL: control arm painted outside the last rect\n"); fails++; }
    }

    fprintf(stderr, "[vpharness] %s (%s)\n", fails ? "FAIL" : "PASS", out);
    return fails ? 1 : 0;
}
