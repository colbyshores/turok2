/* Turok 2 host-side bridge to the Turok 1 state-driven renderer. */
#include "common.h"
#include "structs/batch.h"
#include "structs/texture.h"
#include "structs/light.h"
#include "globals/render.h"
#include "globals/game.h"
#include "globals/engine.h"
#include "globals/scene.h"
#include "structs/model.h"
#include "protos/iset.h"
#include "protos/cache.h"
#include "t2native.h"
#include "t2model.h"
#include "turok_gfx.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

extern void Texture_GetInfo(void **node, TextureInfo *info);
extern void *Texture_Request(s32 *texture);
extern void Model_AdvanceMorph(sptr *arg0, f32 arg1);
extern void turok_gfx_scissor_rect(int ulx, int uly, int lrx, int lry, int out[4]);
extern void turok_gfx_viewport_rect(const short vscale[4], const short vtrans[4], int out[4]);
extern unsigned char gIdentityMtx[0x40];
extern void turok_n64mtx_to_float(const void *mtx, float out[16]);
extern s32 Render_SetRenderModeId(s32 id);
extern void Render_SetupFog(void);
extern void Render_InvalidateModeCache(void);

/* geometry-mode bits (F3DEX2 standard) */
#define T2_G_ZBUFFER          0x00000001u
#define T2_G_SHADE            0x00000004u
#define T2_G_CULL_BACK        0x00000400u
#define T2_G_FOG              0x00010000u
#define T2_G_LIGHTING         0x00020000u
#define T2_G_TEXTURE_GEN      0x00040000u
#define T2_G_TEXTURE_GEN_LINEAR 0x00080000u
#define T2_G_SHADING_SMOOTH   0x00200000u

/* texture wrap bits */
#define T2_TX_MIRROR 1
#define T2_TX_CLAMP  2
extern u32 gFrameCount;
extern u32 gFrameCountGameplay;
static int s_dbg_dump508;
static u32 s_dbg_cur_flags; static s32 s_dbg_cur_tex;

/* Parse-once renderer debug configuration. Every T2_* environment toggle is read a single
 * time in t2_dbg_init() (called from T2R_FrameBegin, before any draw/material-bind path) and
 * cached here, so no per-draw / per-texture / per-material-bind path calls getenv(). Presence
 * checks are stored as 0/1; numeric toggles keep their original parse (atof / strtoul base). */
typedef struct {
    int noshadow, nohud, noskin, nodecal;
    int baseline_ia16, dump508;
    int debug_frame, debug_mat, debug_mesh, debug_skin_all, debug_floor;
    int nolitvert, nomeshcache, notexgen, nofog, nocull, skin_notexgen, nodyn;
    int f3pt, point;
    int force_aa;      /* TUROK_NATIVE_FORCE_AA=1: test hook, force gRenderAntiAlias=1 per frame */
    int rmcensus;      /* T2_RMCENSUS: log every render-mode emit (id, word, AA) and dump at exit */
    float qscale;
    int skip_exact_set;  unsigned int skip_exact;
    int skip_mat_set;    unsigned int skip_mat;
    int skip_tex_set;    int skip_tex;
} T2DbgCfg;
static T2DbgCfg s_cfg;

static float t2_dbg_qscale(void)
{
    return s_cfg.qscale;
}
static int t2_dbg_skip_mat(unsigned int flags)
{
    if (s_cfg.skip_exact_set) return flags == s_cfg.skip_exact;
    if (!s_cfg.skip_mat_set) return 0;
    return (flags & s_cfg.skip_mat) == s_cfg.skip_mat;
}

typedef struct {
    /* HAL-owned state (geometry mode, frame cycle, depth source, last render-mode word, fog)
     * is read from the HAL (tgfx_native_geom_mode / tgfx_drawstate_get_frame /
     * tgfx_drawstate_last_rendermode / tgfx_drawstate_frame_cycle_raw), not mirrored here.
     * HAL Phase 1c retired the duplicate R.geom/R.cycle/R.depth_prim/R.render_word/R.fog
     * fields and the never-read R.blend/R.tex_lut/R.fill/R.fill5551 staging fields. */
    int render_id;
    int combine_id;
    int prim_lod;
    unsigned char prim[4], env[4];
    int tex_filter;        /* G_TF_* */
    int tex_lod;           /* G_TL_* */
    int alpha_compare;     /* G_AC_* */
    int tex_on;
    TGfxTex tex;
    int tex_w, tex_h;
    int tex_clamp_s, tex_clamp_t, tex_mirror_s, tex_mirror_t;
    int tex_point, tex_nomip;
    float tex_scale_s, tex_scale_t, tex_q_s, tex_q_t;
    int tex_scales_set;
    u16 tex_scale_s_arg, tex_scale_t_arg;
    int deferred;            /* set by T2R_BeginDeferredAlpha: suppress item scaleS/scaleT override */
    /* model/texture arena */
    int mat_valid;
    u16 mat_override_scale_s, mat_override_scale_t;
} T2RState;

static T2RState R;
static int s_dbg_dbginit;

/* T2_RMCENSUS: one row per distinct (render id, word, gRenderAntiAlias) triple emitted through
 * the two T2R setters (the only render-mode chokepoints that carry the true id). The frame-init
 * walk (turok_native_walk_render_mode(0)) and the DrawModelShared fixed word are NOT counted:
 * they are not id-carrying emits (docs/decisions.md todo-11). Dumped at process exit. */
typedef struct { int id; unsigned int word; int aa; unsigned long n; } T2RmRow;
static T2RmRow s_rm_rows[128];
static int s_rm_nrows;
static void t2_rm_census(int id, unsigned int word)
{
    int i;
    if (!s_cfg.rmcensus) return;
    for (i = 0; i < s_rm_nrows; i++) {
        if (s_rm_rows[i].id == id && s_rm_rows[i].word == word && s_rm_rows[i].aa == (int) gRenderAntiAlias) {
            s_rm_rows[i].n++;
            return;
        }
    }
    if (s_rm_nrows < 128) {
        s_rm_rows[s_rm_nrows].id = id; s_rm_rows[s_rm_nrows].word = word;
        s_rm_rows[s_rm_nrows].aa = (int) gRenderAntiAlias; s_rm_rows[s_rm_nrows].n = 1;
        s_rm_nrows++;
    }
}
static void t2_rm_census_dump(void)
{
    int i, j;
    T2RmRow t;
    for (i = 1; i < s_rm_nrows; i++) {           /* insertion sort by (id, word) */
        t = s_rm_rows[i];
        for (j = i - 1; j >= 0 && (s_rm_rows[j].id > t.id ||
                 (s_rm_rows[j].id == t.id && s_rm_rows[j].word > t.word)); j--)
            s_rm_rows[j + 1] = s_rm_rows[j];
        s_rm_rows[j + 1] = t;
    }
    fprintf(stderr, "[rmcensus] %d distinct (id, aa, word) triples\n", s_rm_nrows);
    for (i = 0; i < s_rm_nrows; i++)
        fprintf(stderr, "[rmcensus] id=%2d aa=%d word=0x%08X n=%lu\n",
                s_rm_rows[i].id, s_rm_rows[i].aa, s_rm_rows[i].word, s_rm_rows[i].n);
    fflush(stderr);
}
/* ---- CI4+IA16 baseline LoadBlock clamp (todo-13 P1a/P1b) -----------------------------
 * The BASELINE (tag pre-native-baseline, src/us/code/Texture/Texture.c case 3, TARGET_PORT arm)
 * expands a fmt-3 (CI4 texels + IA16 TLUT) bank into a w*h IA16 image with
 * T2Port_TextureCI4IA16 (port/game/t2tex.c:41, which REFUSES w*h > 4096 and returns NULL — the
 * baseline then falls back to the CI4 + G_TT_IA16 TLUT path with NO truncation) and loads it with
 *   gDPLoadBlock(G_TX_LOADTILE, 0, 0, WIDTH*HEIGHT-1, ...)
 * The gDPLoadBlock macro clamps lrs to G_TX_LDBLK_MAX_TXL = 2047 (include/gbi_t2.h:103,190), so
 * the interpreter loads min(w*h, 2048) pixels (GfxDpLoadBlock: size_bytes = (lrs+1)<<1 for
 * G_IM_SIZ_16b, /tmp/t2base_build/_deps/libultraship-src/src/fast/interpreter.cpp:2454) and
 * ImportTextureIA16 (:767) uploads height = size_bytes / line_bytes, line_bytes = ((w*2)+7)>>3
 * words * 8 = w*2 for every power-of-two width the ROM uses (fmt-3 widths 16..128, census).
 * So the baseline renders h_eff = min(h, 2048/w) rows — for 64x64 that is the floor's 64x32
 * (hash 0x432c4705b079dbdf, floor_residual/FINDINGS.md F1), for 128x32 -> 16, for 32x128 -> 64.
 * The native path decodes the FULL image and truncates to the first h_eff rows (row-major, so the
 * kept rows are exactly the ones the LoadBlock loaded). Pure helper so the selftest can pin it. */
static int t2_ia16_clamped_height(int w, int h)
{
    int h_eff;
    if (w <= 0 || h <= 0) return h;
    if ((long) w * (long) h > 4096) return h;   /* T2Port_TextureCI4IA16 refuses: baseline CI fallback */
    if ((long) w * (long) h <= 2048) return h;  /* lrs never reaches the 2047 clamp */
    h_eff = 2048 / w;
    return (h_eff > 0 && h_eff < h) ? h_eff : h;
}

/* Env decision for the clamp above (default ON = baseline parity). Split out of t2_dbg_init so the
 * selftest can drive every spelling without touching the process environment. NULL = unset.
 *   unset                 -> 1 (clamp ON, default)
 *   T2_BASELINE_IA16=1    -> 1 (legacy spelling, meaning preserved)
 *   T2_BASELINE_IA16=0    -> 0 (explicit opt-out)
 *   T2_FULL_IA16=1        -> 0 (hardware-truth arm: full CI4+IA16 upload, FIDELITY.md 11/12)
 *   T2_FULL_IA16=0        -> 1 (no-op spelling of unset) */
static int t2_ia16_clamp_decide(const char *baseline_env, const char *full_env)
{
    if (baseline_env != NULL && strcmp(baseline_env, "0") == 0) return 0;
    if (full_env != NULL && strcmp(full_env, "0") != 0) return 0;
    return 1;
}

static void t2_dbg_init(void)
{
    const char *e;
    if (s_dbg_dbginit) return;
    s_dbg_dbginit = 1;
    s_cfg.noshadow = getenv("T2_NOSHADOW") != NULL;
    s_cfg.nohud = getenv("T2_NOHUD") != NULL;
    s_cfg.noskin = getenv("T2_NOSKIN") != NULL;
    s_cfg.nodecal = getenv("T2_NODECAL") != NULL;
    /* todo-13 P1a: the CI4+IA16 baseline LoadBlock clamp is the DEFAULT (the parity target is the
     * baseline Fast3D interpreter — see t2_ia16_clamp_decide / T2R_TextureLoadResource). Opt out
     * with T2_FULL_IA16=1 (hardware-truth arm: real N64 hardware loads the CI4+IA16 TLUT with no
     * truncation) or the explicit-negative spelling T2_BASELINE_IA16=0. T2_BASELINE_IA16=1 keeps
     * its old meaning (clamp ON, same as the default), so every existing recipe is unchanged. */
    s_cfg.baseline_ia16 = t2_ia16_clamp_decide(getenv("T2_BASELINE_IA16"), getenv("T2_FULL_IA16"));
    s_cfg.dump508 = getenv("T2_DUMP508") != NULL;
    s_cfg.debug_frame = getenv("T2_DEBUG_FRAME") != NULL;
    s_cfg.debug_mat = getenv("T2_DEBUG_MAT") != NULL;
    s_cfg.debug_mesh = getenv("T2_DEBUG_MESH") != NULL;
    s_cfg.debug_skin_all = getenv("T2_DEBUG_SKIN_ALL") != NULL;
    s_cfg.debug_floor = getenv("T2_DEBUG_FLOOR") != NULL;
    s_cfg.nolitvert = getenv("T2_NOLITVERT") != NULL;
    s_cfg.nomeshcache = getenv("T2_NOMESHCACHE") != NULL;
    s_cfg.notexgen = getenv("T2_NOTEXGEN") != NULL;
    s_cfg.nofog = getenv("T2_NOFOG") != NULL;
    s_cfg.nocull = getenv("T2_NOCULL") != NULL;
    s_cfg.skin_notexgen = getenv("T2_SKIN_NOTEXGEN") != NULL;
    s_cfg.nodyn = getenv("T2_NODYN") != NULL;
    s_cfg.f3pt = getenv("T2_F3PT") != NULL;
    s_cfg.point = getenv("T2_POINT") != NULL;
    e = getenv("T2_QSCALE");
    s_cfg.qscale = e ? (float) atof(e) : 1.0f;
    e = getenv("T2_SKIP_EXACT");
    if (e) { s_cfg.skip_exact_set = 1; s_cfg.skip_exact = (unsigned int) strtoul(e, NULL, 16); }
    e = getenv("T2_SKIP_MAT");
    if (e) { s_cfg.skip_mat_set = 1; s_cfg.skip_mat = (unsigned int) strtoul(e, NULL, 16); }
    e = getenv("T2_SKIP_TEX");
    if (e) { s_cfg.skip_tex_set = 1; s_cfg.skip_tex = (int) strtoul(e, NULL, 10); }
    /* Test/harness-only render-mode arms, inert by default. The forced-AA hook matches the value
     * "1" (not mere presence) and is RE-APPLIED every frame in T2R_FrameBegin: the scheduler's
     * Video_UpdateResolution (t2sched.c:147 -> Video.c:185-197) re-applies gRenderAntiAlias from
     * gVideoModeFlags while gAppliedResolution != gResolution (the first retraces after boot), so
     * a boot-time force would be overwritten; a per-frame force is idempotent and survives it. */
    e = getenv("TUROK_NATIVE_FORCE_AA");
    s_cfg.force_aa = (e != NULL && strcmp(e, "1") == 0) ? 1 : 0;
    s_cfg.rmcensus = getenv("T2_RMCENSUS") != NULL;
    if (s_cfg.rmcensus) atexit(t2_rm_census_dump);
}

/* Cross-file accessors for the GL material-bind path (gl/05_material.inc), which must not call
 * getenv() per bind. Backed by the parse-once config above; t2_dbg_init() is idempotent, so this
 * is safe even if a bind were to run before the first T2R_FrameBegin. */
int t2_native_env_f3pt(void) { t2_dbg_init(); return s_cfg.f3pt; }
int t2_native_env_point(void) { t2_dbg_init(); return s_cfg.point; }

static int t2_hud_tex_lookup(int kind, const void *img, const void *mask, int w, int h, TGfxTex *out_tex, TGfxTex *out_mask);
static int t2_tex_is_hud_cached(TGfxTex t);
static void t2_tex_drop_ref(int keep_if_hash, unsigned long long keep_hash);

static unsigned long long t2_hash_bytes(const void *p, unsigned int n)
{
    const unsigned char *b = (const unsigned char *)p;
    unsigned long long h = 14695981039346656037ULL;
    unsigned int i;
    for (i = 0; i < n; i++) {
        h ^= b[i];
        h *= 1099511628211ULL;
    }
    return h;
}

extern void t2_gl_make_current_here(void);
extern void t2_gl_release_current(void);

void T2R_FrameBegin(void)
{
    t2_dbg_init();
    if (s_cfg.force_aa && gRenderAntiAlias != 1) {
        /* TUROK_NATIVE_FORCE_AA=1 (test/harness only, inert by default): force the AA render-mode
         * arm every frame. Per-frame (not boot-time) because Video_UpdateResolution re-applies
         * gRenderAntiAlias from gVideoModeFlags on the early retraces (Video.c:193-196); the
         * cache invalid makes the next emit re-derive its word under AA=1. */
        gRenderAntiAlias = 1;
        Render_InvalidateModeCache();
    }
    t2_gl_make_current_here();
    /* The previous frame's last material texture: R.tex owns one reference and the memset below
     * drops it — route it through the retire guard (deferred release after the replay; skipped
     * frames accumulate safely until the next drawn frame's flush). */
    t2_tex_drop_ref(0, 0);
    memset(&R, 0, sizeof R);   /* also clears R.deferred (deferred-alpha staging flag) */
    R.deferred = 0;
    R.render_id = -1;
    R.combine_id = -1;
    R.tex_filter = 0;
    R.tex_lod = 0;
    R.tex_filter = 0x2000;
    R.alpha_compare = 0;
    R.prim[3] = 255;
    R.env[3] = 255;
    R.tex = TGFX_NULL;
    /* HAL owns geometry mode + last render-mode word now (Phase 1c). Reset them to the
     * RSP-init values the retired R.geom/R.render_word memset produced: geom = G_ZBUFFER
     * (rspinit_dl) and render word = 0 (RSP reset other_mode_l). */
    turok_native_walk_geometry_mode(0xFFFFFFFFu, T2_G_ZBUFFER);
    turok_native_walk_render_mode(0);
    turok_native_walk_render_id(-1);   /* HAL mirror of R.render_id (statetrace rid=) */
    tgfx_drawstate_frame_init();
    {
        int out[4];
        turok_gfx_scissor_rect(0, 0, gScreenWidth, gScreenHeight, out);
        tgfx_set_viewport(out[0], out[1], out[2], out[3]);
        tgfx_set_scissor(out[0], out[1], out[2], out[3]);
    }
    tgfx_clear_depth_rect(0, 0, gScreenWidth, gScreenHeight);
}

void T2R_FrameBuildEnd(void)
{
    t2_gl_release_current();
}

void T2R_InvalidateModeCache(void)
{
    R.render_id = -1;
    R.combine_id = -1;
    turok_native_walk_render_id(-1);
}

/* Canonical Turok 2 render-mode ids are the Render_SetRenderMode cases in
 * src/us/code/Render/Render.c: 0..30. There is no valid id outside that range, and no
 * word->id inference: every setter must carry the true id (the removed
 * t2_render_id_for_word() heuristic guessed presets from blender bits and mislabelled
 * modes; the id is game state, not a property of the word). */
#define T2_RENDER_ID_MAX 30

static void t2_fatal_render_id(const char *where, int id)
{
    fprintf(stderr, "T2R FATAL: invalid render id %d at %s\n", id, where);
    fflush(stderr);
    abort();
}

void T2R_SetRenderModeCase(int id, unsigned int word)
{
    if (id < 0 || id > T2_RENDER_ID_MAX) t2_fatal_render_id("T2R_SetRenderModeCase", id);
    R.render_id = id;
    turok_native_walk_render_id(id);
    turok_native_walk_render_mode(word);
    t2_rm_census(id, word);
}

void T2R_SetRenderModeWord(unsigned int word, int render_id)
{
    /* render_id must be the explicit canonical Render.c case id for `word`
     * (AutomapDraw/Cinema: 28; shadow passes: 23/24). No inference fallback. */
    if (render_id < 0 || render_id > T2_RENDER_ID_MAX) t2_fatal_render_id("T2R_SetRenderModeWord", render_id);
    R.render_id = render_id;
    turok_native_walk_render_id(render_id);
    turok_native_walk_render_mode(word);
    t2_rm_census(render_id, word);
}

