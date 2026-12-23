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
extern unsigned char gIdentityMtx[0x40] DATA_ALIGN4;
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
    int dec_census;    /* T2_DEC_CENSUS: one decoder/geometry-cache census line per frame (todo-18) */
    int skin_mesh;     /* T2_SKIN_MESH=N: retained FLOAT skinned mesh arm (todo-19). Value parse
                        * (strtol, default 0 = off, "0"/garbage = off); T2_NOSKIN takes precedence
                        * (the skinned path returns before this is consulted). */
    int geo_force_reload;  /* T2_GEO_FORCE_RELOAD=N: force a geo-cache flush every N frames (leak probe, todo-18) */
    int f3pt, point;
    /* ---- todo-20 HAL Phase 4 CPU-lighting / TEXGEN A/B arms -----------------------------
     * All four are VALUE-parsed (t2_env_value_parse, strtol) and default 0 = OFF, so every
     * documented golden is byte-identical while they are unset. Registered in
     * docs/migration-switches.md with owner / removal phase. */
    int littrunc;      /* T2_LITTRUNC: baseline per-light integer TRUNCATION in t2_skin_vertex
                        * mode 0 instead of the single round-half-up (todo-20 S1 / D1). */
    int qlit;          /* T2_QLIT: upload u_qlit=1 so the vertex shader truncates the shade to a
                        * byte per light instead of accumulating in float (todo-20 S2 / D2). */
    int qfog;          /* T2_QFOG: upload u_qfog=1 so the shader truncates the fog factor to a
                        * byte before interpolation (todo-20 S2; fog parity was settled earlier,
                        * this only arms the pre-existing dead branch). */
    int texgentrunc;   /* T2_TEXGENTRUNC: truncate the texgen uv to the S10.5 integer grid,
                        * trunc(dotx*multU)/(32*texW) -- toward zero, NOT floor (a negative-vector case in the lit selftest pins the difference) -- on BOTH the GPU shader and the CPU-baked
                        * clipv_uv path (todo-20 S3 / D3). */
    int force_aa;      /* TUROK_NATIVE_FORCE_AA=1: test hook, force gRenderAntiAlias=1 per frame */
    int rmcensus;      /* T2_RMCENSUS: log every render-mode emit (id, word, AA) and dump at exit */
    int ccmensus;      /* T2_CCMENSUS (todo-21): combine-id emit census + texture-kind attribution,
                        * dumped at exit. VALUE-parsed (t2_env_value_parse), NOT mere presence, so
                        * T2_CCMENSUS=0 really means off -- unlike T2_RMCENSUS / T2_DEC_CENSUS. */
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
/* T2_CCMENSUS (todo-21 HAL Phase 5): combine-mode census.
 *
 * Three counters per engine combine id 0..41 -- the ROM's Render_SetCombineMode case numbers, which
 * is exactly what g_turok_cc_selectors is indexed by:
 *   set   — EVERY write of an id into R.combine_id, counted at the one funnel t2_cc_set(), which is
 *           fed by the T2R_SetCombineModeId chokepoint plus the two direct writes that bypass it
 *           (T2R_DrawModelFlat and T2R_DrawModelShared). It counts WRITES, so a repeated
 *           write of the SAME id counts again: T2R_SetupMaterial calls T2R_SetCombineModeId on every
 *           material setup, so an id a material keeps re-selecting is counted once per setup, not
 *           once per state change. The gCurrentCombineMode early-out lives in matched-C
 *           Render_SetCombineMode (src/us/code/Render/Render.c:13-18) and gates ONLY the callers
 *           that go through that function (e.g. T2R_DrawShadowQuad, T2R_DecalBegin);
 *           the port's own T2R_SetCombineModeId calls never reach it and are counted unconditionally.
 *           The two `R.combine_id = -1` invalidations are not writes of an id and are not counted.
 *   setup — how many of those writes came from a SUCCESSFUL T2R_SetupMaterial (the counters are
 *           noted at its single success point), which separates an id the material system really
 *           drives from one an emitter happens to poke. `setup` counts material setups, so it also
 *           re-counts an id a material keeps; `set - setup` is emitter-driven, not "wasted" writes.
 *   kind  — texture-frame kind histogram at the write: 0..5 = info.frame->kind, 6 = no texture
 *           bound, 7 = out-of-range kind. This is the evidence behind the TEX1/LOD NOT_TESTED note:
 *           id 35 (the two-tile LOD blend) is only reachable from kinds 4/5, and the shipped ROM
 *           has no kind 4/5 assets, so its row is never exercised by any capture.
 * The dump prints ALL 42 rows including the zero ones, so "never emitted" is stated rather than
 * inferred from a missing line. Dumped once at process exit like t2_rm_census_dump.
 */
#define T2_CC_N         42          /* == TGFX_CC_COUNT: the ROM's 42 Render_SetCombineMode cases */
#define T2_CC_KINDS      8
#define T2_CC_NO_TEX     6          /* kind bucket: no texture bound at the write */
#define T2_CC_ODD_KIND   7          /* kind bucket: kind outside 0..5 */
static unsigned long s_cc_set[T2_CC_N];
static unsigned long s_cc_setup[T2_CC_N];
static unsigned long s_cc_kind[T2_CC_N][T2_CC_KINDS];
static unsigned long s_cc_other;    /* writes with an id outside 0..41 (must stay 0) */
static int s_cc_kind_now = T2_CC_NO_TEX;

/* Called by T2R_SetupMaterial's TEXTURE branch only, to label the kind of the texture the combine
 * writes below will read. A kind outside 0..5 lands in ODD_KIND; the no-texture path assigns
 * NO_TEX directly (t2_cc_notex) — routing 6 through this clamp would relabel it as ODD_KIND. */
static void t2_cc_texkind(int kind)
{
    s_cc_kind_now = (kind >= 0 && kind <= 5) ? kind : T2_CC_ODD_KIND;
}
static void t2_cc_notex(void) { s_cc_kind_now = T2_CC_NO_TEX; }

/* The census funnel: EVERY write of an id into R.combine_id goes through here. */
static void t2_cc_set(int id)
{
    R.combine_id = id & 0xFFFF;
    if (!s_cfg.ccmensus) return;
    if (id < 0 || id >= T2_CC_N) { s_cc_other++; return; }
    s_cc_set[id]++;
    s_cc_kind[id][s_cc_kind_now]++;
}

/* Noted at T2R_SetupMaterial's single success point; also clears the kind label so emitters that
 * run outside a material setup (shadow quad, decal, flat model) are attributed NO_TEX. */
static void t2_cc_setup_done(void)
{
    if (s_cfg.ccmensus && R.combine_id >= 0 && R.combine_id < T2_CC_N) s_cc_setup[R.combine_id]++;
    s_cc_kind_now = T2_CC_NO_TEX;
}

static void t2_cc_census_dump(void)
{
    int i, k, live = 0;
    unsigned long total = 0;
    fprintf(stderr, "[ccmensus] set = every write of an id into R.combine_id (repeats included),"
                    " setup = writes from a successful T2R_SetupMaterial, kinds = %d..%d / %d no-tex / %d other\n",
            0, 5, T2_CC_NO_TEX, T2_CC_ODD_KIND);
    for (i = 0; i < T2_CC_N; i++) {
        total += s_cc_set[i];
        if (s_cc_set[i]) live++;
        fprintf(stderr, "[ccmensus] id=%2d set=%-8lu setup=%-8lu kinds=",
                i, s_cc_set[i], s_cc_setup[i]);
        for (k = 0; k < T2_CC_KINDS; k++) fprintf(stderr, "%s%lu", k ? "," : "", s_cc_kind[i][k]);
        fprintf(stderr, "%s\n", s_cc_set[i] ? "" : "   <-- NEVER EMITTED");
    }
    fprintf(stderr, "[ccmensus] %d/%d ids emitted, %lu writes total, %lu out-of-range\n",
            live, T2_CC_N, total, s_cc_other);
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

/* T2_SKIN_MESH value parse (todo-19 cond 6): strtol VALUE parse, not mere presence -- "0" and
 * garbage both disable (default off), any other nonzero value enables. T2_NOSKIN takes precedence
 * at the call site. Pure so T2R_SkinMeshSelftest can cover unset/0/1/garbage. */
static int t2_skin_mesh_parse(const char *e)
{
    return e ? (int) strtol(e, NULL, 10) : 0;
}

/* Shared VALUE parse for the todo-20 HAL Phase 4 arms (T2_LITTRUNC / T2_QLIT / T2_QFOG /
 * T2_TEXGENTRUNC): strtol VALUE parse, NOT mere presence -- unset, "0" and garbage all DISABLE and
 * any other nonzero value arms. Same convention as T2_SKIN_MESH above (todo-19 cond 6), so a
 * recipe that writes `T2_QLIT=0` really means "off". Pure so the selftest can drive every spelling
 * without touching the process environment. */
static int t2_env_value_parse(const char *e)
{
    return e ? (int) strtol(e, NULL, 10) : 0;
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
    /* todo-20 HAL Phase 4 CPU-lighting / TEXGEN A/B arms (docs/migration-switches.md). All four
     * are value-parsed and default OFF, so the goldens are byte-identical while they are unset. */
    s_cfg.littrunc    = t2_env_value_parse(getenv("T2_LITTRUNC"));
    s_cfg.qlit        = t2_env_value_parse(getenv("T2_QLIT"));
    s_cfg.qfog        = t2_env_value_parse(getenv("T2_QFOG"));
    s_cfg.texgentrunc = t2_env_value_parse(getenv("T2_TEXGENTRUNC"));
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
    /* VALUE-parsed on purpose (see the T2_CCMENSUS block): a census that a harness script passes
     * through must be switchable off with =0, unlike the older presence-parsed censuses. */
    s_cfg.ccmensus = t2_env_value_parse(getenv("T2_CCMENSUS"));
    s_cfg.dec_census = getenv("T2_DEC_CENSUS") != NULL;
    s_cfg.skin_mesh = t2_skin_mesh_parse(getenv("T2_SKIN_MESH"));
    e = getenv("T2_GEO_FORCE_RELOAD");
    s_cfg.geo_force_reload = e ? (int) strtol(e, NULL, 10) : 0;
    if (s_cfg.rmcensus) atexit(t2_rm_census_dump);
    if (s_cfg.ccmensus) atexit(t2_cc_census_dump);
}

/* Cross-file accessors for the GL material-bind path (gl/05_material.inc), which must not call
 * getenv() per bind. Backed by the parse-once config above; t2_dbg_init() is idempotent, so this
 * is safe even if a bind were to run before the first T2R_FrameBegin. */
int t2_native_env_f3pt(void) { t2_dbg_init(); return s_cfg.f3pt; }
int t2_native_env_point(void) { t2_dbg_init(); return s_cfg.point; }
/* todo-20: the GL side of the CPU-lighting / TEXGEN arms. Same parse-once pattern, so the material
 * bind and the CPU clip path never call getenv(). Each MUST be stubbed in port/tests/t2_vp_harness.c,
 * which links t2_native WITHOUT the game bridge TU these definitions live in. */
int t2_native_env_qlit(void) { t2_dbg_init(); return s_cfg.qlit; }
int t2_native_env_qfog(void) { t2_dbg_init(); return s_cfg.qfog; }
int t2_native_env_texgentrunc(void) { t2_dbg_init(); return s_cfg.texgentrunc; }

static int t2_hud_tex_lookup(int kind, const void *img, const void *mask, int w, int h, TGfxTex *out_tex, TGfxTex *out_mask);
static int t2_tex_is_hud_cached(TGfxTex t);
static void t2_tex_drop_ref(int keep_if_hash, unsigned long long keep_hash);
/* geometry-cache lifetime + decoder census (defined with the slot table below) */
static void t2_geo_retire_sweep(void);
static int  t2_geo_reload_detected(int *why);
static void t2_geo_flush(const char *why);
static void t2_dbg_census_frame(void);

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
    /* Level-reload geometry-cache flush (D-8): free the previous frame's retired owner tokens,
     * then flush s_geo_slots when the level identity (gScene.m_nLevel / gScene.m_pLevelHeader) or
     * the gameplay-frame counter (reset to 0 by every CScene__LoadLevel, incl. same-index reloads)
     * indicates a (re)load. Runs at frame BEGIN. The token free is safe regardless of whether the
     * previous frame drained the ledger (this frame-begin also runs on skipped-draw / two-task
     * frames with no tgfx_native_end_frame): the ledger flush releases by kind+handle and never
     * dereferences the owner pointer (tgfx_common.c:920-933; rev3 condition 4). */
    t2_geo_retire_sweep();
    {
        int why = 0;
        if (t2_geo_reload_detected(&why))
            t2_geo_flush(why == 1 ? "first" : why == 2 ? "level/header" : "gameplay-decrease");
    }
    /* T2_GEO_FORCE_RELOAD=N (leak probe, inert by default): force a flush every N frames to
     * simulate repeated same-index reloads; the census then shows geo_slots / owner_live return
     * to the post-flush baseline instead of growing per visit. Flushes never change pixels (the
     * meshes are content-hash deduped and recreated identically on the next draw). */
    if (s_cfg.geo_force_reload > 0 && gFrameCount > 0 &&
        (gFrameCount % (u32) s_cfg.geo_force_reload) == 0) t2_geo_flush("force");
    t2_dbg_census_frame();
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
    t2_cc_set(id);   /* the census funnel — the only place R.combine_id takes an id */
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
                int i;  /* declared here: the ARM (devkitARM gcc) build keeps -std=gnu89 */
                fprintf(f, "P6\n%d %d\n255\n", w, h);
                for (i = 0; i < w * h; i++) fwrite(rgba + i * 4, 1, 3, f);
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
        t2_cc_texkind((int) info.frame->kind);   /* T2_CCMENSUS: label the combine writes below */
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
        t2_cc_notex();                           /* T2_CCMENSUS: no texture bound on this path */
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
    t2_cc_setup_done();   /* T2_CCMENSUS: attribute the surviving combine id to a material setup */
    R.mat_valid = 1;
    return 1;
}

/* ---------- model stream helpers ---------- */
/* One opcode step of the packed stream (Render.c:331-336 format). Shared by the two
 * matched-C-frozen scanners below (T2Model_PackedLength / PackedVertexCount, called from
 * Render.c:368/:416/:420) and by the unified decode core (t2_packed_decode). NON-ALLOCATING:
 * it reads the opcode at p (the caller owns the terminator/bounds contract) and returns the
 * class, the byte length of THIS single opcode, and its decoded fields. The triangle-pair
 * lookahead is NOT part of a single step (the callers apply it) so the scanners keep their
 * exact terminator-inclusive length semantics (p - packed + 1) and cnt==0->32 vertex count. */
#define T2OP_TRI     0
#define T2OP_VLOAD   1
#define T2OP_BONE    2
#define T2OP_MODIFY  3
#define T2OP_UNKNOWN 4
typedef struct {
    int cls;
    int len;
    int first;          /* VLOAD first slot / MODIFY target slot */
    int cnt;            /* VLOAD count, cnt==0 already mapped to 32 */
    int bone;           /* BONE matrix index (segment-1), unvalidated */
    unsigned int w;     /* MODIFY post-scale word: high u16 = S, low u16 = T */
    int a, b, d;        /* TRI 5-bit slot refs */
} T2Op;

/* Byte length of the opcode whose first byte is `c` -- the SINGLE source of truth for both the
 * opcode decode (t2_op_step) and the decoder's bounds pre-check (t2_packed_decode), so the two can
 * never disagree about how many bytes an opcode reads. TRI/VLOAD/BONE = 2, MODIFY = 5, unknown = 1. */
static int t2_op_length(unsigned char c)
{
    if (c & 0x80) return 2;
    switch (c & 0x60) {
    case 0x20: return 2;
    case 0x40: return 2;
    case 0x60: return 5;
    default:   return 1;
    }
}

/* Decode the opcode at `p`. Reads t2_op_length(*p) bytes -- the CALLER must guarantee those bytes
 * are in bounds. The matched-C scanners (T2Model_PackedLength/PackedVertexCount) call this with no
 * length bound (their frozen contract is "a terminator exists within valid memory"); the decode
 * core bounds-checks with t2_op_length BEFORE calling it (rev3 condition 1). */
static T2Op t2_op_step(const unsigned char *p)
{
    T2Op o;
    unsigned char c = *p;
    o.first = o.cnt = o.bone = 0; o.w = 0; o.a = o.b = o.d = 0;
    o.len = t2_op_length(c);
    if (c & 0x80) {
        unsigned int w = ((unsigned int) p[0] << 8) | p[1];
        o.cls = T2OP_TRI;
        o.a = (int) ((w >> 10) & 31); o.b = (int) ((w >> 5) & 31); o.d = (int) (w & 31);
    } else {
        switch (c & 0x60) {
        case 0x20: {
            unsigned int w = ((unsigned int) p[0] << 8) | p[1];
            o.cls = T2OP_VLOAD;
            o.first = (int) ((w >> 5) & 31);
            o.cnt = (int) (w & 31);
            if (o.cnt == 0) o.cnt = 32;
            break;
        }
        case 0x40: o.cls = T2OP_BONE; o.bone = (int) p[1]; break;
        case 0x60:
            o.cls = T2OP_MODIFY; o.first = (int) (c & 31);
            o.w = ((unsigned int) p[1] << 24) | ((unsigned int) p[2] << 16) |
                  ((unsigned int) p[3] << 8) | (unsigned int) p[4];
            break;
        default: o.cls = T2OP_UNKNOWN; break;
        }
    }
    return o;
}