void T2R_SetCombineModeId(int id)
{
    R.combine_id = id & 0xFFFF;
}
int T2R_DebugCombine(void) { return R.combine_id; }
int T2R_DebugRender(void) { return R.render_id; }

void T2R_SetPrimColor(int m, int r, int g, int b, int a)
{
    R.prim_lod = m & 0xFF;
    R.prim[0] = (unsigned char) r;
    R.prim[1] = (unsigned char) g;
    R.prim[2] = (unsigned char) b;
    R.prim[3] = (unsigned char) a;
}

void T2R_SetEnvColor(int r, int g, int b, int a)
{
    R.env[0] = (unsigned char) r;
    R.env[1] = (unsigned char) g;
    R.env[2] = (unsigned char) b;
    R.env[3] = (unsigned char) a;
}

void T2R_SetFogColor(int r, int g, int b, int a)
{
    (void) a;  /* HAL frame_fog forces fog alpha 255; the retired R.fog[3] mirror was never read */
    tgfx_drawstate_frame_fog((u8)r, (u8)g, (u8)b, (tgfx_native_geom_mode() & T2_G_FOG) != 0);
}

void T2R_SetFogPosition(int min, int max)
{
    tgfx_drawstate_frame_fog_position(min, max);
}

void T2R_SetGeometryMode(unsigned int clear_bits, unsigned int set_bits)
{
    const TGfxDrawState *fs;
    turok_native_walk_geometry_mode(clear_bits, set_bits);
    /* Re-publish fog with the new G_FOG gate. Fog colour comes from HAL's frame state
     * (the retired R.fog mirror is gone); geometry bits from HAL's geom mirror. */
    fs = tgfx_drawstate_get_frame();
    tgfx_drawstate_frame_fog(fs->fog[0], fs->fog[1], fs->fog[2],
                             (tgfx_native_geom_mode() & T2_G_FOG) != 0);
}

void T2R_SetCycleType(int cyc_word)
{
    tgfx_drawstate_frame_cycle((unsigned int) ((cyc_word & 3) << 20));
}

void T2R_SetTextureFilter(unsigned int filter)
{
    R.tex_filter = (int) filter;
}

void T2R_SetTextureLOD(unsigned int lod)
{
    R.tex_lod = (int) lod;
}

void T2R_SetTextureLUT(unsigned int lut)
{
    /* HAL owns texture LUT; the retired R.tex_lut mirror was never read.
     *
     * Baseline Render_BeginDeferredAlpha emits G_SETOTHERMODE_H (shift 46, len 2, data 0), i.e.
     * gDPSetTextureLUT(G_TT_NONE). That is a no-op in this decoded-texture HAL: textures are decoded
     * to RGBA32 on the CPU at bind time (t2_decode_texture / t2_hud_decode), so there is no RDP
     * colour-LUT stage to disable and no per-draw LUT mode to carry. The deferred-alpha mask
     * (sDeferredAlphaTexture, 32x32 I4) is decoded straight to RGBA32 by the kind-0 path in
     * t2_hud_decode, so G_TT_NONE has nothing to affect here. */
    (void) lut;
}

void T2R_SetAlphaCompare(unsigned int ac)
{
    R.alpha_compare = (int) ac;
}

void T2R_SetBlendColor(int r, int g, int b, int a)
{
    (void) r; (void) g; (void) b; (void) a;  /* R.blend was never read (HAL owns blend colour) */
}

void T2R_SetDepthSource(int prim)
{
    tgfx_drawstate_frame_depth_source(prim ? 1 : 0);
}

void T2R_SetTextureScale(int scaleS, int scaleT, int level, int tile, int on)
{
    (void) level; (void) tile;
    R.tex_on = on ? 1 : 0;
    R.tex_scale_s_arg = (u16) (scaleS & 0xFFFF);
    R.tex_scale_t_arg = (u16) (scaleT & 0xFFFF);
    R.tex_q_s = (float) R.tex_scale_s_arg / 65536.0f;
    R.tex_q_t = (float) R.tex_scale_t_arg / 65536.0f;
    if (R.tex_w > 0) R.tex_scale_s = R.tex_q_s / 32.0f / (float) R.tex_w;
    if (R.tex_h > 0) R.tex_scale_t = R.tex_q_t / 32.0f / (float) R.tex_h;
    R.tex_scales_set = 1;
}

void T2R_LoadMatrix(const void *mtx)
{
    if (mtx != NULL) turok_native_walk_matrix_n64(2, mtx);
}

void T2R_LoadProjection(const void *mtx)
{
    if (mtx != NULL) turok_native_walk_matrix_n64(3, mtx);
}

void T2R_SetViewport(int x, int y, int w, int h)
{
    int out[4];
    turok_gfx_scissor_rect(x, y, x + w, y + h, out);
    tgfx_set_viewport(out[0], out[1], out[2], out[3]);
}

/* Camera viewport from the N64 Vp (vscale/vtrans), mirroring the Fast3D interpreter's
 * CalcAndSetViewport (the oracle). The integer T2R_SetViewport above re-derives the rect from
 * the game's clamped inclusive screen bounds and lands 1px short at the right/bottom edge; the
 * camera publishes the true viewport in m_vp, so feed that through the one converter instead. */
void T2R_SetViewportN64(const short vscale[4], const short vtrans[4])
{
    int out[4];
    turok_gfx_viewport_rect(vscale, vtrans, out);
    tgfx_set_viewport(out[0], out[1], out[2], out[3]);
}

void T2R_SetScissor(int x0, int y0, int x1, int y1)
{
    int out[4];
    /* Todo 16 (R4-D4): NO degenerate early return. The old `x1<=x0||y1<=y0` guard left s_sc STALE
     * during a CCamera__MoveViewport collapse (a view could stage draws against the previous,
     * larger scissor). The mapped rect — including a zero or negative extent (turok_gfx_scissor_rect
     * yields NEGATIVE w/h for an inverted rect) — is stored and captured into the record; the
     * executor's clip-all test (w<=0||h<=0, run BEFORE glScissor) draws nothing for it. N64 truth:
     * a squeezed-out scissor clips, it does not carry over. */
    turok_gfx_scissor_rect(x0, y0, x1, y1, out);
    tgfx_set_scissor(out[0], out[1], out[2], out[3]);
}

void T2R_SetLookAt(const void *lookat)
{
    if (lookat != NULL) turok_native_walk_lookat_pair(lookat);
}

void T2R_Lights1(const void *lights1)
{
    if (lights1 != NULL) turok_native_walk_lights1(lights1);
}

void T2R_NumLights(int n)
{
    turok_native_walk_num_lights(n);
}

void T2R_Light(int index, const void *light)
{
    if (light != NULL) turok_native_walk_light(index, light);
}

void T2R_SetFillColor(unsigned int packed5551)
{
    (void) packed5551;  /* R.fill/R.fill5551 were never read; fill colour flows via frame clear */
}

void T2R_SetFrameClear(unsigned int fill5551, int depth)
{
    TGfxFrameClear c;
    unsigned int r = (fill5551 >> 11) & 31;
    unsigned int g = (fill5551 >> 6) & 31;
    unsigned int b = (fill5551 >> 1) & 31;
    memset(&c, 0, sizeof c);
    c.fill5551 = (r << 11) | (g << 6) | (b << 1) | (fill5551 & 1);
    c.depth = depth;
    c.lb_top = 0; c.lb_bottom = TGFX_SCREEN_HT;
    tgfx_set_frame_clear(&c);
}

void T2R_ClearFrame(int depth, unsigned int color5551)
{
    T2R_SetFrameClear(color5551, depth);
}

void T2R_StageDepthClear(void)
{
    tgfx_native_stage_depth_clear();
}

void T2R_ClearDepthRectPixels(int x0, int x1, int y0, int y1)
{
    if (x1 > x0 && y1 > y0) {
        tgfx_clear_depth_rect(x0, y0, x1, y1);
        tgfx_native_stage_depth_clear();
    }
}

void T2R_FillRectRaw(unsigned int w0, unsigned int w1)
{
    int x0 = (int) ((w1 >> 14) & 0x3FF);
    int y0 = (int) ((w1 >> 2) & 0x3FF);
    int x1 = (int) ((w0 >> 14) & 0x3FF);
    int y1 = (int) ((w0 >> 2) & 0x3FF);
    unsigned int rgba;
    if (x1 <= x0 || y1 <= y0) return;
    if ((tgfx_native_geom_mode() & T2_G_ZBUFFER) != 0 && tgfx_drawstate_frame_cycle_raw() == 3) {
        tgfx_clear_depth_rect(x0, y0, x1, y1);
        return;
    }
    T2R_DrawFillPixels(x0, y0, x1, y1,
        ((unsigned int) R.prim[3] << 24) | ((unsigned int) R.prim[2] << 16) |
        ((unsigned int) R.prim[1] << 8) | R.prim[0]);
}

void T2R_DepthClearRectRaw(unsigned int w0, unsigned int w1)
{
    int x0 = (int) ((w1 >> 14) & 0x3FF);
    int y0 = (int) ((w1 >> 2) & 0x3FF);
    int x1 = (int) ((w0 >> 14) & 0x3FF);
    int y1 = (int) ((w0 >> 2) & 0x3FF);
    if (x1 > x0 && y1 > y0) tgfx_clear_depth_rect(x0, y0, x1, y1);
}

void T2R_DrawTint(unsigned int rgba)
{
    TGfxDrawState st = *tgfx_drawstate_get_frame();
    unsigned char c[4];
    c[0] = (unsigned char) (rgba & 0xFF);
    c[1] = (unsigned char) ((rgba >> 8) & 0xFF);
    c[2] = (unsigned char) ((rgba >> 16) & 0xFF);
    c[3] = (unsigned char) ((rgba >> 24) & 0xFF);
    st.dt = 0; st.du = 0; st.dc = 0;
    tgfx_drawstate_apply_rendermode(&st, tgfx_drawstate_last_rendermode());
    tgfx_native_stage_tint_state(c, &st);
}

/* ---------- texture decode ---------- */
static unsigned int t2_be16(const unsigned char *p)
{
    return ((unsigned int) p[0] << 8) | p[1];
}

static void t2_rgba5551(unsigned int v, unsigned char *out)
{
    unsigned int r = (v >> 11) & 31, g = (v >> 6) & 31, b = (v >> 1) & 31;
    out[0] = (unsigned char) ((r * 255) / 31);
    out[1] = (unsigned char) ((g * 255) / 31);
    out[2] = (unsigned char) ((b * 255) / 31);
    out[3] = (v & 1) ? 255 : 0;
}

static void t2_ia16(unsigned int v, unsigned char *out)
{
    out[0] = out[1] = out[2] = (unsigned char) (v >> 8);
    out[3] = (unsigned char) (v & 0xFF);
}

static void t2_decode_texture(void **resource, int frame_idx, int palette_idx, unsigned char **out_rgba,
                              int *out_w, int *out_h)
{
    void *header = *resource;
    unsigned char *info = (unsigned char *) CISet__GetBlock(header, 0);
    void *frames = CISet__GetBlock(header, 1);
    void *palettes = CISet__GetBlock(header, 2);
    const unsigned char *data = (const unsigned char *) CISet__GetBlock(frames, frame_idx);
    const unsigned char *pal = NULL;
    int fmt = info[0];
    int w = 1 << info[2];
    int h = 1 << info[3];
    unsigned char *rgba;
    int x, y, i;

    if (fmt == 4) { w = 32; h = 32; }
    if (fmt == 5) { w = 64; h = 64; }
    rgba = (unsigned char *) malloc((size_t) w * (size_t) h * 4);
    if (rgba == NULL) { *out_rgba = NULL; *out_w = *out_h = 0; return; }
    if (palettes != NULL && *(s32 *) palettes > 0) {
        pal = (const unsigned char *) CISet__GetBlock(palettes, palette_idx);
    }
    switch (fmt) {
    case 0: { /* CI8, RGBA16 palette */
        unsigned char p256[256 * 4];
        for (i = 0; i < 256; i++) {
            unsigned int v = pal ? t2_be16(pal + i * 2) : 0;
            t2_rgba5551(v, p256 + i * 4);
        }
        for (i = 0; i < w * h; i++) {
            unsigned char idx = data[i];
            memcpy(rgba + i * 4, p256 + idx * 4, 4);
        }
        break;
    }
    case 1: { /* CI4, RGBA16 palette */
        unsigned char p16[16 * 4];
        for (i = 0; i < 16; i++) {
            unsigned int v = pal ? t2_be16(pal + i * 2) : 0;
            t2_rgba5551(v, p16 + i * 4);
        }
        for (i = 0; i < w * h; i++) {
            unsigned char b = data[i >> 1];
            unsigned char idx = (i & 1) ? (b & 15) : (b >> 4);
            memcpy(rgba + i * 4, p16 + idx * 4, 4);
        }
        break;
    }
    case 3: { /* CI4, IA16 palette */
        unsigned char p16[16 * 4];
        for (i = 0; i < 16; i++) {
            unsigned int v = pal ? t2_be16(pal + i * 2) : 0;
            t2_ia16(v, p16 + i * 4);
        }
        for (i = 0; i < w * h; i++) {
            unsigned char b = data[i >> 1];
            unsigned char idx = (i & 1) ? (b & 15) : (b >> 4);
            memcpy(rgba + i * 4, p16 + idx * 4, 4);
        }
        break;
    }
    case 2: /* RGBA32 */
        memcpy(rgba, data, (size_t) w * (size_t) h * 4);
        break;
    case 4: /* RGBA16 mip chain, top level 32x32, rows 64 bytes */
        for (i = 0; i < w * h; i++) {
            int xx = i % w, yy = i / w;
            unsigned int v = t2_be16(data + yy * 64 + xx * 2);
            t2_rgba5551(v, rgba + i * 4);
        }
        break;
    case 5: /* I4 mip chain, top level 64x64, rows 32 bytes */
        for (i = 0; i < w * h; i++) {
            int xx = i % w, yy = i / w;
            unsigned char b = data[yy * 32 + (xx >> 1)];
            unsigned char idx = (xx & 1) ? (b & 15) : (b >> 4);
            unsigned char v = (unsigned char) (idx * 17);
            rgba[i * 4 + 0] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = rgba[i * 4 + 3] = v;
        }
        break;
    default:
        memset(rgba, 255, (size_t) w * (size_t) h * 4);
        break;
    }
    (void) x; (void) y;
    *out_rgba = rgba;
    *out_w = w;
    *out_h = h;
}

void T2R_TextureLoadResource(void *node, int frame, int palette, int scaleS, int scaleT, int wrapS, int wrapT, int mode)
{
    unsigned char *rgba = NULL;
    int w = 0, h = 0;
    unsigned long long hash;
    (void) mode;
    t2_decode_texture((void **) node, frame, palette, &rgba, &w, &h);
    if (rgba != NULL && s_cfg.baseline_ia16) {
        /* Baseline Fast3D gDPLoadBlock 2047 clamp for CI4+IA16 (todo-13 P1a default-ON, P1b
         * generalized): EVERY fmt-3 bank with w*h > 2048 loses its bottom rows down to
         * h_eff = min(h, 2048/w) — 64x64->32 (the floor), 128x32->16, 32x128->64 (census indices
         * 28/1665 and 1806). The old quirk fired only at exactly 64x64. h_eff feeds R.tex_h and the
         * content hash below, so the UV scale divisor (R.tex_scale_t), the upload and the dedup
         * key all use the clamped height, not just the floor's 64x64 case. */
        void *hdr = *((void **) node);
        unsigned char *fi = hdr ? (unsigned char *) CISet__GetBlock(hdr, 0) : NULL;
        if (fi != NULL && fi[0] == 3) {
            int h_eff = t2_ia16_clamped_height(w, h);
            if (h_eff > 0 && h_eff < h) h = h_eff;
        }
    }
    if (s_dbg_dump508 && rgba != NULL && s_cfg.dump508) {
        static int done;
        if (!done) {
            FILE *f = fopen("/tmp/t2out/rt_tex508.ppm", "wb");
            done = 1;
            if (f) {
                fprintf(f, "P6\n%d %d\n255\n", w, h);
                for (int i = 0; i < w * h; i++) fwrite(rgba + i * 4, 1, 3, f);
                fclose(f);
                fprintf(stderr, "DUMP508 %dx%d fmtinfo=%u,%u,%u,%u,%u,%u\n", w, h, ((unsigned char*)CISet__GetBlock(node,0))[0], ((unsigned char*)CISet__GetBlock(node,0))[1], ((unsigned char*)CISet__GetBlock(node,0))[2], ((unsigned char*)CISet__GetBlock(node,0))[3], ((unsigned char*)CISet__GetBlock(node,0))[4], ((unsigned char*)CISet__GetBlock(node,0))[5]);
            }
        }
    }
    if (rgba != NULL) {
        hash = t2_hash_bytes(rgba, (unsigned int) (w * h * 4));
        hash ^= ((unsigned long long) w << 32) ^ (unsigned long long) h;
        /* Drop the reference R.tex carries BEFORE installing the new texture — at ANY dimensions.
         * The old code only dropped inside the same-size branch, so a different-size replacement
         * silently lost the old material handle (a leak). Keep-hash semantics: an ownerless
         * material create that dedups to R.tex's own handle REUSES that reference (a dedup hit
         * for an unowned create does not bump refs), so the same-hash handle must NOT be retired
         * — it is the very reference the new R.tex names. The hash folds in w/h, so a
         * different-dimension load can never match keep_hash and always retires the old handle.
         * Inside the guard (render-api §5.8 / turok-hal P6): HUD-cached handles are skipped (the
         * s_hudtex slot owns them; releasing here would free a texture the slot still hands out)
         * and dead handles are skipped; live material handles are RETIRED, never released —
         * dynamic skinned parts stage the handle without a reference and replay at frame end, so
         * freeing mid-build is a use-after-release (frame 13201's gray weapon parts). */
        t2_tex_drop_ref(1, hash);
        R.tex = tgfx_tex_create(w, h, TGFX_TF_RGBA32, rgba, hash);
        free(rgba);
    } else {
        /* decode failure / no data: the previous R.tex reference is dropped here too (it used to
         * leak — no release path existed for this branch). */
        t2_tex_drop_ref(0, 0);
        R.tex = TGFX_NULL;
    }
    R.tex_w = w;
    R.tex_h = h;
    R.tex_clamp_s = (wrapS & T2_TX_CLAMP) ? 1 : 0;
    R.tex_clamp_t = (wrapT & T2_TX_CLAMP) ? 1 : 0;
    R.tex_mirror_s = (wrapS & T2_TX_MIRROR) ? 1 : 0;
    R.tex_mirror_t = (wrapT & T2_TX_MIRROR) ? 1 : 0;
    R.tex_on = 1;
    R.tex_q_s = (float) (u16) (scaleS & 0xFFFF) / 65536.0f * t2_dbg_qscale();
    R.tex_q_t = (float) (u16) (scaleT & 0xFFFF) / 65536.0f * t2_dbg_qscale();
    R.tex_scale_s = R.tex_q_s / 32.0f / (float) (w > 0 ? w : 1);
    R.tex_scale_t = R.tex_q_t / 32.0f / (float) (h > 0 ? h : 1);
    R.tex_scale_s_arg = (u16) (scaleS & 0xFFFF);
    R.tex_scale_t_arg = (u16) (scaleT & 0xFFFF);
    R.tex_scales_set = 1;
}