unsigned int T2Model_PackedLength(const unsigned char *packed)
{
    const unsigned char *p = packed;
    unsigned char c = *p;
    while (c != 0) {
        T2Op o = t2_op_step(p);
        p += o.len;
        if (o.cls == T2OP_TRI && (*p & 0x80)) p += 2;   /* triangle-pair lookahead */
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
        T2Op o = t2_op_step(p);
        if (o.cls == T2OP_VLOAD) total += (unsigned int) o.cnt;
        p += o.len;
        if (o.cls == T2OP_TRI && (*p & 0x80)) p += 2;   /* triangle-pair lookahead */
        c = *p;
    }
    return total;
}

typedef struct {
    int16_t x, y, z;
    int64_t s, t;        /* UNCLAMPED de-quantised UV (int64: T2_QSCALE<1 debug => r can exceed INT32_MAX) */
    uint8_t cn[4];
    uint8_t bone;        /* bone latched at vertex-load time (segment-1 matrix index) */
    int32_t src;         /* load-event output index this vertex derives from (lineage) */
} T2DecVtx;

/* Slot kinds (todo-19 D-P3-6): the static scan and the skinned scan must never match each other's
 * slots. memset-zeroed slots are T2_GEO_STATIC, so the untouched static path keeps working. */
#define T2_GEO_STATIC 0
#define T2_GEO_SKIN   1

typedef struct {
    const T2ModelPart *part;
    const void *vtx_base;
    unsigned long long packed_hash;
    unsigned long long geom_hash;
    TGfxMesh mesh;
    void *owner;          /* stable HAL owner token (s_geo_slots reallocs, so not &slot) */
    int nv;
    int ni;
    unsigned long last_use;   /* gFrameCount at last hit/alloc -- LRU key for the bounded backstop */
    /* ---- skinned (T2_GEO_SKIN) fields, todo-19; zero for static slots ---- */
    int8_t kind;              /* T2_GEO_STATIC / T2_GEO_SKIN */
    const void *bone_base;    /* persistent key: bone-array base pointer (identity, NOT contents) */
    unsigned long long vtx_hash;  /* persistent key: base_vtx bytes */
    unsigned long long qfold;     /* persistent key: effective (qs,qt) bits folded */
    struct { unsigned long frame; unsigned long long ctx; } claim;
                              /* last (frame, light/mode ctx) the retained buffer was refreshed
                               * for; see t2_skin_claim_decide */
    T2DecVtx *tv;  int tvn;   /* decoded template (positions/bone/lineage/raw uv) */
    uint16_t *tidx; int tin;  /* decoded template index list */
    TGfxVtxDyn *upd;          /* per-frame update buffer (tvn entries) */
} T2GeoSlot;

static T2GeoSlot *s_geo_slots;
static int s_geo_count, s_geo_cap;

/* ---- level-reload flush + bounded eviction (D-8) --------------------------------------
 * s_geo_slots used to pin every mesh it ever created: a level change (or a same-index reload)
 * decompresses fresh model parts at new addresses, so the old slots never match again yet keep
 * their mesh alive through the HAL owner token forever -> unbounded growth across levels.
 *
 * Trigger: at frame BEGIN
 * compare a cached token against (gScene.m_nLevel, gScene.m_pLevelHeader) and flush on EITHER
 * changing. m_nLevel ALONE misses same-index reloads: CScene__LoadLevel assigns m_nLevel
 * directly with no -1 between loads (CScene.c:961 and the VM_TEXT variant :1146; the -1 init is
 * boot-only :411), New Game reloads level 0 (CEngineApp_engine.c:1472), and CScene__UpdateWarp
 * can warp to the same index. The header is re-assigned from the freshly requested block on every
 * load (CScene.c:1022/:1207) so it USUALLY changes on a same-index reload -- but heap reuse is
 * deterministic, so the header ADDRESS is NOT guaranteed to differ (rev3 condition 3). The
 * reliable same-index signal is gFrameCountGameplay, which CScene__LoadLevel resets to 0
 * (CScene.c:944/:1131) and New Game resets (CEngineApp_engine.c:1559): a DECREASE between two
 * frame-begins can only be a (re)load. So flush when the pair changes OR gFrameCountGameplay
 * decreased.
 *
 * Even with both detectors a hard LRU bound (T2_GEO_SLOT_MAX) caps the table absolutely, so a
 * reload path that slips past both is leak-BOUNDED, not leak-free-by-luck. The cap is far above
 * any measured working set, so normal play never evicts.
 *
 * Initial sentinel { m_nLevel = -1, header = NULL, gameplay = 0 }: the first frame flushes an
 * empty slot table -- harmless. */
#define T2_GEO_SLOT_MAX 8192
static s32 s_geo_tok_level = -1;
static const void *s_geo_tok_header = NULL;
static u32 s_geo_tok_gameplay = 0;
static int s_geo_tok_valid = 0;

/* Released owner tokens are freed at the NEXT frame-begin -- best-effort, NOT a strict drain gate
 * (T2R_FrameBegin also runs on skipped-draw / two-task frames with no end_frame drain, so the ledger
 * may not have drained). Harmless: tgfx_owner_flush reads only kind+handle, never the owner POINTER
 * (TGfxOwnerRef tgfx_common.c:662, pushed by own_push tgfx_common.c:670; flush :920-933), so a freed
 * token still queued is never dereferenced. Matches t2_geo_retire_sweep (:1323-1329), decisions todo-18. */
static void **s_geo_retire; static int s_geo_nretire, s_geo_retire_cap;

/* debug census counters (T2_DEC_CENSUS) -- one line per frame from t2_dbg_census_frame(). */
static unsigned long s_census_decode, s_census_cache_hit, s_census_cache_rebuild;
static unsigned long s_census_tri_skipped, s_census_unknown_ops, s_census_shade_calls;
static unsigned long s_census_nv_sum, s_census_ni_sum;
static int s_census_max_bone;
static unsigned long s_census_flushes;
/* skinned mesh-path counters (todo-19): slot hit/miss/rebuild, claim keep, same-frame ctx
 * conflict (dyn fallback), TEXGEN carve-out dyn draws, update bytes, and the bone-count
 * histogram (Phase-3b bone-palette sizing input: <=4/<=8/<=14/<=20/<=60/>60 per decode). */
static unsigned long s_census_skin_hit, s_census_skin_miss, s_census_skin_rebuild;
static unsigned long s_census_skin_keep, s_census_skin_ctx_conflict, s_census_skin_texgen_dyn;
static unsigned long s_census_skin_upd_bytes;
static unsigned long s_census_skin_bone_hist[6];
static void t2_skin_bone_hist(int max_bone)
{
    if (!s_cfg.dec_census) return;
    if      (max_bone <= 4)  s_census_skin_bone_hist[0]++;
    else if (max_bone <= 8)  s_census_skin_bone_hist[1]++;
    else if (max_bone <= 14) s_census_skin_bone_hist[2]++;
    else if (max_bone <= 20) s_census_skin_bone_hist[3]++;
    else if (max_bone <= 60) s_census_skin_bone_hist[4]++;
    else                     s_census_skin_bone_hist[5]++;
}

/* One census line per frame that drew geometry (T2_DEC_CENSUS). Reports the PREVIOUS frame's
 * decode/cache/shade totals (accumulated during its draws), the current slot-table size and the
 * HAL owner-ledger live count (the D-8 leak signal), then resets the per-frame accumulators. */
static void t2_dbg_census_frame(void)
{
    int live = 0;
    if (!s_cfg.dec_census) return;
    /* rev4 condition 2: skin-only frames carry skin counters with zero static decode activity --
     * the gate covers EVERY per-frame accumulator, not just the static decode trio. When the gate
     * returns early all counters (incl. upd_bytes/bone_hist, which only grow alongside decode or
     * the skin counters) are zero, so the print-then-reset below never skips a reset that matters:
     * no carryover across frames. */
    if (s_census_decode == 0 && s_census_cache_hit == 0 && s_census_cache_rebuild == 0 &&
        s_census_skin_hit == 0 && s_census_skin_miss == 0 && s_census_skin_rebuild == 0 &&
        s_census_skin_keep == 0 && s_census_skin_ctx_conflict == 0 && s_census_skin_texgen_dyn == 0) return;
    tgfx_owner_stats(&live, NULL);
    fprintf(stderr,
        "[decensus] frame=%u decode=%u hit=%u rebuild=%u nv=%u ni=%u tri_skip=%u unknown=%u "
        "shade=%u maxbone=%d geo_slots=%d owner_live=%d flushes=%u"
        " skin(hit=%u miss=%u rebuild=%u keep=%u ctxconf=%u texgendyn=%u updb=%u)"
        " bone(le4=%u le8=%u le14=%u le20=%u le60=%u gt60=%u)\n",
        gFrameCount, s_census_decode, s_census_cache_hit, s_census_cache_rebuild,
        s_census_nv_sum, s_census_ni_sum, s_census_tri_skipped, s_census_unknown_ops,
        s_census_shade_calls, s_census_max_bone, s_geo_count, live, s_census_flushes,
        s_census_skin_hit, s_census_skin_miss, s_census_skin_rebuild, s_census_skin_keep,
        s_census_skin_ctx_conflict, s_census_skin_texgen_dyn, s_census_skin_upd_bytes,
        s_census_skin_bone_hist[0], s_census_skin_bone_hist[1], s_census_skin_bone_hist[2],
        s_census_skin_bone_hist[3], s_census_skin_bone_hist[4], s_census_skin_bone_hist[5]);
    s_census_decode = s_census_cache_hit = s_census_cache_rebuild = 0;
    s_census_nv_sum = s_census_ni_sum = s_census_tri_skipped = s_census_unknown_ops = 0;
    s_census_shade_calls = 0; s_census_max_bone = 0;
    s_census_skin_hit = s_census_skin_miss = s_census_skin_rebuild = 0;
    s_census_skin_keep = s_census_skin_ctx_conflict = s_census_skin_texgen_dyn = 0;
    s_census_skin_upd_bytes = 0;
    memset(s_census_skin_bone_hist, 0, sizeof s_census_skin_bone_hist);
}

static void t2_geo_retire_push(void *tok)
{
    if (tok == NULL) return;
    if (s_geo_nretire >= s_geo_retire_cap) {
        int nc = s_geo_retire_cap ? s_geo_retire_cap * 2 : 64;
        void **np = (void **) realloc(s_geo_retire, (size_t) nc * sizeof *np);
        /* OOM on the retire list: free the token immediately rather than leak. Safe because the
         * owner-ledger flush reads only kind+handle, never the owner pointer (tgfx_common.c:920-933),
         * so a freed token is never dereferenced even if its pointer value is still queued. */
        if (np == NULL) { free(tok); return; }
        s_geo_retire = np; s_geo_retire_cap = nc;
    }
    s_geo_retire[s_geo_nretire++] = tok;
}

/* Release one slot's mesh (deferred handle drop -- staged draws this frame survive the
 * end-of-frame replay) and queue its owner token for next-frame free. */
static void t2_geo_release_slot(int i)
{
    if (s_geo_slots[i].owner != NULL) {
        if (s_geo_slots[i].mesh != TGFX_NULL) tgfx_owner_release(s_geo_slots[i].owner);
        t2_geo_retire_push(s_geo_slots[i].owner);
        s_geo_slots[i].owner = NULL;
    }
    s_geo_slots[i].mesh = TGFX_NULL;
    /* skinned template/update payloads go with the slot (todo-19 cond 7) -- harmless for static
     * slots, whose payload pointers are NULL. */
    free(s_geo_slots[i].tv);    s_geo_slots[i].tv = NULL;
    free(s_geo_slots[i].tidx);  s_geo_slots[i].tidx = NULL;
    free(s_geo_slots[i].upd);   s_geo_slots[i].upd = NULL;
}

/* Release every live slot's mesh and queue its token; keep the array allocated for reuse. */
static void t2_geo_flush(const char *why)
{
    int i;
    if (s_cfg.dec_census && s_geo_count > 0) {
        int live = 0; tgfx_owner_stats(&live, NULL);
        fprintf(stderr, "[geocensus] flush frame=%u why=%s slots=%d owner_live=%d\n",
                gFrameCount, why, s_geo_count, live);
        s_census_flushes++;
    }
    for (i = 0; i < s_geo_count; i++) t2_geo_release_slot(i);
    s_geo_count = 0;
}

void T2R_CacheBlockFreed(const void *data, int size)
{
    const char *lo = (const char *) data, *hi = lo + size;
    int i = 0;
    if (data == NULL) return;
    while (i < s_geo_count) {
        const char *p = (const char *) s_geo_slots[i].part;
        if (p < lo || p >= hi) { i++; continue; }
        t2_geo_release_slot(i);
        s_geo_slots[i] = s_geo_slots[--s_geo_count];
    }
}

/* Free the tokens retired at the previous frame-begin. This is best-effort defence-in-depth, NOT a
 * strict drain gate: T2R_FrameBegin also runs on T2_DRAW_FROM skipped-draw frames and two-task
 * builds that do NOT run tgfx_native_end_frame, so a retired token can be freed while its POINTER
 * value still sits in the owner ledger's pending queue. That is harmless: tgfx_owner_flush drains by
 * kind+handle and never dereferences the owner pointer (tgfx_common.c:920-933). The one-frame defer
 * only narrows the window in which a freed token's stale pointer lingers in the queue -- it does not
 * guarantee the queue was drained first (rev3 condition 4). */
static void t2_geo_retire_sweep(void)
{
    int i;
    for (i = 0; i < s_geo_nretire; i++) free(s_geo_retire[i]);
    s_geo_nretire = 0;
}

/* Level-reload detector: returns 1 (and refreshes the token) when a reload happened. */
static int t2_geo_reload_detected(int *why)
{
    s32 lvl = gScene.m_nLevel;
    const void *hdr = (const void *) gScene.m_pLevelHeader;
    u32 gp = gFrameCountGameplay;
    int changed;
    /* *why labels the branch for the census: 1=first-frame sentinel, 2=level/header change,
     * 3=gameplay-counter decrease (the same-index-reload signal). */
    if (!s_geo_tok_valid)                                       { changed = 1; *why = 1; }
    else if (lvl != s_geo_tok_level || hdr != s_geo_tok_header) { changed = 1; *why = 2; }
    else if (gp < s_geo_tok_gameplay)                           { changed = 1; *why = 3; }
    else                                                        { changed = 0; *why = 0; }
    s_geo_tok_level = lvl; s_geo_tok_header = hdr; s_geo_tok_gameplay = gp; s_geo_tok_valid = 1;
    return changed;
}

static int t2_geo_lru_victim(void)
{
    int i, victim = 0;
    unsigned long best = s_geo_slots[0].last_use;
    for (i = 1; i < s_geo_count; i++)
        if (s_geo_slots[i].last_use < best) { best = s_geo_slots[i].last_use; victim = i; }
    return victim;
}