void T2R_TextureOff(void)
{
    t2_tex_drop_ref(0, 0);
    R.tex_on = 0;
    R.tex = TGFX_NULL;
    R.tex_w = R.tex_h = 0;
}

/* ---------- native material setup (port of Render_SetupMaterial) ---------- */
static int t2_map_render_id(int id)
{
    switch (id) {
    case 0: return TGFX_RM_PASS_XLU_SURF;
    case 1: return TGFX_RM_FOG_SHADE_A_XLU_SURF;
    case 2: return TGFX_RM_PASS_ZB_XLU_SURF;
    case 3: return TGFX_RM_PASS_ZB_CLD_SURF;
    case 4: return TGFX_RM_FOG_SHADE_A_XLU_DECAL;
    case 5: return TGFX_RM_FOG_SHADE_A_XLU_SURF_ZUPD;
    case 6: return TGFX_RM_FOG_SHADE_A_TEX_EDGE;
    case 7: return TGFX_RM_FOG_SHADE_A_OPA_DECAL;
    case 8: return TGFX_RM_FOG_SHADE_A_OPA_INTER_AA;
    case 9: return TGFX_RM_FOG_SHADE_A_OPA_INTER_RA;
    case 10: return TGFX_RM_FOG_SHADE_A_OPA_SURF_AA;
    case 11: return TGFX_RM_FOG_SHADE_A_OPA_SURF_RA;
    case 12: return TGFX_RM_XLU_INTER;
    case 13: return TGFX_RM_ZB_CLD_SURF;
    case 14: return TGFX_RM_XLU_SURF;
    case 15: return TGFX_RM_ZB_XLU_DECAL;
    case 16: return TGFX_RM_PCL_SURF_BLEND;
    case 17: return TGFX_RM_TEX_EDGE;
    case 18: return TGFX_RM_TEX_EDGE_NODEPTH;
    case 19: return TGFX_RM_CLD_SURF;
    case 20: return TGFX_RM_NOOP;
    case 21: return TGFX_RM_XLU_SURF_NODEPTH;
    case 22: return TGFX_RM_VISCVG;
    case 23: return TGFX_RM_FOG_SHADE_A_ZB_CLD_SURF;
    case 24: return TGFX_RM_FOG_SHADE_A_ZB_XLU_DECAL;
    case 25: return TGFX_RM_PASS_XLU_SURF_2D;
    case 26: return TGFX_RM_PASS_CLD_SURF_2D;
    case 27: return TGFX_RM_T2_27;
    case 28: return TGFX_RM_T2_28;
    case 29: return TGFX_RM_T2_29;
    case 30: return TGFX_RM_T2_30;
    default: t2_fatal_render_id("t2_map_render_id", id); return TGFX_RM_NOOP;
    }
}

/* Pure tail render-mode selector, extracted verbatim from the T2R_SetupMaterial decision tree
 * (inputs: mat->flags bits 0x80/0x100/0x200/0x1000, gBlendState, gRenderZModeInter,
 * gRenderImageRead). Returns a canonical Render.c id from the reachable material-tail set
 * {1,3,4,5,6,7,8,9,10,11}; host boot (flags 0, blend 0, ZModeInter 1, ImageRead 0) selects 9
 * (OPA_INTER RA). Unit-tested over the full input matrix by T2R_RenderModesSelftest. */
int t2_pick_tail_enum(int mat_flags, int gBlendState, int gRenderZModeInter, int gRenderImageRead)
{
    int tailEnum;
    if ((mat_flags & 0x100) || gBlendState == 1 || gBlendState == 4 || gBlendState == 6) {
        if (gBlendState == 0) {
            tailEnum = 3;
            if (!(mat_flags & 0x1000)) {
                tailEnum = 1;
                if (mat_flags & 0x200) tailEnum = 4;
            }
        } else {
            tailEnum = 5;
            if (mat_flags & 0x1000) tailEnum = 3;
        }
    } else if (mat_flags & 0x80) {
        tailEnum = 6;
    } else {
        tailEnum = 7;
        if (!(mat_flags & 0x200)) {
            if (gRenderZModeInter != 0) {
                tailEnum = 9;
                if (gRenderImageRead != 0) tailEnum = 8;
            } else {
                tailEnum = 0xB;
                if (gRenderImageRead != 0) tailEnum = 10;
            }
        }
    }
    return tailEnum;
}

int T2R_SetupMaterial(void *material, int pass)
{
    Material *mat = (Material *) material;
    TextureInfo info;
    R.deferred = 0;   /* a real material setup ends any deferred-alpha staging window */
    s_dbg_cur_flags = mat->flags; s_dbg_cur_tex = mat->texture;
    void *node;
    s32 tailEnum;
    s32 a = 0, b = 0;
    s32 pass_in = pass, speed = -1;
    u32 maskS, maskT, extra, extra2, mode;
    memset(&info, 0, sizeof info);
    if (t2_dbg_skip_mat(mat->flags)) return 0;
    if (s_cfg.skip_tex_set && mat->texture == (s32) s_cfg.skip_tex) return 0;
    if ((mat->flags & 0x100) && mat->prim[3] == 0) {
        return 0;
    }
    tailEnum = -1;
    if (mat->texture != 0 && !(gEngineApp_m_Settings.cheatFlags & 0x400)) {
        node = Texture_Request(&mat->texture);
        s_dbg_cur_tex = mat->texture;
        s_dbg_dump508 = (mat->flags == 0x54c && mat->texture == 27430044);
        if (node == 0) return 0;
        Texture_GetInfo(node, &info);
        speed = info.frame->speed;
        if (pass < 0) pass = (s32) gFrameCountGameplay / info.frame->speed;
        if (info.count != 0) a = pass % info.count; else a = 0;
        if (info.palettes != 0) b = pass % info.palettes; else b = 0;
        if (mat->flags & 0x10) {
            maskS = 1u << (info.frame->shiftS + 6);
            maskT = 1u << (info.frame->shiftT + 6);
        } else {
            maskS = mat->scaleS;
            maskT = mat->scaleT;
        }
        if (mat->flags & 0x20) {
            extra = T2_TX_CLAMP; extra2 = T2_TX_CLAMP;
        } else {
            extra = 0; extra2 = 0;
        }
        if (mat->flags & 0x800) {
            extra |= T2_TX_MIRROR; extra2 |= T2_TX_MIRROR;
        }
        T2R_TextureLoadResource(node, a, b, (int) maskS, (int) maskT, (int) extra, (int) extra2, 0);
        if (mat->flags & 0x2000) T2R_SetTextureLOD(1 << 16);
        else T2R_SetTextureLOD(0);
        T2R_SetPrimColor(info.frame->lod, mat->prim[0], mat->prim[1], mat->prim[2], mat->prim[3]);
        if (mat->flags & 0x400) {
            T2R_SetEnvColor(mat->env[0], mat->env[1], mat->env[2],
                            gBlendState == 0 ? mat->prim[3] : (int) gBlendState_m_Color[3]);
            if (mat->flags & 2) {
                if (!(mat->flags & 0x1000)) T2R_SetCombineModeId(2);
                else if (gBlendState == 0) T2R_SetCombineModeId(0);
                else T2R_SetCombineModeId(1);
            } else if (!(mat->flags & 0x1000)) {
                T2R_SetCombineModeId(4);
            } else {
                T2R_SetCombineModeId(3);
            }
            CCache__Unlock(0, node);
        } else if (mat->flags & 2) {
            if (mat->flags & 0x2000) {
                switch (info.frame->kind) {
                case 4: case 5:
                    T2R_SetEnvColor(mat->env[0], mat->env[1], mat->env[2], mat->env[3]);
                    T2R_SetCombineModeId(0x23);
                    break;
                default:
                    T2R_SetCombineModeId(5);
                    break;
                }
            } else if (gBlendState == 0) {
                T2R_SetCombineModeId(6);
            } else {
                T2R_SetEnvColor((int) gBlendState_m_Color[0], (int) gBlendState_m_Color[1],
                                (int) gBlendState_m_Color[2], (int) gBlendState_m_Color[3]);
                switch (gBlendState) {
                case 1: case 2: T2R_SetCombineModeId(7); break;
                case 3: T2R_SetCombineModeId(8); break;
                case 7: T2R_SetCombineModeId(9); break;
                case 4: case 5: T2R_SetCombineModeId(10); break;
                case 6:
                    T2R_SetPrimColor(0, mat->prim[0], mat->prim[1], mat->prim[2], (int) gBlendState_m_Color[4]);
                    T2R_SetCombineModeId(0xB);
                    break;
                default: break;
                }
            }
            CCache__Unlock(0, node);
        } else {
            if (mat->flags & 0x2000) {
                switch (info.frame->kind) {
                case 4:
                    T2R_SetEnvColor(mat->env[0], mat->env[1], mat->env[2], mat->env[3]);
                    T2R_SetCombineModeId(0x25);
                    break;
                case 5:
                    T2R_SetEnvColor(mat->env[0], mat->env[1], mat->env[2], mat->env[3]);
                    T2R_SetCombineModeId(0x24);
                    break;
                default:
                    T2R_SetCombineModeId(0xC);
                    break;
                }
            } else if (gBlendState == 0) {
                T2R_SetCombineModeId(0xD);
            } else {
                T2R_SetEnvColor((int) gBlendState_m_Color[0], (int) gBlendState_m_Color[1],
                                (int) gBlendState_m_Color[2], (int) gBlendState_m_Color[3]);
                switch (gBlendState) {
                case 1: case 2: T2R_SetCombineModeId(0xE); break;
                case 3: T2R_SetCombineModeId(0xF); break;
                case 7: T2R_SetCombineModeId(9); break;
                case 4: case 5: T2R_SetCombineModeId(0x10); break;
                case 6:
                    T2R_SetPrimColor(0, mat->prim[0], mat->prim[1], mat->prim[2], (int) gBlendState_m_Color[4]);
                    T2R_SetCombineModeId(0x11);
                    break;
                default: break;
                }
            }
            CCache__Unlock(0, node);
        }
    } else {
        if (gPrimColorOverride != 0) {
            if (gPrimAlphaOverride != 0) {
                T2R_SetPrimColor(0, gPrimColorOverrideR, gPrimColorOverrideG, gPrimColorOverrideB, gPrimAlphaOverrideValue);
            } else {
                T2R_SetPrimColor(0, gPrimColorOverrideR, gPrimColorOverrideG, gPrimColorOverrideB, mat->prim[3]);
            }
        } else if (gPrimAlphaOverride != 0) {
            T2R_SetPrimColor(0, mat->prim[0], mat->prim[1], mat->prim[2], gPrimAlphaOverrideValue);
        } else {
            T2R_SetPrimColor(0, mat->prim[0], mat->prim[1], mat->prim[2], mat->prim[3]);
        }
        T2R_TextureOff();
        if (mat->flags & 2) {
            T2R_SetCombineModeId(0x12);
        } else if (gBlendState == 0) {
            T2R_SetCombineModeId(0x13);
        } else {
            T2R_SetEnvColor((int) gBlendState_m_Color[0], (int) gBlendState_m_Color[1],
                            (int) gBlendState_m_Color[2], (int) gBlendState_m_Color[3]);
            switch (gBlendState) {
            case 1: case 2: T2R_SetCombineModeId(0x14); break;
            case 3: T2R_SetCombineModeId(0x15); break;
            case 7: T2R_SetCombineModeId(0x16); break;
            case 4: case 5: T2R_SetCombineModeId(0x17); break;
            case 6:
                T2R_SetPrimColor(0, mat->prim[0], mat->prim[1], mat->prim[2], (int) gBlendState_m_Color[4]);
                T2R_SetCombineModeId(0x11);
                break;
            default: break;
            }
        }
    }
    tailEnum = t2_pick_tail_enum((int) mat->flags, (int) gBlendState,
                                 (int) gRenderZModeInter, (int) gRenderImageRead);
    if (tailEnum != -1) {
        /* Render_SetCombineMode/SetRenderMode are driven through the same raw word
         * table as Render_SetRenderMode in Render.c.  Use its id-based word builder. */
        Render_SetRenderModeId(tailEnum);
    }
    { extern u32 gFrameCount; if (s_cfg.debug_frame && gFrameCount >= 13198) {
        static struct { u32 flags; s32 tex; u8 fmt, w, h; } seen[256]; static int ns;
        int k, dup = 0;
        u8 f = (mat->texture && info.frame) ? info.frame->format : 255;
        u8 ws = (mat->texture && info.frame) ? (u8)(1 << info.frame->shiftS > 255 ? 255 : (1 << info.frame->shiftS)) : 0;
        u8 hs = (mat->texture && info.frame) ? (u8)(1 << info.frame->shiftT > 255 ? 255 : (1 << info.frame->shiftT)) : 0;
        for (k = 0; k < ns; k++) if (seen[k].flags == mat->flags && seen[k].tex == mat->texture && seen[k].fmt == f && seen[k].w == ws && seen[k].h == hs) { dup = 1; break; }
        if (!dup && ns < 256) { seen[ns].flags = mat->flags; seen[ns].tex = mat->texture; seen[ns].fmt = f; seen[ns].w = ws; seen[ns].h = hs; ns++;
            fprintf(stderr, "MATF flags=%x tex=%d fmt=%u w=%u h=%u prim=%d,%d,%d,%d env=%d,%d,%d,%d scale=%u,%u comb=%d rend=%d\n",
                mat->flags, mat->texture, f, ws, hs, mat->prim[0], mat->prim[1], mat->prim[2], mat->prim[3], mat->env[0], mat->env[1], mat->env[2], mat->env[3], mat->scaleS, mat->scaleT, R.combine_id, R.render_id);
        }
    }}
    if (s_cfg.debug_mat) {
        static struct { u32 flags; s32 tex; u16 sS, sT; u8 fmt, wsh, hsh, cnt, pal; } s_seen[1024];
        static int s_nseen;
        int k; u32 flags = mat->flags; s32 tex = mat->texture; u16 sS = mat->scaleS, sT = mat->scaleT;
        u8 fmt = (mat->texture && info.frame) ? info.frame->format : 255;
        u8 wsh = (mat->texture && info.frame) ? info.frame->shiftS : 0;
        u8 hsh = (mat->texture && info.frame) ? info.frame->shiftT : 0;
        u8 cnt = (u8)(info.count > 255 ? 255 : info.count);
        u8 pal = (u8)(info.palettes > 255 ? 255 : info.palettes);
        int dup = 0;
        for (k = 0; k < s_nseen; k++) {
            if (s_seen[k].flags == flags && s_seen[k].tex == tex && s_seen[k].sS == sS && s_seen[k].sT == sT &&
                s_seen[k].fmt == fmt && s_seen[k].wsh == wsh && s_seen[k].hsh == hsh && s_seen[k].cnt == cnt && s_seen[k].pal == pal) { dup = 1; break; }
        }
        if (!dup && s_nseen < 1024) {
            s_seen[s_nseen].flags = flags; s_seen[s_nseen].tex = tex; s_seen[s_nseen].sS = sS; s_seen[s_nseen].sT = sT;
            s_seen[s_nseen].fmt = fmt; s_seen[s_nseen].wsh = wsh; s_seen[s_nseen].hsh = hsh; s_seen[s_nseen].cnt = cnt; s_seen[s_nseen].pal = pal;
            s_nseen++;
            fprintf(stderr, "MAT flags=%x tex=%d fmt=%u w=%d h=%d cnt=%d pal=%d pass=%d(pin=%d spd=%d gfc=%u gfcp=%u) a=%d b=%d mask=%u,%u wrap=%u,%u prim=%d,%d,%d,%d env=%d,%d,%d,%d scale=%u,%u comb=%d rend=%d q=%.4f,%.4f wtex=%d,%d off=%d\n",
                flags, tex, fmt, info.frame ? (1 << wsh) : 0, info.frame ? (1 << hsh) : 0, info.count, info.palettes, pass, pass_in, speed, (unsigned)gFrameCount, (unsigned)gFrameCountGameplay, a, b, maskS, maskT, extra, extra2,
                mat->prim[0], mat->prim[1], mat->prim[2], mat->prim[3], mat->env[0], mat->env[1], mat->env[2], mat->env[3],
                mat->scaleS, mat->scaleT, R.combine_id, R.render_id, R.tex_q_s, R.tex_q_t, R.tex_w, R.tex_h, R.tex_on);
        }
    }
    mode = 0x260404;
    if (mat->flags & 0x1000) mode |= gFogGeometryMode;
    T2R_SetGeometryMode(mode, 0);
    mode = 0;
    if (!(mat->flags & 0x1000)) mode = gFogGeometryMode;
    if (gBlendState == 7) mode |= 0x20000;
    if (!(mat->flags & 0x42)) mode |= 0x20000;
    mode |= 0x200004;
    if (!(mat->flags & 4)) mode |= 0x400;
    if (mat->flags & 0x10) mode |= 0x60000;
    T2R_SetGeometryMode(0, mode);
    R.mat_valid = 1;
    return 1;
}

/* ---------- model stream helpers ---------- */
unsigned int T2Model_PackedLength(const unsigned char *packed)
{
    const unsigned char *p = packed;
    unsigned char c = *p;
    while (c != 0) {
        if (c & 0x80) {
            p += 2;
            if (*p & 0x80) p += 2;
        } else {
            switch (c & 0x60) {
            case 0x20: case 0x40: p += 2; break;
            case 0x60: p += 5; break;
            default: p += 1; break;
            }
        }
        c = *p;
    }
    return (unsigned int) (p - packed + 1);
}

unsigned int T2Model_PackedVertexCount(const unsigned char *packed)
{
    const unsigned char *p = packed;
    unsigned char c = *p;
    unsigned int total = 0;
    while (c != 0) {
        if (c & 0x80) {
            p += 2;
            if (*p & 0x80) p += 2;
        } else {
            switch (c & 0x60) {
            case 0x20: {
                unsigned int w = ((unsigned int) p[0] << 8) | p[1];
                unsigned int cnt = w & 31;
                if (cnt == 0) cnt = 32;
                total += cnt;
                p += 2;
                break;
            }
            case 0x40: p += 2; break;
            case 0x60: p += 5; break;
            default: p += 1; break;
            }
        }
        c = *p;
    }
    return total;
}

typedef struct {
    const T2ModelPart *part;
    const void *vtx_base;
    const void *bone_base;
    unsigned long long packed_hash;
    unsigned long long geom_hash;
    TGfxMesh mesh;
    void *owner;          /* stable HAL owner token (s_geo_slots reallocs, so not &slot) */
    int nv;
    int ni;
} T2GeoSlot;