static int t2_geo_slot_alloc(void)
{
    if (s_geo_count >= T2_GEO_SLOT_MAX) {
        /* Bounded backstop (D-8): evict the least-recently-used slot and reuse its index. */
        int victim = t2_geo_lru_victim();
        t2_geo_release_slot(victim);
        memset(&s_geo_slots[victim], 0, sizeof s_geo_slots[0]);
        s_geo_slots[victim].owner = malloc(1);
        if (s_geo_slots[victim].owner == NULL) return -1;
        s_geo_slots[victim].last_use = (unsigned long) gFrameCount;
        return victim;
    }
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
     * life (until the slot is flushed/evicted, when the token is retired and freed next frame). */
    s_geo_slots[s_geo_count].owner = malloc(1);
    if (s_geo_slots[s_geo_count].owner == NULL) return -1;
    s_geo_slots[s_geo_count].last_use = (unsigned long) gFrameCount;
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

/* ================= unified packed-stream decode core (todo-18) =================
 * One opcode walk shared by the static cached-MESH path (t2_part_mesh) and the dynamic skinned-DYN
 * path (t2_stage_skinned_part). It reproduces the two former decoders' single-token behaviour
 * EXACTLY: 0x80 triangle pairs (5-bit slot refs + pair lookahead), 0x20 vertex load (vtx_cursor
 * consumption + the two defensive guards), 0x40 bone latch (per vertex-slot at LOAD time -- vault
 * 3ds-gpu-skinning-rigid-bone-palette.md §43.15), 0x60 MODIFYVTX copy-on-write via t2_unquantize_uv.
 *
 * The core is pass-agnostic: it stores RAW object-space positions, the latched bone index, and
 * UNCLAMPED int64 UVs (D-1 made explicit -- the MESH int16 clamp is applied by the static caller at
 * store, the DYN caller keeps float). Per-pass staging (bone transform / CPU shade / UV width /
 * mesh-vs-dyn) lives in the callers.
 *
 * Load-source lineage (rev3 condition 1): a 0x20 load sets src = its own output index; a 0x60
 * copy-on-write copies the source vertex and carries its src unchanged (chained mods keep pointing
 * at the original load). Downstream per-vertex work (bone transform, shade) keys on src == own index
 * so it runs once per LOAD event -- matching the old skinned path, whose 0x60 mutated only cache u/v
 * (:1607-1609) and never re-transformed. Without lineage the COW copies (nv = loads + applied mods)
 * would be re-shaded, inflating the workload above the old path (D-9).
 *
 * Failure policy (PD E-01 adapted): the stream is engine-produced, so an unknown opcode is a counted
 * 1-byte skip (the format's own rule -- T2Model_PackedLength agrees), NOT fatal; but the walk is
 * BOUNDED by packed_len (D-5) and every realloc is checked (D-7): an overrun or OOM returns -1 and
 * the caller frees via t2_dec_free. Invariant: ni == 3*ntri_emitted (do NOT assert nv <= ni --
 * unreferenced loads and MODIFYVTX copies legitimately make nv > ni). */
typedef struct {
    T2DecVtx *v;
    int nv, vcap;
    uint16_t *idx;
    int ni, icap;
    int ntri_emitted, tri_skipped, mod_applied, unknown_ops, max_bone;
} T2DecOut;

static void t2_dec_reset(T2DecOut *out)
{
    memset(out, 0, sizeof *out);
}

static void t2_dec_free(T2DecOut *out)
{
    free(out->v); free(out->idx);
    out->v = NULL; out->idx = NULL;
    out->nv = out->vcap = out->ni = out->icap = 0;
}

/* Map one decoded vertex to the retained MESH vertex. The int16 UV clamp lives HERE (static path
 * only -- D-1: the MESH int16 format cannot represent post-scale sm > 32767*q, so the deferred-q
 * arm clamps; the DYN path keeps the unclamped float). `flag` is the pad: set to 0 (D-2/D-3 -- no
 * bone overload; GL ignores it, C3D overwrites it with w=1). */
static void t2_dec_to_n64(const T2DecVtx *dv, TGfxVtxN64 *o)
{
    int64_t ss = dv->s, tt = dv->t;
    o->x = dv->x; o->y = dv->y; o->z = dv->z;
    o->flag = 0;
    if (ss > 32767) ss = 32767; else if (ss < -32768) ss = -32768;
    if (tt > 32767) tt = 32767; else if (tt < -32768) tt = -32768;
    o->s = (int16_t) ss; o->t = (int16_t) tt;
    memcpy(o->cn.rgba, dv->cn, 4);
}

/* returns 0 ok, -1 OOM/overrun (caller must t2_dec_free on 0; on -1 nothing was allocated). */
static int t2_packed_decode(const unsigned char *packed, unsigned int packed_len,
                            const Vtx_t *base_vtx, unsigned int vtx_count,
                            float qs, float qt, T2DecOut *out)
{
    int cache[64];
    int i, bone = 0;
    unsigned int vtx_cursor = 0;
    const unsigned char *p = packed;
    const unsigned char *end = packed + packed_len;   /* always non-NULL: packed_len==0 => end==p => immediate overrun (rev3 cond 1) */
    T2DecVtx *v = NULL;
    uint16_t *idx = NULL;
    int nv = 0, ni = 0, vcap, icap;

    t2_dec_reset(out);
    for (i = 0; i < 64; i++) cache[i] = -1;
    vcap = (int) vtx_count + (int) (packed_len / 2) + 16;
    icap = (int) (packed_len / 2) * 3 + 24;
    v = (T2DecVtx *) malloc((size_t) vcap * sizeof *v);
    idx = (uint16_t *) malloc((size_t) icap * sizeof *idx);
    if (v == NULL || idx == NULL) { free(v); free(idx); return -1; }

    while (1) {
        T2Op o;
        if (p >= end) { free(v); free(idx); t2_dec_reset(out); return -1; }   /* D-5 overrun: no terminator within packed_len */
        if (*p == 0) break;
        /* Truncated opcode: the opcode's own bytes must fit before t2_op_step reads them (TRI/VLOAD/
         * BONE read p[1], MODIFY reads p[1..4]). No OOB read at end-1 (rev3 condition 1). */
        if ((size_t) (end - p) < (size_t) t2_op_length(*p)) { free(v); free(idx); t2_dec_reset(out); return -1; }
        o = t2_op_step(p);
        switch (o.cls) {
        case T2OP_TRI:
            p += 2;
            if (cache[o.a] >= 0 && cache[o.b] >= 0 && cache[o.d] >= 0) {
                if (ni + 3 > icap) {
                    int nc = icap * 2 + 16;
                    uint16_t *np = (uint16_t *) realloc(idx, (size_t) nc * sizeof *np);
                    if (np == NULL) { free(v); free(idx); t2_dec_reset(out); return -1; }
                    idx = np; icap = nc;
                }
                idx[ni++] = (uint16_t) cache[o.a];
                idx[ni++] = (uint16_t) cache[o.b];
                idx[ni++] = (uint16_t) cache[o.d];
                out->ntri_emitted++;
            } else out->tri_skipped++;
            /* pair lookahead: consume a second TRI only if BOTH its bytes are in bounds (p+2<=end),
             * else leave it for the loop-top truncated-opcode check (partial pair => -1, no OOB). */
            if ((size_t) (end - p) >= 2 && (*p & 0x80)) {
                T2Op o2 = t2_op_step(p);
                p += 2;
                if (cache[o2.a] >= 0 && cache[o2.b] >= 0 && cache[o2.d] >= 0) {
                    if (ni + 3 > icap) {
                        int nc = icap * 2 + 16;
                        uint16_t *np = (uint16_t *) realloc(idx, (size_t) nc * sizeof *np);
                        if (np == NULL) { free(v); free(idx); t2_dec_reset(out); return -1; }
                        idx = np; icap = nc;
                    }
                    idx[ni++] = (uint16_t) cache[o2.a];
                    idx[ni++] = (uint16_t) cache[o2.b];
                    idx[ni++] = (uint16_t) cache[o2.d];
                    out->ntri_emitted++;
                } else out->tri_skipped++;
            }
            break;
        case T2OP_VLOAD:
            p += 2;
            for (i = 0; i < o.cnt; i++) {
                const Vtx_t *hv;
                T2DecVtx *dv;
                /* Defensive guards (D-4): unreachable for engine streams (vtx_count is the
                 * PackedVertexCount of THIS stream; first<=31, cnt<=32 => first+i<=62), kept as
                 * belt-and-braces against adversarial data. On a guard the slot is invalidated and
                 * vtx_cursor does NOT advance (matches both former decoders). */
                if (vtx_cursor >= vtx_count || o.first + i >= 64) {
                    if (o.first + i < 64) cache[o.first + i] = -1;
                    continue;
                }
                if (nv + 1 > vcap) {
                    int nc = vcap * 2 + 16;
                    T2DecVtx *np = (T2DecVtx *) realloc(v, (size_t) nc * sizeof *np);
                    if (np == NULL) { free(v); free(idx); t2_dec_reset(out); return -1; }
                    v = np; vcap = nc;
                }
                hv = &base_vtx[vtx_cursor++];
                dv = &v[nv];
                dv->x = hv->ob[0]; dv->y = hv->ob[1]; dv->z = hv->ob[2];
                dv->s = (int64_t) hv->tc[0]; dv->t = (int64_t) hv->tc[1];
                memcpy(dv->cn, hv->cn, 4);
                dv->bone = (uint8_t) bone;
                dv->src = (int32_t) nv;                 /* lineage: a load is its own source */
                cache[o.first + i] = nv++;
            }
            break;
        case T2OP_BONE:
            bone = o.bone;
            if (bone > out->max_bone) out->max_bone = bone;   /* D-6 census only (no matrix count plumbed) */
            p += 2;
            break;
        case T2OP_MODIFY:
            p += 5;
            if (cache[o.first] >= 0) {
                int srcidx = cache[o.first];
                T2DecVtx dv = v[srcidx];
                dv.s = t2_unquantize_uv((int64_t) (int16_t) (o.w >> 16), qs);   /* UNCLAMPED int64 (D-1) */
                dv.t = t2_unquantize_uv((int64_t) (int16_t) o.w, qt);
                dv.src = v[srcidx].src;                 /* carry source lineage (chained mods -> load) */
                if (nv + 1 > vcap) {
                    int nc = vcap * 2 + 16;
                    T2DecVtx *np = (T2DecVtx *) realloc(v, (size_t) nc * sizeof *np);
                    if (np == NULL) { free(v); free(idx); t2_dec_reset(out); return -1; }
                    v = np; vcap = nc;
                }
                v[nv] = dv;
                cache[o.first] = nv++;
                out->mod_applied++;
            }
            break;
        default:
            p += 1;
            out->unknown_ops++;                          /* D-10: counted skip (format's own rule) */
            break;
        }
    }
    out->v = v; out->nv = nv; out->vcap = vcap;
    out->idx = idx; out->ni = ni; out->icap = icap;
    return 0;
}

static TGfxMesh t2_part_mesh(const T2ModelPart *part, const void *textures, int scaleS, int scaleT)
{
    unsigned long long packed_hash, vtx_hash, content_hash;
    float qs, qt;
    unsigned char *packed = (unsigned char *) part + sizeof(T2ModelPart);
    const unsigned char *frame_base = (const unsigned char *) part + part->frame_rel;
    const Vtx_t *base_vtx = (const Vtx_t *) (((textures && !s_cfg.nolitvert) ? (const unsigned char *) textures : frame_base) + part->vtx_rel);
    int si = -1;
    int i, k;
    TGfxVtxN64 *verts = NULL;
    T2DecOut out;
    int nv, ni;

    packed_hash = t2_hash_bytes(packed, part->packed_len);
    vtx_hash = t2_hash_bytes(base_vtx, part->vtx_count * (unsigned int) sizeof(Vtx_t));
    /* Static cache key after cleanup (D-3/D-14): (part, vtx_base, packed_hash) + geom_hash =
     * packed ^ vtx_hash*FNV ^ vtx_count<<48 ^ q-fold. The dead pose_hash (fixed 32*64 bone_base
     * assumption) and the bone_base key term are gone -- the only caller passed bone_base=NULL. */
    content_hash = packed_hash ^ (vtx_hash * 1099511628211ULL) ^ ((unsigned long long) part->vtx_count << 48);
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
        if (s_geo_slots[i].kind != T2_GEO_STATIC) continue;  /* skinned slots never match a static key (todo-19) */
        if (s_geo_slots[i].part == part && s_geo_slots[i].vtx_base == (const void *) base_vtx &&
            s_geo_slots[i].packed_hash == packed_hash) {
            if (s_geo_slots[i].geom_hash == content_hash && s_geo_slots[i].mesh != TGFX_NULL) {
                s_geo_slots[i].last_use = (unsigned long) gFrameCount;   /* LRU touch */
                if (s_cfg.dec_census) s_census_cache_hit++;
                return s_geo_slots[i].mesh;
            }
            si = i;
            break;
        }
    }

    /* Decode through the unified core. On failure (OOM/overrun) leave any existing slot/mesh
     * untouched and return TGFX_NULL -- never stage a partial mesh (condition C). */
    if (t2_packed_decode(packed, part->packed_len, base_vtx, part->vtx_count, qs, qt, &out) != 0)
        return TGFX_NULL;
    nv = out.nv; ni = out.ni;
    if (s_cfg.dec_census) {
        s_census_decode++;
        s_census_tri_skipped += (unsigned long) out.tri_skipped;
        s_census_unknown_ops += (unsigned long) out.unknown_ops;
        s_census_nv_sum += (unsigned long) nv;
        s_census_ni_sum += (unsigned long) ni;
        if (out.max_bone > s_census_max_bone) s_census_max_bone = out.max_bone;
    }

    verts = (TGfxVtxN64 *) malloc((size_t) (nv > 0 ? nv : 1) * sizeof *verts);
    if (verts == NULL) { t2_dec_free(&out); return TGFX_NULL; }
    for (k = 0; k < nv; k++) t2_dec_to_n64(&out.v[k], &verts[k]);

    if (s_cfg.debug_mesh && s_dbg_cur_flags == 0x54c && s_dbg_cur_tex == 27430044) {
        static int logged; static const void *seen[64]; static int ns;
        int dup = 0;
        for (k = 0; k < ns; k++) if (seen[k] == part) { dup = 1; break; }
        if (!dup && ns < 64 && !logged) {
            seen[ns++] = part;
            fprintf(stderr, "MESH part=%p nv=%d ni=%d ntris=%d\n", (void*)part, nv, ni, ni/3);
            for (k = 0; k < nv && k < 40; k++)
                fprintf(stderr, "  mv%d xyz=%d,%d,%d st=%d,%d cn=%u,%u,%u,%u\n", k, verts[k].x, verts[k].y, verts[k].z, verts[k].s, verts[k].t, verts[k].cn.rgba[0], verts[k].cn.rgba[1], verts[k].cn.rgba[2], verts[k].cn.rgba[3]);
            for (k = 0; k < ni && k < 60; k += 3)
                fprintf(stderr, "  mt%d %u,%u,%u\n", k/3, out.idx[k], out.idx[k+1], out.idx[k+2]);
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
        if (si < 0) { free(verts); t2_dec_free(&out); return TGFX_NULL; }
        s_geo_slots[si].kind = T2_GEO_STATIC;
        s_geo_slots[si].part = part;
        s_geo_slots[si].vtx_base = (const void *) base_vtx;
        s_geo_slots[si].packed_hash = packed_hash;
        s_geo_slots[si].nv = nv;
        s_geo_slots[si].ni = ni;
        tgfx_owner_begin(s_geo_slots[si].owner);
        s_geo_slots[si].mesh = tgfx_mesh_create(verts, nv, out.idx, ni, content_hash);
        tgfx_owner_end();
        s_geo_slots[si].geom_hash = content_hash;
        if (s_cfg.dec_census) s_census_cache_rebuild++;
    } else {
        /* Hand the slot's current mesh back to the ledger (deferred release), then rebuild under the
         * same owner: a shared handle keeps its other owners' references, so the co-tenant survives, and
         * the old handle is only destroyed after this frame's staged draws have replayed. */
        tgfx_owner_release(s_geo_slots[si].owner);
        s_geo_slots[si].nv = nv;
        s_geo_slots[si].ni = ni;
        tgfx_owner_begin(s_geo_slots[si].owner);
        s_geo_slots[si].mesh = tgfx_mesh_create(verts, nv, out.idx, ni, content_hash);
        tgfx_owner_end();
        s_geo_slots[si].geom_hash = content_hash;
        if (s_cfg.dec_census) s_census_cache_rebuild++;
    }
    s_geo_slots[si].last_use = (unsigned long) gFrameCount;
    free(verts);
    t2_dec_free(&out);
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

/* mode-0 shade accumulation, split out of t2_skin_vertex so the selftest can pin vectors
 * (TUROK_SELFTEST=lit). Two arms, one output byte per channel:
 *
 *  trunc == 0  DEFAULT, byte-identical to the pre-todo-20 port. Seed a float with the ambient byte,
 *              add the diffuse term, and round HALF-UP once at the end: `(int)(sh + 0.5f)`.
 *  trunc == 1  T2_LITTRUNC (todo-20 S1, baseline APPROXIMATION -- NOT exact parity). The LUS Fast3D interpreter accumulates
 *              the shade in an `int` seeded with the ambient byte and adds `intensity * col` per
 *              light, so the C conversion truncates the FLOAT SUM `(int)(r + d*col)` toward zero ONCE PER LIGHT, then clamps HIGH
 *              only (interpreter.cpp:1538-1597:  ★ APPROXIMATION, not bit-exact: the port does `v += (int)(d * col)` (truncate the PRODUCT, then add) whereas the interpreter truncates the whole float sum `(int)(r + d*col)`; they differ when the fractional parts interact, so the arm only approximates the baseline accumulator and stays default OFF (measured marginally WORSE, docs/decisions.md todo-20 S1).
 *              `int r = current_lights[n-1].col; ... if (intensity > 0) r += intensity * col;`
 *              `d->color.r = r > 255 ? 255 : r;`). There is NO low clamp: with the game's ambient
 *              floored at 5 by CScene__ComputeLights -- src/us/code/CScene/CScene.c:2951-2965, the
 *              three `if (!(m2_x >= 5.0f)) m2_x = 5.0f;` floors for the ambient vector `e` at
 *              :2954 (x), :2959 (y), :2964 (z); the diffuse `c` floors are the matching trio at
 *              :2939/:2944/:2949, and :2967-2979 are the (u32) STORES of the clamped values, not the
 *              clamp itself) and the `d > 0` gate, the added term is never negative, so the port's
 *              old [0,255] clamp and the baseline's >255-only clamp agree.
 *
 * T2 only ever runs ONE directional light (Lights1 -- T2R_NumLights / T2R_Light have no game
 * callers), so "per light" is one truncation here; the shape keeps it right if that changes.
 * Pure: `d` is the caller's dot term, `lb` the 9 light bytes mode 0 already reads
 * (lb[0..2] ambient, lb[8..10] diffuse colour, lb[16..18] direction) -- no new light input, so
 * neither the per-draw ctx_hash nor the persistent content_hash changes (docs/decisions.md todo-20). */
static void t2_skin_shade_mode0(const unsigned char *lb, float d, int trunc, unsigned char out[3])
{
    int k;
    for (k = 0; k < 3; k++) {
        int v;
        if (trunc) {
            v = (int) lb[k];                                  /* int accumulator, seeded with ambient */
            if (d > 0.0f) v += (int) (d * (float) lb[8 + k]);  /* int += float => TRUNC, per light */
            if (v > 255) v = 255;                             /* baseline clamps high only */
        } else {
            float sh = (float) lb[k];
            if (d > 0.0f) sh += d * (float) lb[8 + k];
            v = (int) (sh + 0.5f);                            /* single round-half-up (pre-todo-20) */
            if (v < 0) v = 0;
            if (v > 255) v = 255;
        }
        out[k] = (unsigned char) v;
    }
}
/* Per-load skinned vertex transform+shade, extracted VERBATIM from the former 0x20 handler
 * (D-12/D-13: the shade formula must move verbatim -- any "cleanup" there changes pixels and is
 * gated by the goldens). mode: 0 = cpu_shade (ambient lb[0..2] + max(0,d)*diffuse lb[8..10], the
 * light direction rotated into bone space and normalised, the vertex normal NOT renormalised);
 * 1 = lit (normal rotated by the bone matrix, renormalised to 127, stored as signed bytes);
 * 2 = raw cn copy. Runs ONCE per LOAD vertex (lineage: src == own index). */
static void t2_skin_vertex(const T2DecVtx *dv, const float bm[16], const unsigned char *lb,
                           int mode, T2RVtx *o)
{
    float x = (float) dv->x, y = (float) dv->y, z = (float) dv->z;
    o->x = x * bm[0] + y * bm[4] + z * bm[8] + bm[12];
    o->y = x * bm[1] + y * bm[5] + z * bm[9] + bm[13];
    o->z = x * bm[2] + y * bm[6] + z * bm[10] + bm[14];
    o->u = (float) dv->s;
    o->v = (float) dv->t;
    if (mode == 0) {
        float n0 = (float) (signed char) dv->cn[0];
        float n1 = (float) (signed char) dv->cn[1];
        float n2 = (float) (signed char) dv->cn[2];
        float dv0 = (float) (signed char) lb[16] / 127.0f;
        float dv1 = (float) (signed char) lb[17] / 127.0f;
        float dv2 = (float) (signed char) lb[18] / 127.0f;
        float c0 = dv0 * bm[0] + dv1 * bm[1] + dv2 * bm[2];
        float c1 = dv0 * bm[4] + dv1 * bm[5] + dv2 * bm[6];
        float c2 = dv0 * bm[8] + dv1 * bm[9] + dv2 * bm[10];
        float clen = __builtin_sqrtf(c0 * c0 + c1 * c1 + c2 * c2);
        float d;
        if (clen > 0.0001f) { c0 /= clen; c1 /= clen; c2 /= clen; }
        /* Same dot the pre-todo-20 code computed inline (same operands, same order, same /127). */
        d = (n0 * c0 + n1 * c1 + n2 * c2) / 127.0f;
        /* s_cfg.littrunc is read directly (same TU, parse-once in t2_dbg_init, which every frame
         * path runs before any skinned staging). Default 0 keeps the old round-half-up byte for byte. */
        t2_skin_shade_mode0(lb, d, s_cfg.littrunc, o->rgba);
        o->rgba[3] = dv->cn[3];
    } else if (mode == 1) {
        float nx = (float) (signed char) dv->cn[0];
        float ny = (float) (signed char) dv->cn[1];
        float nz = (float) (signed char) dv->cn[2];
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
        o->rgba[0] = (unsigned char) (signed char) rx;
        o->rgba[1] = (unsigned char) (signed char) ry;
        o->rgba[2] = (unsigned char) (signed char) rz;
        o->rgba[3] = dv->cn[3];
    } else {
        o->rgba[0] = dv->cn[0]; o->rgba[1] = dv->cn[1];
        o->rgba[2] = dv->cn[2]; o->rgba[3] = dv->cn[3];
    }
}

static void t2_stage_skinned_part(const T2ModelPart *part, const void *textures,
                                  const void *bone_base, const void *lights,
                                  int scaleS, int scaleT);   /* fwd: the mesh path's dyn fallback */

/* Build the retained float vertex list from the decoded template (todo-19 D-P3-3): one pass,
 * tmp[i] = transform+shade of a LOAD event (lineage src==i, verbatim t2_skin_vertex), then
 * upd[i] = tmp[src(i)] position/rgba + the output vertex's OWN float uv (MODIFYVTX-ed). This is
 * bit-identical to the dyn path's expansion (tris[k] = scratch[src] + own uv) because the same
 * t2_skin_vertex runs once per LOAD event with the same bone matrix and light bytes. Shared with
 * T2R_SkinMeshSelftest for the bit-identity check (deepseek rev3 condition 4). Returns -1 on OOM
 * (upd left untouched). */
static int t2_skin_build_upd(const T2DecVtx *tv, int tvn, const void *bone_base,
                             const unsigned char *lb, int mode, TGfxVtxDyn *upd, int count_shade)
{
    T2RVtx *tmp = (T2RVtx *) malloc((size_t) tvn * sizeof *tmp);
    int i;
    if (tmp == NULL) return -1;
    for (i = 0; i < tvn; i++) {
        if (tv[i].src == i) {
            float bm[16];
            turok_n64mtx_to_float((const unsigned char *) bone_base + (size_t) tv[i].bone * 64, bm);
            t2_skin_vertex(&tv[i], bm, lb, mode, &tmp[i]);
            if (count_shade && s_cfg.dec_census) s_census_shade_calls++;
        }
    }
    for (i = 0; i < tvn; i++) {
        int src = tv[i].src;
        if (src < 0 || src >= tvn) src = i;   /* defensive: the decoder guarantees 0 <= src <= i */
        upd[i].x = tmp[src].x; upd[i].y = tmp[src].y; upd[i].z = tmp[src].z;
        upd[i].u = (float) tv[i].s; upd[i].v = (float) tv[i].t;
        memcpy(upd[i].rgba, tmp[src].rgba, 4);
    }
    free(tmp);
    return 0;
}

/* Per-draw light/mode context (todo-19 cond 1): the PERSISTENT slot key must NOT contain light
 * bytes (they change per frame; a light change refreshes the retained buffer in place, it must not
 * churn slots), but two draws of the same part in the SAME frame can differ in mode/lights -- the
 * claim ctx separates those. mode 0 (cpu_shade) reads lb[0..2], lb[8..10], lb[16..18]; modes 1/2
 * read no light bytes at all, and lb may be NULL (guard: only mode 0 with lights != NULL hashes
 * light bytes). */
static unsigned long long t2_skin_ctx_hash(int mode, const unsigned char *lb, const void *lights)
{
    static const int lb_idx[9] = { 0, 1, 2, 8, 9, 10, 16, 17, 18 };
    unsigned long long h = 1469598103934665603ULL;
    int k;
    h = (h ^ (unsigned long long) mode) * 1099511628211ULL;
    if (mode == 0 && lights != NULL)
        for (k = 0; k < 9; k++)
            h = (h ^ (unsigned long long) lb[lb_idx[k]]) * 1099511628211ULL;
    return h;
}

/* Claim decision (todo-19 cond 1): 0 = refresh for this ctx (new frame, or new slot),
 * 1 = keep (same frame, same ctx: the retained buffer already holds this ctx's shading),
 * 2 = conflict (same frame, DIFFERENT ctx: bounded dyn fallback -- re-updating mid-frame would
 * churn the buffer for the frame's other draw). Pure so the selftest can cover the table. */
static int t2_skin_claim_decide(unsigned long claim_frame, unsigned long long claim_ctx,
                                unsigned long frame, unsigned long long ctx)
{
    if (claim_frame != frame) return 0;
    return (claim_ctx == ctx) ? 1 : 2;
}

/* Retained FLOAT skinned mesh staging (todo-19, T2_SKIN_MESH=1). Same decode core, same
 * t2_skin_vertex, same material/drawstate as the dyn path -- the difference is WHERE the expanded
 * vertices live: a retained float mesh (tgfx_mesh_create_f/update_verts_f) keyed by the part's
 * PERSISTENT identity (part/bone_base/vtx_base pointers + packed/vtx hashes + effective q),
 * refreshed once per frame per (frame, ctx) claim instead of re-decoded and re-expanded per draw.
 * Fallbacks to the dyn path (t2_stage_skinned_part) are total: nothing is half-staged. */
static void t2_stage_skinned_part_mesh(const T2ModelPart *part, const void *textures,
                                       const void *bone_base, const void *lights,
                                       int scaleS, int scaleT)
{
    unsigned char *packed = (unsigned char *) part + sizeof(T2ModelPart);
    const unsigned char *frame_base = (const unsigned char *) part + part->frame_rel;
    const Vtx_t *base_vtx = (const Vtx_t *) (((textures && !s_cfg.nolitvert) ? (const unsigned char *) textures : frame_base) + part->vtx_rel);
    unsigned int geom = tgfx_native_geom_mode();
    int lit = (geom & T2_G_LIGHTING) != 0;
    int use_texgen = (geom & T2_G_TEXTURE_GEN) != 0;
    int cpu_shade = lit && !use_texgen && lights != NULL;
    const unsigned char *lb = (const unsigned char *) lights;
    int mode = cpu_shade ? 0 : (lit ? 1 : 2);
    float qs, qt;
    unsigned long long packed_hash, vtx_hash, content_hash, ctx_hash, qfold;
    T2GeoSlot *slot = NULL;
    int i, need_create = 0;
    const float *mn, *mx;

    /* TEXGEN carve-out BEFORE any slot work (deepseek rev3 cond 2): the float format carries no
     * normal, so a TEXGEN skinned part stays on the dyn path in Phase 3a (the CPU texgen body
     * would need the s16 normal; documented behavior delta). With T2_SKIN_NOTEXGEN the material's
     * TEXGEN flag is cleared anyway and the part may use the mesh path. */
    if (use_texgen && !s_cfg.skin_notexgen) {
        if (s_cfg.dec_census) s_census_skin_texgen_dyn++;
        t2_stage_skinned_part(part, textures, bone_base, lights, scaleS, scaleT);
        return;
    }

    t2_effective_q(scaleS, scaleT, &qs, &qt);
    packed_hash = t2_hash_bytes(packed, part->packed_len);
    vtx_hash = t2_hash_bytes(base_vtx, part->vtx_count * (unsigned int) sizeof(Vtx_t));
    {   /* domain-prefixed FNV (todo-19 cond 7): the 'SKIN' prefix keeps a skinned key from ever
         * colliding with a static geom_hash. Pointer identity is intentional -- the level-reload
         * flush and the LRU bound retire stale pointers; the hash is only the lookup index, the
         * field-by-field compare below is the authority. nv/ni ride along via vtx_count. */
        unsigned long long h = 1469598103934665603ULL;
        unsigned int qsb, qtb;
        memcpy(&qsb, &qs, sizeof qsb);
        memcpy(&qtb, &qt, sizeof qtb);
        qfold = ((unsigned long long) qsb << 32) | (unsigned long long) qtb;
#define T2SK_MIX(v) do { h = (h ^ (unsigned long long) (v)) * 1099511628211ULL; } while (0)
        T2SK_MIX(0x534B494EULL);                       /* 'SKIN' domain */
        T2SK_MIX((unsigned long long) (uintptr_t) part);
        T2SK_MIX((unsigned long long) (uintptr_t) bone_base);
        T2SK_MIX((unsigned long long) (uintptr_t) base_vtx);
        T2SK_MIX(packed_hash);
        T2SK_MIX(vtx_hash);
        T2SK_MIX(part->vtx_count);
        T2SK_MIX(qfold);
#undef T2SK_MIX
        content_hash = h;
    }
    ctx_hash = t2_skin_ctx_hash(mode, lb, lights);

    for (i = 0; i < s_geo_count; i++) {
        T2GeoSlot *sl = &s_geo_slots[i];
        if (sl->kind != T2_GEO_SKIN || sl->mesh == TGFX_NULL) continue;
        if (sl->part == part && sl->bone_base == (const void *) bone_base &&
            sl->vtx_base == (const void *) base_vtx && sl->packed_hash == packed_hash &&
            sl->vtx_hash == vtx_hash && sl->qfold == qfold) { slot = sl; break; }
    }

    if (slot != NULL) {
        int dec = t2_skin_claim_decide(slot->claim.frame, slot->claim.ctx,
                                       (unsigned long) gFrameCount, ctx_hash);
        if (dec == 1) {                           /* already refreshed for this ctx this frame */
            slot->last_use = (unsigned long) gFrameCount;   /* LRU touch */
            if (s_cfg.dec_census) { s_census_skin_hit++; s_census_skin_keep++; }
            goto stage_mesh;
        }
        if (dec == 2) {                           /* same-frame ctx conflict: bounded dyn fallback */
            if (s_cfg.dec_census) { s_census_skin_hit++; s_census_skin_ctx_conflict++; }
            t2_stage_skinned_part(part, textures, bone_base, lights, scaleS, scaleT);
            return;
        }
        slot->last_use = (unsigned long) gFrameCount;       /* LRU touch (new frame) */
        if (s_cfg.dec_census) s_census_skin_hit++;
    } else {
        /* Slot miss: decode the template ONCE (deepseek rev3 cond 2: decode only on slot miss). */
        T2DecOut out;
        int si;
        if (t2_packed_decode(packed, part->packed_len, base_vtx, part->vtx_count, qs, qt, &out) != 0)
            return;                               /* OOM/overrun: nothing staged (condition C) */
        if (s_cfg.dec_census) {
            s_census_decode++;
            s_census_tri_skipped += (unsigned long) out.tri_skipped;
            s_census_unknown_ops += (unsigned long) out.unknown_ops;
            s_census_nv_sum += (unsigned long) out.nv;
            s_census_ni_sum += (unsigned long) out.ni;
            if (out.max_bone > s_census_max_bone) s_census_max_bone = out.max_bone;
            t2_skin_bone_hist(out.max_bone);
        }
        /* ni<=0 gate BEFORE slot allocation (deepseek rev3 cond 2): no slot/claim/payload for an
         * empty stream. */
        if (out.ni <= 0) { t2_dec_free(&out); return; }
        si = t2_geo_slot_alloc();
        if (si < 0) { t2_dec_free(&out); return; }
        slot = &s_geo_slots[si];
        slot->kind = T2_GEO_SKIN;
        slot->part = part;
        slot->bone_base = (const void *) bone_base;
        slot->vtx_base = (const void *) base_vtx;
        slot->packed_hash = packed_hash;
        slot->vtx_hash = vtx_hash;
        slot->qfold = qfold;
        slot->tv = out.v;  slot->tvn = out.nv;    /* the decode output BECOMES the template */
        slot->tidx = out.idx; slot->tin = out.ni;
        slot->nv = out.nv; slot->ni = out.ni;
        slot->upd = (TGfxVtxDyn *) malloc((size_t) out.nv * sizeof(TGfxVtxDyn));
        if (slot->upd == NULL) {                  /* nothing staged; slot returns to the pool */
            t2_geo_release_slot(si);
            memset(slot, 0, sizeof *slot);
            return;
        }
        if (s_cfg.dec_census) s_census_skin_miss++;
        need_create = 1;                          /* fresh slot: first draw must never stage NULL */
    }

    /* Refresh the update buffer from the template with THIS ctx's bone/lights. */
    if (t2_skin_build_upd(slot->tv, slot->tvn, bone_base, lb, mode, slot->upd, 1) != 0) {
        if (need_create) { t2_geo_release_slot((int) (slot - s_geo_slots)); memset(slot, 0, sizeof *slot); }
        return;                                   /* OOM: nothing staged */
    }
    if (s_cfg.dec_census) s_census_skin_upd_bytes += (unsigned long) slot->tvn * (unsigned long) sizeof(TGfxVtxDyn);

    if (need_create) {
        TGfxMesh m;
        tgfx_owner_begin(slot->owner);
        m = tgfx_mesh_create_f(slot->upd, slot->tvn, slot->tidx, slot->tin, content_hash);
        tgfx_owner_end();
        /* Post-create validation (deepseek rev3 cond 3): format and vertex count must match the
         * template. On failure roll back through the OWNER LEDGER (tgfx_owner_release, deferred) --
         * never a bare tgfx_mesh_release, which could free a deduped handle a co-tenant holds or a
         * handle a staged draw still references. */
        if (m == TGFX_NULL || tgfx_mesh_format(m) != 1 ||
            tgfx_mesh_bounds(m, &mn, &mx) != slot->tvn) {
            if (m != TGFX_NULL) tgfx_owner_release(slot->owner);
            t2_geo_release_slot((int) (slot - s_geo_slots));
            memset(slot, 0, sizeof *slot);
            return;
        }
        /* rev4 condition 3: a dedup hit INSIDE create_f returns the EXISTING mesh's bytes. After
         * a flush/reload the released handle can still be alive (the owner-ledger release drains
         * at end-of-frame), and its buffer holds the PREVIOUS frame's pose/light shading -- the
         * persistent content_hash deliberately excludes light/mode/bone bytes, so it cannot tell
         * the two apart. Upload the fresh upd unconditionally after a successful create: for a
         * true new create this re-uploads identical bytes (cheap no-op); for the dedup hit it is
         * the fix (falsifier: T2_GEO_FORCE_RELOAD landing on the capture frame). */
        tgfx_mesh_update_verts_f(m, slot->upd, slot->tvn);
        slot->mesh = m;
        slot->geom_hash = content_hash;
        if (s_cfg.dec_census) s_census_skin_rebuild++;
    } else {
        tgfx_mesh_update_verts_f(slot->mesh, slot->upd, slot->tvn);
        if (s_cfg.dec_census) s_census_skin_rebuild++;
    }
    slot->claim.frame = (unsigned long) gFrameCount;
    slot->claim.ctx = ctx_hash;

stage_mesh:
    {
        TGfxMaterial mat;
        TGfxDrawState st;
        t2_build_material(&mat, scaleS, scaleT);
        if (cpu_shade) mat.key.flags &= ~TGFX_MF_LIGHTING;
        if (s_cfg.skin_notexgen) mat.key.flags &= ~TGFX_MF_TEXGEN;
        t2_build_drawstate(&st);
        tgfx_native_stage_state(slot->mesh, &mat, &st);
    }
}

static void t2_stage_skinned_part(const T2ModelPart *part, const void *textures, const void *bone_base,
                                 const void *lights, int scaleS, int scaleT)
{
    unsigned char *packed = (unsigned char *) part + sizeof(T2ModelPart);
    const unsigned char *frame_base = (const unsigned char *) part + part->frame_rel;
    const Vtx_t *base_vtx = (const Vtx_t *) (((textures && !s_cfg.nolitvert) ? (const unsigned char *) textures : frame_base) + part->vtx_rel);
    unsigned int geom = tgfx_native_geom_mode();
    int lit = (geom & T2_G_LIGHTING) != 0;
    int use_texgen = (geom & T2_G_TEXTURE_GEN) != 0;
    int cpu_shade = lit && !use_texgen && lights != NULL;
    const unsigned char *lb = (const unsigned char *) lights;
    int mode = cpu_shade ? 0 : (lit ? 1 : 2);
    float qs, qt;
    T2DecOut out;
    T2RVtx *scratch = NULL, *tris = NULL;
    int i, k;

    t2_effective_q(scaleS, scaleT, &qs, &qt);
    if (t2_packed_decode(packed, part->packed_len, base_vtx, part->vtx_count, qs, qt, &out) != 0)
        return;                                   /* OOM/overrun: nothing staged (condition C) */
    if (s_cfg.dec_census) {
        s_census_decode++;
        s_census_tri_skipped += (unsigned long) out.tri_skipped;
        s_census_unknown_ops += (unsigned long) out.unknown_ops;
        s_census_nv_sum += (unsigned long) out.nv;
        s_census_ni_sum += (unsigned long) out.ni;
        if (out.max_bone > s_census_max_bone) s_census_max_bone = out.max_bone;
        t2_skin_bone_hist(out.max_bone);   /* every skinned decode feeds the 3b sizing histogram */
    }

    /* Preserve the old staging gate (ntris > 0): a stream with zero emitted triangles must not
     * build a material or stage a draw. */
    if (out.ni <= 0) { t2_dec_free(&out); return; }

    /* Heap scratch (no VLA -- nv = loads + applied mods is stream-controlled and can exceed
     * vtx_count). Indexed by output index; only src==own (LOAD) entries are transformed/shaded,
     * COW copies reuse their source's transformed result (rev3 condition 1-2). */
    scratch = (T2RVtx *) malloc((size_t) out.nv * sizeof *scratch);
    tris = (T2RVtx *) malloc((size_t) out.ni * sizeof *tris);
    if (scratch == NULL || tris == NULL) { free(scratch); free(tris); t2_dec_free(&out); return; }

    for (i = 0; i < out.nv; i++) {
        if (out.v[i].src == i) {                  /* a LOAD event: transform+shade once (workload parity) */
            float bm[16];
            turok_n64mtx_to_float((const unsigned char *) bone_base + (size_t) out.v[i].bone * 64, bm);
            t2_skin_vertex(&out.v[i], bm, lb, mode, &scratch[i]);
            if (s_cfg.dec_census) s_census_shade_calls++;
        }
    }
    /* Expand: each triangle corner copies its output vertex's SOURCE transform (position/rgba) and
     * overwrites u/v with the output vertex's own (possibly MODIFYVTX-ed) UV. Matches the old path:
     * a modify changed only u/v; position/rgba stayed as at load. */
    for (k = 0; k < out.ni; k++) {
        int oi = out.idx[k];
        tris[k] = scratch[out.v[oi].src];
        tris[k].u = (float) out.v[oi].s;
        tris[k].v = (float) out.v[oi].t;
    }
    {
        TGfxMaterial mat;
        TGfxDrawState st;
        t2_build_material(&mat, scaleS, scaleT);
        if (cpu_shade) mat.key.flags &= ~TGFX_MF_LIGHTING;
        if (s_cfg.skin_notexgen) mat.key.flags &= ~TGFX_MF_TEXGEN;
        t2_build_drawstate(&st);
        if (s_cfg.debug_skin_all) fprintf(stderr, "SK lit=%d geom=%x comb=%d texon=%d tex=%u flags=%x ntri=%d z=%.0f\n", lit, geom, R.combine_id, R.tex_on, (unsigned)R.tex, mat.key.flags, out.ni/3, (double)tris[0].z);
        t2_stage_dyn(tris, out.ni, 0, &mat, &st);
    }
    free(tris);
    free(scratch);
    t2_dec_free(&out);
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
        mesh = t2_part_mesh(part, textures, scaleS, scaleT);
        if (mesh == TGFX_NULL) return;
        t2_build_material(&mat, scaleS, scaleT);
        t2_build_drawstate(&st);
        tgfx_native_stage_state(mesh, &mat, &st);
    } else if (matrix != NULL) {
        if (s_cfg.noskin) return;                 /* T2_NOSKIN precedence over T2_SKIN_MESH */
        T2R_LoadMatrix(&gIdentityMtx);
        if (s_cfg.skin_mesh)
            t2_stage_skinned_part_mesh(part, textures, matrix, lights, scaleS, scaleT);
        else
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
    t2_cc_set(TGFX_CC_PRIMITIVE);   /* direct write (flat model) — counted by T2_CCMENSUS */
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
    t2_cc_set(2);                   /* direct write (flat model path) — counted by T2_CCMENSUS */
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

/* ================= TUROK_SELFTEST=recipes (todo-21 HAL Phase 5) =================
 * Drift guard for the generated combine selector table (port/src/t2_cc_selectors.c, produced by
 * tools/gen_cc_selectors.py). `--check` catches a hand edit at build time; this catches it at RUN
 * time and, more importantly, re-derives all 42 rows from the pinned RAW G_SETCOMBINE words with an
 * INDEPENDENT C implementation of the normalization — so a decode bug in the generator itself (the
 * one way a wrong table could ship without anyone editing the .c) fails here too.
 *
 * The pinned facts below are the ones the migration depends on; each is stated as a check so a
 * future re-derivation that changes one of them has to be a deliberate edit, not a silent drift.
 * Pure: no GL, no capture, no environment. Returns the failure count.
 */
/* Field layout from GCCc0w0/GCCc1w0/GCCc0w1/GCCc1w1 (lib/ultralib/include/PR/gbi.h:3045-3059):
 *   w0[23:20]=a_rgb0 [19:15]=c_rgb0 [14:12]=A_a0 [11:9]=C_a0 [8:5]=a_rgb1 [4:0]=c_rgb1
 *   w1[31:28]=b_rgb0 [27:24]=b_rgb1 [23:21]=A_a1 [20:18]=C_a1 [17:15]=d_rgb0 [14:12]=B_a0
 *      [11:9]=D_a0  [8:6]=d_rgb1  [5:3]=B_a1  [2:0]=D_a1
 * Written in a deliberately different shape from the generator's decoder so a shared typo in one
 * of the two cannot hide. */
#define T2_CCF(w, shift, mask)  (unsigned int)(((w) >> (shift)) & (mask))
/* libultra builds an rgb mux slot with _SHIFTL(value, shift, width), which TRUNCATES G_CCMUX_0 (31)
 * into the field: a/b 4-bit 0xF, c 5-bit 0x1F, d 3-bit 0x7 all MEAN ZERO. Alpha slots are verbatim
 * because G_ACMUX_0 is already 7. The rule is derived from the width, never from a per-row table. */
static unsigned int t2_cc_norm_rgb(unsigned int raw, unsigned int width)
{
    return raw == ((((unsigned int) 1) << width) - 1u) ? 31u : raw;
}
static void t2_cc_decode(const unsigned int w[2], unsigned char out[16])
{
    const unsigned int w0 = w[0] & 0xFFFFFFu;      /* w0[31:24] is the G_SETCOMBINE opcode 0xFC */
    const unsigned int w1 = w[1];
    out[0]  = (unsigned char) t2_cc_norm_rgb(T2_CCF(w0, 20, 0xFu), 4);
    out[1]  = (unsigned char) t2_cc_norm_rgb(T2_CCF(w1, 28, 0xFu), 4);
    out[2]  = (unsigned char) t2_cc_norm_rgb(T2_CCF(w0, 15, 0x1Fu), 5);
    out[3]  = (unsigned char) t2_cc_norm_rgb(T2_CCF(w1, 15, 0x7u), 3);
    out[4]  = (unsigned char) T2_CCF(w0, 12, 0x7u);
    out[5]  = (unsigned char) T2_CCF(w1, 12, 0x7u);
    out[6]  = (unsigned char) T2_CCF(w0,  9, 0x7u);
    out[7]  = (unsigned char) T2_CCF(w1,  9, 0x7u);
    out[8]  = (unsigned char) t2_cc_norm_rgb(T2_CCF(w0,  5, 0xFu), 4);
    out[9]  = (unsigned char) t2_cc_norm_rgb(T2_CCF(w1, 24, 0xFu), 4);
    out[10] = (unsigned char) t2_cc_norm_rgb(T2_CCF(w0,  0, 0x1Fu), 5);
    out[11] = (unsigned char) t2_cc_norm_rgb(T2_CCF(w1,  6, 0x7u), 3);
    out[12] = (unsigned char) T2_CCF(w1, 21, 0x7u);
    out[13] = (unsigned char) T2_CCF(w1,  3, 0x7u);
    out[14] = (unsigned char) T2_CCF(w1, 18, 0x7u);
    out[15] = (unsigned char) T2_CCF(w1,  0, 0x7u);
}

/* Rows whose RAW d_rgb slot is 7 (== truncated G_CCMUX_0). Copying the 7 verbatim would silently
 * turn "add zero" into "add the previous cycle's alpha" (G_CCMUX_COMBINED_ALPHA is also 7) on 18
 * rows, 16 of which are emittable — this is the single most consequential normalization rule. */
static const int kCcD7Rows[] = { 3, 4, 12, 13, 14, 15, 16, 17, 19, 20, 21, 23, 27, 33, 34, 36, 37, 40 };
/* Rows that read the SECOND texture tile, and the rows that read LOD_FRACTION. Documented in
 * docs/decisions.md todo-21 as the TEX1/LOD surface the 3DS backend must reproduce. The scan that
 * validates them (section (6) below) covers EVERY selector position, not only the slots these rows
 * happen to read, so a re-derivation that moves a selector to another slot or the other cycle is
 * caught. Slot numbering: 0..3 = cycle-0 rgb a,b,c,d; 4..7 = cycle-0 alpha A,B,C,D;
 * 8..11 = cycle-1 rgb a,b,c,d; 12..15 = cycle-1 alpha A,B,C,D. */
static const int kCcTex1Rgb[] = { 5, 12, 26, 35 };
static const int kCcTex1A[]   = { 5, 12, 27, 36, 37 };
static const int kCcLodRgb[]  = { 5, 12, 35 };
/* The exact (row, slot) occurrences behind those row sets: row membership alone would not notice
 * TEXEL1 moving from `c` to `b`, or from cycle 0 to cycle 1, so the positions are pinned too. */
typedef struct { unsigned char row, slot; } T2CcSlotPin;
static const T2CcSlotPin kCcTex1RgbSlots[] = { {5, 0}, {12, 0}, {26, 2}, {35, 0} };
static const T2CcSlotPin kCcTex1ASlots[]   = { {5, 4}, {12, 4}, {27, 4}, {36, 4}, {37, 4} };
static const T2CcSlotPin kCcLodRgbSlots[]  = { {5, 2}, {12, 2}, {35, 2} };
static int t2_cc_slot_pinned(const T2CcSlotPin *pins, int n, int row, int slot)
{
    int i;
    for (i = 0; i < n; i++) {
        if (pins[i].row == (unsigned char) row && pins[i].slot == (unsigned char) slot) return 1;
    }
    return 0;
}

int T2R_CcSelectorsSelftest(void)
{
    int checks = 0, fail = 0;
    int i, k, id;
    unsigned char dec[16];
    /* Keep the census out of the test's own emits, exactly like the render-mode test does, so an
     * atexit dump under T2_CCMENSUS=1 shows only real gameplay writes. */
    int save_census = s_cfg.ccmensus;
    int save_comb_id = R.combine_id;
    s32 save_cur = gCurrentCombineMode;
    s_cfg.ccmensus = 0;
#define CC_CHECK(cond, ...) do { checks++; if (!(cond)) { fail++; \
    fprintf(stderr, "[ccselftest] FAIL: " __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

    CC_CHECK(TGFX_CC_COUNT == T2_CC_N, "TGFX_CC_COUNT=%d must stay 1:1 with the ROM's 42 cases",
             (int) TGFX_CC_COUNT);
    CC_CHECK((int) TGFX_CC_PRIMITIVE == 25 && (int) TGFX_CC_T2_35 == 35 &&
             (int) TGFX_CC_BLACK_PRIMALPHA_PASS2 == 34,
             "enum pins moved: PRIMITIVE=%d T2_35=%d BLACK_PRIMALPHA_PASS2=%d",
             (int) TGFX_CC_PRIMITIVE, (int) TGFX_CC_T2_35, (int) TGFX_CC_BLACK_PRIMALPHA_PASS2);

    /* (1) the independent decode must reproduce every generated row */
    for (id = 0; id < TGFX_CC_COUNT; id++) {
        t2_cc_decode(g_turok_cc_rawwords[id], dec);
        for (k = 0; k < 16; k++) {
            CC_CHECK(dec[k] == g_turok_cc_selectors[id][k],
                     "id %d slot %d: raw %08X/%08X decodes to %u, table has %u",
                     id, k, g_turok_cc_rawwords[id][0], g_turok_cc_rawwords[id][1],
                     dec[k], g_turok_cc_selectors[id][k]);
        }
        CC_CHECK((g_turok_cc_rawwords[id][0] >> 24) == 0xFCu,
                 "id %d: raw w0 top byte is 0x%02X, not the G_SETCOMBINE opcode 0xFC",
                 id, g_turok_cc_rawwords[id][0] >> 24);
    }

    /* (2) the d-slot normalization: the pinned rows are exactly the rows with a raw d of 7, and each
     *     must normalize to 31 (ZERO), never to 7 (COMBINED_ALPHA) */
    {
        int nd7 = (int) (sizeof kCcD7Rows / sizeof kCcD7Rows[0]);
        int seen = 0;
        for (id = 0; id < TGFX_CC_COUNT; id++) {
            unsigned int d0 = T2_CCF(g_turok_cc_rawwords[id][1], 15, 0x7u);
            unsigned int d1 = T2_CCF(g_turok_cc_rawwords[id][1],  6, 0x7u);
            int pinned = 0;
            for (k = 0; k < nd7; k++) if (kCcD7Rows[k] == id) pinned = 1;
            if (d0 == 7u || d1 == 7u) {
                CC_CHECK(pinned, "id %d has a raw d slot of 7 but is not in the pinned d7 list", id);
                seen++;
            } else {
                CC_CHECK(!pinned, "pinned d7 id %d no longer has a raw d slot of 7", id);
            }
            if (d0 == 7u) CC_CHECK(g_turok_cc_selectors[id][3] == 31,
                                   "id %d d_rgb0 raw 7 must normalize to 31 (ZERO), got %u",
                                   id, g_turok_cc_selectors[id][3]);
            if (d1 == 7u) CC_CHECK(g_turok_cc_selectors[id][11] == 31,
                                   "id %d d_rgb1 raw 7 must normalize to 31 (ZERO), got %u",
                                   id, g_turok_cc_selectors[id][11]);
        }
        CC_CHECK(seen == nd7, "d7 rows: %d raw-7 rows present, %d pinned", seen, nd7);
    }

    /* (3) case 30 is the ROM's only fall-through: it stores FCFFFFFF/FFFDFCFE, has no `jr $ra`, and
     *     falls into case 31, which stores FCFFFFFF/FFFEFD7E through the common tail. The LAST write
     *     wins, so the table must store case 31's word — the pre-fix table stored the discarded one. */
    CC_CHECK(g_turok_cc_rawwords[30][0] == g_turok_cc_rawwords[31][0] &&
             g_turok_cc_rawwords[30][1] == g_turok_cc_rawwords[31][1],
             "id 30 must store the SURVIVING (case 31) raw word, got %08X/%08X vs %08X/%08X",
             g_turok_cc_rawwords[30][0], g_turok_cc_rawwords[30][1],
             g_turok_cc_rawwords[31][0], g_turok_cc_rawwords[31][1]);
    for (k = 0; k < 16; k++)
        CC_CHECK(g_turok_cc_selectors[30][k] == g_turok_cc_selectors[31][k],
                 "id 30 slot %d must equal id 31 (fall-through, last write wins)", k);
    {
        unsigned char disc[16];
        int diff[16], ndiff = 0;
        t2_cc_decode(g_turok_cc_discarded30, disc);
        for (k = 0; k < 16; k++) if (disc[k] != g_turok_cc_selectors[30][k]) diff[ndiff++] = k;
        CC_CHECK(ndiff == 2 && diff[0] == 3 && diff[1] == 11,
                 "the discarded case-30 word must differ from the stored row in exactly d_rgb0/d_rgb1"
                 " (slots 3 and 11); got %d difference(s)", ndiff);
        CC_CHECK(disc[3] == 3 && disc[11] == 3,
                 "the discarded case-30 word's d slots must be PRIMITIVE (3), got %u/%u",
                 disc[3], disc[11]);
        CC_CHECK(g_turok_cc_selectors[30][3] == 5 && g_turok_cc_selectors[30][11] == 5,
                 "the surviving case-31 row's d slots must be ENVIRONMENT (5), got %u/%u",
                 g_turok_cc_selectors[30][3], g_turok_cc_selectors[30][11]);
    }

    /* (4) raw-word aliasing: the jump table has 42 DISTINCT targets, so the only way two rows can
     *     share a raw word is case 30's fall-through. Any new alias means a decode bug. */
    {
        int aliases = 0;
        for (i = 0; i < TGFX_CC_COUNT; i++)
            for (k = i + 1; k < TGFX_CC_COUNT; k++)
                if (g_turok_cc_rawwords[i][0] == g_turok_cc_rawwords[k][0] &&
                    g_turok_cc_rawwords[i][1] == g_turok_cc_rawwords[k][1]) {
                    aliases++;
                    CC_CHECK(i == 30 && k == 31, "unexpected raw-word alias between ids %d and %d", i, k);
                }
        CC_CHECK(aliases == 1, "expected exactly one raw-word alias pair (30/31), found %d", aliases);
    }

    /* (5) id 35 is the two-tile LOD blend the kind-4/5 material path selects (T2R_SetupMaterial,
     *     flags&2 && flags&0x2000 && kind 4/5), and it is NOT a libultra modulate mode: libultra has
     *     G_CC_MODULATERGB == G_CC_MODULATEI == `TEXEL0,0,SHADE,0, 0,0,0,SHADE` and G_CC_MODULATERGBA
     *     == G_CC_MODULATEIA == `TEXEL0,0,SHADE,0, TEXEL0,0,SHADE,0` (gbi.h:481-485), and case 35 is
     *     neither of them. Cycle 0 IS the F3DEX2
     *     two-tile blend (TEXEL1-TEXEL0)*LOD_FRACTION+TEXEL0 with alpha = prim.a; cycle 1 then lerps
     *     PRIM over ENV by that cycle-0 result ((PRIM-ENV)*COMBINED+ENV) and carries the alpha
     *     through, so the pixel that survives is a PRIM/ENV lerp with A = prim.a — NOT TEXEL0.a,
     *     which is what the retired TGFX_CC_MODULATERGBA name implied. */
    CC_CHECK(g_turok_cc_selectors[35][0] == 2 && g_turok_cc_selectors[35][1] == 1 &&
             g_turok_cc_selectors[35][2] == 13 && g_turok_cc_selectors[35][3] == 1,
             "id 35 CYCLE-0 rgb must be (TEXEL1-TEXEL0)*LOD_FRACTION+TEXEL0, got %u,%u,%u,%u",
             g_turok_cc_selectors[35][0], g_turok_cc_selectors[35][1],
             g_turok_cc_selectors[35][2], g_turok_cc_selectors[35][3]);
    CC_CHECK(g_turok_cc_selectors[35][8] == 3 && g_turok_cc_selectors[35][9] == 5 &&
             g_turok_cc_selectors[35][10] == 0 && g_turok_cc_selectors[35][11] == 5,
             "id 35 cycle-1 rgb must be (PRIM-ENV)*COMBINED+ENV, got %u,%u,%u,%u",
             g_turok_cc_selectors[35][8], g_turok_cc_selectors[35][9],
             g_turok_cc_selectors[35][10], g_turok_cc_selectors[35][11]);
    CC_CHECK(g_turok_cc_selectors[35][7] == 3,
             "id 35 cycle-0 alpha d must be PRIMITIVE (A = prim.a), got %u",
             g_turok_cc_selectors[35][7]);
    CC_CHECK(g_turok_cc_selectors[35][15] == 0,
             "id 35 cycle-1 alpha d must be COMBINED (carry the cycle-0 alpha), got %u",
             g_turok_cc_selectors[35][15]);

    /* (6) the TEX1 / LOD_FRACTION surface, pinned so the 3DS TEV lowering (todo-23) is written
     *     against a fixed surface. The scan covers ALL 16 selector positions — rgb a,b,c,d of BOTH
     *     cycles (slots 0..3 and 8..11) for TEXEL1 and LOD_FRACTION, alpha A,B,C,D of BOTH cycles
     *     (slots 4..7 and 12..15) for TEXEL1 — not just the a/c slots the shipped rows happen to
     *     use, so a re-derivation that moves a selector to another slot or the other cycle changes
     *     the census and fails here. The exact (row, slot) pairs are pinned as well. LOD_FRACTION is
     *     scannable in rgb only: G_ACMUX_LOD_FRACTION is 0 (it aliases COMBINED) and the alpha
     *     fields are 3-bit, so 13 cannot be stored in an alpha slot — the loop asserts the decoded
     *     table never contains one. */
    {
        int n_tex1_rgb = 0, n_tex1_a = 0, n_lod = 0;
        int occ_rgb = 0, occ_a = 0, occ_l = 0;
        int want_tex1_rgb = (int) (sizeof kCcTex1Rgb / sizeof kCcTex1Rgb[0]);
        int want_tex1_a = (int) (sizeof kCcTex1A / sizeof kCcTex1A[0]);
        int want_lod = (int) (sizeof kCcLodRgb / sizeof kCcLodRgb[0]);
        int want_occ_rgb = (int) (sizeof kCcTex1RgbSlots / sizeof kCcTex1RgbSlots[0]);
        int want_occ_a = (int) (sizeof kCcTex1ASlots / sizeof kCcTex1ASlots[0]);
        int want_occ_l = (int) (sizeof kCcLodRgbSlots / sizeof kCcLodRgbSlots[0]);
        for (id = 0; id < TGFX_CC_COUNT; id++) {
            const unsigned char *r = g_turok_cc_selectors[id];
            int t_rgb = 0, t_a = 0, l = 0, s;
            int pin_rgb = 0, pin_a = 0, pin_l = 0;
            for (s = 0; s < 16; s++) {
                const int rgb_slot = (s < 4) || (s >= 8 && s < 12);
                if (r[s] == 2) {           /* G_CCMUX_TEXEL1 / G_ACMUX_TEXEL1 */
                    if (rgb_slot) {
                        t_rgb = 1; occ_rgb++;
                        CC_CHECK(t2_cc_slot_pinned(kCcTex1RgbSlots, want_occ_rgb, id, s),
                                 "id %d slot %d reads TEXEL1 in rgb but is not a pinned occurrence", id, s);
                    } else {
                        t_a = 1; occ_a++;
                        CC_CHECK(t2_cc_slot_pinned(kCcTex1ASlots, want_occ_a, id, s),
                                 "id %d slot %d reads TEXEL1 in alpha but is not a pinned occurrence", id, s);
                    }
                } else if (r[s] == 13) {   /* G_CCMUX_LOD_FRACTION */
                    CC_CHECK(rgb_slot, "id %d alpha slot %d holds 13: LOD_FRACTION is not a G_ACMUX"
                             " value (G_ACMUX_LOD_FRACTION aliases 0) and alpha fields are 3-bit", id, s);
                    if (rgb_slot) {
                        l = 1; occ_l++;
                        CC_CHECK(t2_cc_slot_pinned(kCcLodRgbSlots, want_occ_l, id, s),
                                 "id %d slot %d reads LOD_FRACTION but is not a pinned occurrence", id, s);
                    }
                }
            }
            /* row membership, now DERIVED from the full 16-position scan above */
            for (k = 0; k < want_tex1_rgb; k++) if (kCcTex1Rgb[k] == id) pin_rgb = 1;
            for (k = 0; k < want_tex1_a; k++)   if (kCcTex1A[k] == id)   pin_a = 1;
            for (k = 0; k < want_lod; k++)      if (kCcLodRgb[k] == id)  pin_l = 1;
            CC_CHECK(t_rgb == pin_rgb, "id %d TEXEL1-in-rgb membership changed (%d vs %d)", id, t_rgb, pin_rgb);
            CC_CHECK(t_a == pin_a, "id %d TEXEL1-in-alpha membership changed (%d vs %d)", id, t_a, pin_a);
            CC_CHECK(l == pin_l, "id %d LOD_FRACTION-in-rgb membership changed (%d vs %d)", id, l, pin_l);
            n_tex1_rgb += t_rgb; n_tex1_a += t_a; n_lod += l;
        }
        /* Every occurrence found above had to be pinned, and each (row, slot) is visited exactly
         * once, so equal occurrence counts mean the sets are equal — the pinned positions are both
         * necessary and sufficient. */
        CC_CHECK(occ_rgb == want_occ_rgb && occ_a == want_occ_a && occ_l == want_occ_l,
                 "TEX1/LOD slot occurrences: rgb=%d/%d alpha=%d/%d lod=%d/%d",
                 occ_rgb, want_occ_rgb, occ_a, want_occ_a, occ_l, want_occ_l);
        CC_CHECK(n_tex1_rgb == want_tex1_rgb && n_tex1_a == want_tex1_a && n_lod == want_lod,
                 "TEX1/LOD row counts: rgb=%d/%d alpha=%d/%d lod=%d/%d",
                 n_tex1_rgb, want_tex1_rgb, n_tex1_a, want_tex1_a, n_lod, want_lod);
    }

    /* (7) the live setter path: every id must round-trip through T2R_SetCombineModeId unchanged
     *     (the census funnel added in todo-21 must not alter the value it stores). */
    for (id = 0; id < TGFX_CC_COUNT; id++) {
        T2R_SetCombineModeId(id);
        CC_CHECK(T2R_DebugCombine() == id, "setter round-trip: id %d stored %d", id, T2R_DebugCombine());
    }
    R.combine_id = save_comb_id;
    gCurrentCombineMode = save_cur;
    s_cfg.ccmensus = save_census;
#undef CC_CHECK
    fprintf(stderr, "[ccselftest] %d checks, %d failure(s) -> %s\n", checks, fail,
            fail ? "FAIL" : "PASS");
    fflush(stderr);
    return fail;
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

/* ---- decoder selftest (TUROK_SELFTEST=decoder, todo-18) --------------------------------
 * Pure checks on the unified packed-stream decode core -- no GL, no capture. Covers the shared
 * opcode-step parser + scanner semantics (terminator-inclusive length, cnt==0->32), the decode
 * core invariants (ni == 3*ntri_emitted; nv > ni is legal), triangle-pair lookahead, invalid-slot
 * skip, unknown-opcode counted skip, bone latch at LOAD (vault 3ds-gpu-skinning §43.15),
 * MODIFYVTX copy-on-write + load-source lineage (workload = loads, NOT loads+mods), the int64 UV
 * width boundary (T2_QSCALE<1 debug => r > INT32_MAX survives unclamped), the static int16 clamp
 * map (separate case per condition 7), and the flag==0 pad contract. Plant-and-fail per PD E-01 /
 * 3ds_native_gfx_spec §9.5. */
/* Decode a stream held in a heap buffer of EXACTLY `len` bytes, so any read past the last valid
 * byte is a heap-buffer-overflow (ASAN-catchable). Returns the decoder result; the truncated cases
 * expect -1 with no overread (rev3 condition 1). */
static int t2_dec_truncated(const unsigned char *bytes, unsigned int len,
                            const Vtx_t *vtx, unsigned int vcnt)
{
    T2DecOut out;
    unsigned char *buf = (unsigned char *) malloc((size_t) (len ? len : 1));
    int r;
    if (buf == NULL) return -2;
    if (len) memcpy(buf, bytes, (size_t) len);
    r = t2_packed_decode(buf, len, vtx, vcnt, 1.0f, 1.0f, &out);
    t2_dec_free(&out);   /* safe on the reset (NULL) out left by a -1 return */
    free(buf);
    return r;
}

int T2R_DecoderSelftest(void)
{
    int checks = 0, fail = 0;
    Vtx_t vtx[40];
    int i;
    T2DecOut out;
#define DC_CHECK(cond, ...) do { checks++; if (!(cond)) { fail++; \
    fprintf(stderr, "[decselftest] FAIL: " __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

    for (i = 0; i < 40; i++) {
        memset(&vtx[i], 0, sizeof vtx[i]);
        vtx[i].ob[0] = (s16) (i * 10); vtx[i].ob[1] = (s16) (i * 20); vtx[i].ob[2] = (s16) (i * 30);
        vtx[i].tc[0] = (s16) (i * 100); vtx[i].tc[1] = (s16) (i * 200);
        vtx[i].cn[0] = (u8) (i + 1); vtx[i].cn[1] = (u8) (i + 2);
        vtx[i].cn[2] = (u8) (i + 3); vtx[i].cn[3] = 255;
    }

    /* (1) basic load + single triangle */
    {
        unsigned char s[] = { 0x20, 0x03,  0x80, 0x22,  0x00 };
        DC_CHECK(T2Model_PackedLength(s) == 5, "basic PackedLength=%u want 5", T2Model_PackedLength(s));
        DC_CHECK(T2Model_PackedVertexCount(s) == 3, "basic PackedVertexCount=%u want 3", T2Model_PackedVertexCount(s));
        DC_CHECK(t2_packed_decode(s, 5, vtx, 3, 1.0f, 1.0f, &out) == 0, "basic decode ok");
        DC_CHECK(out.nv == 3 && out.ni == 3, "basic nv=%d ni=%d want 3,3", out.nv, out.ni);
        DC_CHECK(out.ni == 3 * out.ntri_emitted, "basic ni=%d != 3*ntri=%d", out.ni, 3 * out.ntri_emitted);
        DC_CHECK(out.v[0].x == 0 && out.v[1].x == 10 && out.v[2].x == 20, "basic positions wrong");
        DC_CHECK(out.idx[0] == 0 && out.idx[1] == 1 && out.idx[2] == 2, "basic indices wrong");
        t2_dec_free(&out);
    }

    /* (2) cnt==0 -> 32 */
    {
        unsigned char s[] = { 0x20, 0x00,  0x00 };
        DC_CHECK(T2Model_PackedVertexCount(s) == 32, "cnt0->32 = %u want 32", T2Model_PackedVertexCount(s));
        DC_CHECK(t2_packed_decode(s, 3, vtx, 32, 1.0f, 1.0f, &out) == 0, "cnt0 decode ok");
        DC_CHECK(out.nv == 32, "cnt0 nv=%d want 32", out.nv);
        t2_dec_free(&out);
    }

    /* (3) MODIFYVTX workload + load-source lineage (rev3 condition 1) */
    {
        unsigned char s[] = {
            0x20, 0x03,
            0x60, 0x00, 0x00, 0x01, 0x00,
            0x60, 0x00, 0x00, 0x02, 0x00,
            0x80, 0x22,
            0x00
        };
        int loads = 0;
        DC_CHECK(t2_packed_decode(s, sizeof s, vtx, 3, 1.0f, 1.0f, &out) == 0, "mod workload decode");
        DC_CHECK(out.nv == 5, "mod nv=%d want 5 (3 loads + 2 mods)", out.nv);
        DC_CHECK(out.mod_applied == 2, "mod_applied=%d want 2", out.mod_applied);
        DC_CHECK(out.ni == 3, "mod ni=%d want 3", out.ni);
        for (i = 0; i < out.nv; i++) if (out.v[i].src == i) loads++;
        DC_CHECK(loads == 3, "lineage loads=%d want 3 (shade count = loads, not loads+mods)", loads);
        DC_CHECK(out.v[3].src == 0 && out.v[4].src == 0, "mod lineage src=%d,%d want 0,0", out.v[3].src, out.v[4].src);
        DC_CHECK(out.idx[0] == 4, "mod tri references last-mod idx=%d want 4", out.idx[0]);
        t2_dec_free(&out);
    }

    /* (4) int64 UV width boundary (T2_QSCALE<1 debug): r > INT32_MAX survives unclamped */
    {
        float q = 0.5f / 65536.0f;
        long long r = t2_unquantize_uv(32767, q);
        unsigned char s[] = { 0x20, 0x01,  0x60, 0x7F, 0xFF, 0x00, 0x00,  0x00 };
        DC_CHECK(r > 2147483647LL, "int64 width: r=%lld must exceed INT32_MAX", r);
        DC_CHECK((long long) __builtin_floorf((float) r * q) == 32767, "int64 round-trip floor(r*q)=%lld want 32767",
                 (long long) __builtin_floorf((float) r * q));
        DC_CHECK(t2_packed_decode(s, sizeof s, vtx, 1, q, q, &out) == 0, "int64 core decode");
        DC_CHECK(out.nv == 2, "int64 core nv=%d want 2", out.nv);
        DC_CHECK(out.v[1].s > 2147483647LL, "core stored unclamped int64 s=%lld", (long long) out.v[1].s);
        t2_dec_free(&out);
    }

    /* (5) static int16 clamp map (SEPARATE case per condition 7) + flag==0 pad contract */
    {
        T2DecVtx dv; TGfxVtxN64 o;
        memset(&dv, 0, sizeof dv);
        dv.s = 40000; dv.t = -40000;
        t2_dec_to_n64(&dv, &o);
        DC_CHECK(o.s == 32767 && o.t == -32768, "static clamp over s=%d t=%d want 32767,-32768", o.s, o.t);
        dv.s = 32767; dv.t = -32768;
        t2_dec_to_n64(&dv, &o);
        DC_CHECK(o.s == 32767 && o.t == -32768, "static clamp boundary s=%d t=%d want 32767,-32768", o.s, o.t);
        dv.s = 32768; dv.t = -32769;
        t2_dec_to_n64(&dv, &o);
        DC_CHECK(o.s == 32767 && o.t == -32768, "static clamp +1 s=%d t=%d want 32767,-32768", o.s, o.t);
        DC_CHECK(o.flag == 0, "flag pad must be 0 (D-2/D-3), got %u", (unsigned) o.flag);
    }

    /* (6) invalid-slot triangle skip */
    {
        unsigned char s[] = { 0x80, 0x22,  0x00 };
        DC_CHECK(t2_packed_decode(s, 3, vtx, 0, 1.0f, 1.0f, &out) == 0, "invalid tri decode");
        DC_CHECK(out.ni == 0 && out.tri_skipped == 1, "invalid tri ni=%d skip=%d want 0,1", out.ni, out.tri_skipped);
        DC_CHECK(out.nv == 0, "invalid tri nv=%d want 0", out.nv);
        t2_dec_free(&out);
    }

    /* (7) unknown opcode counted skip */
    {
        unsigned char s[] = { 0x01, 0x20, 0x01, 0x00 };
        DC_CHECK(t2_packed_decode(s, 4, vtx, 1, 1.0f, 1.0f, &out) == 0, "unknown decode");
        DC_CHECK(out.unknown_ops == 1, "unknown_ops=%d want 1", out.unknown_ops);
        DC_CHECK(out.nv == 1, "unknown then load nv=%d want 1", out.nv);
        t2_dec_free(&out);
    }

    /* (8) bone latch at LOAD time (vault §43.15) */
    {
        unsigned char s[] = { 0x40, 0x05,  0x20, 0x01,  0x00 };
        DC_CHECK(t2_packed_decode(s, 5, vtx, 1, 1.0f, 1.0f, &out) == 0, "bone decode");
        DC_CHECK(out.v[0].bone == 5, "bone latch=%d want 5", out.v[0].bone);
        DC_CHECK(out.max_bone == 5, "max_bone=%d want 5", out.max_bone);
        t2_dec_free(&out);
    }

    /* (9) triangle-pair lookahead */
    {
        unsigned char s[] = { 0x20, 0x03,  0x80, 0x22, 0x80, 0x22,  0x00 };
        DC_CHECK(T2Model_PackedLength(s) == 7, "pair PackedLength=%u want 7", T2Model_PackedLength(s));
        DC_CHECK(t2_packed_decode(s, 7, vtx, 3, 1.0f, 1.0f, &out) == 0, "pair decode");
        DC_CHECK(out.ntri_emitted == 2 && out.ni == 6, "pair ntri=%d ni=%d want 2,6", out.ntri_emitted, out.ni);
        DC_CHECK(out.ni == 3 * out.ntri_emitted, "pair ni==3*ntri");
        t2_dec_free(&out);
    }

    /* (10) plant-and-fail: no terminator within packed_len => D-5 overrun => -1 */
    {
        unsigned char s[] = { 0x20, 0x01, 0x20, 0x01 };
        DC_CHECK(t2_packed_decode(s, 4, vtx, 1, 1.0f, 1.0f, &out) == -1, "overrun must fail (plant-and-fail)");
    }

    /* (11) truncated opcodes (rev3 condition 1): each stream is decoded from a heap buffer sized
     *      EXACTLY len, so a read past the last valid byte is an ASAN heap-buffer-overflow. Every
     *      case must return -1 with no overread -- the loop-top opcode-length pre-check and the
     *      pair-lookahead p+2<=end guard are what make these OOB-free. */
    {
        unsigned char a[] = { 0x20 };                          /* VLOAD needs 2 */
        unsigned char b[] = { 0x40 };                          /* BONE needs 2 */
        unsigned char c[] = { 0x60, 0x00, 0x00 };              /* MODIFY needs 5 */
        unsigned char d[] = { 0x80 };                          /* TRI needs 2 */
        unsigned char e[] = { 0x20, 0x03, 0x80, 0x22, 0x80 };  /* first tri ok, pair 2nd tri truncated */
        unsigned char f[] = { 0x00 };                          /* packed_len==0 => no valid bytes */
        DC_CHECK(t2_dec_truncated(a, 1, vtx, 1) == -1, "truncated VLOAD (1 byte) must fail OOB-free");
        DC_CHECK(t2_dec_truncated(b, 1, vtx, 1) == -1, "truncated BONE (1 byte) must fail OOB-free");
        DC_CHECK(t2_dec_truncated(c, 3, vtx, 1) == -1, "truncated MODIFY (3 of 5) must fail OOB-free");
        DC_CHECK(t2_dec_truncated(d, 1, vtx, 1) == -1, "truncated TRI (1 byte) must fail OOB-free");
        DC_CHECK(t2_dec_truncated(e, 5, vtx, 3) == -1, "partial TRI pair must fail OOB-free");
        DC_CHECK(t2_dec_truncated(f, 0, vtx, 1) == -1, "packed_len==0 must fail (no valid bytes)");
    }

    /* a freed cache block takes exactly the slots decoded from it (todo-29) */
    {
        static const unsigned char block[64];
        int n0 = s_geo_count, a = t2_geo_slot_alloc(), b = t2_geo_slot_alloc(), c = t2_geo_slot_alloc();
        DC_CHECK(a >= 0 && b >= 0 && c >= 0, "slot alloc");
        if (a >= 0 && b >= 0 && c >= 0) {
            s_geo_slots[a].part = block;            /* first byte of the block */
            s_geo_slots[b].part = block + 32;       /* first byte after it */
            s_geo_slots[c].part = block + 31;       /* last byte of it */
            T2R_CacheBlockFreed(block, 32);
            DC_CHECK(s_geo_count == n0 + 1, "freed block: %d slots left, want %d", s_geo_count, n0 + 1);
            DC_CHECK(s_geo_count == n0 + 1 && s_geo_slots[n0].part == block + 32, "the neighbour's slot stays");
            T2R_CacheBlockFreed(block + 32, 1);
            DC_CHECK(s_geo_count == n0, "freed neighbour: %d slots left, want %d", s_geo_count, n0);
            T2R_CacheBlockFreed(NULL, 32);
        }
    }
#undef DC_CHECK
    fprintf(stderr, "[decselftest] %d checks, %d failure(s) -> %s\n", checks, fail, fail ? "FAIL" : "PASS");
    fflush(stderr);
    return fail;
}

/* ---- skinmesh selftest (TUROK_SELFTEST=skinmesh, todo-19) ---------------------------------
 * Needs the GL backend live (retained float mesh create/update/AABB) but stages NO draws and runs
 * before the first frame. Covers: create_f atomic falsifiers (invalid args -> NULL with the owner
 * ledger untouched), fmt-tagged dedup and the planted cross-format collision (same hash, s16 vs
 * float -> two live handles), wrong-format update no-ops, the update nv-equality contract, AABB
 * refresh on pose update with two-instance isolation, the shared UV expression (turok_uv_cpu)
 * against independent floorf vectors, the claim decision table, the ctx-hash light/mode rules,
 * the T2_SKIN_MESH parse (unset/0/1/garbage), and the retained-upd vs dyn-expansion BIT identity
 * over a synthetic skinned stream in all three shade modes (lineage + MODIFYVTX uv included).
 * Plant-and-fail per PD E-01 / 3ds_native_gfx_spec 9.5. */
int T2R_SkinMeshSelftest(void)
{
    int checks = 0, fail = 0;
    int live0 = 0, live1 = 0;
    int mesh0 = 0, mesh1 = 0;
#define SC_CHECK(cond, ...) do { checks++; if (!(cond)) { fail++; \
    fprintf(stderr, "[skinselftest] FAIL: " __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

    tgfx_owner_stats(&live0, NULL);
    tgfx_resource_stats(&mesh0, NULL);   /* live mesh handles: the resource-side leak baseline */

    /* (1) atomic falsifiers: invalid args rejected before anything is allocated */
    {
        TGfxVtxDyn v1; TGfxMesh m;
        uint16_t ix[3] = { 0, 0, 0 };
        const uint64_t H = 0x1111222233334444ULL;
        v1.x = 1; v1.y = 2; v1.z = 3; v1.u = 0.5f; v1.v = 0.25f;
        v1.rgba[0] = 255; v1.rgba[1] = 0; v1.rgba[2] = 0; v1.rgba[3] = 255;
        m = tgfx_mesh_create_f(NULL, 3, ix, 3, H);
        SC_CHECK(m == TGFX_NULL, "create_f(NULL verts) must be rejected");
        m = tgfx_mesh_create_f(&v1, 0, ix, 3, H);
        SC_CHECK(m == TGFX_NULL, "create_f(nv=0) must be rejected");
        m = tgfx_mesh_create_f(&v1, -1, ix, 3, H);
        SC_CHECK(m == TGFX_NULL, "create_f(nv<0) must be rejected");
        m = tgfx_mesh_create_f(&v1, 1, NULL, 3, H);
        SC_CHECK(m == TGFX_NULL, "create_f(idx==NULL, ni>0) must be rejected");
        m = tgfx_mesh_create_f(&v1, 1, ix, -2, H);
        SC_CHECK(m == TGFX_NULL, "create_f(ni<0) must be rejected");
        tgfx_owner_stats(&live1, NULL);
        SC_CHECK(live1 == live0, "owner ledger grew on rejected create_f (%d -> %d)", live0, live1);
    }

    /* (2..7) float mesh lifecycle: create, fmt tag, dedup, planted collision, wrong-fmt no-ops,
     * AABB refresh + two-instance isolation */
    {
        const uint64_t HF = 0xABCDEF0123456789ULL, HS = 0x0F1E2D3C4B5A6978ULL;
        TGfxVtxDyn fv[3], fv2[3];
        TGfxVtxN64 sv[3];
        uint16_t ix[3] = { 0, 1, 2 };
        TGfxMesh mf, mf2, ms, mb, mc;
        const float *mn, *mx;
        float mn0[3], mx0[3];
        int k;

        for (k = 0; k < 3; k++) {
            fv[k].x = (float) k; fv[k].y = 0; fv[k].z = 0;
            fv[k].u = 0.1f + 0.1f * (float) k; fv[k].v = 0.2f;
            fv[k].rgba[0] = (unsigned char) (10 + k); fv[k].rgba[1] = 20;
            fv[k].rgba[2] = 30; fv[k].rgba[3] = 255;
            memset(&sv[k], 0, sizeof sv[k]);
            sv[k].x = (int16_t) k; sv[k].cn.rgba[3] = 255;
        }
        mf = tgfx_mesh_create_f(fv, 3, ix, 3, HF);
        SC_CHECK(mf != TGFX_NULL, "create_f valid must succeed");
        SC_CHECK(tgfx_mesh_format(mf) == 1, "create_f format=%d want 1", tgfx_mesh_format(mf));
        SC_CHECK(tgfx_mesh_bounds(mf, &mn, &mx) == 3, "create_f bounds nv");
        mf2 = tgfx_mesh_create_f(fv, 3, ix, 3, HF);
        SC_CHECK(mf2 == mf, "float dedup: same hash must return the same handle");

        /* planted cross-format collision: the SAME hash as an s16 mesh must NOT dedup */
        ms = tgfx_mesh_create(sv, 3, ix, 3, HF);
        SC_CHECK(ms != TGFX_NULL && ms != mf, "planted collision: s16 create with float's hash must be a new handle");
        SC_CHECK(tgfx_mesh_format(ms) == 0, "s16 mesh format=%d want 0", tgfx_mesh_format(ms));
        SC_CHECK(tgfx_mesh_format(mf) == 1, "float mesh still format 1 after planted collision");
        SC_CHECK(tgfx_mesh_lookup(HF) == ms, "s16 lookup must find the s16 mesh, not the float one");
        SC_CHECK(tgfx_mesh_hash(ms) == HF && tgfx_mesh_hash(mf) == HF, "both meshes keep the planted hash");

        /* wrong-format updates are no-ops (falsifiers) */
        memcpy(mn0, mn, sizeof mn0); memcpy(mx0, mx, sizeof mx0);
        { TGfxVtxN64 big[3];
          for (k = 0; k < 3; k++) { memset(&big[k], 0, sizeof big[k]); big[k].x = 9999; big[k].cn.rgba[3] = 255; }
          tgfx_mesh_update_verts(mf, big, 3);          /* s16 update on a float mesh: refused */
          SC_CHECK(tgfx_mesh_bounds(mf, &mn, &mx) == 3 && mn[0] == mn0[0] && mx[0] == mx0[0],
                   "s16 update_verts must NOT touch a float mesh");
          tgfx_mesh_update_verts_f(ms, fv, 3);         /* float update on an s16 mesh: refused */
          SC_CHECK(tgfx_mesh_bounds(ms, &mn, &mx) == 3 && (int) mn[0] == 0 && (int) mx[0] == 2,
                   "float update_verts_f must NOT touch an s16 mesh"); }
        /* nv-equality contract */
        tgfx_mesh_update_verts_f(mf, fv, 2);
        SC_CHECK(tgfx_mesh_bounds(mf, &mn, &mx) == 3, "update_verts_f wrong nv must be a no-op");

        /* AABB refresh + two-instance isolation: updating A must not move B */
        mb = tgfx_mesh_create_f(fv, 3, ix, 3, HF + 1);
        mc = tgfx_mesh_create_f(fv, 3, ix, 3, HF + 2);
        for (k = 0; k < 3; k++) { fv2[k] = fv[k]; fv2[k].x = fv[k].x + 1000.0f; }
        tgfx_mesh_update_verts_f(mb, fv2, 3);
        SC_CHECK(tgfx_mesh_bounds(mb, &mn, &mx) == 3 && mn[0] > 999.0f,
                 "update_verts_f must refresh the AABB (mn0=%.1f)", mn ? mn[0] : -1.0f);
        SC_CHECK(tgfx_mesh_bounds(mc, &mn, &mx) == 3 && mn[0] == 0.0f,
                 "two-instance isolation: updating A must not move B");

        tgfx_mesh_release(mf); tgfx_mesh_release(mf2);
        tgfx_mesh_release(ms); tgfx_mesh_release(mb); tgfx_mesh_release(mc);
        SC_CHECK(tgfx_mesh_format(mf) == -1, "released float mesh format must read -1");
    }

    /* (8) shared UV expression vs independent floorf (D-P3-5, expanded per rev4 condition 1).
     * Clip-path caveats: the quantiser q comes from tex_q = mult/65536 and is never negative in
     * game (q <= 0 therefore means only the q == 0 scale branch); negative tc floors toward -inf,
     * which is what GLSL floor does too -- the negative vector pins that agreement, it is not a
     * game case. The clip path calls the helper once per axis, so the one-axis cases below are
     * exactly what a (qs=0, qt!=0) draw evaluates. */
    {
        float r;
        r = turok_uv_cpu(0.7f, 2.0f, 1.0f, 0.5f, 0.0f);
        SC_CHECK(r == __builtin_floorf(0.7f * 2.0f) * 0.5f, "uv q=2: %.6f want %.6f", (double) r, (double) (__builtin_floorf(1.4f) * 0.5f));
        r = turok_uv_cpu(-0.7f, 2.0f, 1.0f, 0.5f, 0.0f);
        SC_CHECK(r == __builtin_floorf(-1.4f) * 0.5f, "uv negative tc floors toward -inf (GLSL agreement): %.6f", (double) r);
        /* q == 0 on BOTH axes: pure scale+bias branch (the q<=0 game case) */
        r = turok_uv_cpu(0.7f, 0.0f, 2.0f, 0.0f, 0.0f);
        SC_CHECK(r == 0.7f * 2.0f, "uv q=0 both-axes scale branch: %.6f", (double) r);
        r = turok_uv_cpu(-3.25f, 0.0f, 2.0f, 0.0f, 0.0f);
        SC_CHECK(r == -3.25f * 2.0f, "uv q=0 negative tc: %.6f", (double) r);
        /* one axis q == 0 while the other quantises (per-axis call of the clip path) */
        r = turok_uv_cpu(0.7f, 0.0f, 4.0f, 0.25f, 0.0f);
        SC_CHECK(r == 0.7f * 4.0f, "uv one-axis q=0 (scale): %.6f", (double) r);
        r = turok_uv_cpu(0.7f, 3.0f, 4.0f, 4.0f / 3.0f, 0.0f);
        SC_CHECK(r == __builtin_floorf(2.1f) * (4.0f / 3.0f), "uv one-axis q=3 (floor): %.6f", (double) r);
        /* T2_QSCALE>1 large r: q=4, tc=1000 -> r=4000 exact in float32, steps = ts/q */
        r = turok_uv_cpu(1000.0f, 4.0f, 1.0f, 0.25f, 0.0f);
        SC_CHECK(r == 4000.0f * 0.25f, "uv large-r q=4 (T2_QSCALE>1): %.6f", (double) r);
        r = turok_uv_cpu(1000.5f, 4.0f, 1.0f, 0.25f, 0.0f);
        SC_CHECK(r == __builtin_floorf(4002.0f) * 0.25f, "uv large-r fractional: %.6f", (double) r);
        /* bias off vs on at the same quantised input */
        r = turok_uv_cpu(0.7f, 2.0f, 1.0f, 0.5f, 0.0f);
        SC_CHECK(r == 0.5f, "uv bias off: %.6f", (double) r);
        r = turok_uv_cpu(0.7f, 2.0f, 1.0f, 0.5f, 0.03125f);
        SC_CHECK(r == 0.5f + 0.03125f, "uv bias on: %.6f", (double) r);
        r = turok_uv_cpu(1.0f, 4.0f, 1.0f, 0.25f, 0.03125f);
        SC_CHECK(r == 4.0f * 0.25f + 0.03125f, "uv q=4 exact: %.6f", (double) r);
    }

    /* (9) claim decision table */
    SC_CHECK(t2_skin_claim_decide(5, 0xAAAA, 5, 0xAAAA) == 1, "same frame same ctx -> keep");
    SC_CHECK(t2_skin_claim_decide(5, 0xAAAA, 5, 0xBBBB) == 2, "same frame diff ctx -> conflict");
    SC_CHECK(t2_skin_claim_decide(5, 0xAAAA, 6, 0xAAAA) == 0, "new frame -> refresh");
    SC_CHECK(t2_skin_claim_decide(0, 0, 0, 0xCCCC) == 2, "zeroed claim same frame -> conflict (never stages a stale buffer)");
    SC_CHECK(t2_skin_claim_decide(0, 0, 1, 0xCCCC) == 0, "zeroed claim new frame -> refresh");

    /* (10) ctx-hash rules: mode 0 hashes the 9 light bytes; modes 1/2 hash none; NULL guard */
    {
        unsigned char lbA[64], lbB[64];
        int k;
        for (k = 0; k < 64; k++) { lbA[k] = (unsigned char) (k + 1); lbB[k] = (unsigned char) (k + 1); }
        lbB[0] ^= 0x80; lbB[9] ^= 0x80; lbB[18] ^= 0x80;
        SC_CHECK(t2_skin_ctx_hash(0, lbA, lbA) != t2_skin_ctx_hash(0, lbB, lbB), "mode0 light change must change ctx");
        SC_CHECK(t2_skin_ctx_hash(1, lbA, lbA) == t2_skin_ctx_hash(1, lbB, lbB), "mode1 must ignore light bytes");
        SC_CHECK(t2_skin_ctx_hash(2, lbA, lbA) == t2_skin_ctx_hash(2, lbB, lbB), "mode2 must ignore light bytes");
        SC_CHECK(t2_skin_ctx_hash(0, NULL, NULL) == t2_skin_ctx_hash(0, NULL, NULL), "mode0 NULL-lights guard is stable");
        SC_CHECK(t2_skin_ctx_hash(0, lbA, lbA) != t2_skin_ctx_hash(1, lbA, lbA), "mode itself is in the ctx");
    }

    /* (11) T2_SKIN_MESH parse */
    SC_CHECK(t2_skin_mesh_parse(NULL) == 0, "unset -> 0");
    SC_CHECK(t2_skin_mesh_parse("0") == 0, "0 -> 0");
    SC_CHECK(t2_skin_mesh_parse("1") == 1, "1 -> 1");
    SC_CHECK(t2_skin_mesh_parse("garbage") == 0, "garbage -> 0");
    SC_CHECK(t2_skin_mesh_parse("7") != 0, "7 -> nonzero");

    /* (12) retained-upd vs dyn-expansion BIT identity (modes 0/1/2), incl. MODIFYVTX lineage */
    {
        /* load 3 (slots 0-2), tri(0,1,2), modify slot 1 (S=16,T=32), pair-tri(0,1,2)+(0,1,2),
         * terminator. nv = 3 loads + 1 COW copy = 4; ni = 9. */
        unsigned char stream[] = { 0x20, 0x03, 0x80, 0x22, 0x61, 0x00, 0x10, 0x00, 0x20,
                                   0x80, 0x22, 0x80, 0x22, 0x00 };
        Vtx_t vtx[4];
        unsigned char lb[64];
        T2DecOut out;
        int mode, i, k;
        for (i = 0; i < 4; i++) {
            memset(&vtx[i], 0, sizeof vtx[i]);
            vtx[i].ob[0] = (s16) (i * 7); vtx[i].ob[1] = (s16) (i * -5); vtx[i].ob[2] = (s16) (i * 3 + 1);
            vtx[i].tc[0] = (s16) (i * 100); vtx[i].tc[1] = (s16) (i * 200 + 7);
            vtx[i].cn[0] = (u8) (i + 1); vtx[i].cn[1] = (u8) (i + 2);
            vtx[i].cn[2] = (u8) (i + 3); vtx[i].cn[3] = 255;
        }
        for (k = 0; k < 64; k++) lb[k] = (unsigned char) (k * 3 + 1);
        SC_CHECK(t2_packed_decode(stream, sizeof stream, vtx, 3, 1.0f, 1.0f, &out) == 0, "synthetic decode");
        /* nv = 3 loads + 1 MODIFYVTX COW copy; ni = 9: the decode core emits every TRI opcode
         * (the pair lookahead is a SCANNER length rule only), the modify re-points slot 1 to the
         * COW copy, so the last two tris reference (0,3,2). */
        SC_CHECK(out.nv == 4 && out.ni == 9, "synthetic nv=%d ni=%d want 4/9", out.nv, out.ni);
        for (mode = 0; mode < 3; mode++) {
            TGfxVtxDyn *upd = (TGfxVtxDyn *) malloc((size_t) out.nv * sizeof *upd);
            T2RVtx *scratch = (T2RVtx *) malloc((size_t) out.nv * sizeof *scratch);
            T2RVtx *tris = (T2RVtx *) malloc((size_t) out.ni * sizeof *tris);
            int bad = 0;
            SC_CHECK(upd && scratch && tris, "selftest scratch alloc");
            if (!upd || !scratch || !tris) { free(upd); free(scratch); free(tris); continue; }
            SC_CHECK(t2_skin_build_upd(out.v, out.nv, gIdentityMtx, lb, mode, upd, 0) == 0, "build_upd mode %d", mode);
            {   /* the SAME bone conversion the retained path uses (no hardcoded-identity assumption) */
                float bm[16];
                turok_n64mtx_to_float(gIdentityMtx, bm);
                for (i = 0; i < out.nv; i++)
                    if (out.v[i].src == i)
                        t2_skin_vertex(&out.v[i], bm, lb, mode, &scratch[i]);
            }
            for (k = 0; k < out.ni; k++) {
                int oi = out.idx[k];
                tris[k] = scratch[out.v[oi].src];
                tris[k].u = (float) out.v[oi].s;
                tris[k].v = (float) out.v[oi].t;
            }
            for (k = 0; k < out.ni; k++) {
                int oi = out.idx[k];
                if (upd[oi].x != tris[k].x || upd[oi].y != tris[k].y || upd[oi].z != tris[k].z ||
                    upd[oi].u != tris[k].u || upd[oi].v != tris[k].v ||
                    memcmp(upd[oi].rgba, tris[k].rgba, 4) != 0) bad++;
            }
            SC_CHECK(bad == 0, "mode %d: retained upd differs from dyn expansion in %d corners", mode, bad);
            /* the MODIFYVTX copy (output 3) must carry the modified uv and the source's position */
            SC_CHECK(out.v[3].src == 1 && upd[3].x == upd[1].x, "mode %d: COW copy keeps source position", mode);
            free(upd); free(scratch); free(tris);
        }
        t2_dec_free(&out);
    }

    /* every mesh this test created was released -- the live-handle count must be back to the
     * baseline (resource-side leak falsifier, rev4 condition 1) */
    tgfx_resource_stats(&mesh1, NULL);
    SC_CHECK(mesh1 == mesh0, "live mesh count %d -> %d across selftest (leak)", mesh0, mesh1);

#undef SC_CHECK
    tgfx_owner_stats(&live1, NULL);
    if (live1 != live0) { fail++; fprintf(stderr, "[skinselftest] FAIL: owner ledger %d -> %d across selftest\n", live0, live1); }
    fprintf(stderr, "[skinselftest] %d checks, %d failure(s) -> %s\n", checks, fail, fail ? "FAIL" : "PASS");
    fflush(stderr);
    return fail;
}

/* ================= TUROK_SELFTEST=lit (todo-20) ==========================================
 * CPU-lighting / TEXGEN vectors for the Phase-4 arms. Pure: no GL, no capture, no environment
 * mutation. Three groups:
 *   (A) t2_env_value_parse  -- the value-parse contract every T2_* arm shares (0/garbage/unset OFF);
 *   (B) t2_skin_shade_mode0 -- the S1 rounding: baseline per-light TRUNCATION vs the port's single
 *                              round-half-up, pinned on exactly-representable dot terms so the
 *                              expected bytes are hand-computable, plus the falsifier that the two
 *                              arms can never differ by more than 1 (the +/-1 LSB signature);
 *   (C) turok_uv_cpu_texgen -- the S3 S10.5 grid: trunc BEFORE the /32 and the tile-width divide,
 *                              trunc toward zero (not floor), mult == 0, and the half-texel bias.
 * The TUROK_NATIVE_LITZERO half of the same `lit` word is tgfx_lightzero_selftest() in
 * tgfx_common.c (it needs the HAL's static light state); both print under [litselftest]. */
int T2R_LightSelftest(void)
{
    int checks = 0, fail = 0;
#define LS_CHECK(cond, ...) do { checks++; if (!(cond)) { fail++; \
    fprintf(stderr, "[litselftest] FAIL: " __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

    /* ---- (A) value parse: unset / "" / "0" / garbage all DISABLE; nonzero arms ---- */
    LS_CHECK(t2_env_value_parse(NULL) == 0, "unset must be OFF");
    LS_CHECK(t2_env_value_parse("") == 0, "empty must be OFF");
    LS_CHECK(t2_env_value_parse("0") == 0, "\"0\" must be OFF (value parse, not presence)");
    LS_CHECK(t2_env_value_parse("garbage") == 0, "garbage must be OFF");
    LS_CHECK(t2_env_value_parse("1") != 0, "\"1\" must arm");
    LS_CHECK(t2_env_value_parse("7") == 7, "\"7\" parsed as %d", t2_env_value_parse("7"));
    LS_CHECK(t2_env_value_parse("-3") == -3, "\"-3\" parsed as %d (nonzero -> armed)",
             t2_env_value_parse("-3"));
    LS_CHECK(t2_env_value_parse("2x") == 2, "\"2x\" prefix-parses to 2 (strtol contract)");
    /* Same contract as T2_SKIN_MESH, so one table covers both parsers. */
    LS_CHECK(t2_env_value_parse("0") == t2_skin_mesh_parse("0") &&
             t2_env_value_parse("zz") == t2_skin_mesh_parse("zz") &&
             t2_env_value_parse("3") == t2_skin_mesh_parse("3"),
             "T2_* arms and T2_SKIN_MESH must keep one value-parse rule");

    /* ---- (B) mode-0 shade: trunc vs round-half-up --------------------------------------
     * lb layout (the 9 bytes mode 0 reads): [0..2] ambient, [8..10] diffuse colour,
     * [16..18] direction (unused by the shade helper -- the caller rotates it).
     * Every `d` below is a binary fraction, so d*col is EXACT in float32 and the expected bytes are
     * hand-computable: trunc(amb + t) vs (int)(amb + t + 0.5). */
    {
        struct { float d; int amb, col, want_trunc, want_round; const char *why; } v[] = {
            /*        d     amb col  trunc          round           why */
            {  0.5f,   8,  205,   8 + 102,        8 + 103, "t=102.5 -> trunc 102, half-up 103" },
            {  0.25f,  8,  205,   8 + 51,         8 + 51,  "t=51.25 -> both 51 (agree)" },
            {  0.75f,  8,  205,   8 + 153,        8 + 154, "t=153.75 -> trunc 153, half-up 154" },
            {  0.125f, 8,  205,   8 + 25,         8 + 26,  "t=25.625 -> trunc 25, half-up 26" },
            {  1.0f,   8,  205,   8 + 205,        8 + 205, "t exact integer -> agree" },
            {  0.0f,   8,  205,   8,              8,       "d==0: ambient only (gate is d > 0)" },
            { -0.5f,   8,  205,   8,              8,       "d < 0: ambient only, no negative term" },
            {  0.5f,   0,  205,   102,            103,     "zero ambient isolates the term" },
            {  0.5f, 250,  205,   255,            255,     "352/353 both clamp to 255" },
            {  1.0f, 250,  200,   255,            255,     "450 clamps high in both arms" },
            {  0.5f,  10,  100,   60,             60,      "t=50 exact -> agree" },
            {  0.25f,  0,   127,  31,             32,      "t=31.75 -> trunc 31, half-up 32" },
        };
        unsigned char lb[20];
        unsigned char got_t[3], got_r[3];
        size_t i;
        for (i = 0; i < sizeof v / sizeof v[0]; i++) {
            memset(lb, 0, sizeof lb);
            lb[0] = lb[1] = lb[2] = (unsigned char) v[i].amb;
            lb[8] = lb[9] = lb[10] = (unsigned char) v[i].col;
            lb[16] = 0; lb[17] = 127; lb[18] = 0;
            t2_skin_shade_mode0(lb, v[i].d, 1, got_t);
            t2_skin_shade_mode0(lb, v[i].d, 0, got_r);
            LS_CHECK(got_t[0] == v[i].want_trunc && got_t[1] == v[i].want_trunc &&
                     got_t[2] == v[i].want_trunc,
                     "shade d=%g amb=%d col=%d TRUNC gave %d/%d/%d want %d (%s)",
                     (double) v[i].d, v[i].amb, v[i].col, got_t[0], got_t[1], got_t[2],
                     v[i].want_trunc, v[i].why);
            LS_CHECK(got_r[0] == v[i].want_round && got_r[1] == v[i].want_round &&
                     got_r[2] == v[i].want_round,
                     "shade d=%g amb=%d col=%d ROUND gave %d/%d/%d want %d (%s)",
                     (double) v[i].d, v[i].amb, v[i].col, got_r[0], got_r[1], got_r[2],
                     v[i].want_round, v[i].why);
        }
        /* Per-channel independence: three different colours, one dot term. */
        lb[0] = 10; lb[1] = 20; lb[2] = 30;
        /* terms: 0.5*100 = 50 exact, 0.5*150 = 75 exact, 0.5*205 = 102.5 -> only the third channel
         * has a fraction, so only it can separate the two arms. */
        lb[8] = 100; lb[9] = 150; lb[10] = 205;
        t2_skin_shade_mode0(lb, 0.5f, 1, got_t);
        LS_CHECK(got_t[0] == 60 && got_t[1] == 95 && got_t[2] == 132,
                 "per-channel trunc gave %d/%d/%d want 60/95/132", got_t[0], got_t[1], got_t[2]);
        t2_skin_shade_mode0(lb, 0.5f, 0, got_r);
        LS_CHECK(got_r[0] == 60 && got_r[1] == 95 && got_r[2] == 133,
                 "per-channel round gave %d/%d/%d want 60/95/133", got_r[0], got_r[1], got_r[2]);

        /* The signature falsifier: over a full sweep of the dot term the two arms differ on many
         * samples but NEVER by more than 1 -- which is exactly the +/-1 LSB class the golden shows
         * (28.2 % of all channel samples at |delta| == 1). If an arm ever moved a byte by 2 the
         * formula, not the rounding, is wrong.
         *
         * DENOMINATOR (rev6 condition 3): k runs 0..255 EXCLUSIVE of 256, so the sweep is exactly
         * 256 dot terms x 3 channels = 768 channel samples, which is what the line below prints.
         * (It used to run k <= 256 -- 257 x 3 = 771 samples -- while still printing /768, so the
         * reported fraction was a lie by one term.) d == 1.0 is not lost: it is pinned explicitly in
         * the vector table above ("t exact integer -> agree"). The two shade calls are hoisted out
         * of the channel loop -- the output does not depend on `c`, so 512 calls replace 1542. */
        {
            int diffs = 0, worst = 0, samples = 0, k;
            for (k = 0; k < 256; k++) {
                float d = (float) k / 256.0f;
                int c;
                t2_skin_shade_mode0(lb, d, 1, got_t);
                t2_skin_shade_mode0(lb, d, 0, got_r);
                for (c = 0; c < 3; c++) {
                    int a = got_t[c], b = got_r[c], ad = a > b ? a - b : b - a;
                    samples++;
                    if (ad) diffs++;
                    if (ad > worst) worst = ad;
                }
            }
            LS_CHECK(samples == 768, "sweep covered %d channel samples, expected 256x3 = 768",
                     samples);
            LS_CHECK(worst <= 1, "trunc vs round differ by %d somewhere (must be <= 1)", worst);
            LS_CHECK(diffs > 0, "trunc and round never differed over the sweep -- the arms are not "
                     "actually distinct (diffs=%d)", diffs);
            fprintf(stderr, "[litselftest] shade sweep: %d/%d channel samples differ, max |delta| = %d\n",
                    diffs, samples, worst);
        }
    }

    /* ---- (C) texgen S10.5 grid ---------------------------------------------------------
     * steps == 1/(32*texW) is a power of two for every power-of-two tile the ROM uses, so the
     * expected values below are exact. mult == 2048 is the reflect-map value the vault note
     * measured (1<<(6+widthShift) with widthShift 5 -> 2048, texW 32). */
    {
        const float st32 = 1.0f / 1024.0f;      /* 1/(32*32) */
        float got;
        /* exact case: dotx*mult is an integer -> trunc is a no-op, both paths agree */
        got = turok_uv_cpu_texgen(0.25f, 2048.0f, st32, 0.0f);
        LS_CHECK(got == 0.5f, "texgen exact gave %.9f want 0.5", (double) got);
        /* trunc matters: 0.3f * 2048 == 614.4000244140625 (x2048 is exact) -> trunc 614 ->
         * 614/1024 = 0.599609375, while the untruncated float path gives 0.600000023841858 */
        got = turok_uv_cpu_texgen(0.3f, 2048.0f, st32, 0.0f);
        LS_CHECK(got == 614.0f / 1024.0f, "texgen trunc gave %.9f want %.9f", (double) got,
                 (double) (614.0f / 1024.0f));
        /* trunc goes toward ZERO, not to -inf (a floor here would give -615) */
        got = turok_uv_cpu_texgen(-0.3f, 2048.0f, st32, 0.0f);
        LS_CHECK(got == -614.0f / 1024.0f, "texgen trunc-toward-zero gave %.9f want %.9f",
                 (double) got, (double) (-614.0f / 1024.0f));
        /* mult == 0 (no texture scale word): the uv is the bias alone, same as the float path */
        got = turok_uv_cpu_texgen(0.3f, 0.0f, st32, 0.015625f);
        LS_CHECK(got == 0.015625f, "texgen mult=0 gave %.9f want the bias", (double) got);
        /* the half-texel centre offset lands AFTER the trunc + normalise */
        got = turok_uv_cpu_texgen(0.25f, 2048.0f, st32, 0.5f / 32.0f);
        LS_CHECK(got == 0.5f + 0.5f / 32.0f, "texgen bias gave %.9f want %.9f",
                 (double) got, (double) (0.5f + 0.5f / 32.0f));
        /* the grid is the RAW multU, not the folded tex_scale: trunc on the folded grid would give
         * floor(0.3 * 2048/1024) = floor(0.6) = 0 -- a whole texel off, not a fraction. */
        got = turok_uv_cpu_texgen(0.3f, 2048.0f, st32, 0.0f);
        LS_CHECK(got > 0.5f, "texgen trunc must stay on the S10.5 grid (got %.9f)", (double) got);
        /* and it must agree with the (int32_t) cast the baseline actually uses */
        {
            float dotx = 0.3f, mult = 2048.0f;
            int32_t u = (int32_t) (dotx * mult);
            LS_CHECK((float) u == __builtin_truncf(dotx * mult),
                     "truncf must match the baseline (int32_t) cast (%d vs %g)",
                     u, (double) __builtin_truncf(dotx * mult));
        }
    }

#undef LS_CHECK
    fprintf(stderr, "[litselftest] %d checks, %d failure(s) -> %s\n", checks, fail,
            fail ? "FAIL" : "PASS");
    fflush(stderr);
    return fail;
}