static T2GeoSlot *s_geo_slots;
static int s_geo_count, s_geo_cap;

static int t2_geo_find(const T2ModelPart *part)
{
    int i;
    for (i = 0; i < s_geo_count; i++)
        if (s_geo_slots[i].part == part) return i;
    return -1;
}

static int t2_geo_slot_alloc(void)
{
    if (s_geo_count >= s_geo_cap) {
        int nc = s_geo_cap ? s_geo_cap * 2 : 256;
        T2GeoSlot *np = (T2GeoSlot *) realloc(s_geo_slots, (size_t) nc * sizeof *np);
        if (np == NULL) return -1;
        s_geo_slots = np;
        s_geo_cap = nc;
    }
    memset(&s_geo_slots[s_geo_count], 0, sizeof s_geo_slots[0]);
    /* Stable, unique owner token for the HAL owner ledger. The s_geo_slots array reallocs, so the
     * slot's own address cannot tag the ledger; a per-slot heap token stays put for the slot's whole
     * life (slots are never freed, so the token lives exactly as long as its mesh ownership). */
    s_geo_slots[s_geo_count].owner = malloc(1);
    if (s_geo_slots[s_geo_count].owner == NULL) return -1;
    return s_geo_count++;
}

/* Effective per-material UV quantiser (tex_q) for a draw, matching t2_build_material's override
 * logic exactly: base from R, replaced by the scaleS/scaleT args when either is non-zero (each
 * scaled by the T2_QSCALE debug multiplier). Kept in sync with t2_build_material so the CPU-side
 * MODIFYVTX de-quantisation uses the same q the vertex shader will apply. */
static void t2_effective_q(int scaleS, int scaleT, float *qs, float *qt)
{
    /* During the deferred-alpha pass the baseline emits no gSPTexture, so an item's scaleS/scaleT
     * must NOT override the shared mask quantiser (q=2048/65536) bound in T2R_BeginDeferredAlpha. */
    if ((scaleS | scaleT) != 0 && !R.deferred) {
        *qs = (float) (u16) (scaleS & 0xFFFF) / 65536.0f * t2_dbg_qscale();
        *qt = (float) (u16) (scaleT & 0xFFFF) / 65536.0f * t2_dbg_qscale();
    } else {
        *qs = R.tex_q_s;
        *qt = R.tex_q_t;
    }
}

/* A packed-stream MODIFYVTX (0x60) stores the raw w1 halves as already-post-scale S/T, i.e. the
 * value the interpreter computes as U = (tc*factor)>>16 == floor(tc*q). The native vertex shader
 * re-applies floor(a_uv*u_texQ), so writing the post-scale half straight into s/t double-quantises
 * it (2048 -> 256 at q=0.125). Recover a raw tc whose quantisation reproduces sm: the smallest
 * integer r with floor(r*q)==sm. q<=0 means the quantiser is off, so leave the value untouched. */
static long long t2_unquantize_uv(long long sm, float q)
{
    long long r;
    int guard;
    if (!(q > 0.0f)) return sm;
    r = (long long) __builtin_floorf((float) sm / q);
    for (guard = 0; guard < 4 && (long long) __builtin_floorf((float) r * q) < sm; guard++) r++;
    for (guard = 0; guard < 4 && r > 0 && (long long) __builtin_floorf((float) r * q) > sm; guard++) r--;
    return r;
}

static TGfxMesh t2_part_mesh(const T2ModelPart *part, const void *textures, const void *bone_base, int scaleS, int scaleT)
{
    unsigned long long packed_hash, vtx_hash, content_hash, pose_hash = 0;
    float qs, qt;
    unsigned char *packed = (unsigned char *) part + sizeof(T2ModelPart);
    const unsigned char *frame_base = (const unsigned char *) part + part->frame_rel;
    const Vtx_t *base_vtx = (const Vtx_t *) (((textures && !s_cfg.nolitvert) ? (const unsigned char *) textures : frame_base) + part->vtx_rel);
    int si = -1;
    int i;
    TGfxVtxN64 *verts = NULL;
    uint16_t *indices = NULL;
    int nv = 0, ni = 0, vcap = 0, icap = 0;
    int cache[64];
    int bone = 0;
    unsigned int vtx_cursor = 0;
    const unsigned char *p;
    unsigned char c;

    packed_hash = t2_hash_bytes(packed, part->packed_len);
    vtx_hash = t2_hash_bytes(base_vtx, part->vtx_count * (unsigned int) sizeof(Vtx_t));
    if (bone_base != NULL) {
        pose_hash = t2_hash_bytes(bone_base, 32 * 64);
    }
    content_hash = packed_hash ^ (vtx_hash * 1099511628211ULL) ^ ((unsigned long long) part->vtx_count << 48) ^
                   (pose_hash * 0x9E3779B97F4A7C15ULL);
    if (part->vtx_count == 0) content_hash ^= 0x9E3779B97F4A7C15ULL;
    /* Converted MODIFYVTX UVs depend on the effective per-material quantiser, so fold it into the
     * content hash: a part drawn under a different texture scale must not reuse a stale mesh. */
    t2_effective_q(scaleS, scaleT, &qs, &qt);
    {
        unsigned int qsb, qtb;
        memcpy(&qsb, &qs, sizeof qsb);
        memcpy(&qtb, &qt, sizeof qtb);
        content_hash ^= ((unsigned long long) qsb * 0x9E3779B97F4A7C15ULL) ^
                        ((unsigned long long) qtb * 0xC2B2AE3D27D4EB4FULL);
    }

    if (!s_cfg.nomeshcache)
    for (i = 0; i < s_geo_count; i++) {
        if (s_geo_slots[i].part == part && s_geo_slots[i].vtx_base == (const void *) base_vtx &&
            s_geo_slots[i].bone_base == bone_base && s_geo_slots[i].packed_hash == packed_hash) {
            if (s_geo_slots[i].geom_hash == content_hash && s_geo_slots[i].mesh != TGFX_NULL)
                return s_geo_slots[i].mesh;
            si = i;
            break;
        }
    }

    for (i = 0; i < 64; i++) cache[i] = -1;
    vcap = (int) part->vtx_count + (int) (part->packed_len / 2) + 16;
    icap = (int) (part->packed_len / 2) * 3 + 24;
    verts = (TGfxVtxN64 *) malloc((size_t) vcap * sizeof *verts);
    indices = (uint16_t *) malloc((size_t) icap * sizeof *indices);
    if (verts == NULL || indices == NULL) { free(verts); free(indices); return TGFX_NULL; }

    p = packed;
    c = *p;
    while (c != 0) {
        if (c & 0x80) {
            unsigned int w = ((unsigned int) p[0] << 8) | p[1];
            int a = (int) ((w >> 10) & 31), b = (int) ((w >> 5) & 31), d = (int) (w & 31);
            p += 2;
            if (cache[a] >= 0 && cache[b] >= 0 && cache[d] >= 0) {
                if (ni + 3 > icap) { icap = icap * 2 + 16; indices = (uint16_t *) realloc(indices, (size_t) icap * sizeof *indices); }
                indices[ni++] = (uint16_t) cache[a];
                indices[ni++] = (uint16_t) cache[b];
                indices[ni++] = (uint16_t) cache[d];
            }
            if (*p & 0x80) {
                w = ((unsigned int) p[0] << 8) | p[1];
                a = (int) ((w >> 10) & 31); b = (int) ((w >> 5) & 31); d = (int) (w & 31);
                p += 2;
                if (cache[a] >= 0 && cache[b] >= 0 && cache[d] >= 0) {
                    if (ni + 3 > icap) { icap = icap * 2 + 16; indices = (uint16_t *) realloc(indices, (size_t) icap * sizeof *indices); }
                    indices[ni++] = (uint16_t) cache[a];
                    indices[ni++] = (uint16_t) cache[b];
                    indices[ni++] = (uint16_t) cache[d];
                }
            }
        } else {
            switch (c & 0x60) {
            case 0x20: {
                unsigned int w = ((unsigned int) p[0] << 8) | p[1];
                int first = (int) ((w >> 5) & 31);
                int cnt = (int) (w & 31);
                if (cnt == 0) cnt = 32;
                p += 2;
                for (i = 0; i < cnt; i++) {
                    const Vtx_t *hv;
                    TGfxVtxN64 *v;
                    if (nv + 1 > vcap) { vcap = vcap * 2 + 16; verts = (TGfxVtxN64 *) realloc(verts, (size_t) vcap * sizeof *verts); }
                    if (vtx_cursor >= part->vtx_count || first + i >= 64) { if (first + i < 64) cache[first + i] = -1; continue; }
                    hv = &base_vtx[vtx_cursor++];
                    v = &verts[nv];
                    if (bone_base != NULL) {
                        float bm[16];
                        float x = (float) hv->ob[0], y = (float) hv->ob[1], z = (float) hv->ob[2];
                        turok_n64mtx_to_float((const unsigned char *) bone_base + (size_t) bone * 64, bm);
                        v->x = (int16_t) (x * bm[0] + y * bm[4] + z * bm[8] + bm[12]);
                        v->y = (int16_t) (x * bm[1] + y * bm[5] + z * bm[9] + bm[13]);
                        v->z = (int16_t) (x * bm[2] + y * bm[6] + z * bm[10] + bm[14]);
                    } else {
                        v->x = hv->ob[0]; v->y = hv->ob[1]; v->z = hv->ob[2];
                    }
                    v->flag = (uint16_t) bone;
                    v->s = hv->tc[0]; v->t = hv->tc[1];
                    memcpy(v->cn.rgba, hv->cn, 4);
                    cache[first + i] = nv++;
                }
                break;
            }
            case 0x40:
                bone = (int) p[1];
                p += 2;
                break;
            case 0x60: {
                int first = (int) (c & 31);
                unsigned int w;
                p += 1;
                w = ((unsigned int) p[0] << 24) | ((unsigned int) p[1] << 16) | ((unsigned int) p[2] << 8) | p[3];
                p += 4;
                if (cache[first] >= 0) {
                    TGfxVtxN64 v = verts[cache[first]];
                    long long rs = t2_unquantize_uv((long long) (int16_t) (w >> 16), qs);
                    long long rt = t2_unquantize_uv((long long) (int16_t) w, qt);
                    if (rs > 32767) rs = 32767; else if (rs < -32768) rs = -32768;
                    if (rt > 32767) rt = 32767; else if (rt < -32768) rt = -32768;
                    v.s = (int16_t) rs;
                    v.t = (int16_t) rt;
                    if (nv + 1 > vcap) { vcap = vcap * 2 + 16; verts = (TGfxVtxN64 *) realloc(verts, (size_t) vcap * sizeof *verts); }
                    verts[nv] = v;
                    cache[first] = nv++;
                }
                break;
            }
            default:
                p += 1;
                break;
            }
        }
        c = *p;
    }

    if (s_cfg.debug_mesh && s_dbg_cur_flags == 0x54c && s_dbg_cur_tex == 27430044) {
        static int logged; static const void *seen[64]; static int ns;
        int k, dup = 0;
        for (k = 0; k < ns; k++) if (seen[k] == part) { dup = 1; break; }
        if (!dup && ns < 64 && !logged) {
            seen[ns++] = part;
            fprintf(stderr, "MESH part=%p nv=%d ni=%d ntris=%d\n", (void*)part, nv, ni, ni/3);
            for (k = 0; k < nv && k < 40; k++)
                fprintf(stderr, "  mv%d xyz=%d,%d,%d st=%d,%d cn=%u,%u,%u,%u\n", k, verts[k].x, verts[k].y, verts[k].z, verts[k].s, verts[k].t, verts[k].cn.rgba[0], verts[k].cn.rgba[1], verts[k].cn.rgba[2], verts[k].cn.rgba[3]);
            for (k = 0; k < ni && k < 60; k += 3)
                fprintf(stderr, "  mt%d %u,%u,%u\n", k/3, indices[k], indices[k+1], indices[k+2]);
            if (ns >= 4) logged = 1;
        }
    }
    /* A cached slot whose content hash changed (a different effective texture-q after the MODIFYVTX
     * UV fix, or morphed vertices) must NOT be refreshed in place: tgfx_mesh_update_verts rewrites the
     * shared/deduped mesh's VBO and CPU copy but leaves its stored content hash at the old value, so
     * tgfx_mesh_lookup(old_hash) keeps returning a mesh that now holds new geometry (stale dedup hit),
     * and a co-tenant sharing that deduped mesh silently adopts the new vertices while its own
     * geom_hash still names the old one. So rebuild under the new content_hash instead.
     *
     * Ownership goes through the HAL owner ledger (tgfx_owner_*), NOT a bare tgfx_mesh_release, for two
     * reasons: (1) content-hash dedup lets two slots share one mesh handle, and the backend only bumps
     * refs when an owner NEWLY adopts it (tgfx_owner_adopt returns 0 while s_cur_owner is NULL), so with
     * no per-slot owner a shared mesh keeps refs==1 and releasing one slot frees the co-tenant's mesh;
     * (2) a mesh freed mid-frame can still be referenced by draw records staged earlier this frame
     * (replayed by tgfx_native_replay_all before tgfx_native_end_frame drains the ledger). So each slot
     * owns its mesh via a stable token: begin/end around the create adopt the handle for that slot
     * (bumping refs on a dedup hit), and owner_release on replacement DEFERS the drop to the end-of-frame
     * flush, after every staged draw has replayed. */
    if (si < 0) {
        si = t2_geo_slot_alloc();
        if (si < 0) { free(verts); free(indices); return TGFX_NULL; }
        s_geo_slots[si].part = part;
        s_geo_slots[si].vtx_base = (const void *) base_vtx;
        s_geo_slots[si].bone_base = bone_base;
        s_geo_slots[si].packed_hash = packed_hash;
        s_geo_slots[si].nv = nv;
        s_geo_slots[si].ni = ni;
        tgfx_owner_begin(s_geo_slots[si].owner);
        s_geo_slots[si].mesh = tgfx_mesh_create(verts, nv, indices, ni, content_hash);
        tgfx_owner_end();
        s_geo_slots[si].geom_hash = content_hash;
    } else {
        /* Hand the slot's current mesh back to the ledger (deferred release), then rebuild under the
         * same owner: a shared handle keeps its other owners' references, so the co-tenant survives, and
         * the old handle is only destroyed after this frame's staged draws have replayed. */
        tgfx_owner_release(s_geo_slots[si].owner);
        s_geo_slots[si].nv = nv;
        s_geo_slots[si].ni = ni;
        tgfx_owner_begin(s_geo_slots[si].owner);
        s_geo_slots[si].mesh = tgfx_mesh_create(verts, nv, indices, ni, content_hash);
        tgfx_owner_end();
        s_geo_slots[si].geom_hash = content_hash;
    }
    free(verts);
    free(indices);
    return s_geo_slots[si].mesh;
}


static void t2_build_material(TGfxMaterial *m, int scaleS, int scaleT)
{
    unsigned int flags = 0;
    unsigned int geom = tgfx_native_geom_mode();
    memset(m, 0, sizeof *m);
    m->key.combine = (uint16_t) (R.combine_id >= 0 ? R.combine_id : 0);
    if (R.render_id < 0) t2_fatal_render_id("t2_build_material", R.render_id);
    m->key.render = (uint16_t) t2_map_render_id(R.render_id);
    if (R.tex_on) {
        if (geom & T2_G_FOG) flags |= TGFX_MF_FOG;
        if (geom & T2_G_LIGHTING) flags |= TGFX_MF_LIGHTING;
        if (geom & T2_G_CULL_BACK) flags |= TGFX_MF_CULL_BACK;
        if (geom & T2_G_TEXTURE_GEN) flags |= TGFX_MF_TEXGEN;
        if (R.tex_clamp_s) flags |= TGFX_MF_CLAMP_S;
        if (R.tex_clamp_t) flags |= TGFX_MF_CLAMP_T;
        if (R.tex_mirror_s) flags |= TGFX_MF_MIRROR_S;
        if (R.tex_mirror_t) flags |= TGFX_MF_MIRROR_T;
        m->tex = R.tex;
    } else {
        if (geom & T2_G_FOG) flags |= TGFX_MF_FOG;
        if (geom & T2_G_LIGHTING) flags |= TGFX_MF_LIGHTING;
        if (geom & T2_G_CULL_BACK) flags |= TGFX_MF_CULL_BACK;
        m->tex = TGFX_NULL;
    }
    if (R.alpha_compare != 0) flags |= TGFX_MF_ALPHA_MASK;
    if (R.tex_filter == 0) flags |= TGFX_MF_TEX_POINT;
    if ((R.tex_lod & 0x10000) == 0) flags |= TGFX_MF_NO_MIP;
    if (s_cfg.notexgen) flags &= ~TGFX_MF_TEXGEN;
    if (s_cfg.nofog) flags &= ~TGFX_MF_FOG;
    if (s_cfg.nocull) flags &= ~TGFX_MF_CULL_BACK;
    m->key.flags = flags;
    m->tex1 = TGFX_NULL;
    memcpy(m->prim, R.prim, 4);
    memcpy(m->env, R.env, 4);
    m->prim_lod = (uint8_t) R.prim_lod;
    m->tex_scale_s = R.tex_scale_s;
    m->tex_scale_t = R.tex_scale_t;
    m->tex_q_s = R.tex_q_s;
    m->tex_q_t = R.tex_q_t;
    if ((scaleS | scaleT) != 0 && !R.deferred) {
        float qs = (float) (u16) (scaleS & 0xFFFF) / 65536.0f * t2_dbg_qscale();
        float qt = (float) (u16) (scaleT & 0xFFFF) / 65536.0f * t2_dbg_qscale();
        if (s_cfg.debug_mat && (qs != R.tex_q_s || qt != R.tex_q_t)) {
            static int s_logged;
            if (s_logged < 40) { s_logged++; fprintf(stderr, "MATOVR q=(%.4f,%.4f)->(%.4f,%.4f) scaleArg=%d,%d wtex=%d,%d comb=%d\n", R.tex_q_s, R.tex_q_t, qs, qt, scaleS, scaleT, R.tex_w, R.tex_h, R.combine_id); }
        }
        m->tex_q_s = qs; m->tex_q_t = qt;
        m->tex_scale_s = qs / 32.0f / (float) (R.tex_w > 0 ? R.tex_w : 1);
        m->tex_scale_t = qt / 32.0f / (float) (R.tex_h > 0 ? R.tex_h : 1);
    }
}

static void t2_build_drawstate(TGfxDrawState *st)
{
    uint32_t geom = tgfx_native_geom_mode();
    uint32_t cycle = tgfx_drawstate_frame_cycle_raw();
    /* Start from HAL's published frame state (fog, dsp, aspect, ...). dsp now comes from the
     * frame state itself, which HAL persists across frames (tgfx_drawstate_frame_init) — the
     * canonical HAL behaviour that replaces the retired R.depth_prim (which memset reset to 0
     * each frame; T2R_SetDepthSource has no callers, so dsp is 0 in every captured frame). */
    *st = *tgfx_drawstate_get_frame();
    st->gf = (geom & T2_G_FOG) ? 1 : 0;
    st->cy2 = (cycle == 1) ? 1 : 0;
    tgfx_drawstate_apply_rendermode(st, tgfx_drawstate_last_rendermode());
    st->dt = (((geom & T2_G_ZBUFFER) != 0) || st->dsp) && (cycle == 0 || cycle == 1);
}

static void t2_build_material(TGfxMaterial *m, int scaleS, int scaleT);
static void t2_build_drawstate(TGfxDrawState *st);
static void t2_stage_dyn(const T2RVtx *v, int nv, int prim, const TGfxMaterial *mat, const TGfxDrawState *st);
static void t2_stage_skinned_part(const T2ModelPart *part, const void *textures, const void *bone_base,
                                 const void *lights, int scaleS, int scaleT)
{
    unsigned char *packed = (unsigned char *) part + sizeof(T2ModelPart);
    const unsigned char *frame_base = (const unsigned char *) part + part->frame_rel;
    const Vtx_t *base_vtx = (const Vtx_t *) (((textures && !s_cfg.nolitvert) ? (const unsigned char *) textures : frame_base) + part->vtx_rel);
    T2RVtx cache[64];
    int cache_valid[64];
    T2RVtx *tris = NULL;
    int ntris = 0, tcap = 0;
    unsigned int vtx_cursor = 0;
    int bone = 0;
    const unsigned char *p = packed;
    unsigned char c = *p;
    int i;
    unsigned int geom = tgfx_native_geom_mode();
    int lit = (geom & T2_G_LIGHTING) != 0;
    int use_texgen = (geom & T2_G_TEXTURE_GEN) != 0;
    int cpu_shade = lit && !use_texgen && lights != NULL;
    const unsigned char *lb = (const unsigned char *) lights;
    float qs, qt;

    t2_effective_q(scaleS, scaleT, &qs, &qt);
    for (i = 0; i < 64; i++) cache_valid[i] = 0;
    while (c != 0) {
        if (c & 0x80) {
            unsigned int w = ((unsigned int) p[0] << 8) | p[1];
            int idxs[3];
            int t;
            idxs[0] = (int) ((w >> 10) & 31); idxs[1] = (int) ((w >> 5) & 31); idxs[2] = (int) (w & 31);
            p += 2;
            if (cache_valid[idxs[0]] && cache_valid[idxs[1]] && cache_valid[idxs[2]]) {
                if (ntris + 1 > tcap) { tcap = tcap ? tcap * 2 : 64; tris = (T2RVtx *) realloc(tris, (size_t) tcap * 6 * sizeof *tris); }
                for (t = 0; t < 3; t++) tris[ntris * 3 + t] = cache[idxs[t]];
                ntris++;
            }
            if (*p & 0x80) {
                w = ((unsigned int) p[0] << 8) | p[1];
                idxs[0] = (int) ((w >> 10) & 31); idxs[1] = (int) ((w >> 5) & 31); idxs[2] = (int) (w & 31);
                p += 2;
                if (cache_valid[idxs[0]] && cache_valid[idxs[1]] && cache_valid[idxs[2]]) {
                    if (ntris + 1 > tcap) { tcap = tcap ? tcap * 2 : 64; tris = (T2RVtx *) realloc(tris, (size_t) tcap * 6 * sizeof *tris); }
                    for (t = 0; t < 3; t++) tris[ntris * 3 + t] = cache[idxs[t]];
                    ntris++;
                }
            }
        } else {
            switch (c & 0x60) {
            case 0x20: {
                unsigned int w = ((unsigned int) p[0] << 8) | p[1];
                int first = (int) ((w >> 5) & 31);
                int cnt = (int) (w & 31);
                if (cnt == 0) cnt = 32;
                p += 2;
                for (i = 0; i < cnt; i++) {
                    const Vtx_t *hv;
                    T2RVtx *v;
                    float bm[16];
                    if (vtx_cursor >= part->vtx_count || first + i >= 64) { if (first + i < 64) cache_valid[first + i] = 0; continue; }
                    hv = &base_vtx[vtx_cursor++];
                    v = &cache[first + i];
                    turok_n64mtx_to_float((const unsigned char *) bone_base + (size_t) bone * 64, bm);
                    {
                        float x = (float) hv->ob[0], y = (float) hv->ob[1], z = (float) hv->ob[2];
                        v->x = x * bm[0] + y * bm[4] + z * bm[8] + bm[12];
                        v->y = x * bm[1] + y * bm[5] + z * bm[9] + bm[13];
                        v->z = x * bm[2] + y * bm[6] + z * bm[10] + bm[14];
                    }
                    v->u = (float) hv->tc[0];
                    v->v = (float) hv->tc[1];
                    if (cpu_shade) {
                        float n0 = (float) (signed char) hv->cn[0];
                        float n1 = (float) (signed char) hv->cn[1];
                        float n2 = (float) (signed char) hv->cn[2];
                        float dv0 = (float) (signed char) lb[16] / 127.0f;
                        float dv1 = (float) (signed char) lb[17] / 127.0f;
                        float dv2 = (float) (signed char) lb[18] / 127.0f;
                        float c0 = dv0 * bm[0] + dv1 * bm[1] + dv2 * bm[2];
                        float c1 = dv0 * bm[4] + dv1 * bm[5] + dv2 * bm[6];
                        float c2 = dv0 * bm[8] + dv1 * bm[9] + dv2 * bm[10];
                        float clen = __builtin_sqrtf(c0 * c0 + c1 * c1 + c2 * c2);
                        float sh[3];
                        int kk;
                        if (clen > 0.0001f) { c0 /= clen; c1 /= clen; c2 /= clen; }
                        sh[0] = (float) lb[0]; sh[1] = (float) lb[1]; sh[2] = (float) lb[2];
                        {
                            float d = (n0 * c0 + n1 * c1 + n2 * c2) / 127.0f;
                            if (d > 0.0f) {
                                sh[0] += d * (float) lb[8];
                                sh[1] += d * (float) lb[9];
                                sh[2] += d * (float) lb[10];
                            }
                        }
                        for (kk = 0; kk < 3; kk++) {
                            int s8 = (int) (sh[kk] + 0.5f);
                            if (s8 < 0) s8 = 0; if (s8 > 255) s8 = 255;
                            v->rgba[kk] = (unsigned char) s8;
                        }
                        v->rgba[3] = hv->cn[3];
                    } else if (lit) {
                        float nx = (float) (signed char) hv->cn[0];
                        float ny = (float) (signed char) hv->cn[1];
                        float nz = (float) (signed char) hv->cn[2];
                        float tx = nx * bm[0] + ny * bm[4] + nz * bm[8];
                        float ty = nx * bm[1] + ny * bm[5] + nz * bm[9];
                        float tz = nx * bm[2] + ny * bm[6] + nz * bm[10];
                        float len = __builtin_sqrtf(tx * tx + ty * ty + tz * tz);
                        int rx, ry, rz;
                        if (len > 0.0001f) { tx *= 127.0f / len; ty *= 127.0f / len; tz *= 127.0f / len; }
                        rx = (int) (tx + (tx >= 0 ? 0.5f : -0.5f));
                        ry = (int) (ty + (ty >= 0 ? 0.5f : -0.5f));
                        rz = (int) (tz + (tz >= 0 ? 0.5f : -0.5f));
                        if (rx > 127) rx = 127; if (rx < -127) rx = -127;
                        if (ry > 127) ry = 127; if (ry < -127) ry = -127;
                        if (rz > 127) rz = 127; if (rz < -127) rz = -127;
                        v->rgba[0] = (unsigned char) (signed char) rx;
                        v->rgba[1] = (unsigned char) (signed char) ry;
                        v->rgba[2] = (unsigned char) (signed char) rz;
                        v->rgba[3] = hv->cn[3];
                    } else {
                        v->rgba[0] = hv->cn[0]; v->rgba[1] = hv->cn[1];
                        v->rgba[2] = hv->cn[2]; v->rgba[3] = hv->cn[3];
                    }
                    cache_valid[first + i] = 1;
                }
                break;
            }
            case 0x40:
                bone = (int) p[1];
                p += 2;
                break;
            case 0x60: {
                int first = (int) (c & 31);
                unsigned int w;
                p += 1;
                w = ((unsigned int) p[0] << 24) | ((unsigned int) p[1] << 16) | ((unsigned int) p[2] << 8) | p[3];
                p += 4;
                if (cache_valid[first]) {
                    cache[first].u = (float) t2_unquantize_uv((long long) (int16_t) (w >> 16), qs);
                    cache[first].v = (float) t2_unquantize_uv((long long) (int16_t) w, qt);
                }
                break;
            }
            default:
                p += 1;
                break;
            }
        }
        c = *p;
    }
    if (tris != NULL && ntris > 0) {
        TGfxMaterial mat;
        TGfxDrawState st;
        t2_build_material(&mat, scaleS, scaleT);
        if (cpu_shade) mat.key.flags &= ~TGFX_MF_LIGHTING;
        if (s_cfg.skin_notexgen) mat.key.flags &= ~TGFX_MF_TEXGEN;
        t2_build_drawstate(&st);
        if (s_cfg.debug_skin_all) fprintf(stderr, "SK lit=%d geom=%x comb=%d texon=%d tex=%u flags=%x ntri=%d z=%.0f\n", lit, geom, R.combine_id, R.tex_on, (unsigned)R.tex, mat.key.flags, ntris, (double)tris[0].z);
        t2_stage_dyn(tris, ntris * 3, 0, &mat, &st);
    }
    free(tris);
}

void T2R_StagePart(void *part_desc, const void *matrix, int segment, const void *lights, const void *textures, int scaleS, int scaleT, int pass)
{
    T2ModelPart *part = (T2ModelPart *) part_desc;
    TGfxMesh mesh;
    TGfxMaterial mat;
    TGfxDrawState st;
    (void) pass;
    if (part == NULL || part->packed_len == 0) return;
    if (lights != NULL) T2R_Lights1(lights);
    if (segment == 0) {
        T2R_LoadMatrix(matrix);
        if (s_cfg.debug_floor && s_dbg_cur_flags == 0x54c && s_dbg_cur_tex == 27430044) {
            static const void *seen_p[128], *seen_m[128]; static int ns;
            int k, dup = 0;
            for (k = 0; k < ns; k++) if (seen_p[k] == part && seen_m[k] == matrix) { dup = 1; break; }
            if (!dup && ns < 128) {
                const unsigned char *base = (const unsigned char *) ((textures && !s_cfg.nolitvert) ? textures : ((const unsigned char *) part + part->frame_rel));
                const Vtx_t *bv = (const Vtx_t *) (base + part->vtx_rel);
                seen_p[ns] = part; seen_m[ns] = matrix; ns++;
                fprintf(stderr, "FLOOR part=%p mtx=%p vrel=%d frel=%d vc=%u plen=%u scale=%d,%d q=%.4f,%.4f ts=%.6f,%.6f wt=%d,%d texrel=%ld m0=%d,%d,%d,%d\n",
                    (void*)part, matrix, part->vtx_rel, part->frame_rel, part->vtx_count, part->packed_len, scaleS, scaleT, R.tex_q_s, R.tex_q_t, R.tex_scale_s, R.tex_scale_t, R.tex_w, R.tex_h, (long)((const unsigned char*)part - (const unsigned char*)base),
                    matrix ? (int)((const signed char*)matrix)[0] : 0, matrix ? (int)((const signed char*)matrix)[1] : 0, matrix ? (int)((const signed char*)matrix)[2] : 0, matrix ? (int)((const signed char*)matrix)[3] : 0);
                for (k = 0; k < 4 && k < (int) part->vtx_count; k++)
                    fprintf(stderr, "  v%d ob=%d,%d,%d tc=%d,%d cn=%u,%u,%u,%u\n", k, bv[k].ob[0], bv[k].ob[1], bv[k].ob[2], bv[k].tc[0], bv[k].tc[1], bv[k].cn[0], bv[k].cn[1], bv[k].cn[2], bv[k].cn[3]);
            }
        }
        mesh = t2_part_mesh(part, textures, NULL, scaleS, scaleT);
        if (mesh == TGFX_NULL) return;
        t2_build_material(&mat, scaleS, scaleT);
        t2_build_drawstate(&st);
        tgfx_native_stage_state(mesh, &mat, &st);
    } else if (matrix != NULL) {
        if (s_cfg.noskin) return;
        T2R_LoadMatrix(&gIdentityMtx);
        t2_stage_skinned_part(part, textures, matrix, lights, scaleS, scaleT);
    }
}

void T2R_DrawModel(void **resource, void *matrix, int segment, void *lights, void *textures, int lod, int pass)
{
    void *header;
    void **parts;
    void **lodParts;
    void *part;
    int count, i;
    header = *resource;
    parts = (void **) CISet__GetBlock(header, 2);
    if (parts == NULL || lod < 0 || lod >= *(s32 *) parts) return;
    CCache__LockForDisplayList(0, resource);
    lodParts = (void **) CISet__GetBlock((s32 *) parts, lod);
    count = *(s32 *) lodParts;
    for (i = 0; i < count; i++) {
        part = CISet__GetBlock((s32 *) lodParts, i);
        if (T2R_SetupMaterial(CISet__GetBlock((s32 *) part, 0), pass) != 0) {
            T2R_StagePart(CISet__GetBlock((s32 *) part, 1), matrix, segment, lights, textures, 0, 0, pass);
        }
    }
}

void T2R_DrawModelFlat(int alpha, void **resource, void *matrix, int segment, void *lights, void *textures, int lod)
{
    void *header;
    void **parts;
    void **lodParts;
    void *part;
    int count, i;
    /* Baseline Render_DrawModelFlat emits no gSPViewport: the flat/shadow model inherits the
     * camera viewport already stored by CCamera__DisplayListSetup (0,0,640,480). The previous
     * raw tgfx_set_viewport(0,0,gScreenWidth,gScreenHeight) pushed game coords (0,0,480,360)
     * straight into the GL viewport -- wrong on the 640x480 target. Inherit the camera rect. */
    header = *resource;
    parts = (void **) CISet__GetBlock(header, 2);
    if (parts == NULL || lod < 0 || lod >= *(s32 *) parts) return;
    CCache__LockForDisplayList(0, resource);
    lodParts = (void **) CISet__GetBlock((s32 *) parts, lod);
    count = *(s32 *) lodParts;
    R.combine_id = TGFX_CC_PRIMITIVE;
    {
        /* Baseline (HEAD Render_DrawModelFlat) emitted the raw word
         * gFogRenderModeShadeA | 0x104E50, which is exactly canonical case 24
         * (Render.c: gFogRenderModeShadeA | 0x104E50); derive it from the id so the
         * word tracks the live fog state instead of hardcoding the fog-on value.
         * HEAD invalidates gCurrentCombineMode/gCurrentRenderMode to -1 BEFORE and
         * AFTER the raw emit (Render.c HEAD :1309-1310, :1329-1330), so a later
         * Render_SetRenderMode/CombineMode always re-emits; mirror that exactly.
         * (Restoring the entry cache here was a defect: entry cache 9 + staged id 24
         * made a later Render_SetRenderMode(9) early-return and leave the native
         * state on the case-24 word.) */
        gCurrentRenderMode = -1;
        gCurrentCombineMode = -1;
        Render_SetRenderModeId(24);
        gCurrentRenderMode = -1;
        gCurrentCombineMode = -1;
    }
    t2_tex_drop_ref(0, 0);   /* the flat model draws untextured: drop the previous R.tex ref */
    R.tex_on = 0; R.tex = TGFX_NULL;
    T2R_SetPrimColor(0, 0, 0, 0, alpha);
    /* Baseline HEAD Render_DrawModelFlat (Render.c:1310/1314) clears only 0x00270404
     * (gSPClearGeometryMode word 0xD9D8FBFB, keep-mask 0xD8FBFB) then sets
     * gFogGeometryMode|0x20000|0x200004|0x400 (word 0xD9FFFFFF / w1=geom), preserving
     * G_ZBUFFER (bit0). The prior clear-all (0x00FFFFFF) dropped G_ZBUFFER -> dt=0 leak. */
    T2R_SetGeometryMode(0x00270404u, 0);
    T2R_SetGeometryMode(0, gFogGeometryMode | 0x20000u | 0x200004u | 0x400u);
    for (i = 0; i < count; i++) {
        part = CISet__GetBlock((s32 *) lodParts, i);
        T2R_StagePart(CISet__GetBlock((s32 *) part, 1), matrix, segment, lights, textures, 0, 0, 0);
    }
}

void T2R_DrawModelShared(void **resource, void *matrix, int segment, void *lights, void *textures, int lod, int pass)
{
    void *header;
    void **parts;
    void **lodParts;
    void *part;
    int count, i;
    if (T2R_SetupMaterial(&gScene_m_Geom, pass) == 0) return;
    /* Baseline (HEAD Render_DrawModelShared) emitted the fixed raw word 0x0C184F50.
     * That word is canonical case 29 with fog off (gFogRenderModeShadeA|0x104F50 =
     * 0x0C080000|0x104F50); the old id 24 was the fog-ON case-24 id paired with a
     * fog-off word, i.e. inconsistent. The true id for this word is 29. Keep the
     * baseline's fixed fog-off word (id-based derivation would emit 0xC8104F50 under
     * fog and change output). Both ids map to the same GL blend/depth group
     * (05_material.inc), so the preset change is output-neutral. HEAD leaves the
     * mode caches exactly as Render_SetupMaterial's Render_SetRenderMode(tailEnum)
     * left them (no invalidate, no set), so save/restore the cache around the emit
     * to reproduce that end state. */
    {
        s32 cache_save = gCurrentRenderMode;
        Render_SetRenderModeId(29);
        gCurrentRenderMode = cache_save;
        turok_native_walk_render_mode(0x0C184F50u);
    }
    R.combine_id = 2;
    header = *resource;
    parts = (void **) CISet__GetBlock(header, 2);
    if (parts == NULL || lod < 0 || lod >= *(s32 *) parts) return;
    CCache__LockForDisplayList(0, resource);
    lodParts = (void **) CISet__GetBlock((s32 *) parts, lod);
    count = *(s32 *) lodParts;
    for (i = 0; i < count; i++) {
        part = CISet__GetBlock((s32 *) lodParts, i);
        T2R_StagePart(CISet__GetBlock((s32 *) part, 1), matrix, segment, lights, textures, 0, 0, pass);
    }
}

void T2R_BeginDeferredAlpha(void)
{
    TGfxTex t = TGFX_NULL, m = TGFX_NULL;

    /* Baseline Render_BeginDeferredAlpha (recovered via `git log -L :Render_BeginDeferredAlpha`,
     * pre-port decompile) emitted, right after Texture_InvalidateCache():
     *   SETTIMG sDeferredAlphaTexture; SETTILE tile7; LOADBLOCK tile7 (I16, 256 texels);
     *   SETTILE tile0 (I / 4-bit, line 2, tmem 0, masks=maskt=5); G_SETTILESIZE tile0 lrs=lrt=124;
     *   G_TEXTURE tile=0 scale S=T=2048; G_SETOTHERMODE_H shift46 len2 data0 (= gDPSetTextureLUT
     *   G_TT_NONE); G_GEOMETRYMODE keep-mask 0xFFFFFF (CLEAR=0) set gFogGeometryMode|0x00260404;
     *   Render_SetRenderMode(0x1D) (canonical case 29).
     *
     * The mask is a 32x32 I4 texture (0x200 B): high nibble first, each nibble *17 replicated into
     * all RGBA channels -- exactly the kind-0 decode in t2_hud_decode. It lands in tile 0 (the
     * material tile), so it binds to R.tex, NOT a second tile (no R.tex1 / TGFX_MF_TEX1).
     *
     * The baseline emits NO G_SETCOMBINE here: the deferred re-draw inherits the combiner / env /
     * LUT left by the last accepted opaque material (observed comb=13), so R.combine_id, R.env and
     * the LUT are deliberately left untouched (do NOT force a *_PASS2 combiner). The G_SETOTHERMODE_H
     * word is gDPSetTextureLUT(G_TT_NONE), a no-op in this decoded-texture HAL (see T2R_SetTextureLUT).
     *
     * The caller (Render_DrawBatches) then re-stages every 0x4000-flagged material with prim
     * (0,0,0,env[3]) via T2R_SetPrimColor + T2R_StagePart; it does NOT call Render_SetupMaterial in
     * that loop, so the state established here survives the whole deferred staging window. */

    /* Bind the shared alpha-mask into the material tile (tile 0 == R.tex). Set tex_w/h before the
     * scale call so R.tex_scale_s/t are derived from 32x32 with q = 2048/65536 = 0.03125. */
    if (t2_hud_tex_lookup(0, sDeferredAlphaTexture, NULL, 32, 32, &t, &m)) {
        t2_tex_drop_ref(0, 0);   /* drop the previous material's ref; the mask itself is slot-owned */
        R.tex = t; R.tex_on = 1; R.tex_w = 32; R.tex_h = 32;
        R.tex_clamp_s = R.tex_clamp_t = 0;
        R.tex_mirror_s = R.tex_mirror_t = 0;
        T2R_SetTextureScale(2048, 2048, 0, 0, 1);   /* q = 2048/65536 = 0.03125 */
    }

    /* Geometry: keep-mask 0xFFFFFF => clear nothing (preserve inherited G_ZBUFFER and other bits),
     * then set gFogGeometryMode|0x00260404 (no G_ZBUFFER bit in the set). */
    T2R_SetGeometryMode(0, gFogGeometryMode | 0x00260404u);

    /* Render mode 29 (baseline cmd 11: canonical case 29, word gFogRenderModeShadeA | 0x104F50). */
    Render_SetRenderModeId(29);

    /* Suppress item scaleS/scaleT override for the rest of this frame's deferred staging so the
     * mask q governs (t2_build_material / t2_effective_q honour R.deferred). Cleared by the next
     * T2R_SetupMaterial (translucent pass) or by T2R_FrameBegin. */
    R.deferred = 1;
}

void T2R_EndDeferredAlpha(void)
{
    /* Close the deferred-alpha staging window opened by T2R_BeginDeferredAlpha: clear R.deferred so
     * post-batch staging later in the same frame (trails, shadows, decals) is not affected by the
     * scale-suppression guard. T2R_SetupMaterial and T2R_FrameBegin also clear it as a safety net. */
    R.deferred = 0;
}

void T2R_DrawShadowQuad(void *matrix, int pass, int alpha)
{
    TGfxTex t = TGFX_NULL, m = TGFX_NULL;
    if (s_cfg.noshadow) { if (matrix) T2R_LoadMatrix(matrix); return; }
    T2R_SetCycleType(1);
    Render_SetCombineMode(34);
    /* Baseline sShadowQuadDL2/sShadowQuadDL bake the fog-on words of canonical
     * cases 24 (gFogRenderModeShadeA|0x104E50 = 0xC8104E50) and 23
     * (gFogRenderModeShadeA|0x104B50 = 0xC8104B50); derive from the ids so the
     * words track the live fog state. In the captured gameplay frame fog is ON
     * (gFogRenderModeShadeA = 0xC8000000), so the derived words equal the baked
     * baseline words exactly (pass 0 -> 0xC8104B50, pass != 0 -> 0xC8104E50);
     * in fog-off frames (menu/title, shadeA = 0x0C080000) the derived words are
     * the fog-off variants 0x0C184B50/0x0C184E50. */
    if (pass != 0) Render_SetRenderModeId(24);
    else           Render_SetRenderModeId(23);
    /* Baseline sShadowQuadDL/DL2 (data_rodata.c:2422-2423 / 2437-2438) clear only 0x00060400
     * (gSPGeometryMode keep-mask 0xF9FBFF -> word D9F9FBFF) then set 0x00210004 (D9FFFFFF,
     * w1=00210004), so G_ZBUFFER (bit0) is PRESERVED and the shadow draw keeps dt=1. The prior
     * clear-all (0x00FFFFFF) dropped G_ZBUFFER and leaked dt=0 to later staged draws. */
    T2R_SetGeometryMode(0x00060400u, 0);
    T2R_SetGeometryMode(0, 0x00210004u);
    T2R_SetPrimColor(0, 255, 255, 255, alpha);
    if (matrix != NULL) T2R_LoadMatrix(matrix);
    if (t2_hud_tex_lookup(2, gShadowTexture, NULL, 16, 16, &t, &m)) {
        t2_tex_drop_ref(0, 0);   /* the shadow texture is slot-owned; drop the previous ref */
        R.tex = t; R.tex_on = 1; R.tex_w = 16; R.tex_h = 16;
        R.tex_clamp_s = R.tex_clamp_t = 1;
        R.tex_mirror_s = R.tex_mirror_t = 0;
        T2R_SetTextureScale(0x8000, 0x8000, 0, 0, 1);
    }
    T2R_DrawDecalQuad();
}

/* ---------- dynamic primitives ---------- */
static void t2_stage_dyn(const T2RVtx *v, int nv, int prim, const TGfxMaterial *mat, const TGfxDrawState *st)
{
    TGfxVtxDyn *dv;
    int i;
    if (v == NULL || nv <= 0) return;
    dv = (TGfxVtxDyn *) malloc((size_t) nv * sizeof *dv);
    if (dv == NULL) return;
    for (i = 0; i < nv; i++) {
        dv[i].x = v[i].x; dv[i].y = v[i].y; dv[i].z = v[i].z;
        dv[i].u = v[i].u; dv[i].v = v[i].v;
        memcpy(dv[i].rgba, v[i].rgba, 4);
    }
    tgfx_native_stage_dyn_state(dv, nv, mat, prim, st);
    free(dv);
}

void T2R_DrawTris(const T2RVtx *v, int nv, int prim)
{
    TGfxMaterial mat;
    if (s_cfg.nodyn) return;
    TGfxDrawState st;
    t2_build_material(&mat, 0, 0);
    t2_build_drawstate(&st);
    t2_stage_dyn(v, nv, prim, &mat, &st);
}

void T2R_DrawLine3D(const T2RVtx *a, const T2RVtx *b, unsigned int rgba)
{
    T2RVtx v[2];
    memcpy(&v[0], a, sizeof *a);
    memcpy(&v[1], b, sizeof *b);
    v[0].rgba[0] = (unsigned char) (rgba & 0xFF);
    v[0].rgba[1] = (unsigned char) ((rgba >> 8) & 0xFF);
    v[0].rgba[2] = (unsigned char) ((rgba >> 16) & 0xFF);
    v[0].rgba[3] = (unsigned char) ((rgba >> 24) & 0xFF);
    v[1].rgba[0] = v[0].rgba[0]; v[1].rgba[1] = v[0].rgba[1];
    v[1].rgba[2] = v[0].rgba[2]; v[1].rgba[3] = v[0].rgba[3];
    T2R_DrawTris(v, 2, TGFX_PRIM_LINES);
}

static void t2_ndc_from_pixels(float px, float py, float *ox, float *oy)
{
    float w = (float) (gScreenWidth > 0 ? gScreenWidth : 320);
    float h = (float) (gScreenHeight > 0 ? gScreenHeight : 240);
    *ox = px * (2.0f / w) - 1.0f;
    *oy = 1.0f - py * (2.0f / h);
}

void T2R_DrawFillPixels(int x0, int y0, int x1, int y1, unsigned int rgba)
{
    TGfxVtxDyn v[4];
    TGfxMaterial mat;
    TGfxDrawState st;
    int i;
    float xs[2], ys[2];
    t2_ndc_from_pixels((float) x0, (float) y0, &xs[0], &ys[0]);
    t2_ndc_from_pixels((float) x1, (float) y1, &xs[1], &ys[1]);
    for (i = 0; i < 4; i++) {
        v[i].x = (i == 0 || i == 1) ? xs[0] : xs[1];
        v[i].y = (i == 0 || i == 2) ? ys[1] : ys[0];
        v[i].z = 0.0f; v[i].u = 0.0f; v[i].v = 0.0f;
        v[i].rgba[0] = v[i].rgba[1] = v[i].rgba[2] = v[i].rgba[3] = 255;
    }
    memset(&mat, 0, sizeof mat);
    mat.key.combine = 25;
    mat.key.render = TGFX_RM_PASS_CLD_SURF_2D;
    mat.key.flags = 0;
    mat.tex = TGFX_NULL; mat.tex1 = TGFX_NULL;
    mat.prim[0] = (uint8_t) (rgba & 0xFF);
    mat.prim[1] = (uint8_t) ((rgba >> 8) & 0xFF);
    mat.prim[2] = (uint8_t) ((rgba >> 16) & 0xFF);
    mat.prim[3] = (uint8_t) ((rgba >> 24) & 0xFF);
    mat.env[0] = mat.env[1] = mat.env[2] = mat.env[3] = 255;
    mat.tex_scale_s = 1.0f; mat.tex_scale_t = 1.0f;
    memset(&st, 0, sizeof st);
    st = *tgfx_drawstate_get_frame();
    st.dt = 0; st.du = 0; st.dc = 0; st.gf = 0; st.df = 0;
    st.asc = 1.0f; st.arat = 1.0f;
    tgfx_native_stage_dyn_state(v, 4, &mat, TGFX_PRIM_QUADS_NDC, &st);
}

void T2R_DrawTexRectPixels(int x0, int y0, int x1, int y1, float s0, float t0, float dsdx, float dtdy,
                           unsigned int rgba, int mirror_s, int mirror_t, int clamp_s, int clamp_t, int point_sample)
{
    (void) x0; (void) y0; (void) x1; (void) y1; (void) s0; (void) t0; (void) dsdx; (void) dtdy;
    (void) rgba; (void) mirror_s; (void) mirror_t; (void) clamp_s; (void) clamp_t; (void) point_sample;
}

void T2R_RawPrimColor(unsigned int w1)
{
    T2R_SetPrimColor((int) ((w1 >> 24) & 0xFF), (int) ((w1 >> 16) & 0xFF),
                     (int) ((w1 >> 8) & 0xFF), (int) (w1 & 0xFF),
                     (int) ((w1 >> 24) & 0xFF));
}

void T2R_RawEnvColor(unsigned int w1)
{
    T2R_SetEnvColor((int) ((w1 >> 24) & 0xFF), (int) ((w1 >> 16) & 0xFF),
                    (int) ((w1 >> 8) & 0xFF), (int) (w1 & 0xFF));
}

void T2R_RawFogColor(unsigned int w1)
{
    T2R_SetFogColor((int) ((w1 >> 24) & 0xFF), (int) ((w1 >> 16) & 0xFF),
                    (int) ((w1 >> 8) & 0xFF), (int) (w1 & 0xFF));
}

void T2R_RawFillColor(unsigned int w0, unsigned int w1)
{
    T2R_SetFillColor((w1 >> 16) & 0xFFFF);
}

void T2R_RawTexRect(unsigned int w0, unsigned int w1, unsigned int w2, unsigned int w3)
{
    (void) w0; (void) w1; (void) w2; (void) w3;
}

void T2R_RawGeometryMode(unsigned int w0, unsigned int w1)
{
    unsigned int clear = (~w0) & 0x00FFFFFFu;
    T2R_SetGeometryMode(clear, w1);
}

void T2R_RawTextureScale(unsigned int w0, unsigned int w1)
{
    int level = (int) ((w0 >> 11) & 7);
    T2R_SetTextureScale((int) (w1 >> 16), (int) (w1 & 0xFFFF), level, (int) ((w0 >> 8) & 7),
                        (int) ((w0 >> 1) & 0x7F));
}

/* ---------- HUD 2D textured tiles ---------- */
typedef struct {
    int kind; /* 0 = I4, 1 = RGBA16 + I4 mask */
    const void *img, *mask;
    int tw, th;
    unsigned long long hash;
    TGfxTex tex, masktex;
    void *owner;  /* stable HAL owner token (malloc'd once per slot: s_hudtex reallocs, so &slot
                   * is not stable; slots are never freed, so the token lives as long as the slot's
                   * ownership). NEVER NULL: token allocation failure fails slot creation outright
                   * (an unowned slot would share deduped handles at refs==1 with no owner — the
                   * latent UAR this ownership exists to remove). */
} T2HudTexSlot;

static T2HudTexSlot *s_hudtex;
static int s_hudtex_n, s_hudtex_cap;

/* Is `t` a GPU handle owned by a live HUD cache slot (tex or masktex)? Such handles are
 * referenced non-owningly by R.tex (deferred-alpha mask, shadow, HUD tiles); the slot owns their
 * lifetime, so the material-load release path must never drop them. */
static int t2_tex_is_hud_cached(TGfxTex t)
{
    int i;
    if (t == TGFX_NULL) return 0;
    for (i = 0; i < s_hudtex_n; i++) {
        if (s_hudtex[i].tex == t || s_hudtex[i].masktex == t) return 1;
    }
    return 0;
}

/* Drop the reference R.tex currently carries — the ONE guard every R.tex overwrite/drop site
 * routes through (replacement, T2R_TextureOff, the rgba==NULL decode failure, T2R_DrawModelFlat's
 * texture clear, the mask/shadow/decal overwrites in T2R_BeginDeferredAlpha/T2R_DrawShadowQuad/
 * T2R_DecalBegin, and the final R.tex before the T2R_FrameBegin memset). R.tex holds an OWNED
 * reference for a material texture and a NON-OWNING reference for a HUD-cached handle (slot owns
 * those), so HUD-cached handles are skipped (retiring one would eat the slot's reference), dead
 * handles are skipped (already retired/released this frame), and a live material handle is
 * RETIRED — released by the end-of-frame flush after the replay, never mid-frame (render-api
 * §5.8). keep_if_hash: the replacement in T2R_TextureLoadResource passes 1 with the new content
 * hash — an unowned same-hash create dedups to the SAME handle and REUSES its reference (dedup
 * hits do not bump refs for ownerless creates), so that handle must not be retired; the hash
 * folds in w/h, so the keep can only ever match a same-dimension same-content texture. */
static void t2_tex_drop_ref(int keep_if_hash, unsigned long long keep_hash)
{
    if (R.tex == TGFX_NULL || t2_tex_is_hud_cached(R.tex) || !tgfx_tex_alive(R.tex)) return;
    if (keep_if_hash && tgfx_tex_hash(R.tex) == keep_hash) return;
    tgfx_tex_retire(R.tex);
}
static TGfxTex s_white_tex = TGFX_NULL;

static TGfxTex t2_white_tex(void)
{
    if (s_white_tex == TGFX_NULL) {
        static const unsigned char white[4] = {255, 255, 255, 255};
        s_white_tex = tgfx_tex_create(1, 1, TGFX_TF_RGBA32, white, 0x51A7E00D12345678ULL);
    }
    return s_white_tex;
}

static void t2_hud_decode(int kind, const void *img, const void *mask, int w, int h,
                          unsigned char **out_img, unsigned char **out_mask,
                          unsigned long long *out_hash)
{
    int n = w * h;
    int i;
    unsigned char *a = (unsigned char *) malloc((size_t) n * 4);
    unsigned char *m = NULL;
    unsigned long long hash = 14695981039346656037ULL;
    const unsigned char *src = (const unsigned char *) img;
    if (a == NULL) { *out_img = NULL; *out_mask = NULL; *out_hash = 0; return; }
    if (kind == 2) {
        for (i = 0; i < n; i++) {
            unsigned char v = src[i];
            a[i * 4 + 0] = a[i * 4 + 1] = a[i * 4 + 2] = a[i * 4 + 3] = v;
        }
        hash = t2_hash_bytes(src, (unsigned int) n);
    } else if (kind == 0) {
        for (i = 0; i < n; i++) {
            unsigned char b = src[i >> 1];
            unsigned char nib = (i & 1) ? (b & 15) : (b >> 4);
            unsigned char v = (unsigned char) (nib * 17);
            a[i * 4 + 0] = a[i * 4 + 1] = a[i * 4 + 2] = a[i * 4 + 3] = v;
        }
        hash = t2_hash_bytes(src, (unsigned int) ((n + 1) >> 1));
    } else {
        for (i = 0; i < n; i++) {
            unsigned int v = ((unsigned int) src[i * 2] << 8) | src[i * 2 + 1];
            unsigned int r = (v >> 11) & 31, g = (v >> 6) & 31, bl = (v >> 1) & 31;
            a[i * 4 + 0] = (unsigned char) ((r * 255) / 31);
            a[i * 4 + 1] = (unsigned char) ((g * 255) / 31);
            a[i * 4 + 2] = (unsigned char) ((bl * 255) / 31);
            a[i * 4 + 3] = (v & 1) ? 255 : 0;
        }
        hash ^= t2_hash_bytes(src, (unsigned int) (n * 2));
        /* kind 1 REQUIRES its I4 mask (docs/assets/TEXTURES.md; Hud.c passes pixels + w*h*2 with
         * size w*h/2 — Hud.c:690/715/1045/1072): the two-tile combiner reads it as TEXEL1. The old
         * code malloc'd `m` unconditionally but filled it only when mask != NULL, so a NULL mask
         * handed t2_hud_tex_lookup UNINITIALIZED bytes to upload as masktex (todo-13 defensive
         * hole; no in-tree kind-1 caller does this — Hud.c:567/573/579/585 all pass a computed
         * mask). A NULL mask is now a decode FAILURE like every other here: the lookup returns 0
         * and the draw is skipped (draws 0 px) instead of painting a random-alpha mask. */
        if (mask == NULL) {
            free(a);
            *out_img = NULL; *out_mask = NULL; *out_hash = 0;
            return;
        }
        m = (unsigned char *) malloc((size_t) n * 4);
        if (m == NULL) {
            free(a);
            *out_img = NULL; *out_mask = NULL; *out_hash = 0;
            return;
        }
        {
            const unsigned char *ms = (const unsigned char *) mask;
            for (i = 0; i < n; i++) {
                unsigned char b = ms[i >> 1];
                unsigned char nib = (i & 1) ? (b & 15) : (b >> 4);
                unsigned char v = (unsigned char) (nib * 17);
                m[i * 4 + 0] = m[i * 4 + 1] = m[i * 4 + 2] = m[i * 4 + 3] = v;
            }
            hash ^= t2_hash_bytes(ms, (unsigned int) ((n + 1) >> 1)) * 1099511628211ULL;
        }
    }
    hash ^= ((unsigned long long) kind << 48) ^ ((unsigned long long) w << 32) ^ ((unsigned long long) h << 16);
    *out_img = a;
    *out_mask = m;
    *out_hash = hash;
}

static int t2_hud_tex_lookup(int kind, const void *img, const void *mask, int w, int h,
                             TGfxTex *out_tex, TGfxTex *out_mask)
{
    unsigned char *a = NULL, *m = NULL;
    unsigned long long hash = 0;
    int i;
    for (i = 0; i < s_hudtex_n; i++) {
        T2HudTexSlot *sl = &s_hudtex[i];
        if (sl->img == img && sl->mask == mask && sl->tw == w && sl->th == h && sl->kind == kind) {
            /* verify content did not change under a reused pointer */
            unsigned char *a2 = NULL, *m2 = NULL; unsigned long long h2 = 0;
            t2_hud_decode(kind, img, mask, w, h, &a2, &m2, &h2);
            free(a2); free(m2);
            /* Trust the cached handle only if it is still ALIVE and its stored GPU hash still
             * matches the slot's content hash (and, for kind 1, the mask texture too). A handle
             * released out from under the slot (recycled slot id) fails this and is recreated
             * below, so a stale/dead handle is never handed back. */
            if (h2 == sl->hash &&
                tgfx_tex_alive(sl->tex) && tgfx_tex_hash(sl->tex) == sl->hash &&
                (kind != 1 || sl->masktex == TGFX_NULL ||
                 (tgfx_tex_alive(sl->masktex) &&
                  tgfx_tex_hash(sl->masktex) == (sl->hash ^ 0x9E3779B97F4A7C15ULL)))) {
                *out_tex = sl->tex; *out_mask = sl->masktex; return 1;
            }
            hash = h2;
            break;
        }
    }
    t2_hud_decode(kind, img, mask, w, h, &a, &m, &hash);
    if (a == NULL) return 0;
    if (i >= s_hudtex_n) {
        if (s_hudtex_n >= s_hudtex_cap) {
            int nc = s_hudtex_cap ? s_hudtex_cap * 2 : 128;
            T2HudTexSlot *ns = (T2HudTexSlot *) realloc(s_hudtex, (size_t) nc * sizeof *ns);
            if (ns == NULL) { free(a); free(m); return 0; }
            s_hudtex = ns; s_hudtex_cap = nc;
        }
        /* Stable, unique owner token for the HAL owner ledger (same pattern as the skinned-geometry
         * slots): the slot OWNS its textures, so a content-hash dedup hit with a material texture
         * takes a real reference (refs>1) instead of sharing refs==1 with no owner — releasing the
         * co-tenant used to free the HUD slot's live handle mid-frame (latent UAR: the deferred-alpha
         * mask, shadow and HUD tiles all hand these handles to staged draws). Allocation failure
         * FAILS the lookup outright (no unowned HUD texture is ever created): the replacement path
         * below then never needs an unowned fallback, and a shared handle can never be retired or
         * released without an owner record behind it. */
        {   void *tok = malloc(1);
            if (tok == NULL) { free(a); free(m); return 0; }
            i = s_hudtex_n++;
            memset(&s_hudtex[i], 0, sizeof s_hudtex[i]);
            s_hudtex[i].img = img; s_hudtex[i].mask = mask; s_hudtex[i].tw = w; s_hudtex[i].th = h; s_hudtex[i].kind = kind;
            s_hudtex[i].owner = tok;
        }
    } else {
        /* Replacing a live slot: hand its GPU objects back DEFERRED, never release them here — a
         * draw staged earlier this frame (deferred-alpha re-draw, shadow quad, HUD tile) may still
         * name the old handle and replays at frame end. owner_release moves every handle the slot
         * owns to the ledger's pending queue (drained by tgfx_native_end_frame after the replay)
         * and clears the owner record, so the re-create below re-adopts cleanly under the same
         * token. If R.tex still references an old handle, clear it first so no dangling non-owning
         * reference survives the replacement. */
        if (s_hudtex[i].tex != TGFX_NULL && R.tex == s_hudtex[i].tex) { R.tex = TGFX_NULL; R.tex_on = 0; R.tex_w = R.tex_h = 0; }
        if (s_hudtex[i].masktex != TGFX_NULL && R.tex == s_hudtex[i].masktex) { R.tex = TGFX_NULL; R.tex_on = 0; R.tex_w = R.tex_h = 0; }
        tgfx_owner_release(s_hudtex[i].owner);   /* never NULL: token allocated at slot creation */
    }
    tgfx_owner_begin(s_hudtex[i].owner);
    s_hudtex[i].tex = tgfx_tex_create(w, h, TGFX_TF_RGBA32, a, hash);
    s_hudtex[i].masktex = TGFX_NULL;
    if (kind == 1 && m != NULL) {
        s_hudtex[i].masktex = tgfx_tex_create(w, h, TGFX_TF_RGBA32, m, hash ^ 0x9E3779B97F4A7C15ULL);
    }
    tgfx_owner_end();
    s_hudtex[i].hash = hash;
    free(a); free(m);
    *out_tex = s_hudtex[i].tex;
    *out_mask = s_hudtex[i].masktex;
    return 1;
}

void T2R_HudDrawTile(int kind, const void *img, const void *mask, int tw, int th,
                     float x, float y, float dw, float dh, float u0, float v0, float u1, float v1)
{
    TGfxTex tex = TGFX_NULL, masktex = TGFX_NULL;
    TGfxMaterial mat;
    TGfxDrawState st;
    TGfxVtxDyn v[4];
    float xs[2], ys[2];
    int combine;
    int i;
    if (s_cfg.nohud) return;
    if (img == NULL || tw <= 0 || th <= 0) return;
    if (!t2_hud_tex_lookup(kind, img, mask, tw, th, &tex, &masktex)) return;
    combine = R.combine_id >= 0 ? R.combine_id : 0x1B;
    memset(&mat, 0, sizeof mat);
    mat.key.combine = (uint16_t) combine;
    /* No silent unset fallback (phase 1b): an unset render id here is a programming
     * error. Every in-tree HUD caller stages a render mode first (Hud_SetupTextureMode
     * -> 0x19, COnScreen__BeginText -> 0x15, Hud_SetupFillMode -> 0x15), and the
     * phase-1b capture probe recorded zero unset-id hits, so fail loudly instead of
     * silently substituting the old default id 25 (TGFX_RM_PASS_XLU_SURF_2D). */
    if (R.render_id < 0) t2_fatal_render_id("T2R_HudDrawTile", R.render_id);
    mat.key.render = (uint16_t) t2_map_render_id(R.render_id);
    mat.key.flags = TGFX_MF_CLAMP_S | TGFX_MF_CLAMP_T | TGFX_MF_NO_MIP;
    if (kind == 1 && masktex != TGFX_NULL) mat.key.flags |= TGFX_MF_TEX1;
    mat.tex = tex;
    mat.tex1 = (kind == 1) ? masktex : TGFX_NULL;
    memcpy(mat.prim, R.prim, 4);
    memcpy(mat.env, R.env, 4);
    mat.prim_lod = 0;
    mat.tex_scale_s = 1.0f; mat.tex_scale_t = 1.0f;
    mat.tex_q_s = 0.0f; mat.tex_q_t = 0.0f;

    t2_ndc_from_pixels(x, y, &xs[0], &ys[0]);
    t2_ndc_from_pixels(x + dw, y + dh, &xs[1], &ys[1]);
    for (i = 0; i < 4; i++) {
        v[i].z = 0.0f;
        v[i].rgba[0] = v[i].rgba[1] = v[i].rgba[2] = v[i].rgba[3] = 255;
    }
    /* bl, tl, br, tr */
    v[0].x = xs[0]; v[0].y = ys[1]; v[0].u = u0; v[0].v = v1;
    v[1].x = xs[0]; v[1].y = ys[0]; v[1].u = u0; v[1].v = v0;
    v[2].x = xs[1]; v[2].y = ys[1]; v[2].u = u1; v[2].v = v1;
    v[3].x = xs[1]; v[3].y = ys[0]; v[3].u = u1; v[3].v = v0;

    st = *tgfx_drawstate_get_frame();
    st.dt = 0; st.du = 0; st.dc = 0; st.gf = 0; st.df = 0; st.dsp = 0;
    st.cy2 = 1; st.asc = 1.0f; st.arat = 1.0f; st.zm = 0;
    if (R.render_id >= 0) tgfx_drawstate_apply_rendermode(&st, tgfx_drawstate_last_rendermode());
    st.dt = 0; st.du = 0; st.dc = 0; st.dsp = 0;
    tgfx_native_stage_dyn_state(v, 4, &mat, TGFX_PRIM_QUADS_NDC, &st);
}

void T2R_HudFillRect(int x0, int y0, int x1, int y1, int r, int g, int b, int a)
{
    if (x1 <= x0 || y1 <= y0) return;
    T2R_DrawFillPixels(x0, y0, x1, y1,
        ((unsigned int) r) | ((unsigned int) g << 8) | ((unsigned int) b << 16) | ((unsigned int) a << 24));
}

void T2R_DecalBegin(void)
{
    TGfxTex t = TGFX_NULL, m = TGFX_NULL;
    if (s_cfg.nodecal) return;
    T2R_SetCycleType(1);
    Render_SetCombineMode(34);
    Render_SetRenderMode(0x17);
    /* Baseline sDecalSetupDList (data_rodata.c:2831-2832 / 2840-2841) uses the same geometry
     * commands as the shadow DL: clear only 0x00060400 (keep-mask 0xF9FBFF -> D9F9FBFF, preserves
     * G_ZBUFFER) then set 0x00210004 (D9FFFFFF, w1=00210004). Match it so the decal keeps dt=1. */
    T2R_SetGeometryMode(0x00060400u, 0);
    T2R_SetGeometryMode(0, 0x00210004u);
    T2R_SetPrimColor(0, 255, 255, 255, 200);
    if (t2_hud_tex_lookup(2, gShadowTexture, NULL, 16, 16, &t, &m)) {
        t2_tex_drop_ref(0, 0);   /* the decal texture is slot-owned; drop the previous ref */
        R.tex = t; R.tex_on = 1; R.tex_w = 16; R.tex_h = 16;
        R.tex_clamp_s = R.tex_clamp_t = 1;
        R.tex_mirror_s = R.tex_mirror_t = 0;
        T2R_SetTextureScale(0x8000, 0x8000, 0, 0, 1);
    }
}

void T2R_DrawDecalQuad(void)
{
    Vtx_t *q = (Vtx_t *) gUnitQuadVtx;
    if (s_cfg.nodecal) return;
    T2RVtx tv[6];
    static const int idx[6] = {0, 1, 2, 2, 3, 0};
    int k;
    for (k = 0; k < 6; k++) {
        Vtx_t *v = &q[idx[k]];
        tv[k].x = v->ob[0]; tv[k].y = v->ob[1]; tv[k].z = v->ob[2];
        tv[k].u = v->tc[0]; tv[k].v = v->tc[1];
        tv[k].rgba[0] = v->cn[0]; tv[k].rgba[1] = v->cn[1];
        tv[k].rgba[2] = v->cn[2]; tv[k].rgba[3] = v->cn[3];
    }
    T2R_DrawTris(tv, 6, 0);
}

/* ================= TUROK_SELFTEST=rendermodes =================
 * Validates the 31 canonical render modes (Render.c ids 0..30) end-to-end through the real
 * emit path: Render_SetRenderModeId -> Render_SetRenderMode (AA/RA + fog-prefix word
 * composition) -> T2R_SetRenderModeCase -> turok_native_walk_render_mode -> the HAL's last
 * render-mode word (tgfx_drawstate_last_rendermode), which is the exact word every draw's
 * df/du/dc/zm decode is derived from.
 *
 * Golden table: generated from the corrected decoder /tmp/t2out/aa_ra/decode_modes.py
 * (output /tmp/t2out/aa_ra/decode_output.txt). BASELINE = the LUS Fast3D interpreter
 * (/tmp/t2base_build/_deps/libultraship-src/src/fast/interpreter.cpp): the T2 word
 * (include/gbi_t2.h:163 gDPSetRenderMode -> GFX_W(pkt,0xE200001C,mode)) replaces
 * other_mode_L bits 3..31 verbatim (handler interpreter.cpp:3795-3801 -> GfxSpSetOtherMode
 * :2976-2981, unmasked OR, bits 0..2 sticky); with word-only low bits the effective L == word.
 * Fog prefixes come from Render_SetupFog (Render.c:762-771): ON -> ShadeA 0xC8000000 /
 * FogA 0xC4000000, OFF -> both 0x0C080000. The selftest drives Render_SetupFog itself, so the
 * fog-off column is produced by the real code path, not a table lookup.
 *
 * LUS-visible AA/RA difference across all 31 pairs: exactly ONE — id 18 G_TL_LOD (cheat-0x200
 * only). Everything else differs only in raw RDP bits (AA_EN/IM_RD/CVG) that the native path
 * does not consume — the basis for keeping the AA/RA collapse in t2_map_render_id/TGfxMaterialKey.
 */
static const unsigned int kRmSelfAA[31] = {
    0x0C1849D8u, 0xC81049D8u, 0x0C184A50u, 0x0C184B50u, 0xC8104DD8u,
    0xC81041F8u, 0xC8113078u, 0xC8112E10u, 0xC8112478u, 0xC8112438u,
    0xC8112078u, 0xC8112038u, 0x005045D8u, 0x00504B50u, 0x005049D8u,
    0x00504E50u, 0x00504B53u, 0x00553078u, 0x00553048u, 0x00504340u,
    0x00000000u, 0x00504240u, 0x0FA54040u, 0xC8104B50u, 0xC8104E50u,
    0x0C184240u, 0x0C184340u, 0x0F0A4000u, 0x00507048u, 0xC8104F50u,
    0xC4104F50u
};
static const unsigned int kRmSelfRA[31] = {
    0x0C184A50u, 0xC8104A50u, 0x0C184A50u, 0x0C184B50u, 0xC8104E50u,
    0xC81041F0u, 0xC8113078u, 0xC8112E10u, 0xC8112478u, 0xC8112438u,
    0xC8112230u, 0xC8112038u, 0x004045D0u, 0x00504B50u, 0x00504A50u,
    0x00504E50u, 0x00504B53u, 0x00553078u, 0x0F0A7008u, 0x00504340u,
    0x00000000u, 0x00504240u, 0x0FA54040u, 0xC8104B50u, 0xC8104E50u,
    0x0C184240u, 0x0C184340u, 0x0F0A4000u, 0x00507040u, 0xC8104F50u,
    0xC4104F50u
};
/* ids whose Render.c word is composed from gFogRenderModeShadeA/FogA (fog-off word =
 * (word & 0x03FFFFFF) | 0x0C080000, decode_modes.py fog_off_word / notes.md 3b). */
#define T2_RM_FOG_PREFIXED ((1u<<1)|(1u<<4)|(1u<<5)|(1u<<6)|(1u<<7)|(1u<<8)|(1u<<9)| \
                            (1u<<10)|(1u<<11)|(1u<<23)|(1u<<24)|(1u<<29)|(1u<<30))
#define T2_RM_NOFOG_PREFIX 0x0C080000u

static int rm_fail, rm_checks;
#define RM_CHECK(cond, ...) do { rm_checks++; if (!(cond)) { rm_fail++; \
    fprintf(stderr, "[rmselftest] FAIL: " __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

int T2R_RenderModesSelftest(void)
{
    /* Save every global the test touches and restore it: the test runs at app init, before the
     * first frame, and must leave the boot state exactly as it found it. */
    s32 save_aa = gRenderAntiAlias, save_fog = gFogEnabled, save_geom = gFogGeometryMode;
    u32 save_shadeA = gFogRenderModeShadeA, save_fogA = gFogRenderModeFogA;
    s32 save_cur = gCurrentRenderMode, save_comb = gCurrentCombineMode;
    uint32_t save_word = tgfx_drawstate_last_rendermode();
    int save_rid = R.render_id;                            /* game-side id, set by every emit */
    int save_rid_mirror = tgfx_drawstate_last_renderid();  /* HAL mirror (statetrace rid=) */
    int save_census = s_cfg.rmcensus;                      /* keep test emits out of T2_RMCENSUS */
    int id, aa, fog;
    rm_fail = 0; rm_checks = 0;
    s_cfg.rmcensus = 0;   /* restored below; the atexit dump then sees only real gameplay emits */

    /* (1) all 31 ids x AA/RA x fog on/off through the real emit path */
    for (id = 0; id <= 30; id++) {
        for (aa = 0; aa <= 1; aa++) {
            for (fog = 0; fog <= 1; fog++) {
                unsigned int expect, got;
                gRenderAntiAlias = aa;
                gFogEnabled = fog;
                Render_SetupFog();               /* derives prefixes + invalidates the cache */
                Render_SetRenderModeId(id);      /* forced re-emit (cache reset inside) */
                got = tgfx_drawstate_last_rendermode();
                expect = aa ? kRmSelfAA[id] : kRmSelfRA[id];
                if (!fog && (T2_RM_FOG_PREFIXED & (1u << id)))
                    expect = (expect & 0x03FFFFFFu) | T2_RM_NOFOG_PREFIX;
                RM_CHECK(got == expect, "id=%d aa=%d fog=%d word=0x%08X want 0x%08X",
                         id, aa, fog, got, expect);
            }
        }
    }

    /* (2) raw XOR pins (decode_output.txt verifier line): the AA/RA pairs differ ONLY in these
     * bits; every LUS-derived field is identical except id18 G_TL_LOD (L bit 16). id12's XOR
     * bit 20 is the second-half blender M field (IN->MEM): use_alpha stays TRUE via the
     * first half (MEM/1MA) in BOTH arms (OR of halves, interpreter.cpp:1781-1784), and the
     * native path consumes no raw blender M/B bits (blend is the id-keyed preset). */
    RM_CHECK((kRmSelfAA[12] ^ kRmSelfRA[12]) == 0x00100008u, "id12 AA^RA=0x%08X want 0x00100008",
             kRmSelfAA[12] ^ kRmSelfRA[12]);
    RM_CHECK((kRmSelfAA[18] ^ kRmSelfRA[18]) == 0x0F5F4040u, "id18 AA^RA=0x%08X want 0x0F5F4040",
             kRmSelfAA[18] ^ kRmSelfRA[18]);
    RM_CHECK((kRmSelfAA[28] ^ kRmSelfRA[28]) == 0x8u, "id28 AA^RA=0x%X want 0x8",
             kRmSelfAA[28] ^ kRmSelfRA[28]);

    /* (3) id 28 pinned word: AutomapDraw.c:353 and Cinema func_0040F240.c:811 pin the AA word
     * 0x507048 directly via T2R_SetRenderModeWord (NOT via Render_SetRenderModeId), while the
     * runtime RA arm emits 0x507040 (covered by the golden loop above). */
    T2R_SetRenderModeWord(0x507048u, 28);
    RM_CHECK(tgfx_drawstate_last_rendermode() == 0x507048u, "id28 pinned word=0x%08X want 0x507048",
             tgfx_drawstate_last_rendermode());

    /* (4) Render_SetRenderModeId rejects the whole invalid range (Render.c:192-198) without
     * staging a word or touching the cache. */
    {
        uint32_t before = tgfx_drawstate_last_rendermode();
        s32 cur_before = gCurrentRenderMode;
        RM_CHECK(Render_SetRenderModeId(31) == 0, "Render_SetRenderModeId(31) not rejected");
        RM_CHECK(Render_SetRenderModeId(-1) == 0, "Render_SetRenderModeId(-1) not rejected");
        RM_CHECK(Render_SetRenderModeId(99) == 0, "Render_SetRenderModeId(99) not rejected");
        RM_CHECK(tgfx_drawstate_last_rendermode() == before, "rejected id staged a word");
        RM_CHECK(gCurrentRenderMode == cur_before, "rejected id touched gCurrentRenderMode");
    }

    /* (5) tail selector matrix: 16 flag combos (bits 0x80/0x100/0x200/0x1000) x blend 0..7 x
     * ZModeInter x ImageRead = 512 cases; outputs must be exactly the reachable set
     * {1,3,4,5,6,7,8,9,10,11}. */
    {
        int seen[12];
        int fl, bl, zmi, ir, t, i;
        static const int allowed[12] = {0,1,0,1,1,1,1,1,1,1,1,1};
        for (i = 0; i < 12; i++) seen[i] = 0;
        for (fl = 0; fl < 16; fl++) {
            int flags = ((fl & 1) ? 0x80 : 0) | ((fl & 2) ? 0x100 : 0) |
                        ((fl & 4) ? 0x200 : 0) | ((fl & 8) ? 0x1000 : 0);
            for (bl = 0; bl < 8; bl++) {
                for (zmi = 0; zmi < 2; zmi++) {
                    for (ir = 0; ir < 2; ir++) {
                        t = t2_pick_tail_enum(flags, bl, zmi, ir);
                        rm_checks++;
                        if (t < 1 || t > 11 || !allowed[t]) {
                            rm_fail++;
                            fprintf(stderr, "[rmselftest] FAIL: tail(flags=0x%x blend=%d zmi=%d ir=%d)=%d outside reachable set\n",
                                    flags, bl, zmi, ir, t);
                        } else {
                            seen[t]++;
                        }
                    }
                }
            }
        }
        for (i = 1; i <= 11; i++)
            RM_CHECK((seen[i] > 0) == (allowed[i] > 0), "tail set: id %d %s (expected %s)", i,
                     seen[i] ? "seen" : "missing", allowed[i] ? "reachable" : "unreachable");
        /* key cases, incl. the host-boot default {0,0,1,0} -> 9 (OPA_INTER RA) */
        RM_CHECK(t2_pick_tail_enum(0, 0, 1, 0) == 9, "host-boot tail=%d want 9", t2_pick_tail_enum(0, 0, 1, 0));
        RM_CHECK(t2_pick_tail_enum(0x200, 0, 1, 0) == 7, "tail(0x200,0,1,0)=%d want 7", t2_pick_tail_enum(0x200, 0, 1, 0));
        RM_CHECK(t2_pick_tail_enum(0x1000, 0, 1, 0) == 9, "tail(0x1000,0,1,0)=%d want 9", t2_pick_tail_enum(0x1000, 0, 1, 0));
        RM_CHECK(t2_pick_tail_enum(0x100 | 0x1000, 0, 1, 0) == 3, "tail(0x1100,0,1,0)=%d want 3", t2_pick_tail_enum(0x1100, 0, 1, 0));
        RM_CHECK(t2_pick_tail_enum(0x100, 0, 1, 0) == 1, "tail(0x100,0,1,0)=%d want 1", t2_pick_tail_enum(0x100, 0, 1, 0));
        RM_CHECK(t2_pick_tail_enum(0x100 | 0x200, 0, 1, 0) == 4, "tail(0x300,0,1,0)=%d want 4", t2_pick_tail_enum(0x300, 0, 1, 0));
        RM_CHECK(t2_pick_tail_enum(0x80, 0, 1, 0) == 6, "tail(0x80,0,1,0)=%d want 6", t2_pick_tail_enum(0x80, 0, 1, 0));
        RM_CHECK(t2_pick_tail_enum(0, 0, 0, 0) == 11, "tail(0,0,0,0)=%d want 11", t2_pick_tail_enum(0, 0, 0, 0));
        RM_CHECK(t2_pick_tail_enum(0, 0, 0, 1) == 10, "tail(0,0,0,1)=%d want 10", t2_pick_tail_enum(0, 0, 0, 1));
        RM_CHECK(t2_pick_tail_enum(0, 0, 1, 1) == 8, "tail(0,0,1,1)=%d want 8", t2_pick_tail_enum(0, 0, 1, 1));
        RM_CHECK(t2_pick_tail_enum(0x200, 0, 0, 0) == 7, "tail(0x200,0,0,0)=%d want 7", t2_pick_tail_enum(0x200, 0, 0, 0));
        RM_CHECK(t2_pick_tail_enum(0, 1, 1, 0) == 5, "tail(0,1,1,0)=%d want 5", t2_pick_tail_enum(0, 1, 1, 0));
        RM_CHECK(t2_pick_tail_enum(0x1000, 1, 1, 0) == 3, "tail(0x1000,1,1,0)=%d want 3", t2_pick_tail_enum(0x1000, 1, 1, 0));
        RM_CHECK(t2_pick_tail_enum(0x100, 1, 1, 0) == 5, "tail(0x100,1,1,0)=%d want 5", t2_pick_tail_enum(0x100, 1, 1, 0));
    }

    /* (6) host-boot tail WORD: id 9 under fog-on RA (the default gameplay arm) is 0xC8112438. */
    gRenderAntiAlias = 0; gFogEnabled = 1; Render_SetupFog();
    Render_SetRenderModeId(t2_pick_tail_enum(0, 0, 1, 0));
    RM_CHECK(tgfx_drawstate_last_rendermode() == 0xC8112438u, "host-boot tail word=0x%08X want 0xC8112438",
             tgfx_drawstate_last_rendermode());

    /* (7) id 27 LUS-opaque pin (docs/decisions.md todo-11): word 0x0F0A4000 has BOTH blender
     * halves M=G_BL_CLR_IN, B=G_BL_1 and no CVG_X_ALPHA, so the LUS use_alpha predicate
     * (interpreter.cpp:1781-1784, OR of both halves) is FALSE, while the native preset
     * TGFX_RM_T2_27 (port/src/gl/05_material.inc) enables GL_BLEND. The divergence is pinned
     * here and left UNCHANGED: the only id-27 caller is CCache__DrawDebug, which has no caller
     * in this tree (census-confirmed absent from gameplay captures), so no pixel/stagehash
     * evidence exists to justify moving the preset. */
    {
        unsigned int w = kRmSelfAA[27];
        int m2 = (int)((w >> 20) & 3), b2 = (int)((w >> 16) & 3);
        int m1 = (int)((w >> 22) & 3), b1 = (int)((w >> 18) & 3);
        int use_alpha = (m2 == 1 && b2 == 0) || (m1 == 1 && b1 == 0) || ((w & 0x1000) != 0);
        RM_CHECK(w == 0x0F0A4000u && kRmSelfRA[27] == 0x0F0A4000u, "id27 word changed");
        RM_CHECK(use_alpha == 0, "id27 LUS use_alpha=%d want 0 (word 0x%08X)", use_alpha, w);
    }

    gRenderAntiAlias = save_aa; gFogEnabled = save_fog; gFogGeometryMode = save_geom;
    gFogRenderModeShadeA = save_shadeA; gFogRenderModeFogA = save_fogA;
    gCurrentRenderMode = save_cur; gCurrentCombineMode = save_comb;
    turok_native_walk_render_mode(save_word);
    R.render_id = save_rid;
    turok_native_walk_render_id(save_rid_mirror);
    s_cfg.rmcensus = save_census;
    /* restore probe: the id pair must match the exact entry values (not a hardcoded -1),
     * so a selftest run leaves no rid/mirror skew for the first frame */
    RM_CHECK(R.render_id == save_rid, "R.render_id restored=%d want %d", R.render_id, save_rid);
    RM_CHECK(tgfx_drawstate_last_renderid() == save_rid_mirror,
             "rid mirror restored=%d want %d", tgfx_drawstate_last_renderid(), save_rid_mirror);
    fprintf(stderr, "[rmselftest] %d checks, %d failure(s) -> %s\n",
            rm_checks, rm_fail, rm_fail ? "FAIL" : "PASS");
    fflush(stderr);
    return rm_fail;
}

/* ---- texture selftest (TUROK_SELFTEST=tex, todo-13) --------------------------------------
 * Pure checks for the CI4+IA16 baseline LoadBlock clamp (P1a/P1b) and the HUD kind-1 mask
 * contract. No GPU and no capture needed: t2_ia16_clamped_height is the single decision point
 * T2R_TextureLoadResource uses, and the HUD cases drive t2_hud_decode directly — the NULL-mask
 * failure path returns before the HAL, so the test creates and leaves behind nothing. */
int T2R_TextureSelftest(void)
{
    int checks = 0, fail = 0;
#define TX_CHECK(cond, ...) do { checks++; if (!(cond)) { fail++; \
    fprintf(stderr, "[texselftest] FAIL: " __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

    /* (1) the gDPLoadBlock 2047 truncation over the fmt-3 census shapes
     * (tools/assets/textures.py census: format==3 -> 64x64 x83, 128x32 x2 (idx 28,1665),
     * 32x128 x1 (idx 1806), 64x32 x17, 32x64 x21, 32x32 x30, 64x16 x2, 16x32 x1, 32x16 x1,
     * 16x16 x6). h_eff = min(h, 2048/w) for 2048 < w*h <= 4096. */
    TX_CHECK(t2_ia16_clamped_height(64, 64) == 32,   "64x64 -> %d want 32", t2_ia16_clamped_height(64, 64));
    TX_CHECK(t2_ia16_clamped_height(128, 32) == 16,  "128x32 -> %d want 16", t2_ia16_clamped_height(128, 32));
    TX_CHECK(t2_ia16_clamped_height(32, 128) == 64,  "32x128 -> %d want 64", t2_ia16_clamped_height(32, 128));
    /* unchanged shapes: w*h <= 2048 never reaches the clamp */
    TX_CHECK(t2_ia16_clamped_height(64, 32) == 32,   "64x32 -> %d want 32", t2_ia16_clamped_height(64, 32));
    TX_CHECK(t2_ia16_clamped_height(32, 64) == 64,   "32x64 -> %d want 64", t2_ia16_clamped_height(32, 64));
    TX_CHECK(t2_ia16_clamped_height(32, 32) == 32,   "32x32 -> %d want 32", t2_ia16_clamped_height(32, 32));
    TX_CHECK(t2_ia16_clamped_height(64, 16) == 16,   "64x16 -> %d want 16", t2_ia16_clamped_height(64, 16));
    TX_CHECK(t2_ia16_clamped_height(16, 32) == 32,   "16x32 -> %d want 32", t2_ia16_clamped_height(16, 32));
    TX_CHECK(t2_ia16_clamped_height(32, 16) == 16,   "32x16 -> %d want 16", t2_ia16_clamped_height(32, 16));
    TX_CHECK(t2_ia16_clamped_height(16, 16) == 16,   "16x16 -> %d want 16", t2_ia16_clamped_height(16, 16));
    TX_CHECK(t2_ia16_clamped_height(128, 16) == 16,  "128x16 -> %d want 16", t2_ia16_clamped_height(128, 16));
    /* >4096 rule: T2Port_TextureCI4IA16 refuses w*h > 4096 (port/game/t2tex.c:50) and the baseline
     * then takes the CI4 + G_TT_IA16 TLUT fallback (pre-native-baseline Texture.c case 3), which
     * has NO LoadBlock truncation — so banks above 4096 texels are NOT clamped here. None exist in
     * the US ROM census (largest fmt-3 bank is exactly 4096), so this arm is documented, not live. */
    TX_CHECK(t2_ia16_clamped_height(128, 64) == 64,  "128x64 (>4096) -> %d want 64 (no clamp)", t2_ia16_clamped_height(128, 64));
    TX_CHECK(t2_ia16_clamped_height(64, 128) == 128, "64x128 (>4096) -> %d want 128 (no clamp)", t2_ia16_clamped_height(64, 128));
    TX_CHECK(t2_ia16_clamped_height(256, 256) == 256, "256x256 (>4096) -> %d want 256 (no clamp)", t2_ia16_clamped_height(256, 256));
    /* degenerate inputs pass through (the caller guards w,h > 0 anyway) */
    TX_CHECK(t2_ia16_clamped_height(0, 64) == 64,    "w=0 passthrough");
    TX_CHECK(t2_ia16_clamped_height(64, 0) == 0,     "h=0 passthrough");
    /* the floor pin: 64x64 CI4+IA16 truncates to the 64x32 upload whose content hash is
     * 0x432c4705b079dbdf (floor_residual/FINDINGS.md F1, manifest watch tex=673) */
    TX_CHECK(t2_ia16_clamped_height(64, 64) * 64 * 2 == 4096,
             "clamped floor upload = %d B want 4096 B (the 2047-pixel LoadBlock)",
             t2_ia16_clamped_height(64, 64) * 64 * 2);

    /* (2) env decision table (P1a): default ON, both opt-out spellings, legacy =1 preserved */
    TX_CHECK(t2_ia16_clamp_decide(NULL, NULL) == 1, "unset -> clamp ON");
    TX_CHECK(t2_ia16_clamp_decide("1", NULL) == 1, "T2_BASELINE_IA16=1 -> ON (legacy meaning preserved)");
    TX_CHECK(t2_ia16_clamp_decide("0", NULL) == 0, "T2_BASELINE_IA16=0 -> OFF");
    TX_CHECK(t2_ia16_clamp_decide(NULL, "1") == 0, "T2_FULL_IA16=1 -> OFF");
    TX_CHECK(t2_ia16_clamp_decide(NULL, "0") == 1, "T2_FULL_IA16=0 -> ON");
    TX_CHECK(t2_ia16_clamp_decide("1", "1") == 0, "FULL wins over BASELINE=1");
    TX_CHECK(t2_ia16_clamp_decide("0", "1") == 0, "both opt out -> OFF");

    /* (3) HUD kind-1 mask contract: a mask is REQUIRED; NULL mask fails the decode instead of
     * handing uninitialized bytes to masktex (todo-13). kind 0 (I4) and kind 2 (I8) legitimately
     * have no mask and must keep succeeding with mask == NULL. */
    {
        /* 2x2 RGBA16 image: two opaque red, two transparent black */
        static const unsigned char img16[8] = { 0xF8, 0x01, 0xF8, 0x01, 0x00, 0x00, 0x00, 0x00 };
        static const unsigned char msk[2] = { 0x3C, 0xA5 };   /* nibbles 3,C,A,5 */
        unsigned char *a = NULL, *m = NULL;
        unsigned long long h = 0, h2 = 0;

        t2_hud_decode(1, img16, msk, 2, 2, &a, &m, &h);
        TX_CHECK(a != NULL && m != NULL && h != 0, "kind1 with mask decodes");
        if (m != NULL) {
            TX_CHECK(m[0] == 3 * 17 && m[4] == 12 * 17 && m[8] == 10 * 17 && m[12] == 5 * 17,
                     "kind1 I4 mask texels %d,%d,%d,%d want 51,204,170,85",
                     m[0], m[4], m[8], m[12]);
            TX_CHECK(a[0] == 255 && a[3] == 255 && a[8] == 0 && a[11] == 0,
                     "kind1 RGBA16 texels wrong (%d,%d / %d,%d)", a[0], a[3], a[8], a[11]);
        }
        free(m); free(a); m = NULL; a = NULL;
        /* the mask is part of the content hash: a different mask must not dedup to the same key */
        {
            static const unsigned char msk2[2] = { 0x3D, 0xA5 };
            unsigned char *x = NULL, *y = NULL;
            t2_hud_decode(1, img16, msk2, 2, 2, &x, &y, &h2);
            TX_CHECK(h2 != 0 && h2 != h, "mask change must change the hash");
            free(x); free(y);
        }
        /* NULL mask: decode failure, nothing allocated, hash 0 */
        a = (unsigned char *) 1; m = (unsigned char *) 1; h = 1;
        t2_hud_decode(1, img16, NULL, 2, 2, &a, &m, &h);
        TX_CHECK(a == NULL && m == NULL && h == 0, "kind1 with NULL mask FAILS the decode (no uninit mask upload)");
        /* and the cache lookup refuses it, so a NULL-mask kind-1 draw stages 0 pixels */
        {
            TGfxTex t = TGFX_NULL, tm = TGFX_NULL;
            TX_CHECK(t2_hud_tex_lookup(1, img16, NULL, 2, 2, &t, &tm) == 0,
                     "kind1 NULL-mask lookup must fail (draw 0 px)");
            TX_CHECK(t == TGFX_NULL && tm == TGFX_NULL, "failed lookup must hand back no handle");
        }
        /* kind 0 (I4) and kind 2 (I8) take no mask and still succeed */
        {
            static const unsigned char img4[2] = { 0x27, 0xB4 };
            static const unsigned char img8[4] = { 0x11, 0x22, 0x33, 0x44 };
            t2_hud_decode(0, img4, NULL, 2, 2, &a, &m, &h);
            TX_CHECK(a != NULL && m == NULL && h != 0, "kind0 I4 with NULL mask still decodes");
            if (a != NULL) {
                TX_CHECK(a[0] == 2 * 17 && a[3] == 2 * 17 && a[4] == 7 * 17,
                         "kind0 I4 texels %d/%d want 34/119", a[0], a[4]);
            }
            free(a); free(m); a = NULL; m = NULL;
            t2_hud_decode(2, img8, NULL, 2, 2, &a, &m, &h);
            TX_CHECK(a != NULL && m == NULL && h != 0, "kind2 I8 with NULL mask still decodes");
            if (a != NULL) {
                TX_CHECK(a[0] == 0x11 && a[3] == 0x11 && a[7] == 0x22 && a[15] == 0x44,
                         "kind2 I8 texels %02X/%02X/%02X want 11/22/44", a[0], a[7], a[15]);
            }
            free(a); free(m); a = NULL; m = NULL;
        }
    }

#undef TX_CHECK
    fprintf(stderr, "[texselftest] %d checks, %d failure(s) -> %s\n", checks, fail, fail ? "FAIL" : "PASS");
    fflush(stderr);
    return fail;
}
