/*
 * tgfx_c3d.c — Citro3D (PICA200) backend for the GBI-free HAL (port/include/turok_gfx.h).
 *
 * 3DS only. Lives inside the SAME C3D frame the existing Fast3D/gfx_3ds window manager
 * opens (gfx_3ds owns C3D_FrameBegin/End + RenderTarget), and native draws composite into that
 * frame.
 *
 * ★ SKELETON SCOPE (Phase 1, SPEC §4 step 1). This file lands the full HAL symbol set so
 * the 3DS build links with the native path switchable. The retained-mesh path (linearAlloc
 * VBO + C3D_BufInfo + a native PICA vertex shader for GPU T&L) and the per-combine C3D_TexEnv
 * preset table are intentionally NOT written yet — they are verified incrementally as S1
 * (mesh build) and S2 (material + draw) reach the 3DS target, against the PC GL oracle.
 *
 * Until then, mesh/texture creation store CPU copies (linearAlloc) keyed by content hash, and
 * draw/frame state calls are no-ops that don't touch C3D — so Fast3D keeps rendering unchanged
 * and there is no cross-backend C3D state fight (spec §7 risk row).
 *
 * ★ MATERIAL-KEY AUDIT (2026-11-29) — the checklist for the S2/C3D pass, measured rather than
 * assumed. `tgfx_gl.c` consumes 11 of the 13 `TGFX_MF_*` bits (FOG, LIGHTING, CULL_BACK, TEXGEN,
 * CLAMP_S/T, MIRROR_S/T, ALPHA_MASK, TEX_POINT, NO_MIP). CONSUMED so far (iter 130): FOG, LIGHTING,
 * TEXGEN, CLAMP_S/T, MIRROR_S/T, ALPHA_MASK and (iter 181, behind the `nativepoint` lever) TEX_POINT;
 * since todo-26 also CULL_BACK and NO_MIP (mip chains exist now). Every PICA path below must
 * read the same flags or the 3DS will silently render the GL look minus the feature. The two exceptions are DEPTH_TEST/DEPTH_WRITE, which have no setter anywhere
 * in `src/PR/tengine` — depth arrives via `tgfx_set_depth_state()` (see the note in turok_gfx.h),
 * so do NOT implement them here and assume they are live.
 */
#if defined(PLATFORM_3DS)

#include "turok_gfx.h"
#include "tgfx_hashidx.h"   /* TEXLOOKUP-O1: O(1) content-hash -> slot for tgfx_tex_lookup */
#include "turok_statetrace.h"

#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <math.h>
#include <limits.h>
#include <malloc.h>   /* mallinfo: the [memw] malloc-heap columns */

#include <3ds.h>
#include <citro3d.h>

/* ★ NOT included: port/fast3d/gfx_cc.h. Its ColourCombinerKey uses a C++20 `operator<=>` with no
 * `#ifdef __cplusplus` guard, so it is not includable from C. Nothing below needs it either: the
 * native planner classifies the game's RAW G_CCMUX_/G_ACMUX_ selectors straight into PICA sources
 * (C3D_S_* below), where the Fast3D route goes selector -> SHADER_* -> TEV. Same inputs, one fewer
 * mapping, and the S1/S2 measurements (not the enum values) are what keep the two arms aligned. */

/* The game's own G_CCMUX_[x] / G_ACMUX_[x] ids (the raw contents of g_turok_cc_selectors' rows).
 * T2 item 22: the reference tree got these from lib/ultralib's PR/gbi.h. T2 has no libultra and
 * will not vendor it (de-libultra policy), so the 24 constants this file references live in
 * port/include/tgfx_cc_mux.h with the same values. Same names, same numbers, no GBI surface. */
#include "tgfx_cc_mux.h"

/* The on-hardware trace channel (sys_3ds.c; gated on turok.cfg `debug 1`). Declared here rather
 * than pulling in the whole 3DS port header — this file only needs the one symbol. */
extern void plat3dsBootLog(const char *msg);

/* The native (retained-mesh) PICA vertex shader, embedded by picasso+bin2s from
 * port/fast3d/shaders/tgfx_native.v.pica (Makefile.3ds). GENERATED — do not edit. */
#include "tgfx_native_shbin.h"
#include "turok_hwinstr.h"
#include "c3d_ctx.h"        /* citro3d's context as the native encoder sees it (plan item 37) */
#include "tgfx_resid.h"

/* The plan pool slot a draw source used last (see the plan pool): valid while `gen` is the pool's. */
typedef struct { uint32_t gen; uint16_t plan; } C3dPlanMemo;

/* ============================ handle tables ============================ */
typedef struct {
    TGfxVtxN64 *verts; int nv;
    uint16_t  *idx;    int ni;
    TGfxVtxN64 *exp;      /* resident de-indexed expansion in the linear heap (VBO-RETAIN), or NULL */
    uint32_t   exp_first; /* vertex index of `exp` from the linear heap base (valid when exp) */
    uint8_t    noretain;  /* morph destination: its expansion is rewritten, so it never lives in the linear heap */
    /* T2 item 22 (plan §3.2 G3): the HAL vertex-format tag of this slot, as `tgfx_mesh_format`
     * reports it — 0 = TGfxVtxN64 (s16), 1 = the retained FLOAT layout (TGfxVtxDyn, 24 B).
     * `tgfx_mesh_create` is the only creator in this backend and `memset`s the slot, so every mesh
     * this file can build is fmt 0; the float creator (`tgfx_mesh_create_f`) is NOT part of the
     * imported set and is not referenced by anything in the 3DS target's undefined-symbol set, so
     * its retained-VBO attribute variant (TGFX3DS_VF_MESHF: FLOAT x3 / FLOAT x2 / UBYTE x4) stays
     * with the TEV/attribute item. The field exists so the tag has ONE owner and the draw below can
     * refuse a format it has no attribute layout for instead of reading float bytes as s16. */
    uint8_t    fmt;
    uint64_t   hash;   int used;
    int        refs;   /* PD-revision 4: owners sharing this content hash (dedup) */
    /* PD-revision 3: object-space AABB for the near-plane straddle test. */
    float      mn[3], mx[3];
    /* 3DS-3: the GPU's view of this mesh. `bi` is built ONCE, at create, and never edited
     * afterwards — vault `citro3d-bufinfo-edits-after-the-first-draw-are-never-sent`: a BufInfo
     * mutated after it has been submitted keeps the OLD configuration on the GPU, silently.
     * Note the current draw does NOT submit `bi`; it expands `verts` on the CPU each frame
     * (tgfx_c3d.c, the draw's per-vertex peek/poke). `verts` is therefore written through by
     * tgfx_mesh_update_verts() for morph destinations, while `bi` stays build-once. If the
     * BufInfo draw is ever revived, that write-through needs a GSPGPU_FlushDataCache (the ARM
     * D-cache is not coherent with PICA DMA; create has the same latent gap today).
     * `bi_ok` being 0 means the linearAlloc failed: the draw then skips this mesh rather than
     * submitting a BufInfo that points at nothing (a silent GPU hang class). */
    C3D_BufInfo bi;
    int        bi_ok;
    C3dPlanMemo pm;    /* the plan of this mesh's previous draw */
} C3dMesh;
static C3dMesh *s_meshes; static int s_nmesh, s_capmesh;

/* ============================ VBO-RETAIN ============================
 * A static mesh's de-indexed expansion is allocated in the linear heap, flushed once, and drawn in place
 * (gfx_citro3d_native_queue_retained) instead of being copied into the streaming VBO each frame.
 * Never written after the flush; freed only through the retire list, drained once C3D_FrameBegin(SYNCDRAW)
 * has returned (GPU idle), so a span queued in frame N is never freed or reused while frame N is in flight.
 * The linear heap is the only home of an expansion: a mesh without a resident span (morph destination,
 * budget full, heap reserve reached) is expanded per draw into the shared scratch. No expansion lives in
 * the malloc heap, which on the Old 3DS is 26 MB (19 in use) shared with the audio banks and every registry.
 * The budget follows the drawn set: when a mesh is refused, spans that have gone undrawn for
 * C3D_RET_IDLE_AGE frames are released at the frame boundary (c3d_ret_reclaim). */
#define C3D_RET_RESERVE_KB 4096   /* keep at least this much linear heap free for textures */
#define C3D_RET_BUDGET_KB  2048   /* hard cap on retained expansions: a long session crossing levels retained
                                   * ~6.7 MB and starved texture uploads (objects vanished); the timedemo win
                                   * needs ~0.5 MB. Past the cap a mesh takes the streaming path. */
#define C3D_RET_IDLE_AGE   120u   /* frames undrawn before a span yields to a refused mesh */
extern int g_cfg_debug;
extern int g_cfg_selftest;
extern uint32_t gfx_citro3d_lin_first(const void *p);
/* The two layouts the GPU reads native vertices in (TGFX3DS_VF_MESH, TGFX3DS_VF_DYN) are these structs. */
_Static_assert(sizeof(TGfxVtxN64) == 16 && offsetof(TGfxVtxN64, flag) == 6 && offsetof(TGfxVtxN64, s) == 8 &&
               offsetof(TGfxVtxN64, cn) == 12, "TGFX3DS_VF_MESH layout");
_Static_assert(sizeof(TGfxVtxDyn) == 24 && offsetof(TGfxVtxDyn, u) == 12 && offsetof(TGfxVtxDyn, rgba) == 20,
               "TGFX3DS_VF_DYN layout");
typedef struct { void *p; uint32_t bytes; } C3dRetire;
static C3dRetire *s_retire; static int s_nretire, s_capretire;
/* Resident spans are TGFX_RK_SPAN residency records (slot = mesh slot, GPU heap, evictable); a dropped
 * span keeps its linear bytes until the retire list frees it, so the budget counts both. */
static uint32_t s_ret_retire_b, s_ret_peak_b, s_ret_logged_b, s_ret_fail, s_ret_refused;
static int s_ret_want;   /* a mesh was refused a span since the last frame boundary */
static uint32_t c3d_ret_bytes(void) { return tgfx_resid_total(TGFX_RK_SPAN, TGFX_HEAP_GPU) + s_ret_retire_b; }

static void c3d_ret_log(const char *why) {
    char b[200];
    snprintf(b, sizeof b, "[tgfx3ds] vboretain %s: live=%u meshes %uKB peak=%uKB refused=%u failed=%u linFreeKB=%u",
             why, (unsigned)s_nretire + (unsigned)tgfx_resid_live(TGFX_RK_SPAN), (unsigned)(c3d_ret_bytes() >> 10),
             (unsigned)(s_ret_peak_b >> 10),
             (unsigned)s_ret_refused, (unsigned)s_ret_fail, (unsigned)(linearSpaceFree() >> 10));
    plat3dsBootLog(b);
}
static int c3d_retire_reserve(int extra);
static TGfxVtxN64 *c3d_exp_alloc_lin(C3dMesh *m, int ni) {
    size_t bytes = (size_t)ni * sizeof(TGfxVtxN64);
    uint32_t first; TGfxVtxN64 *p;
    const int slot = (int) (m - s_meshes);
    if (c3d_ret_bytes() + bytes > ((size_t)C3D_RET_BUDGET_KB << 10) ||
        (size_t)linearSpaceFree() < bytes + ((size_t)C3D_RET_RESERVE_KB << 10)) {
        s_ret_refused++; s_ret_want = 1;
        return NULL;
    }
    /* #29: guarantee this span a way to retire BEFORE it exists (it is about to become a live span). */
    if (!c3d_retire_reserve(1)) { s_ret_fail++; return NULL; }
    p = (TGfxVtxN64 *)linearAlloc(bytes);
    if (!p) { s_ret_fail++; return NULL; }
    first = gfx_citro3d_lin_first(p);
    if (first == 0xFFFFFFFFu) { linearFree(p); s_ret_fail++; return NULL; }
    m->exp_first = first;
    tgfx_resid_track(TGFX_RK_SPAN, slot, TGFX_RC_EVICTABLE);
    tgfx_resid_set_bytes(TGFX_RK_SPAN, slot, TGFX_HEAP_GPU, (uint32_t)bytes);
    if (c3d_ret_bytes() > s_ret_peak_b) s_ret_peak_b = c3d_ret_bytes();
    if (s_ret_peak_b >= s_ret_logged_b + (512u << 10)) { s_ret_logged_b = s_ret_peak_b; if (g_cfg_debug) c3d_ret_log("grow"); }
    return p;
}
/* #29: retiring a span must not be able to fail. The span used to be untracked from the residency ledger
 * first and the retire list grown second; a failed realloc then leaked the linear bytes AND made the budget
 * forget them. The retire list now always has room for every span that could still be live plus those
 * already waiting: the room is reserved BEFORE a span is published (c3d_exp_alloc_lin refuses a span it
 * cannot guarantee a way to retire), so c3d_exp_drop below only ever copies into reserved storage. */
static int c3d_retire_reserve(int extra) {
    int need = s_nretire + tgfx_resid_live(TGFX_RK_SPAN) + extra;
    if (need <= s_capretire) return 1;
    {
        int nc = s_capretire ? s_capretire * 2 : 256;
        C3dRetire *a;
        while (nc < need) nc *= 2;
        a = (C3dRetire *)realloc(s_retire, (size_t)nc * sizeof *a);
        if (!a) return 0;
        s_retire = a; s_capretire = nc;
    }
    return 1;
}
/* Drop a mesh's resident expansion: the span waits on the retire list. */
static void c3d_exp_drop(C3dMesh *m) {
    if (m->exp) {
        /* Ownership moves live -> pending in ONE step: the retire record is written before the residency
         * record is dropped, into storage c3d_retire_reserve guaranteed at publish time. The grow below is
         * only reachable if that invariant was broken; it then leaks (never frees under the GPU) and counts. */
        if (s_nretire == s_capretire && !c3d_retire_reserve(0)) {
            s_ret_fail++;                       /* invariant violated: leak, do not free under the GPU */
            tgfx_resid_untrack(TGFX_RK_SPAN, (int) (m - s_meshes));
            goto done;
        }
        tgfx_resid_untrack(TGFX_RK_SPAN, (int) (m - s_meshes));
        s_retire[s_nretire].p = m->exp;
        s_retire[s_nretire].bytes = (uint32_t)m->ni * sizeof(TGfxVtxN64);
        s_ret_retire_b += s_retire[s_nretire].bytes;
        s_nretire++;
    }
done:
    m->exp = NULL; m->exp_first = 0;
}
static void c3d_tex_retire_drain(void);
/* Called right after C3D_FrameBegin(SYNCDRAW) has returned: no frame is in flight, so everything retired
 * before it (spans and texture images) is dead. */
void tgfx_c3d_retire_drain(void) {
    int i;
    for (i = 0; i < s_nretire; i++) {
        linearFree(s_retire[i].p);
        s_ret_retire_b -= s_retire[i].bytes;
    }
    s_nretire = 0;
    c3d_tex_retire_drain();
}
/* De-index a mesh into TGFX3DS_VF_MESH vertices: the source vertex with `flag` holding the position's w.
 * The PICA reads x,y,z,flag as four s16 and converts them to float exactly, so the shader's position is
 * (x, y, z, 1). */
static void c3d_expand(TGfxVtxN64 *ne, const C3dMesh *me, int ni) {
    int k;
    for (k = 0; k < ni; k++) {
        ne[k] = me->verts[me->idx[k]];
        ne[k].flag = 1;
    }
}
typedef struct {
    int w, h; int fmt; uint64_t hash; int used; int refs;
    /* 3DS-4: the GPU's view of this texture. `ok` = C3D_TexInit succeeded and `tex.data` is a
     * PICA-TILED ABGR8 image; citro3d OWNS that allocation, so it is released with C3D_TexDelete
     * and must never be linearFree'd a second time here (C3D_TexDelete already does it).
     * `pw`/`ph` are the dimensions actually uploaded — PICA tiles are fixed 8x8, so a size that is
     * not a multiple of 8 is rounded UP and `us`/`vs` (= w/pw, h/ph) is the uv correction the
     * sampler applies so the padding is never sampled. */
    C3D_Tex tex;
    int     ok;
    int     perm_fail;   /* unsupported fmt/dimensions: never retry this content */
    /* Class, last use and image bytes are the slot's TGFX_RK_TEX residency record (tgfx_resid.h). */
    uint32_t held;       /* == s_tex_hold while the frame owner already holds it (c3d_tex_hold) */
    int     pw, ph;
    int     mips;        /* mip levels below level 0 (c3d_tex_mips); 0 = none built, -1 = no memory for them */
    float   us, vs;
} C3dTex;

static unsigned s_reg_fail;   /* creates refused because the texture or mesh registry could not grow */
static uint32_t s_tex_hold;   /* the frame-hold generation; defined with C3D_FRAME_TEX_OWNER */
extern unsigned int plat3dsHeapLargestFree(void);
/* Textures outrank retained expansions: on a texture-upload OOM, queue every retained span for release
 * (freed after the next C3D_FrameBegin, so nothing in flight is touched). Those meshes fall back to the
 * streaming path on their next draw; the texture retries a few frames later into the freed space. */
extern int turokGfxRenderFrame(void);
static void c3d_ret_shed(void) {
    static int s_shed_rf = -1;
    int i, rf = turokGfxRenderFrame();
    if (rf >= 0) {                       /* at most one sweep per render frame: a repeat finds nothing left to drop */
        if (rf == s_shed_rf) return;
        s_shed_rf = rf;
    }
    for (i = 0; i < s_nmesh; i++)
        if (s_meshes[i].used && s_meshes[i].exp) c3d_exp_drop(&s_meshes[i]);
}
static C3dTex  *s_textures; static int s_ntex, s_captex;
/* TEXLOOKUP-O1: content-hash registry index (tgfx_hashidx.h; 8 KB heads + 13 B/slot, grown with
 * the slot table). Linked at the one create point where a slot becomes used, unlinked at release,
 * reset at shutdown. s_texidx_bad latches on an insert OOM; lookups then fall back to the scan. */
static TGfxHashIdx s_texidx;
static int s_texidx_bad;

/* ============================ texture residency ============================
 * LRU eviction of GPU images, by budget and under linear-heap pressure. Each slot's class (pinned or
 * evictable), image bytes and last use are its TGFX_RK_TEX record in the residency owner (tgfx_resid.h).
 * Eviction frees only the image: the slot, handle, hash, owner refs and perm_fail stay, `ok` drops to 0
 * so tgfx_tex_alive is false, and the texture loader's next create re-uploads into the same slot (the
 * hydrate branch of tgfx_tex_create). Only TGFX_RC_EVICTABLE textures are candidates.
 * Frame order: the frame reset (after C3D_FrameBegin(SYNCDRAW) has drained the GPU), then the game's
 * build phase (texture loader: tgfx_tex_create / tgfx_tex_alive), then the stage that replays and
 * queues the draws, executed in end_frame (see os_shim.c, the present sequence). Build-phase uses stamp
 * C3D_TEXPOOL_NEXT, the replay they feed; staging stamps the current frame. An image unused for
 * C3D_TEXPOOL_MIN_AGE frames has no draw queued and none in flight.
 * (vault: turok/findings/texture-residency-lru-eviction) */
#define C3D_TEXPOOL_MIN_AGE    2u     /* this frame and last frame are never evicted */
#define C3D_TEXPOOL_IDLE_AGE   120u   /* proactive eviction takes only images unused this many frames */
#define C3D_TEXPOOL_LOW_KB     6144u  /* proactive eviction runs below this much free linear heap... */
#define C3D_TEXPOOL_HIGH_KB    8192u  /* ...and stops once this much is free */
#define C3D_TEXPOOL_FRAME_MAX  32     /* proactive evictions per frame */
/* The texture budget is what the linear heap holds at the first frame boundary, less the retained-span
 * budget and this reserve (the pressure low-water mark plus mesh sources and staging). */
#define C3D_TEXPOOL_RESERVE_KB 8192u
#define C3D_TEXPOOL_MIN_BUDGET_KB 4096u
#ifdef TUROK_TEXPOOL_STRESS
#define C3D_TEXPOOL_PROOF 1           /* the residency regression build (Makefile.3ds TEXPOOL_STRESS=1) */
#define C3D_TEXPOOL_MEMW_EVERY 30u    /* the proof run reads the eviction count before its capture frame */
#else
#define C3D_TEXPOOL_MEMW_EVERY 600u   /* frames between [memw] lines (debug 1) */
#endif
static uint32_t s_texpool_frame = C3D_TEXPOOL_MIN_AGE;   /* the replaying frame; advanced at frame reset */
#define C3D_TEXPOOL_NEXT (s_texpool_frame + 1u)          /* the replay a build-phase use feeds */
static uint32_t s_texpool_budget;     /* bytes; set at the first frame boundary */
static unsigned s_texpool_ev_oom;     /* evictions made to admit an upload that did not fit */
static unsigned s_texpool_oom;        /* uploads that failed after eviction ran out of candidates */
static unsigned s_texpool_untex;      /* replayed draws skipped because their texture has no image */
extern int turokGfxRenderFrame(void);

static uint32_t c3d_texpool_price(int pw, int ph, int bpp) {
    return (uint32_t) (pw * ph * bpp);
}
static int c3d_tex_slot(const C3dTex *t) { return (int) (t - s_textures); }
/* Mark the slot image-less; the caller has freed or retired `t->tex`. */
static void c3d_texpool_drop(C3dTex *t) {
    t->ok = 0;
    tgfx_resid_set_bytes(TGFX_RK_TEX, c3d_tex_slot(t), TGFX_HEAP_GPU, 0);
    tgfx_resid_note_evict(TGFX_RK_TEX);
    tgfx_c3d_texbind_invalidate();   /* the slot keeps its C3D_Tex address; drop the bind shadow */
}
static void c3d_tex_free_image(C3dTex *t);
static void c3d_texpool_evict_one(C3dTex *t) {
    c3d_tex_free_image(t);
    c3d_texpool_drop(t);
}
static void c3d_texpool_evict_slot(int slot) { c3d_texpool_evict_one(&s_textures[slot]); }

/* ============================ texture image retire list ============================
 * The GPU executes frame N from C3D_FrameEnd until the next C3D_FrameBegin(SYNCDRAW) returns, while the
 * CPU runs the game phase of frame N+1. An image a queued draw names must not be freed in that window:
 * linearFree hands the bytes to the next C3D_TexInit, whose texels the in-flight frame would sample.
 * An image that may still be read is copied onto this list and freed by tgfx_c3d_retire_drain, right
 * after the next C3D_FrameBegin(SYNCDRAW) (the same rule as the retained spans above). */
static C3D_Tex *s_tex_retired; static int s_tex_nretired, s_tex_capretired;
static unsigned s_tex_retire_n;   /* images that had to wait for the frame boundary ([memw] texRet) */
/* Defer `t`'s image to the next frame boundary; the caller then marks the slot image-less. On a list
 * allocation failure the image is leaked rather than freed under the GPU. */
/* #29: room for every image that could still be live plus those already waiting, reserved BEFORE an image
 * is created (c3d_tex_upload), so retiring one cannot fail. The bound is the registry size (every image
 * belongs to a registry slot), which only ever over-reserves. */
static int c3d_tex_retire_reserve(void) {
    int need = s_tex_nretired + s_ntex + 1;
    if (need <= s_tex_capretired) return 1;
    {
        int nc = s_tex_capretired ? s_tex_capretired * 2 : 64;
        C3D_Tex *r;
        while (nc < need) nc *= 2;
        r = (C3D_Tex *) realloc(s_tex_retired, (size_t) nc * sizeof *r);
        if (!r) return 0;
        s_tex_retired = r; s_tex_capretired = nc;
    }
    return 1;
}
static void c3d_tex_retire(C3dTex *t) {
    s_tex_retire_n++;
    if (s_tex_nretired == s_tex_capretired && !c3d_tex_retire_reserve()) {
        /* invariant violated (reserve happens at upload): leak the image rather than free it under the
         * GPU, and do not let the caller believe it was retired */
        s_reg_fail++; t->tex.data = NULL; return;
    }
    s_tex_retired[s_tex_nretired++] = t->tex;
}
static void c3d_tex_retire_drain(void) {
    int i;
    for (i = 0; i < s_tex_nretired; i++) C3D_TexDelete(&s_tex_retired[i]);
    s_tex_nretired = 0;
}
/* Free `t`'s image now, or at the next frame boundary when a draw of the current frame names it (held
 * under the frame owner, see C3D_FRAME_TEX_OWNER: its cmds may be queued or executing). Eviction never
 * picks such an image (C3D_TEXPOOL_MIN_AGE) and the frame hold keeps its refcount above zero, so this
 * is the guard behind both rules; texRet counts the times it deferred. */
static void c3d_tex_free_image(C3dTex *t) {
    if (t->held == s_tex_hold) c3d_tex_retire(t);
    else C3D_TexDelete(&t->tex);
}
#ifdef C3D_TEXPOOL_PROOF
/* Proof builds only: while s_texpool_touch_on, drop an evictable image at its first build-phase use of
 * the frame, so every use re-uploads through the hydrate branch. The previous replay may still be
 * reading it on the GPU, so the image goes through the retire list. */
static int s_texpool_touch_on;
static void c3d_texpool_stress_touch(C3dTex *t) {
    const int slot = c3d_tex_slot(t);
    if (!s_texpool_touch_on) return;
    if (!t->ok || tgfx_resid_class(TGFX_RK_TEX, slot) != TGFX_RC_EVICTABLE
        || tgfx_resid_last_use(TGFX_RK_TEX, slot) == C3D_TEXPOOL_NEXT) return;
    c3d_tex_retire(t);
    c3d_texpool_drop(t);
}
#endif
/* C3D_TexInit, evicting least-recently-used images until the allocation succeeds. */
static int c3d_texpool_admit(C3D_Tex *tex, int pw, int ph, GPU_TEXCOLOR fmt, size_t need) {
    const int *c;
    int n, k;
    if (C3D_TexInit(tex, (u16) pw, (u16) ph, fmt)) return 1;
    n = tgfx_resid_lru(TGFX_RK_TEX, TGFX_HEAP_GPU, C3D_TEXPOOL_MIN_AGE, &c);
    for (k = 0; k < n; k++) {
        c3d_texpool_evict_slot(c[k]);
        s_texpool_ev_oom++;
        if ((size_t) linearSpaceFree() >= need && C3D_TexInit(tex, (u16) pw, (u16) ph, fmt)) return 1;
    }
    return 0;
}
/* The line also watches the malloc heap: its largest free block is what a registry growth or a decode
 * buffer needs, and free bytes alone do not show a heap split into small holes. regFail counts texture
 * and mesh creates refused because their registry could not grow. The residency columns: texBudKB is the
 * texture budget, meshKB the linear bytes of mesh sources, lvl the level boundaries seen, ledger the live
 * owner records, texPkKB / meshPkKB the highest texture / mesh-source bytes since the last level boundary. */
static void c3d_texpool_memw(void) {
    int i, live = 0, gpu = 0, own_live = 0, own_cap = 0;
    TGfxResStats rs;
    char b[400];
    for (i = 0; i < s_ntex; i++) if (s_textures[i].used) { live++; if (s_textures[i].ok) gpu++; }
    tgfx_resid_stats(&rs);
    tgfx_owner_stats(&own_live, &own_cap);
    snprintf(b, sizeof b, "[memw] f=%d linFreeKB=%u liveTex=%d gpuTex=%d texKB=%u retKB=%u texOOM=%u "
             "evicted=%u evOOM=%u untex=%u liveMesh=%d regFail=%u mainUsedKB=%u mainBigKB=%u "
             "texBudKB=%u meshKB=%u lvl=%u ledger=%d texPkKB=%u meshPkKB=%u texRet=%u",
             turokGfxRenderFrame(), (unsigned) (linearSpaceFree() >> 10),
             live, gpu, (unsigned) (tgfx_resid_total(TGFX_RK_TEX, TGFX_HEAP_GPU) >> 10),
             (unsigned) (c3d_ret_bytes() >> 10),
             s_texpool_oom, rs.evicted[TGFX_RK_TEX], s_texpool_ev_oom, s_texpool_untex,
             rs.live[TGFX_RK_MESH], s_reg_fail,
             (unsigned) mallinfo().uordblks >> 10, plat3dsHeapLargestFree() >> 10,
             (unsigned) (s_texpool_budget >> 10),
             (unsigned) (tgfx_resid_total(TGFX_RK_MESH, TGFX_HEAP_GPU) >> 10),
             rs.levels, own_live,
             (unsigned) (rs.peak[TGFX_RK_TEX][TGFX_HEAP_GPU] >> 10),
             (unsigned) (rs.peak[TGFX_RK_MESH][TGFX_HEAP_GPU] >> 10), s_tex_retire_n);
    plat3dsBootLog(b);
}
/* Frame boundary (after C3D_FrameBegin(SYNCDRAW): the GPU is idle). Images past the texture budget and,
 * under linear pressure, images idle for C3D_TEXPOOL_IDLE_AGE frames are evicted oldest first, so uploads
 * rarely have to evict mid-frame. TUROK_TEXPOOL_STRESS instead evicts every evictable image not used this
 * frame and re-uploads every used one on its first use: its output must equal a normal build's, which
 * proves rehydration exact. */
static void c3d_texpool_frame(void) {
    extern int g_cfg_debug;
    const int *c;
    int n, k;
    s_texpool_frame++;
    tgfx_resid_set_now(s_texpool_frame);
    if (!s_texpool_budget) {
        const uint64_t room = (uint64_t) linearSpaceFree() + tgfx_resid_total(TGFX_RK_TEX, TGFX_HEAP_GPU);
        const uint64_t keep = ((uint64_t) C3D_RET_BUDGET_KB + C3D_TEXPOOL_RESERVE_KB) << 10;
        const uint64_t floor = (uint64_t) C3D_TEXPOOL_MIN_BUDGET_KB << 10;
        s_texpool_budget = (uint32_t) (room > keep + floor ? room - keep : floor);
    }
#ifdef TUROK_TEXPOOL_STRESS
    { static int s_said;
      if (!s_said++) plat3dsBootLog("[texpool] STRESS build: every evictable image evicted each frame"); }
    s_texpool_touch_on = 1;
    n = tgfx_resid_lru(TGFX_RK_TEX, TGFX_HEAP_GPU, 1u, &c);
    for (k = 0; k < n; k++) c3d_texpool_evict_slot(c[k]);
#else
    tgfx_resid_trim(TGFX_RK_TEX, TGFX_HEAP_GPU, s_texpool_budget, C3D_TEXPOOL_IDLE_AGE,
                    C3D_TEXPOOL_FRAME_MAX, c3d_texpool_evict_slot);
    if ((size_t) linearSpaceFree() < ((size_t) C3D_TEXPOOL_LOW_KB << 10)) {
        n = tgfx_resid_lru(TGFX_RK_TEX, TGFX_HEAP_GPU, C3D_TEXPOOL_IDLE_AGE, &c);
        for (k = 0; k < n && k < C3D_TEXPOOL_FRAME_MAX
                    && (size_t) linearSpaceFree() < ((size_t) C3D_TEXPOOL_HIGH_KB << 10); k++)
            c3d_texpool_evict_slot(c[k]);
    }
#endif
    if (g_cfg_debug && (s_texpool_frame % C3D_TEXPOOL_MEMW_EVERY) == 0) c3d_texpool_memw();
}
/* Frame boundary, after c3d_texpool_frame has advanced the frame. When a mesh was refused a span, release
 * the spans no draw has used for C3D_RET_IDLE_AGE frames, so the budget holds the meshes being drawn and
 * not the ones a previous scene left resident. The spans go through the retire list; the refused mesh
 * takes its span on a later draw, once they are freed. One pass, only after a refusal and at most every
 * C3D_RET_RECLAIM_EVERY frames (a full budget refuses on every frame). */
#define C3D_RET_RECLAIM_EVERY 32u   /* power of two */
static void c3d_span_evict(int slot) { c3d_exp_drop(&s_meshes[slot]); }
static void c3d_ret_reclaim(void) {
    if (!s_ret_want || (s_texpool_frame & (C3D_RET_RECLAIM_EVERY - 1u))) return;
    s_ret_want = 0;
    tgfx_resid_trim(TGFX_RK_SPAN, TGFX_HEAP_GPU, 0u, C3D_RET_IDLE_AGE, INT_MAX, c3d_span_evict);
}

/* CPU-side transform state (unused until the native C3D draw lands; kept so the HAL
 * transform contract is honoured from day one). */
static float s_proj[16];
static float s_mvstack[32][16];
static int   s_mvdepth;
static int   s_inited;

static void mat_identity(float *m) {
    memset(m, 0, 16 * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

/* ==================== 3DS-1: the native PICA vertex shader ====================
 *
 * One program, four uniform-conditional variants (`ifu texgen_en` / `uv_quant` / `light_en` /
 * `fog_en`) rather than one program per material — see the header block in tgfx_native.v.pica for
 * why: `ifu` is resolved ONCE PER DRAW by the shader unit, so the OFF arms cost a bool test, while
 * four programs would each occupy a shader-cache slot and force a program switch per material
 * change. The PC leg is also a single program (tgfx_gl.c `s_prog`), so this keeps the two arms
 * structurally comparable, which is what makes an A/B meaningful.
 *
 * ★ Init is at tgfx_init(), which the 3DS path reaches lazily AFTER gfx_init() has run
 * gfx_3ds_init()'s C3D_Init() — shaderProgramInit/DVLB_ParseFile need a live C3D context.
 *
 * ★ EVERY location is LOGGED with its raw value and the init bails to "not ready" on any negative
 * one, because a uniform that silently resolves to -1 makes every later C3D_Unif*Set a no-op and
 * the whole native path then reads as "the feature does not work" with no error anywhere. That is
 * PD's §44.384/§44.30 lesson (a probe must be able to fail), and it is cheap here: one boot line.
 *
 * ★ BOOL uniforms resolve to a BOOLEAN-register id in 0x68..0x77 (NOT 0..15) — C3D_BoolUnifSet
 * subtracts 0x68 itself, so the RAW returned id is what it wants. A `< 16` range check rejects
 * every valid value and silently drops every bool write (measured on PD: texgen_en = 104 = b0).
 * The range test below is therefore 0x68..0x77 and the log prints the hex id. */
typedef struct {
    int mvp, uvx, tgv, lights, fogv;              /* float vector register bases */
    int uv_quant, texgen_en, light_en, fog_en;    /* boolean register ids (raw, 0x68..0x77) */
    int shade_white;                              /* always false: force shade.rgb = 1 after lighting */
    int fogwinv;                                  /* always false: the reference's behind-camera reciprocal */
    int eye;                                      /* right-eye replay clip-y delta, else zero */
    int eye3d;                                    /* bool: the draw takes the eye delta (false for 2-D) */
    int light_more;                               /* bool: lights 1..3 are present, so the program runs them */
} C3dNativeUniforms;

static DVLB_s           *s_nat_dvlb;
static shaderProgram_s   s_nat_prog;
static C3dNativeUniforms s_nat_u;
static void c3d_unif_blocks_init(void);   /* the float blocks in register order (plan item 37 step 2) */
static int               s_nat_ready;
/* 3DS-3: the native vertex fetch layout, one for the whole program (attributes are fixed by the
 * shader, not by the mesh). Owned here and SET/SAVED-AROUND each native draw because AttrInfo is a
 * single global GPU state block shared with the Fast3D route (gfx_citro3d.cpp `setupPipeline`) — a
 * native draw that left its own layout installed would corrupt every Fast3D draw after it.
 *
 * ★ THREE SEPARATE BUFFERS, NOT ONE PACKED ONE. `BufInfo_Add(bi, base, stride, n, perm)` packs n
 * attributes CONSECUTIVELY from `base`, deriving each attribute's size from its AttrInfo format.
 * TGfxVtxN64 is 16 bytes with the positions at +0 (6 B), a 2-byte `flag` pad at +6, uv at +8 (4 B)
 * and cn at +12 (4 B) — so the packed layout would total 14 B of attributes in a 16 B stride and
 * every attribute after the position would be read 2 bytes early. One BufInfo row per attribute, with
 * the base pointer carrying the element offset (citro3d keeps the low 4 bits of the address as the
 * in-stride offset), expresses the padded layout exactly. */
static C3D_AttrInfo      s_nat_ai;
static int               s_nat_ai_ok;

#define C3D_BOOL_LOC_OK(l) ((l) >= 0x68 && (l) < 0x68 + 16)

static void c3d_native_shader_init(void) {
    if (s_nat_ready) return;
    plat3dsBootLog("[tgfx3ds] sh: enter");
    s_nat_dvlb = DVLB_ParseFile((u32 *) tgfx_native_shbin, tgfx_native_shbin_size);
    plat3dsBootLog("[tgfx3ds] sh: DVLB_ParseFile returned");
    if (!s_nat_dvlb) {
        plat3dsBootLog("[tgfx3ds] native vshader: DVLB_ParseFile FAILED");
        return;
    }
    if (R_FAILED(shaderProgramInit(&s_nat_prog))) {
        plat3dsBootLog("[tgfx3ds] native vshader: shaderProgramInit FAILED");
        return;
    }
    plat3dsBootLog("[tgfx3ds] sh: shaderProgramInit ok");
    shaderProgramSetVsh(&s_nat_prog, &s_nat_dvlb->DVLE[0]);
    plat3dsBootLog("[tgfx3ds] sh: shaderProgramSetVsh ok");
    s_nat_u.mvp       = shaderInstanceGetUniformLocation(s_nat_prog.vertexShader, "mvp");
    s_nat_u.uvx       = shaderInstanceGetUniformLocation(s_nat_prog.vertexShader, "uvx");
    s_nat_u.tgv       = shaderInstanceGetUniformLocation(s_nat_prog.vertexShader, "tgv");
    s_nat_u.lights    = shaderInstanceGetUniformLocation(s_nat_prog.vertexShader, "lights");
    s_nat_u.fogv      = shaderInstanceGetUniformLocation(s_nat_prog.vertexShader, "fogv");
    s_nat_u.uv_quant  = shaderInstanceGetUniformLocation(s_nat_prog.vertexShader, "uv_quant");
    s_nat_u.texgen_en = shaderInstanceGetUniformLocation(s_nat_prog.vertexShader, "texgen_en");
    s_nat_u.light_en  = shaderInstanceGetUniformLocation(s_nat_prog.vertexShader, "light_en");
    s_nat_u.fog_en    = shaderInstanceGetUniformLocation(s_nat_prog.vertexShader, "fog_en");
    s_nat_u.shade_white = shaderInstanceGetUniformLocation(s_nat_prog.vertexShader, "shade_white");
    s_nat_u.fogwinv   = shaderInstanceGetUniformLocation(s_nat_prog.vertexShader, "fogwinv");
    s_nat_u.eye       = shaderInstanceGetUniformLocation(s_nat_prog.vertexShader, "eye");
    s_nat_u.eye3d     = shaderInstanceGetUniformLocation(s_nat_prog.vertexShader, "eye3d");
    s_nat_u.light_more = shaderInstanceGetUniformLocation(s_nat_prog.vertexShader, "light_more");
    {
        char line[224];
        snprintf(line, sizeof line,
                 "[tgfx3ds] native vshader: shbin=%uB loc mvp=%d uvx=%d tgv=%d lights=%d fogv=%d eye=%d "
                 "bools uv_quant=0x%02x texgen=0x%02x light=0x%02x fog=0x%02x shadew=0x%02x fogwinv=0x%02x "
                 "eye3d=0x%02x more=0x%02x",
                 (unsigned) tgfx_native_shbin_size,
                 s_nat_u.mvp, s_nat_u.uvx, s_nat_u.tgv, s_nat_u.lights, s_nat_u.fogv, s_nat_u.eye,
                 (unsigned) (s_nat_u.uv_quant & 0xff), (unsigned) (s_nat_u.texgen_en & 0xff),
                 (unsigned) (s_nat_u.light_en & 0xff), (unsigned) (s_nat_u.fog_en & 0xff),
                 (unsigned) (s_nat_u.shade_white & 0xff), (unsigned) (s_nat_u.fogwinv & 0xff),
                 (unsigned) (s_nat_u.eye3d & 0xff), (unsigned) (s_nat_u.light_more & 0xff));
        plat3dsBootLog(line);
    }
    if (s_nat_u.mvp < 0 || s_nat_u.uvx < 0 || s_nat_u.tgv < 0 || s_nat_u.lights < 0 || s_nat_u.fogv < 0
        || s_nat_u.eye < 0
        || !C3D_BOOL_LOC_OK(s_nat_u.uv_quant) || !C3D_BOOL_LOC_OK(s_nat_u.texgen_en)
        || !C3D_BOOL_LOC_OK(s_nat_u.light_en) || !C3D_BOOL_LOC_OK(s_nat_u.fog_en)
        || !C3D_BOOL_LOC_OK(s_nat_u.shade_white) || !C3D_BOOL_LOC_OK(s_nat_u.fogwinv)
        || !C3D_BOOL_LOC_OK(s_nat_u.eye3d) || !C3D_BOOL_LOC_OK(s_nat_u.light_more)) {
        /* A stale/mismatched .pica, or picasso renamed a uniform. Uploading a uniform to a -1
         * location is undefined, so refuse to arm the native path at all — 3DS-3's draw gates on
         * this flag, and until then Fast3D renders the world (spec §7 fail-safe). */
        plat3dsBootLog("[tgfx3ds] native vshader: uniform resolve FAILED - native draw disabled");
        return;
    }
    /* The shader's `fogwinv` and `shade_white` branches are measurement arms that never ship: both bools
     * are false for the program's lifetime (vault: turok/findings/gbi-free-3ds6-behind-camera-fog-rule-refuted
     * and 3ds6-the-shade-lane-is-not-the-ac-owner-and-the-default-arm-stays-byte-identical). */
    C3D_BoolUnifs[GPU_VERTEX_SHADER] &= (u16) ~(BIT(s_nat_u.fogwinv - 0x68)
                                                | BIT(s_nat_u.shade_white - 0x68));
    /* The vertex fetch layout the shader above declares (its ATTRIBUTE FORMATS block):
     *   v0 pos  s16 x3     v1 uv s16 x2     v2 cn  u8 x4
     * PICA does NOT normalise integer attributes (vault
     * `pica200-integer-vertex-attributes-are-not-normalised`), which is why the SHADER — not this
     * block — applies inv255 / inv127; the job here is only to fetch the raw integers. */
    AttrInfo_Init(&s_nat_ai);
    {
        /* ★ Log the RAW return of every loader. citro3d's AttrInfo_AddLoader reports an error as a
         * NEGATIVE value (a probe must be able to fail visibly, not by silence) — the first cut tested
         * `== 0` and so reported a false REJECTED (measured on device, iter 114). */
        int r0 = AttrInfo_AddLoader(&s_nat_ai, 0, GPU_SHORT, 3);
        int r1 = AttrInfo_AddLoader(&s_nat_ai, 1, GPU_SHORT, 2);
        int r2 = AttrInfo_AddLoader(&s_nat_ai, 2, GPU_UNSIGNED_BYTE, 4);
        char line[176];
        s_nat_ai_ok = (r0 >= 0 && r1 >= 0 && r2 >= 0);
        snprintf(line, sizeof line,
                 "[tgfx3ds] native attr layout: AddLoader s16x3=%d s16x2=%d u8x4=%d -> %s",
                 r0, r1, r2, s_nat_ai_ok ? "ok" : "REJECTED");
        plat3dsBootLog(line);
    }
    if (!s_nat_ai_ok) {
        plat3dsBootLog("[tgfx3ds] native attr layout REJECTED by citro3d - native draw disabled");
        return;
    }
    c3d_unif_blocks_init();
    s_nat_ready = 1;
    /* No constant upload ever writes the eye register, so it starts from a defined zero. */
    C3D_FVUnifSet(GPU_VERTEX_SHADER, s_nat_u.eye, 0.0f, 0.0f, 0.0f, 0.0f);
    plat3dsBootLog("[tgfx3ds] native vshader ready (3DS-1); attr layout s16x3/s16x2/u8x4 accepted (3DS-3)");
}

/* Readiness query: 3DS-3's draw must not submit geometry before the program exists. */
int tgfx_c3d_native_shader_ready(void) { return s_nat_ready; }

/* Defined with the 3DS-2 material code below; declared here because tgfx_init calls it. */
void tgfx_c3d_mat_selftest(void);
/* Defined with the 3DS-4 texture code below; declared here for the same reason. */
void tgfx_c3d_tex_selftest(void);
/* Defined with the 3DS-5(a) stereo code below; declared here for the same reason. */
void tgfx_c3d_stereo_selftest(void);
/* Defined with the 3DS-5(c) hardware-oracle code below; declared here for the same reason. */
void tgfx_c3d_hw_selftest(void);

/* ============================ lifecycle ============================ */

void tgfx_init(void) {
    if (s_inited) return;
    s_inited = 1;
    mat_identity(s_proj);
    mat_identity(s_mvstack[0]);
    s_mvdepth = 0;
    /* 3DS-1: parse the native PICA vertex program + resolve every uniform. This is the ONLY
     * 3DS-side consumer of the shader today (the draw lands with 3DS-3); it makes the seam
     * measurable — a shader that failed to assemble, or a renamed uniform, shows up as a boot
     * line here instead of as a silently-unlit frame three phases later. */
    c3d_native_shader_init();
    /* The self-tests are instruments: they run when `debug 1` or the dev key `selftest 1` is set, never on a
     * player's console. */
    if (g_cfg_debug || g_cfg_selftest) {
        /* 3DS-2: measure the TEV budget for every combine the game can produce (no GPU touched). */
        tgfx_c3d_mat_selftest();
        /* 3DS-4: prove the CPU half of the texture upload (tile bijection, pad replicate, channel order)
         * on the device at boot. The GPU half is a frame-locked capture — see the note
         * on tgfx_c3d_tex_selftest. */
        tgfx_c3d_tex_selftest();
        /* 3DS-5(a): the per-eye transform arithmetic (mono == the Fast3D transform, the shear is exactly
         * sz*c.z + sw*c.w, and the two eyes are exact mirrors of it). Pure CPU, so it runs in the emulator
         * even though the emulator can never arm the right eye (slider reads 0 there). */
        tgfx_c3d_stereo_selftest();
        /* 3DS-5(c): the two decisions in this file that REAL SILICON makes differently from the emulator
         * they are developed on — the zero-coverage discard and the write-frequency dedup. Both are
         * properties of the plan/apply path, so both are assertions here rather than beliefs. */
        tgfx_c3d_hw_selftest();
    }
}


/* T2 item 22: the reference tree had an INERT `tgfx_clear_depth_rect(int,int,int,int)` stub here
 * ("gfx_3ds owns the C3D frame — those hooks are intentionally inert on 3DS"). Turok 2 does not
 * treat it as inert: `tgfx_common.c` defines the real store (`s_dcr_pending`, staged by
 * `CEngineApp__ClearZBuffer`) and the replay hands the record's rect to `tgfx_clear_depth_apply`.
 * Keeping the stub here is a hard link error (`multiple definition of tgfx_clear_depth_rect`), so
 * it is deleted on import and the executor below takes the rect instead. */
/* S4 executor — the mid-frame z reset that puts the first-person weapon on top of the world.
 *
 * ★ P5 STEP 4 (iter 306): this is no longer a stub. PICA has no "clear depth only" primitive, so the
 * reference arm realizes Turok's z fill as a full-screen depth-far QUAD recorded into the command stream
 * (`gfx_dp_fill_rectangle`'s `color_image == z_buf` branch → `clear_framebuffer(false,true)` →
 * `gfx_citro3d_clear_framebuffer`), which is the CLAUDE.md §10 weapon-wall-clip mechanism. The HAL cannot
 * reach that from here (record/replay backend, static function), so `gfx_citro3d.cpp` exposes
 * `gfx_citro3d_native_depth_clear()` — one line, the same call — and this executes it.
 *
 * WHY HERE AND NOT AT BUILD TIME: `CEngineApp__ClearZBuffer` runs in the DL-BUILD phase, before
 * `gfx_run` has opened this frame. Recording then would place the quad before the frame exists. The
 * caller (`tengine.c`) therefore STAGES the op (`tgfx_native_stage_depth_clear`) and emits the marker
 * right there; `tgfx_common.c`'s replay calls this at that marker, i.e. from inside `gfx_run` — so the
 * quad is appended to `sCmds` exactly where the fill rect used to sit: after the world's native draws,
 * before the weapon's.
 *
 * The RECT the game passes is deliberately not used, exactly as on GL: the reference clears the WHOLE
 * depth buffer for this op (`gfx_citro3d_clear_framebuffer` records a full-target quad), and matching that
 * — rather than the smaller rect — is what keeps the two arms identical.
 * Inert unless `tgfx_frame_owned()` (i.e. `TUROK_GBI_DL == 0`); a GBI build's fill rect is the clear. */
extern void gfx_citro3d_native_depth_clear(void);   /* gfx_citro3d.cpp — records the depth-far quad */
/* T2 item 22 (plan §3.2.1a): the rect-carrying door. Declared here because this file is C and
 * gcc 15 makes an undeclared call a hard error. The vtable slot `clear_framebuffer(bool,bool)`
 * keeps its 2-arg signature (it is a `GfxRenderingAPI` member, called through the pointer from
 * `tgfx_frame.c`), so the rect arrives through THIS sibling, never by re-signing the slot. */
extern void gfx_citro3d_native_depth_clear_rect(int x0, int y0, int x1, int y1);
/* T2 item 22 (plan §3.2.1a): re-signed to match `turok_gfx.h:352` — the replay passes the RECORD's
 * rect (GAME pixels, inclusive corners) instead of nothing, and that rect now reaches the PICA
 * executor through the rect-carrying sibling rather than by re-signing the vtable slot.
 *
 * The rect is NOT converted here. `tgfx_clear_depth_apply` is the executor of a staged record and its
 * rect is in game space (gScreenWidth x gScreenHeight, 480x360 at runtime); the game->target
 * conversion is `turok_gfx_scissor_rect` (`tgfx_frame.c:146`, the oracle-matched per-edge
 * trunc(coord*ratio) rule documented at `:117-124`), and the executor that owns the PICA viewport
 * space is `gfx_citro3d_native_depth_clear_rect`, which applies it with the mandatory `+1`
 * (plan §3.2.1f: the record rect is INCLUSIVE, `turok_gfx_scissor_rect` subtracts). Doing the
 * conversion in both places would double-scale (plan §3.7 "NO further conversion" row).
 *
 * The full-target case still routes through the sibling: it calls the shared
 * `tgfx_depth_clear_full_target` predicate (`tgfx_common.c:3256`, the same one the
 * TUROK_SELFTEST=dcr self-test uses) and emits no scissor, which reproduces T1's behaviour and
 * today's hard-coded `C3D_SetViewport(0,0,TOP_W,TOP_H)` + `GPU_SCISSOR_DISABLE` exactly.
 * Inert unless `tgfx_frame_owned()`, as before. */
void tgfx_clear_depth_apply(int x0, int y0, int x1, int y1) {
    if (!s_inited) tgfx_init();
    if (!tgfx_frame_owned()) return;      /* Fast3D's fill rect is the clear */
    gfx_citro3d_native_depth_clear_rect(x0, y0, x1, y1);
}
/* T2 item 22 (plan §3.2.2, §3.7 policies 2-4) — the two spellings this backend needs and the reason
 * they are NOT interchangeable:
 *   c3d_clipall     a `w<=0||h<=0` scissor IS "clip everything" under T2's contract
 *                     (`turok_gfx.h:933-937`), so the degenerate rect is what a CLIP-ALL input must
 *                     become. Until todo-24 a zeroed 3DS record ALSO carried this value: the 3DS arm
 *                     of `turok_native_fill_state` zeroed `d->vp`/`d->sc` (see that function's note at
 *                     `tgfx_common.c:2000-2012`). That branch is gone and both arms now snapshot the
 *                     getters, so a record's `esc` is a real rect again — the §3.6 classification
 *                     sub-case still COUNTS the degenerate case rather than trusting it, because a
 *                     genuine CLIP-ALL input still legitimately reaches here as `w<=0||h<=0`.
 *   c3d_fulltarget_sc "no scissor" has no representation in a 4-int rect, so the producer spells it
 *                     as the whole panel: {0,0,400,240} → applyViewport →
 *                     C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 0, 240, 400), which clips nothing.
 *                     Using {0,0,0,0} here would clip EVERYTHING — the one place where copying the
 *                     viewport sentinel onto the scissor introduces a bug (plan §3.7 policy 3).
 * A viewport has the opposite asymmetry: {0,0,0,0} is applyViewport's own full-panel default
 * (`port/fast3d/gfx_citro3d.cpp:422-423`) and is the size-agnostic spelling this plan uses for a
 * full-target viewport. */
static const int c3d_clipall[4]       = { 0, 0,   0,   0   };
static const int c3d_fulltarget_sc[4] = { 0, 0, 400, 240 };
static const int c3d_fulltarget_vp[4] = { 0, 0,   0,   0   };   /* applyViewport's own default */

/* ★ T2 item 22 review condition 2 (plan §3.6) — the ONE place a record's `evp`/`esc` pair becomes what
 * the PICA executor is handed, written as a PURE function so the §3.6 classification assertions can be
 * made about the code that actually runs instead of about the three constants above.
 *   · every consumer routes through here: the world mesh (`tgfx_draw_mesh_mvp`), the dynamic submit
 *     (`c3d_dyn_submit`) and — through it — the 2-D band/screen fill (`c3d_2d_quad`, which passes the
 *     explicit `{0,0,0,0}` / `{0,0,400,240}` pair), so an assertion on these two is an assertion on all
 *     three paths;
 *   · both are pure: no statics, no GPU call, no allocation, no side effect, so they are assertable at
 *     init before any draw exists, exactly like the rest of the selftest;
 *   · they add no policy. `c3d_pick_scissor` IS the "NULL is banned" rule (§3.2.2) and
 *     `c3d_pick_viewport` IS the "an absent viewport is the full-target sentinel" rule (§3.7 policy 2);
 *     neither re-applies the `vpw <= 0` collapse, because `native_effective_clip` already did that at
 *     the computation boundary (`tgfx_common.c:2043-2046`).
 * What they still CANNOT assert is the GPU-side half of the classification — that `applyViewport`
 * (`port/fast3d/gfx_citro3d.cpp:414-454`) turns a degenerate rect into an empty
 * `GPU_SCISSOR_NORMAL` box rather than `GPU_SCISSOR_DISABLE`. That half needs a device and is a
 * todo-25 deliverable (see the §3.6 status note in docs/decisions.md). */
static const int *c3d_pick_scissor(const int esc[4])
{
    return esc ? esc : c3d_clipall;      /* never NULL — NULL would switch the scissor OFF (§3.2.2) */
}
static void c3d_pick_viewport(const int evp[4], int out[4])
{
    if (evp) { out[0] = evp[0]; out[1] = evp[1]; out[2] = evp[2]; out[3] = evp[3]; }
    else     { out[0] = 0; out[1] = 0; out[2] = 0; out[3] = 0; }  /* the full-target sentinel */
}

/* GBI-free S4: the game-fed backend clip rect. The native draw re-applies it at draw time, same as
 * tgfx_gl.c:2540-2542 — see the `natvp` note in tgfx_draw_mesh_mvp for why (it is the reference
 * implementation of this exact seam, one file over). */
static int s_vp[4];
static int s_sc[4];
void tgfx_set_viewport(int x, int y, int w, int h) { s_vp[0]=x; s_vp[1]=y; s_vp[2]=w; s_vp[3]=h; }
void tgfx_set_scissor(int x, int y, int w, int h) { s_sc[0]=x; s_sc[1]=y; s_sc[2]=w; s_sc[3]=h; }
/* T2 item 22 (plan §3.3), flipped by todo-24 — the read side of the SAME store-only globals the
 * setters above maintain. When item 22 added this pair the getters were GL-only
 * (`port/src/gl/03_frame_state.inc:187-188`), so `tgfx_common.c` still ZEROED the staged record's
 * vp/sc on the 3DS arm; item 22 deliberately shipped the pair WITHOUT flipping that branch
 * (compile-only item). todo-24 flipped it: both arms now snapshot through these two, the zeroed
 * clip-all record is gone, and the two arms mirror each other verbatim so they cannot drift. See the
 * note at `tgfx_common.c:2000-2012` and docs/decisions.md todo-24. */
void tgfx_get_viewport(int out[4]) { out[0]=s_vp[0]; out[1]=s_vp[1]; out[2]=s_vp[2]; out[3]=s_vp[3]; }
void tgfx_get_scissor (int out[4]) { out[0]=s_sc[0]; out[1]=s_sc[1]; out[2]=s_sc[2]; out[3]=s_sc[3]; }

/* S4: the frame clear, as a REAL clear op. `gfx_3ds` owns the C3D frame (C3D_FrameBegin/End +
 * the render target), so this cannot execute at build time; the intent is recorded by
 * CEngineApp__ClearBuffers and this function is the executor the frame owner will call once the
 * native path owns clear+present (tgfx_frame_owned()). It is deliberately NOT a full-screen
 * quad: on PICA a quad inherits the previous draw's alpha test / TEV / cull and silently renders
 * zero fragments in some scenes (vault
 * 30-architecture/patterns/quad-emulated-clear-inherits-the-raster-pipeline.md, PD §44.312).
 * C3D_Clear ignores raster state, which is why it is the right primitive here; per-band colour
 * fills need the scissor, exactly like the GL backend.
 * ★ P5 STEP 5 (iter 308) — the FULL-SCREEN half is now executed: when the native path owns the frame
 * and the recorded intent's band IS the whole screen (no letterbox), the clear colour is handed to
 * the frame owner's own `C3D_RenderTargetClear` via `gfx_citro3d_native_frame_clear_color` — the same
 * C3D_CLEAR_ALL op the backend already issues, with the fog colour instead of black. The scanline
 * band decomposition is still recorded for the FRAMELOG trace and for the letterbox case, which is
 * the one shape that has NO transport: `C3D_FrameBufClear` was MEASURED to be a `GX_MemoryFill` over
 * the framebuffer's backing memory (`framebuffer.o`, `C3D_FrameBufClear`), so it ignores the scissor
 * and cannot clear a band
 * (docs/gbi-free/findings/p5-the-c3d-depth-reset-has-its-executor-and-the-band-clear-cannot-be-a-
 * scissored-clear.md). A letterboxed frame therefore still clears black here — a KNOWN residual, not
 * a silent one: the FGBI arm draws the fog band, so the two arms differ only in cinematics under
 * `TUROK_GBI_DL=0`.
 * ★ P5 STEP 6 (iter 309) — the letterbox residual is CLOSED: the 2-3 bands are now drawn as opaque
 * screen-space quads through the dynamic transport (c3d_stage_frame_clear_bands, below), staged at
 * frame-open so they land before the world. The full-screen case keeps the C3D_RenderTargetClear path. */
static TGfxClearBand s_fcbands[4];
static int           s_fcbandn;
/* 5551 (GPACK_RGBA5551, the game's own packing) -> RGBA8 (what C3D_RenderTargetClear takes), the
 * SAME 5-bit -> 8-bit expansion the GL backend's band loop does (tgfx_gl.c:717-720), so the two
 * backends' fog washes are the same colour to the LSB. */
static uint32_t c3d_fill5551_to_rgba8(uint32_t f)
{
    uint32_t r5 = (f >> 11) & 0x1f, g5 = (f >> 6) & 0x1f, b5 = (f >> 1) & 0x1f;
    uint32_t r8 = (r5 * 255u + 15u) / 31u, g8 = (g5 * 255u + 15u) / 31u, b8 = (b5 * 255u + 15u) / 31u;
    return (r8 << 24) | (g8 << 16) | (b8 << 8) | 0xffu;
}
extern void gfx_citro3d_native_frame_clear_color(uint32_t rgba8);   /* gfx_citro3d.cpp — the door */
static void c3d_stage_frame_clear_bands(void);   /* defined with the 2-D transport below */
void tgfx_frame_clear_apply(int target_w, int target_h)
{
    TGfxFrameClear c;
    if (!s_inited) tgfx_init();
    s_fcbandn = 0;
    if (!tgfx_frame_clear_read(&c)) return;
    s_fcbandn = tgfx_frame_clear_bands(&c, s_fcbands, 4);
    (void)target_w; (void)target_h;
    if (!tgfx_frame_owned()) return;   /* gfx_3ds / Fast3D own the frame today */
    /* The full-screen case: one band, and it is the fog-colour band. Hand its colour to the frame
     * owner's own clear (`end_frame`'s C3D_RenderTargetClear) — a REAL clear, not a quad, so it
     * cannot inherit a previous draw's TEV/alpha-test/cull (vault
     * 30-architecture/patterns/quad-emulated-clear-inherits-the-raster-pipeline.md). The depth half
     * rides the same C3D_CLEAR_ALL, exactly as the reference arm's clear does. */
    if (s_fcbandn == 1 && s_fcbands[0].x0 == 0 && s_fcbands[0].y0 == 0 &&
        s_fcbands[0].x1 >= TGFX_SCREEN_WD && s_fcbands[0].y1 >= TGFX_SCREEN_HT) {
        gfx_citro3d_native_frame_clear_color(c3d_fill5551_to_rgba8(s_fcbands[0].fill5551));
    } else if (s_fcbandn > 0) {
        /* Letterbox (2-3 bands): `C3D_FrameBufClear` is a backing-memory fill and cannot clear a band,
         * so the bands are drawn as opaque screen-space quads through the dynamic transport (see
         * c3d_stage_frame_clear_bands). The frame owner still clears the whole target black, then the
         * quads paint each band over it in stream order (staged here, at frame-open, before the world). */
        c3d_stage_frame_clear_bands();
    }
}

/* ============================ transforms ============================ */
void tgfx_set_projection(const float m[16]) { memcpy(s_proj, m, sizeof s_proj); }
void tgfx_load_matrix(const float m[16]) { memcpy(s_mvstack[s_mvdepth], m, sizeof s_mvstack[0]); }
static void n64mtx_to_float(const void *mtx, float *out) {
    /* N64 `Mtx`: first 8 int32 words = integer portion, last 8 = fraction portion, two 16-bit
     * elements per word (high half = left element). Mirrors gfx_pc.cpp gfx_sp_matrix; see
     * tgfx_gl.c for the full note. out[i*4+j] == Fast3D matrix[i][j]. */
    const int32_t *addr = (const int32_t *)mtx;
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j += 2) {
            int32_t  int_part  = addr[i * 2 + j / 2];
            uint32_t frac_part = (uint32_t) addr[8 + i * 2 + j / 2];
            int32_t v0 = (int32_t)((uint32_t)(int_part & 0xffff0000) | (frac_part >> 16));
            int32_t v1 = (int32_t)(((uint32_t)int_part << 16) | (frac_part & 0xffff));
            out[i * 4 + j]     = (float) v0 / 65536.0f;
            out[i * 4 + j + 1] = (float) v1 / 65536.0f;
        }
    }
}
void tgfx_load_n64mtx(const void *mtx) { float f[16]; n64mtx_to_float(mtx, f); tgfx_load_matrix(f); }
void tgfx_set_projection_n64mtx(const void *mtx) { float f[16]; n64mtx_to_float(mtx, f); tgfx_set_projection(f); }

/* ============================ lighting / fog ============================ */
/* ==================== FOG (cross-cutting box): recorded + planned as a TEV stage ============
 *
 * Turok fogs per fragment from the RAW G_MOVEMEM values; the PC arm reproduces that in the fragment
 * shader from the same two numbers (tgfx_gl.c, from the PC-leg S4/S10 work). On PICA the equivalent
 * is an APPENDED TEV INTERPOLATE stage: out = lerp(PREVIOUS, fogColour, factor) — the mechanism the
 * Fast3D route here already uses for every fogged draw (the perVertexFog/perDrawFog split archived
 * at vault `10-projects/turok/claude-project-memory.md`, driven by the f24 FogLut banding failure
 * documented in the vault note
 * `10-projects/turok/findings/3ds-distance-fog-investigation-foglut-banding.md`). Two things
 * this backend must therefore know, and did not record before now:
 *
 *   o the COLOUR + fm/fo  (tgfx_set_fog)            -> the stage's constant register + the factor,
 *   o WHICH CHANNEL carries the factor              -> the weight operand of that stage.
 *
 * The factor has exactly one per-vertex channel on the PICA (GPU_PRIMARY_COLOR = the shade) and all
 * three texture units are spoken for on this game (unit 2 is the combiner literal source), so the
 * rule is the Fast3D route's, measured there, not a new decision:
 *   - the material's output ALPHA does not depend on the shade  -> weight = PRIMARY.a (per-vertex),
 *   - it does (foliage/decal `texel.a*shade.a`)                 -> weight = CONSTANT.a (per-DRAW),
 *     with the draw's factor in the fog constant's alpha and the combiner's own alpha left intact.
 * `s_fog_*` is recorded state, `c3d_plan_build(..., fog_mode)` is the decision, and the selftest
 * below prints what both modes cost in stages — that is the number the 6-stage ceiling is judged
 * against, and it is measured rather than assumed.
 */
static int     s_fog_valid;                 /* tgfx_set_fog has been called for this draw */
static uint8_t s_fog_rgba[4];               /* the G_FOG colour */
static int     s_fog_mul, s_fog_off;        /* RAW G_MOVEMEM fm/fo (int16, may be negative) */
static int     s_fog_geom, s_fog_draw;      /* the interpreter's two live fog bits */

void tgfx_set_fog(const uint8_t rgba[4], int16_t fm, int16_t fo)
{
    if (rgba) memcpy(s_fog_rgba, rgba, 4);
    s_fog_mul = fm; s_fog_off = fo;
    s_fog_valid = 1;
}
/* The interpreter's live G_FOG bit (see turok_gfx.h). The Citro3D backend still renders world draws
 * on the GBI path, so nothing is gated on it YET; it is recorded because the native draw (3DS-3)
 * must fog from the interpreter's decision, exactly like depth above. */
void tgfx_set_geom_fog(int on) { s_fog_geom = on ? 1 : 0; }
/* The interpreter's live blend-derived fog bit (see turok_gfx.h). Same reasoning: recorded for the
 * native draw, which must not fog a draw the interpreter decided is unfogged. */
void tgfx_set_draw_fog(int on) { s_fog_draw = on ? 1 : 0; }

/* ★ 3DS-3d — THE OTHER THREE PER-DRAW UNIFORM SOURCES. The PICA vertex shader (tgfx_native.v.pica)
 * computes lighting, the reflect-map axes and the fog factor itself; until this seam the C3D backend had
 * nowhere to put their inputs, so a native world draw ran with zeros (unlit, unfogged, texgen off). These
 * record exactly what the interpreter publishes and the GL arm consumes (tgfx_gl.c:869-930), in the SAME
 * units the PICA program's `lights[9]`/`tgv[2]` registers document:
 *   * light coeffs are stored RAW (the shader dots them against n/127, i.e. dot(n,coeff)/127, matching
 *     tgfx_gl.c's `dp3(nrm, u_lcoeff) / 127.0`);
 *   * colours + ambient stay 0..255 (the PICA program's `lights` block is documented in 0..255 units and
 *     the GL arm divides by 255 only because its shader works in 0..1);
 *   * the lookat axes are the interpreter's live transformed axes, already normalized by
 *     `calculate_normal_dir` (gfx_pc.cpp). */
static int   s_light_n;
static float s_lit_coeff[8][3];
static float s_lit_col[8][3];
static float s_lit_amb[3];
static float s_lookat[2][3];
static int   s_lookat_valid;

/* The factor, in the reference's own units: clamp(z/w * fm + fo, 0, 255) / 255. Same expression the
 * Fast3D path's per-vertex fog uses, kept here (not in the shader) so the per-DRAW path and the
 * selftest score the SAME function the per-vertex path bakes into the shade. */
static float c3d_fog_factor(float zw)
{
    float f = (float) s_fog_mul * zw + (float) s_fog_off;
    if (f < 0.0f) f = 0.0f;
    if (f > 255.0f) f = 255.0f;
    return f * (1.0f / 255.0f);
}
/* 3DS-2: the interpreter's live cycle-type decision (rgba.cycle_type == 2) is an INPUT to the TEV
 * plan — a 1-cycle combiner must not emit its (dead) cycle-1 row as a real TEV stage. Recorded, not
 * a no-op, so the plan built at tgfx_bind_material reflects the same cycle count Fast3D uses. */
static int s_cycle_2cyc;
/* ★ WHAT THE DRAW IS ACTUALLY DRAWN WITH — the backend's own published state. The GL backend
 * has the full set; the 3DS backend folds the fog into its own combiner path, so the state the
 * oracle compares there is the fog colour and the cycle type only. */
void tgfx_get_published_state(TGfxStateSnapshot *snap)
{
    if (!snap) return;
    snap->fog_rgba[0] = s_fog_rgba[0];
    snap->fog_rgba[1] = s_fog_rgba[1];
    snap->fog_rgba[2] = s_fog_rgba[2];
    snap->fog_rgba[3] = s_fog_rgba[3];
    snap->cycle_2cyc = s_cycle_2cyc;
}

void tgfx_set_cycle_2cyc(int on) { s_cycle_2cyc = on ? 1 : 0; }
/* The interpreter's live per-draw DEPTH state (see turok_gfx.h). Same reasoning as tgfx_set_geom_fog:
 * the native C3D draw must program depth from the interpreter's decision, not from the render-mode id. */
/* 3DS-2: recorded (not ignored) — these are the ONLY source of depth test/write/compare for the
 * native path (TGFX_MF_DEPTH_TEST/WRITE have no setter, see turok_gfx.h). The TEV plan carries them
 * through to C3D_DepthTest/C3D_DepthMap so the draw programs depth from the interpreter's decision
 * rather than from the render-mode id. `zmode`/`src_prim` select the polygon offset (DEC); the native
 * path has no depth-bias stage yet, so only the sign of the compare is consumed today. */
static int s_dp_test = 1, s_dp_write = 1, s_dp_cmp = 1;   /* default GEQUAL, as the Fast3D path seeds */
static int s_dp_srcprim = 0;
static TGfxZMode s_dp_zmode = TGFX_ZMODE_OPA;
void tgfx_set_depth_state(int test, int update, int compare, int src_prim, TGfxZMode zmode)
{
    s_dp_test = test ? 1 : 0;
    s_dp_write = update ? 1 : 0;
    s_dp_cmp = compare;
    s_dp_srcprim = src_prim ? 1 : 0;
    s_dp_zmode = zmode;
}

/* ============================ textures ============================
 *
 * 3DS-4: N64 texture -> PICA tile upload. Three properties drive this whole block, and each one
 * was measured elsewhere in this project before it was written down here:
 *
 *  ★ PICA stores textures TILED, not linear: 8x8 texel tiles, and inside a tile the 64 texels sit
 *    in MORTON order (the 16 4x4 sub-blocks in a 2x2 arrangement, each 2x2 within). The uploader
 *    must rearrange the texels; the sampler will not. The tile order is identical for every 32-bit
 *    format, which is what makes the OG-3DS 16-bit lomem tier a pure in-place repack later
 *    (CLAUDE.md §"CIA MEMORY MODE": "no re-swizzle needed").
 *  ★ A GPU_RGBA8 texel is ABGR IN MEMORY (byte order A,B,G,R), not RGBA. The source contract here
 *    (textload.c:333) is R,G,B,A, so every texel is reordered on the way in. Same conversion the
 *    Fast3D route's swizzleTexture does (port/fast3d/gfx_citro3d.cpp:920-962). The two helpers
 *    below are a deliberate COPY of that pair, not a link to it: that copy is C++ and static to a
 *    TU this path must not depend on once Fast3D is stripped for the 3DS release (P5).
 *  ★ C3D_TexInit needs POWER-OF-TWO dimensions, not merely multiples of 8: PICA's texture size
 *    register is log2, so a 16x24 upload is REJECTED (measured, iter 116 — the 8x8 self-test image
 *    uploaded and a 12x20 one silently did not, which is the whole reason the self-test exists).
 *    Turok's world textures are already POT (textload.c asserts `1 << shift`) but the HUD/2D set is
 *    not (32x42-style overlays, and the 1x1 white/shadow texels), so a size is rounded UP to the next
 *    power of two — with the edge row/column REPLICATED, not zero-filled, so a bilinear tap that
 *    reaches a pad texel filters the edge rather than bleeding to black — and the excess is absorbed
 *    by a uv scale (us/vs), never by resampling the image. Same `nextPOT` policy the Fast3D route
 *    applies before its own C3D_TexInit (port/fast3d/gfx_citro3d.cpp:964 + :1330).
 */
/* The tile layout itself lives in `port/include/tgfx_pica_tile.h` (plain C99, no platform dependency):
 * `c3d_next_pot`, `c3d_tile_order`, `c3d_rgba_to_abgr`, `c3d_tile_rgba8`, `c3d_untile_rgba8`. */
#include "tgfx_pica_tile.h"

/* Upload result: 1 = GPU image ready, 0 = transient failure (allocation/OOM;
 * a later create may retry), -1 = permanent rejection (format/dimensions this
 * backend can never upload; tgfx_tex_create tombstones it). */
static int c3d_tex_upload(C3dTex *t, const uint32_t *src)
{
    static int s_bad_fmt_logged;
    int pw, ph;
    if ((int) t->fmt != (int) TGFX_TF_RGBA32) {
        /* No caller produces these yet (textload.c decodes EVERY N64 format to RGBA8 before it
         * reaches the HAL, and onscrn.c's 16-bit path pre-combines to RGBA8 too), so the decode
         * for them is deliberately not written on speculation — an unexercised decoder is a bug
         * farm. Log ONCE with the format so a future caller is not silently texture-less. */
        if (s_bad_fmt_logged++ == 0) {
            char line[128];
            snprintf(line, sizeof line, "[tgfx3ds] tex: fmt %d has no PICA decode - no GPU image",
                     (int) t->fmt);
            plat3dsBootLog(line);
        }
        return -1;
    }
    pw = (int) c3d_next_pot((uint32_t) t->w); ph = (int) c3d_next_pot((uint32_t) t->h);
    /* PICA's maximum texture dimension is 1024 (log2 size field is 1..1024). A larger source would
     * need a real downscale, which no caller feeds today (textload caps at the cart's texture sets),
     * so refuse loudly instead of uploading a truncated image that samples garbage past 1024. */
    if (pw > 1024 || ph > 1024) {
        static int s_big_logged;
        if (s_big_logged++ == 0) {
            char line[128];
            snprintf(line, sizeof line, "[tgfx3ds] tex: %dx%d exceeds PICA's 1024 max - no GPU image", t->w, t->h);
            plat3dsBootLog(line);
        }
        return -1;
    }
    /* #29: no image without a guaranteed way to retire it; a refusal is the same transient OOM as TexInit. */
    if (!c3d_tex_retire_reserve() || !c3d_texpool_admit(&t->tex, pw, ph, GPU_RGBA8, (size_t) pw * ph * 4)) {
        /* OOM on the LINEAR heap. The reference for this failure mode is CLAUDE.md's texture-OOM
         * note (C3D_TexInit failing under FCRAM pressure is a real, observed 3DS state): leave the
         * handle GPU-less so the draw skips it (an N64 missing texture is a no-show, not garbage). */
        static int s_oom_logged;
        if (s_oom_logged++ == 0) plat3dsBootLog("[tgfx3ds] tex: C3D_TexInit FAILED (linear heap) - draw will skip");
        s_texpool_oom++;
        c3d_ret_shed();
        return 0;
    }
    c3d_tile_rgba8(src, (uint32_t *) t->tex.data, (uint32_t) t->w, (uint32_t) t->h,
                   (uint32_t) pw, (uint32_t) ph);
    /* ★ todo-24 GPU cache coherency (vault 10-projects/turok/findings/
     * 3ds-effect-visibility-hardware-cache-and-uv-clamp.md §2 + pattern
     * 30-architecture/patterns/pica200-out-of-range-uv-and-gpu-cache-coherency.md §3): the tile above
     * wrote RGBA8 into the LINEAR heap, which is cached write-back FCRAM. The ARM11 D-cache is NOT
     * coherent with PICA reads, so without a flush the sampler can read stale/zero cache lines — a
     * hardware-only "effect sampled as zero/black" that Mandarine/GL never model (they do not model the
     * ARM caches at all). C3D_TexFlush flushes exactly this texture's allocation
     * (C3D_TexCalcTotalSize(size, maxLevel); c3d_texpool_admit uses single-level C3D_TexInit, so
     * maxLevel==0 and the range is exactly pw*ph*4 — no overrun, no non-POT span). Uploads are
     * load-time, so the blocking GSP IPC is acceptable (PD flushes every CPU→linear write:
     * ../perfect_dark/port/src/pdgfx_c3d.cpp:1538-1544,2291-2292,7963). T1 shipped this same gap
     * (../turok tgfx_c3d.c:969, tile with no flush) and NO texture corruption was ever observed
     * there — the vault finding is explicit that T1's 0-px effect symptom was the out-of-range UV
     * clamp, a different hardware-only defect, and that the flush is required coherency practice in
     * its own right (pattern §3), not the fix for an observed T1 failure. Do not claim otherwise.
     * T2 could not inherit the flush from T1 HEAD 2588b7f7 anyway: T1's own flushes live on the
     * UNMERGED branch fix/3ds-effect-visuals (30bf1822 tex-flush / cc01e452 vbo-flush / ea325465
     * gate). Device effect NOT_TESTED until T25 (compile-and-archive item). */
    C3D_TexFlush(&t->tex);
    /* Sampler policy mirrors the GL arm's default (tgfx_gl.c): bilinear magnification and a
     * repeat wrap. ★ The per-draw G_TF_POINT bit (TGFX_MF_TEX_POINT) is a MATERIAL flag and the
     * sampler is a TEXTURE property, so the value stamped here is only the DEFAULT every draw
     * inherits — the per-draw half is asserted at the bind site (3DS-6 iter 181)
     * for the same reason the wrap pair is. It was measured inert at the HUD's
     * 2x magnification (iter 82); the lever exists because MINIFICATION is the regime where the two
     * filters differ by a whole high-pass octave (iter 180 hp ratio 0.611), and the vault's
     * `fast3d-cache-node-default-sampler-is-a-no-op-before-upload` is the hazard being avoided by
     * setting this AFTER C3D_TexInit (before the upload the param block does not exist). */
    C3D_TexSetFilter(&t->tex, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(&t->tex, GPU_REPEAT, GPU_REPEAT);
    t->pw = pw; t->ph = ph; t->mips = 0;
    t->us = (float) t->w / (float) pw;
    t->vs = (float) t->h / (float) ph;
    t->ok = 1;
    tgfx_resid_set_bytes(TGFX_RK_TEX, c3d_tex_slot(t), TGFX_HEAP_GPU,
                         c3d_texpool_price(pw, ph, 4));
    /* FCRAM census: the LINEAR heap is where every one of these lives, and the whole reason the
     * upload is gated on a consuming seam is that a level decodes hundreds of them. One line every
     * 128 uploads is enough to answer "what does arming a native texture seam cost" without
     * turning the boot log into a per-texture diary (which is itself the SD-per-line trap). */
    {
        static int s_nup, s_nlog;
        if ((++s_nup % 128) == 0 || s_nlog++ == 0) {
            char line[160];
            snprintf(line, sizeof line, "[tgfx3ds] tex: %d uploaded, last %dx%d -> %dx%d, linFreeKB=%u",
                     s_nup, t->w, t->h, pw, ph, (unsigned) (linearSpaceFree() / 1024));
            plat3dsBootLog(line);
        }
    }
    return 1;
}

/* 3DS-4 self-test: prove the CPU half of the upload on the device, at boot, in one boot.log line.
 * What it can and cannot say is the point:
 *   - it CAN say the tile permutation is a bijection (round-trip back to linear == source),
 *   - it CAN say the pad band is the replicated edge (not zeros, not uninitialised FCRAM),
 *   - it CAN say the channel order is the documented ABGR one (a known R,G,B,A texel must appear as
 *     the u32 0xRRGGBBAA-free form 0xAABBGGRR-mapped value checked below),
 *   - it CANNOT say whether PICA agrees. Only a rasterized sample can (a frame-locked capture). */
void tgfx_c3d_tex_selftest(void)
{
    uint32_t img8[64], imgodd[12 * 20], back[64];
    C3dTex   *t;
    int i, mism = 0, padok = 1;
    TGfxTex  h8, hodd;
    for (i = 0; i < 64; i++) img8[i] = (uint32_t) (i * 2654435761u);
    /* A known texel for the channel assertion: R=1 G=2 B=3 A=4 -> ABGR in memory -> 0x04030201 on
     * a little-endian host. If the upload dropped/rotated a channel this is the line that says so. */
    img8[0] = 0x04030201u;
    for (i = 0; i < 12 * 20; i++) imgodd[i] = (uint32_t) (0x80000000u + (unsigned) i);
    h8   = tgfx_tex_create(8, 8, TGFX_TF_RGBA32, img8, 0x7433530000000001ULL);
    hodd = tgfx_tex_create(12, 20, TGFX_TF_RGBA32, imgodd, 0x7433530000000002ULL);
    t = (h8 > 0 && (int) h8 <= s_ntex) ? &s_textures[(int) h8 - 1] : NULL;
    if (!t || !t->ok) {
        plat3dsBootLog("[tgfx3ds] texselftest: FAILED - no 8x8 GPU image (C3D_TexInit)");
    } else {
        c3d_untile_rgba8((const uint32_t *) t->tex.data, back, 8, 8);
        for (i = 0; i < 64; i++) {
            /* `back` is ABGR as stored, so undo that one conversion before comparing to the source. */
            if (c3d_rgba_to_abgr(back[i]) != img8[i]) mism++;
        }
        if (c3d_rgba_to_abgr(back[0]) != 0x04030201u) mism += 1000;  /* channel order, reported apart */
        {
            char line[176];
            snprintf(line, sizeof line,
                     "[tgfx3ds] texselftest: 8x8 tile roundtrip mism=%d ch0=%08x (expect 04030201)",
                     mism, (unsigned) c3d_rgba_to_abgr(back[0]));
            plat3dsBootLog(line);
        }
    }
    t = (hodd > 0 && (int) hodd <= s_ntex) ? &s_textures[(int) hodd - 1] : NULL;
    if (!t || !t->ok) {
        plat3dsBootLog("[tgfx3ds] texselftest: FAILED - no 12x20 GPU image");
    } else {
        /* Padded 12x20 -> 16x32 (POT). The pad band must be a COPY of the last real column/row. */
        {
            int pw = t->pw, ph = t->ph, lw = t->w, lh = t->h;
            uint32_t *lin = (uint32_t *) malloc((size_t) pw * (size_t) ph * sizeof(uint32_t));
            if (lin) {
                c3d_untile_rgba8((const uint32_t *) t->tex.data, lin, (uint32_t) pw, (uint32_t) ph);
                /* Pad columns lw..pw-1 must equal column lw-1 of the SAME clamped source row, and
                 * pad rows lh..ph-1 must equal row lh-1 of the same clamped column — i.e. exactly the
                 * edge replication c3d_tile_rgba8 performs. Compared in SOURCE orientation (undo the
                 * ABGR conversion first) so a channel-order bug cannot hide inside a pad check. */
                for (i = 0; i < ph && padok == 1; i++) {
                    int ry = i < lh ? i : lh - 1;
                    uint32_t ref = c3d_rgba_to_abgr(lin[(uint32_t) ry * pw + (lw - 1)]);
                    for (int k = lw; k < pw; k++)
                        if (c3d_rgba_to_abgr(lin[(uint32_t) i * pw + k]) != ref) { padok = 0; break; }
                }
                for (i = 0; i < pw && padok == 1; i++)
                    for (int k = lh; k < ph; k++)
                        if (c3d_rgba_to_abgr(lin[(uint32_t) k * pw + i])
                            != c3d_rgba_to_abgr(lin[(uint32_t) (lh - 1) * pw + i])) { padok = 0; break; }
                free(lin);
            } else padok = -1;
        }
        {
            char line[176];
            snprintf(line, sizeof line,
                     "[tgfx3ds] texselftest: 12x20 -> %dx%d pad-replicate %s", t->pw, t->ph,
                     padok == 1 ? "ok" : (padok == 0 ? "BROKEN" : "skipped(malloc)"));
            plat3dsBootLog(line);
        }
    }
    if (h8)   tgfx_tex_release(h8);
    if (hodd) tgfx_tex_release(hodd);
}

/* Recent transient upload failures, throttled by render frame. A texture that
 * just failed TexInit under heap pressure should not be re-uploaded on every
 * texture-change event during the same pressure window; 60 frames (~2 s at
 * the 30 Hz tick) is long enough for the owner flush/load to change the heap
 * state, short enough that recovery is prompt. Permanent rejections do not
 * use this table - they tombstone their slot (perm_fail below). */
static struct { uint64_t hash; int frame; } s_tex_retry[16];
static unsigned s_tex_retry_i;

/* Nonzero while `hash` failed a transient upload within the last 60 render frames. */
int tgfx_tex_retry_throttled(uint64_t hash) {
    int rf = turokGfxRenderFrame(), ri;
    if (rf < 0 || hash == 0) return 0;
    for (ri = 0; ri < 16; ri++)
        if (s_tex_retry[ri].hash == hash && rf - s_tex_retry[ri].frame < 60) return 1;
    return 0;
}
static void c3d_tex_retry_note(uint64_t hash) {
    int rf = turokGfxRenderFrame();
    if (rf >= 0 && hash != 0) {
        s_tex_retry[s_tex_retry_i % 16].hash = hash;
        s_tex_retry[s_tex_retry_i % 16].frame = rf;
        s_tex_retry_i++;
    }
}

TGfxTex tgfx_tex_create(int w, int h, TGfxTexFmt fmt, const void *texels, uint64_t content_hash) {
    const int evictable = g_tgfx_tex_evictable;
    g_tgfx_tex_evictable = 0;
    if (!s_inited) tgfx_init();
    TGfxTex h2 = tgfx_tex_lookup(content_hash);
    if (h2 != TGFX_NULL) {
        C3dTex *et = &s_textures[(int) h2 - 1];
        if (!evictable)   /* a caller that keeps the handle pins the image */
            tgfx_resid_set_class(TGFX_RK_TEX, (int) h2 - 1, TGFX_RC_PINNED);
#ifdef C3D_TEXPOOL_PROOF
        c3d_texpool_stress_touch(et);
#endif
        tgfx_resid_use(TGFX_RK_TEX, (int) h2 - 1, C3D_TEXPOOL_NEXT);
        if (et->perm_fail) return TGFX_NULL;   /* permanent rejection: never re-attempt */
        if (!et->ok && texels && w > 0 && h > 0) {
            /* Hydrate a slot left GPU-less (a transient upload failure). Upload
             * into the EXISTING slot: handles already naming it stay valid,
             * unlike a rollback/recreate cycle. */
            int up;
            if (tgfx_tex_retry_throttled(content_hash)) return TGFX_NULL;   /* failed within the last 60 frames */
            up = c3d_tex_upload(et, (const uint32_t *) texels);
            if (up < 0) { et->perm_fail = 1; return TGFX_NULL; }
            if (up == 0) { c3d_tex_retry_note(content_hash); return TGFX_NULL; }   /* transient: retried after the window */
        }
        if (tgfx_owner_adopt(TGFX_RES_TEX, (uint32_t) h2))
            s_textures[(int)h2 - 1].refs++;
        return h2;
    }
    if (!texels) return TGFX_NULL;   /* NULL texels = "name an existing hash only": a miss creates nothing (turok_gfx.h, as GL) */
    if (tgfx_tex_retry_throttled(content_hash)) return TGFX_NULL;   /* transient failure inside the throttle window */
    {
        int id = -1;
        for (int i = 0; i < s_ntex; i++) if (!s_textures[i].used) { id = i; break; }
        if (id < 0) {
            if (s_ntex == s_captex) {
                int nc = s_captex ? s_captex * 2 : 128;
                C3dTex *nt;
                if (!tgfx_resid_reserve(TGFX_RK_TEX, nc)) { s_reg_fail++; return TGFX_NULL; }
                nt = (C3dTex *)realloc(s_textures, nc * sizeof(C3dTex));
                if (!nt) { s_reg_fail++; return TGFX_NULL; }
                s_textures = nt; s_captex = nc;
            }
            id = s_ntex++;
        }
        {
            C3dTex *t = &s_textures[id];
            memset(t, 0, sizeof *t);
            t->w = w; t->h = h; t->fmt = (int)fmt;
            t->hash = content_hash; t->used = 1; t->refs = 1;
            tgfx_resid_track(TGFX_RK_TEX, id, evictable ? TGFX_RC_EVICTABLE : TGFX_RC_PINNED);
            tgfx_resid_use(TGFX_RK_TEX, id, C3D_TEXPOOL_NEXT);
            /* 3DS-4: decode -> tile -> C3D_TexInit (see c3d_tex_upload above). */
            if (texels && w > 0 && h > 0) {
                int up = c3d_tex_upload(t, (const uint32_t *) texels);
                if (up < 0) {
                    /* Permanent rejection (format/dimensions): tombstone the slot.
                     * The handle stays published so materials name it, tgfx_tex_alive
                     * stays false, the apply path skips its draws explicitly, and the
                     * lookup above returns TGFX_NULL without ever re-attempting. */
                    t->perm_fail = 1;
                } else if (up == 0) {
                    /* Transient failure (TexInit under heap pressure): roll the slot
                     * back as before, and throttle re-upload of this content for 60
                     * render frames so a sustained-OOM window does not pay a TexInit
                     * attempt on every texture-change event. */
                    static int s_oomlog; static unsigned s_tex_oom;
                    s_tex_oom++;
                    c3d_tex_retry_note(content_hash);
                    if (s_oomlog++ < 4) {
                        char lb[128];
                        snprintf(lb, sizeof lb, "[tgfx3ds] tex create rolled back (no GPU image, oom #%u)", s_tex_oom);
                        plat3dsBootLog(lb);
                    }
                    tgfx_resid_untrack(TGFX_RK_TEX, id);
                    memset(t, 0, sizeof *t);
                    return TGFX_NULL;
                }
            }
        }
        if (!tgfx_hidx_insert(&s_texidx, id, content_hash)) s_texidx_bad = 1;   /* TEXLOOKUP-O1 */
        tgfx_owner_adopt(TGFX_RES_TEX, (uint32_t)(id + 1));
        return (TGfxTex)(id + 1);
    }
}
/* 3DS-4: the GPU texture behind a HAL handle, for the RECORD/REPLAY queue. Returned as `void *`
 * because this file is C and gfx_citro3d.cpp is C++ (the extern is `const void *` there); the
 * object is a C3D_Tex and only that TU dereferences it. Returns 0 when the handle has no GPU image
 * yet, so the caller can queue an UNTEXTURED cmd instead of binding a texture that does not exist.
 * `us`/`vs` are the padded-dimension uv scale the vertex stage must apply. */
int tgfx_c3d_tex_gpu(TGfxTex h, const void **tex, float *us, float *vs)
{
    int i = (int) h - 1;
    if (tex) *tex = NULL;
    if (i < 0 || i >= s_ntex || !s_textures[i].used || !s_textures[i].ok) return 0;
    if (tex) *tex = &s_textures[i].tex;
    if (us) *us = s_textures[i].us;
    if (vs) *vs = s_textures[i].vs;
    return 1;
}
/* Linear scan; used only after a failed index insert latched s_texidx_bad. */
static TGfxTex tex_lookup_scan_fallback(uint64_t content_hash) {
    for (int i = 0; i < s_ntex; i++)
        if (s_textures[i].used && s_textures[i].hash == content_hash) return (TGfxTex)(i + 1);
    return TGFX_NULL;
}
TGfxTex tgfx_tex_lookup(uint64_t content_hash) {
    static unsigned s_steps;
    TGfxTex r = TGFX_NULL;
    int i;
    if (content_hash == 0) return TGFX_NULL;
    if (s_texidx_bad) {
        r = tex_lookup_scan_fallback(content_hash);
    } else {
        i = tgfx_hidx_find(&s_texidx, content_hash, &s_steps);
        if (i >= 0 && i < s_ntex && s_textures[i].used && s_textures[i].hash == content_hash)
            r = (TGfxTex)(i + 1);
    }
    return r;
}
/* A true answer is a use: the texture loader asks this, then draws with the handle without a create. */
int tgfx_tex_alive(TGfxTex h) {
    int i = (int) h - 1;
    if (i < 0 || i >= s_ntex || !s_textures[i].used) return 0;
#ifdef C3D_TEXPOOL_PROOF
    c3d_texpool_stress_touch(&s_textures[i]);
#endif
    if (!s_textures[i].ok) return 0;
    tgfx_resid_use(TGFX_RK_TEX, i, C3D_TEXPOOL_NEXT);
    return 1;
}
uint64_t tgfx_tex_hash(TGfxTex t) {
    int i = (int) t - 1;
    return (i >= 0 && i < s_ntex && s_textures[i].used) ? s_textures[i].hash : 0;
}
uint64_t tgfx_mesh_hash(TGfxMesh m) {
    int i = (int) m - 1;
    return (i >= 0 && i < s_nmesh && s_meshes[i].used) ? s_meshes[i].hash : 0;
}
void tgfx_tex_release(TGfxTex t) {
    int i = (int)t - 1;
    if (i < 0 || i >= s_ntex || !s_textures[i].used) return;
    /* PD-revision 4: refcounted (content-hash dedup shares one object between blocks). */
    if (--s_textures[i].refs > 0) return;
    /* 3DS-4: citro3d owns the tiled allocation — C3D_TexDelete is the ONLY release path. */
    if (s_textures[i].ok) { c3d_tex_free_image(&s_textures[i]); s_textures[i].ok = 0; }
    tgfx_resid_untrack(TGFX_RK_TEX, i);
    tgfx_hidx_remove(&s_texidx, i);   /* TEXLOOKUP-O1: unlink before the slot stops being used */
    s_textures[i].used = 0; s_textures[i].hash = 0; s_textures[i].refs = 0;
}

/* ============================ meshes ============================ */
TGfxMesh tgfx_mesh_create(const TGfxVtxN64 *v, int nv, const uint16_t *idx, int ni, uint64_t content_hash) {
    if (!s_inited) tgfx_init();
    TGfxMesh h = tgfx_mesh_lookup(content_hash);
    if (h != TGFX_NULL) {
        if (tgfx_owner_adopt(TGFX_RES_MESH, (uint32_t) h))
            s_meshes[(int)h - 1].refs++;
        return h;
    }
    {
        /* PD-revision 4: reuse a freed slot so an evict/reload cycle cannot grow this table
         * without bound (the cart cache relocates blocks by design). */
        int id = -1;
        for (int i = 0; i < s_nmesh; i++) if (!s_meshes[i].used) { id = i; break; }
        if (id < 0) {
            if (s_nmesh == s_capmesh) {
                int nc = s_capmesh ? s_capmesh * 2 : 256;
                C3dMesh *nm;
                if (!tgfx_resid_reserve(TGFX_RK_MESH, nc) || !tgfx_resid_reserve(TGFX_RK_SPAN, nc)) {
                    s_reg_fail++; return TGFX_NULL;
                }
                nm = (C3dMesh *)realloc(s_meshes, nc * sizeof(C3dMesh));
                if (!nm) { s_reg_fail++; return TGFX_NULL; }
                s_meshes = nm; s_capmesh = nc;
            }
            id = s_nmesh++;
        }
        {
            C3dMesh *m = &s_meshes[id];
            memset(m, 0, sizeof *m);
            /* Store a linearAlloc (GPU-visible) copy, keyed by content hash. The C3D_BufInfo +
             * retained draw land with S1's 3DS verification. */
            if (nv > 0 && v) {
                m->verts = (TGfxVtxN64 *)linearAlloc((size_t)nv * sizeof(TGfxVtxN64));
                if (m->verts) memcpy(m->verts, v, (size_t)nv * sizeof(TGfxVtxN64));
                m->nv = nv;
            }
            if (ni > 0 && idx) {
                m->idx = (uint16_t *)linearAlloc((size_t)ni * sizeof(uint16_t));
                if (m->idx) memcpy(m->idx, idx, (size_t)ni * sizeof(uint16_t));
                m->ni = ni;
            }
            /* Transactional: a failed vertex or index allocation must not publish a
             * half-built mesh - nv was already recorded above, and the AABB build
             * below reads verts[i] unconditionally, so a NULL verts with nv > 0 was
             * a null dereference and a live-but-incomplete mesh. Roll the slot back
             * and report no mesh; staging then skips the draw as it does for a
             * missing handle, and a later create can retry. */
            if ((nv > 0 && v && !m->verts) || (ni > 0 && idx && !m->idx)) {
                static int s_moomlog;
                if (m->verts) linearFree(m->verts);
                if (m->idx) linearFree(m->idx);
                memset(m, 0, sizeof *m);
                if (s_moomlog++ < 4) plat3dsBootLog("[tgfx3ds] mesh create rolled back (linear alloc failed)");
                return TGFX_NULL;
            }
            /* 3DS-3: the retained BufInfo (see the C3dMesh field note). Built here, once. */
            if (m->verts) {
                int b0, b1, b2;
                BufInfo_Init(&m->bi);
                b0 = BufInfo_Add(&m->bi, (const void *)((const char *)m->verts + 0),
                                 (ptrdiff_t)sizeof(TGfxVtxN64), 1, 0);
                b1 = BufInfo_Add(&m->bi, (const void *)((const char *)m->verts + 8),
                                 (ptrdiff_t)sizeof(TGfxVtxN64), 1, 1);
                b2 = BufInfo_Add(&m->bi, (const void *)((const char *)m->verts + 12),
                                 (ptrdiff_t)sizeof(TGfxVtxN64), 1, 2);
                m->bi_ok = (b0 >= 0 && b1 >= 0 && b2 >= 0);
                if (!m->bi_ok) {
                    char line[128];
                    snprintf(line, sizeof line,
                             "[tgfx3ds] mesh BufInfo REJECTED (pos=%d uv=%d cn=%d)", b0, b1, b2);
                    plat3dsBootLog(line);
                }
            }
            m->hash = content_hash;
            m->used = 1;
            m->refs = 1;
            tgfx_resid_track(TGFX_RK_MESH, id, TGFX_RC_PINNED);   /* the only copy: lives with its owners */
            tgfx_resid_set_bytes(TGFX_RK_MESH, id, TGFX_HEAP_GPU,
                                 (uint32_t) ((size_t) m->nv * sizeof(TGfxVtxN64) + (size_t) m->ni * sizeof(uint16_t)));
            /* PD-revision 3: object-space AABB (bounds the whole vertex array; see tgfx_gl.c). */
            { float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
              for (int i = 0; i < m->nv; i++) {
                  const float p[3] = { (float)m->verts[i].x, (float)m->verts[i].y, (float)m->verts[i].z };
                  for (int k = 0; k < 3; k++) { if (p[k] < mn[k]) mn[k] = p[k]; if (p[k] > mx[k]) mx[k] = p[k]; }
              }
              for (int k = 0; k < 3; k++) { m->mn[k] = mn[k]; m->mx[k] = mx[k]; } }
        }
        /* ★ 3DS-0 DEVICE INSTRUMENT — prove the S1 seam EXECUTES on ARM and measure what its
         * retained table costs the LINEAR heap (where PICA textures live; the tightest FCRAM slice
         * on an Old 3DS, so this number is the budget 3DS-3's draw and 3DS-5's linear-memory rule
         * are judged against). Free unless `debug 1`. With `native s1` on device the world still
         * renders through Fast3D (the native draw is 3DS-1..3), so this table is the ONLY
         * observable of the gate — and it is exactly the table the C3D draw will consume, so
         * "did the seam arm on hardware?" becomes a measurement instead of an assumption. */
        {   extern int g_cfg_debug; extern void plat3dsBootLog(const char *);
            static unsigned s_creates, s_kb; static int s_logged;
            const unsigned b = (unsigned)((size_t)nv * sizeof(TGfxVtxN64) + (size_t)ni * sizeof(uint16_t));
            s_creates++; s_kb += (b + 1023u) / 1024u;
            if (!s_logged && g_cfg_debug) {
                char line[128];
                s_logged = 1;
                snprintf(line, sizeof line,
                         "[tgfx3ds] seam live: mesh #1 nv=%d ni=%d linear=%uKB total=%uKB",
                         nv, ni, (b + 1023u) / 1024u, s_kb);
                plat3dsBootLog(line);
                (void)s_creates;
            }
        }
        tgfx_owner_adopt(TGFX_RES_MESH, (uint32_t)(id + 1));
        return (TGfxMesh)(id + 1);
    }
}
TGfxMesh tgfx_mesh_lookup(uint64_t content_hash) {
    if (content_hash == 0) return TGFX_NULL;
    for (int i = 0; i < s_nmesh; i++)
        if (s_meshes[i].used && s_meshes[i].hash == content_hash) return (TGfxMesh)(i + 1);
    return TGFX_NULL;
}
/* T2 item 22 (plan §3.2 G3, §3.4 row "item 22 must define") — the HAL format query. This is the
 * only HAL entry point the imported set REFERENCES without defining: `tgfx_common.c:218` calls it
 * unconditionally in the near-clip census, so the archive would carry an unresolved symbol without
 * it. Contract (`turok_gfx.h:563-566`): 0 = TGfxVtxN64 (s16), 1 = retained float, -1 = dead.
 * The C3D backend must query it at record-build time rather than assume the s16 layout
 * (lift/turok-hal.md C-06) — which is what `tgfx_draw_mesh_mvp` now does. */
int tgfx_mesh_format(TGfxMesh m) {
    int i = (int)m - 1;
    if (!s_inited || i < 0 || i >= s_nmesh || !s_meshes[i].used) return -1;
    return (int) s_meshes[i].fmt;
}
/* Morph destination sections (CGeometry__Morph) rewrite the live Vtx array each frame. The retained
 * `verts` copy is exactly what the current draw expands per vertex, so an in-place memcpy is the
 * whole upload; refresh the object-space AABB too. (The retained BufInfo is built once and is not
 * the draw's source today — see the struct comment for the flush a revived BufInfo path would need.) */
void tgfx_mesh_update_verts(TGfxMesh m, const TGfxVtxN64 *v, int nv) {
    int i = (int)m - 1;
    if (!s_inited || i < 0 || i >= s_nmesh || !s_meshes[i].used) return;
    if (!v || nv <= 0 || nv != s_meshes[i].nv || !s_meshes[i].verts) return;
    memcpy(s_meshes[i].verts, v, (size_t)nv * sizeof(TGfxVtxN64));
    s_meshes[i].noretain = 1;   /* rewritten in place: never resident in the linear heap */
    c3d_exp_drop(&s_meshes[i]); /* source verts changed: cached expansion is stale */
    { float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
      for (int j = 0; j < nv; j++) {
          const float p[3] = { (float)v[j].x, (float)v[j].y, (float)v[j].z };
          for (int k = 0; k < 3; k++) { if (p[k] < mn[k]) mn[k] = p[k]; if (p[k] > mx[k]) mx[k] = p[k]; }
      }
      for (int k = 0; k < 3; k++) { s_meshes[i].mn[k] = mn[k]; s_meshes[i].mx[k] = mx[k]; } }
}
void tgfx_mesh_release(TGfxMesh m) {
    int i = (int)m - 1;
    if (i < 0 || i >= s_nmesh || !s_meshes[i].used) return;
    if (--s_meshes[i].refs > 0) return;
    if (s_meshes[i].verts) linearFree(s_meshes[i].verts);
    if (s_meshes[i].idx) linearFree(s_meshes[i].idx);
    c3d_exp_drop(&s_meshes[i]);
    tgfx_resid_untrack(TGFX_RK_MESH, i);
    s_meshes[i].verts = NULL; s_meshes[i].idx = NULL; s_meshes[i].exp = NULL;
    s_meshes[i].used = 0; s_meshes[i].hash = 0; s_meshes[i].refs = 0;
}

/* PD-revision 4 leak probe (TUROK_NATIVE_RESLOG=1): live handle counts. */
void tgfx_resource_stats(int *mesh_live, int *tex_live) {
    int m = 0, t = 0, i;
    for (i = 0; i < s_nmesh; i++) if (s_meshes[i].used) m++;
    for (i = 0; i < s_ntex; i++)  if (s_textures[i].used) t++;
    if (mesh_live) *mesh_live = m;
    if (tex_live)  *tex_live = t;
}

/* PD-revision 3: classify a mesh against the eye plane (see turok_gfx.h). Lives here because the
 * bounds are per-mesh backend state; the clipper itself is shared (tgfx_common.c). */
int tgfx_mesh_near_state(TGfxMesh m, const float *mp) {
    int i = (int)m - 1, nIn = 0, nBehind = 0;
    if (mp == NULL || i < 0 || i >= s_nmesh || !s_meshes[i].used) return TGFX_NEAR_IN;
    for (int c = 0; c < 8; c++) {
        const float p[3] = { (c & 1) ? s_meshes[i].mx[0] : s_meshes[i].mn[0],
                             (c & 2) ? s_meshes[i].mx[1] : s_meshes[i].mn[1],
                             (c & 4) ? s_meshes[i].mx[2] : s_meshes[i].mn[2] };
        const float z = p[0]*mp[2] + p[1]*mp[6] + p[2]*mp[10] + mp[14];
        const float w = p[0]*mp[3] + p[1]*mp[7] + p[2]*mp[11] + mp[15];
        if (z + w * (1.0f + TGFX_NEAR_GB) >= 0.0f) nIn++;
        else if (w < TGFX_EYE_W) nBehind++;
    }
    if (nIn == 8) return TGFX_NEAR_IN;
    if (nBehind == 8) return TGFX_NEAR_BEHIND;   /* the eye plane: between eye and near is still drawn */
    return TGFX_NEAR_STRADDLE;
}

/* Hands back the mesh's object-space AABB by reference: two pointer stores instead of two 12-byte
 * copies, which is what the frustum cull pays per staged draw (246 calls a frame —
 * docs/perf/PMU_COUNTERS_2026-12.md). Returns the vertex count; 0 = no such mesh / no vertices. */
int tgfx_mesh_bounds(TGfxMesh m, const float **pmn, const float **pmx) {
    int i = (int)m - 1;
    if (i < 0 || i >= s_nmesh || !s_meshes[i].used || s_meshes[i].nv <= 0) return 0;
    *pmn = s_meshes[i].mn;
    *pmx = s_meshes[i].mx;
    return s_meshes[i].nv;
}

/* ==================== 3DS-2: material key -> TEV / blend / depth ====================
 *
 * The combiner fidelity earned on the PC leg (11/11 scenes, bad_pct 0.0000 %) is expressed in
 * `g_turok_cc_selectors[combine][16]` — the game's OWN G_CCMUX_[x] / G_ACMUX_[x] ids for both cycles —
 * and on PC it is evaluated by a GL fragment shader (tgfx_gl.c). On PICA there is no shader for it:
 * the combiner IS the six fixed-function TEV stages. This block is that translation, and it is
 * STRUCTURALLY the same one the Fast3D route already uses (port/fast3d/gfx_citro3d.cpp:683
 * `buildTevChain` — one N64 cycle per TEV stage, chained through GPU_PREVIOUS), so the two 3DS
 * arms are comparable and a divergence is a bug in one of them, not a design difference.
 *
 * ★ Two things are PLANNED rather than applied directly, because both are measurable without a GPU:
 * (a) the stage chain, so `c3d_mat_selftest()` can walk every TGfxCombine and report how many fit
 *     the 6 PICA stages and how many need the white-texture literal or collide on the single
 *     per-stage constant register; (b) blend/depth/cull/alpha-test, mirrored 1:1 from the GL
 *     backend's ground-truth `apply_render_state` (tgfx_gl.c:1228). The draw (3DS-3) then only
 *     has to call `c3d_mat_apply` and submit vertices.
 *
 * ★ PICA has ONE constant register PER STAGE (per pipe pair). Turok's combiners routinely name TWO
 * per-draw constants in one cycle — `(PRIM-ENV)*TEXEL0+ENV` is G_CC_ROB_SELFILLUM_PSEUDO, used by
 * half the world. That is inexpressible in one stage on PICA. The plan records the collision
 * (`const_collide`) instead of silently dropping one, and first-wins (the Fast3D route's own rule,
 * gfx_citro3d.cpp:621 `recConst`). `c3d_mat_selftest` counts them so the size of the problem is a
 * number, not a guess — the same discipline as the S1 texture-LOD finding. */

/* PICA source operand classification for a raw N64 combiner selector.
 * ★ 3DS-3d adds C3D_S_FOG: the constant of the APPENDED fog stage is neither PRIM nor ENV — it is the
 * G_FOG colour (a different register entirely; `tgfx_set_fog`), and for the per-draw path its alpha is
 * that draw's averaged factor. It cannot be folded from the TGfxMaterial, which is why it needs its own
 * rank rather than reusing C3D_S_CENV (the pre-3DS-3d placeholder: a fogged draw then mixed toward the
 * ENVIRONMENT colour, i.e. toward whatever tint that section used). */
enum { C3D_S_UNSUP = 0, C3D_S_TEX0, C3D_S_TEX1, C3D_S_PRIMARY, C3D_S_PREV,
       C3D_S_CPRIM, C3D_S_CENV, C3D_S_CLIT, C3D_S_CZERO, C3D_S_FOG };

/* Raw G_CCMUX_[x] (rgb plane) -> classification. Case ORDER matters: G_CCMUX_1 == G_CCMUX_CENTER == 6
 * and G_CCMUX_0 == 31, exactly as gfx_pc.cpp's `switch (c[i][0][j])` resolves them (that switch is
 * what the Fast3D route feeds its TEV builder), so the literal wins over the texgen centre — Turok
 * never uses centre/scale in a combiner. */
static int c3d_cls_rgb(unsigned a)
{
    switch (a) {
        case G_CCMUX_COMBINED:      return C3D_S_PREV;
        case G_CCMUX_1:             return C3D_S_CLIT;      /* 6: literal 1 (see above) */
        case G_CCMUX_TEXEL0:        return C3D_S_TEX0;
        case G_CCMUX_TEXEL1:        return C3D_S_TEX1;
        case G_CCMUX_PRIMITIVE:     return C3D_S_CPRIM;
        case G_CCMUX_SHADE:         return C3D_S_PRIMARY;   /* the one per-vertex interpolant */
        case G_CCMUX_ENVIRONMENT:   return C3D_S_CENV;
        case G_CCMUX_TEXEL0_ALPHA:  return C3D_S_TEX0;      /* alpha-as-colour: op SRC_ALPHA */
        case G_CCMUX_TEXEL1_ALPHA:  return C3D_S_TEX1;
        case G_CCMUX_PRIMITIVE_ALPHA: return C3D_S_CPRIM;
        case G_CCMUX_SHADE_ALPHA:   return C3D_S_PRIMARY;
        case G_CCMUX_ENV_ALPHA:     return C3D_S_CENV;
        case G_CCMUX_0:             return C3D_S_CZERO;
        default:                    return C3D_S_UNSUP;     /* NOISE/K4/K5/LOD_FRACTION/PRIM_LOD */
    }
}
/* Raw G_ACMUX_[x] (alpha plane). G_ACMUX_COMBINED == G_ACMUX_LOD_FRACTION == 0 and
 * G_ACMUX_1 == G_ACMUX_PRIM_LOD_FRAC == 6; the COMBINED reading is the one Turok uses (same
 * positional disambiguation gfx_pc.cpp applies). */
static int c3d_cls_a(unsigned a)
{
    switch (a) {
        case G_ACMUX_COMBINED:      return C3D_S_PREV;
        case G_ACMUX_TEXEL0:        return C3D_S_TEX0;
        case G_ACMUX_TEXEL1:        return C3D_S_TEX1;
        case G_ACMUX_PRIMITIVE:     return C3D_S_CPRIM;
        case G_ACMUX_SHADE:         return C3D_S_PRIMARY;
        case G_ACMUX_ENVIRONMENT:   return C3D_S_CENV;
        case G_ACMUX_1:             return C3D_S_CLIT;
        case G_ACMUX_0:             return C3D_S_CZERO;
        default:                    return C3D_S_UNSUP;
    }
}

typedef struct {
    int rgb_func, a_func;            /* GPU_REPLACE / MODULATE / INTERPOLATE */
    int rgb_src[3], a_src[3];        /* GPU_TEVSRC */
    int rgb_op[3],  a_op[3];         /* GPU_TEVOP_RGB_* / GPU_TEVOP_A_* */
    int rgb_const, a_const;          /* C3D_S_CPRIM/CENV/CLIT/CZERO folded here, C3D_S_UNSUP = none */
    int const_collide;               /* two different constants wanted by one pipe in this stage */
    int const_collide_alpha;         /* same, for the alpha pipe (the mix split below splits RGB only) */
    /* ★ 3DS-6 (iter 178) — an OPERAND the classifier could not name was SUBSTITUTED with the shade
     * (the `default:` arm of c3d_plan_stage), which is a different event from a constant collision.
     * `unsupported` has always counted only the collision, so every recorded `unsup=0` reads as "no
     * operand was substituted" when it only ever meant "no constant collided" — the census field was
     * narrower than its name. Counted separately and reported separately so recorded artifacts keep
     * their meaning (iter 177 named this defect and deliberately did not redefine `unsupported`). */
    int substituted;                 /* an unnamed selector was drawn as the shade colour */
} C3dTevStage;

typedef struct {
    int          nstages, over_budget, unsupported;
    int          subst;          /* stages whose operand was substituted (see C3dTevStage.substituted) */
    int          fog;            /* 0 = none, 1 = per-vertex (PRIMARY.a), 2 = per-draw (CONSTANT.a) */
    int          fog_stage;      /* index of the appended fog stage, -1 when fog == 0 */
    /* ★ 3DS-3d — the fog is FROZEN with the plan, like the material. `fog_rgba` is the G_FOG colour
     * that was live when this draw was RECORDED (the appended stage's constant reads it, C3D_S_FOG), and
     * `fog_mul`/`fog_off` are the RAW fm/fo the vertex shader's factor needs. Reading them at replay time
     * would use whichever section was recorded LAST, which is the same class of bug 3DS-3c fixed for the
     * TEV plan. `fog_alpha` is the per-DRAW factor for mode 2 (0..255): the shade alpha is already spoken
     * for on those materials, so the factor rides the fog constant's alpha instead. */
    uint8_t      fog_rgba[4];
    float        fog_mul, fog_off;
    int          fog_alpha;
    C3dTevStage  st[6];
    /* render-mode state, mirrored from tgfx_gl.c apply_render_state */
    int blend, blend_src, blend_dst, depth_test, depth_write, cull;
    /* `at_en` = the cutoff is ON, `at_ref` = its THRESHOLD (0..255). Before iter 160 `at_ref` was a
     * second copy of the enable bit and every test ran at ref 0; see the 3DS-6 note where they are set. */
    int at_en, at_ref;
    /* ★★★ 3DS-6 (iter 130) — THE TEXTURE WRAP, RESOLVED AT PLAN TIME AND RE-ASSERTED PER DRAW.
     * The wrap is a property of the C3D_Tex OBJECT, which this backend shares by CONTENT HASH
     * (`tgfx_tex_lookup`), and the upload stamps it once as GPU_REPEAT/GPU_REPEAT
     * (tgfx_c3d.c, tgfx_c3d_tex_create). So a per-material `G_TX_CLAMP` / `G_TX_MIRROR` request has
     * nowhere to live unless the DRAW re-asserts it — this is the same "a lever written at create time
     * is overwritten per draw" defect class the HUD point sampler, `TGFX_MF_CULL_BACK` and the world
     * sampler each already paid for (CLAUDE.md §10), and the Fast3D 3DS arm solved it the same way:
     * snapshot the draw's wrap per cmd and re-apply it before the bind
     * (gfx_citro3d.cpp:2318-2324 records, :2773-2778 re-asserts). `wrap_s`/`wrap_t` hold
     * GPU_TEXTURE_WRAP_PARAM values so replay is pure playback, like every other plan field. */
    int wrap_s, wrap_t;
    /* ★★★ 3DS-6 ROOT CAUSE (iter 128) — THE DEPTH COMPARE FUNCTION, carried in the plan.
     * `c3d_mat_apply` used to emit `s_dp_cmp ? GPU_GEQUAL : GPU_LEQUAL`, on the comment's claim of
     * "default GEQUAL, as the Fast3D path seeds" (tgfx_c3d.c, the s_dp_* block). MEASURED: that claim is
     * false — GEQUAL appears NOWHERE in the Fast3D 3DS path. It derives `!compare ? GPU_ALWAYS :
     * (decal||inter||src_prim) ? GPU_LEQUAL : GPU_LESS` (gfx_citro3d.cpp:2606-2616), i.e. LESS for opaque
     * geometry, in a window-depth space where the frame clear writes FAR = 1.0
     * (gfx_citro3d.cpp:3667, `C3D_RenderTargetClear(..., 0xFFFFFFFF)`) and the map is `z_ndc + 1`
     * (gfx_citro3d.cpp:2626). Under GEQUAL a fragment is kept only when its depth is >= the buffer's, so
     * against a far-cleared buffer every FIRST-cover fragment is rejected and nothing ever paints. That is
     * the eraser: probe mode 10 (the world's own draws, the shipped plan state, TEV = REPLACE(TEXTURE0))
     * produced a frame pixel-identical to the failing arm (485 colours, one flat fill), while relaxing the
     * depth test alone (mode 9) painted the world's whole 79 % silhouette.
     * `depth_func`/`depth_zoff` are resolved at PLAN time for the same reason every other plan field is:
     * replay must be pure playback. `depth_zoff` is the Fast3D map offset (1.0, and 1.0-0.0015 for a
     * ZMODE_DEC decal's near-bias, gfx_citro3d.cpp:2625) — carried here so the native arm programs the
     * depth MAP it depends on instead of inheriting whatever the last Fast3D draw or the mid-frame clear
     * quad left behind (the clear quad leaves `(0, 1)`, gfx_citro3d.cpp:3088). */
    int depth_func;
    float depth_zoff;
    /* ★ 3DS-5(c) — PICA ZERO-COVERAGE DISCARD: a rule about SILICON, not about the frame.
     * On real PICA200 the SRC_ALPHA / 1-SRC_ALPHA blend intermittently renders alpha==0 fragments as
     * OPAQUE (angle/scene/frame dependent), so an alpha-blended draw with fully transparent texels can
     * flicker its transparent regions to a solid coloured quad. Mandarine's HLE blend always honours
     * alpha 0, so the rule can NEVER be falsified where it is written — it is the same hardware-only
     * class the Fast3D arm's torch-flame "yellow square" turned out to be (CLAUDE.md, commit
     * `4510566`; `port/fast3d/gfx_citro3d.cpp:2616-2633`). `zero_cov` records that this plan carries
     * the discard so `tgfx_c3d_hw_selftest` can assert it is on EVERY blended plan. */
    int zero_cov;
} C3dMatPlan;

/* One TEV stage from one N64 cycle: c[4] = {a,b,c,d} raw selectors, `alpha` picks the classifier.
 * Formula is the N64's own (a-b)*c+d, which PICA expresses as INTERPOLATE(a,b,c) when d==b
 * (do_mix), MODULATE(a,c) when b==d==0 (do_multiply), and REPLACE(d) when c==0 (do_single) — the
 * same three specialisations gfx_cc.cpp:50-56 derives and gfx_citro3d.cpp:636 applies. */
/* ★ 3DS-6 (iter 129) — TEXEL1 IS THE SECOND TILE, AND WHEN THERE IS NO SECOND TILE IT IS THE FIRST.
 * The interpreter's combiner reads TEXEL1 from tile 1, and its GL twin collapses the sample explicitly:
 * `t1 = (u_useTex1 == 1) ? texture(u_tex1, v_uv) : t0` (tgfx_gl.c:492) — because a one-tile material
 * that still names TEXEL1 (Turok's `G_CC_TRILERP`, the dominant world combiner, is `TEXEL1, TEXEL0,
 * LOD_FRACTION, TEXEL0`) must reduce to |t0 - t0|*f + t0 = TEXEL0, not to "whatever tile 1 holds".
 * `u_useTex1` is `TGFX_MF_TEX1`, so the plan mirrors it exactly instead of assuming two tiles exist.
 * MEASURED BEFORE THIS RULE (`warp 2000`, arm B): the native frame carried full-height FLAT surfaces at
 * (223,209,158) and (5,7,9) where the reference is a uniform dark wall — a second texture unit that this
 * backend never binds (`C3D_TexBind` is called for unit 0 only).
 * When the material DOES carry TEX1 the selector stays on unit 1, which is the honest mapping until
 * 3DS-4 grows a second tile upload; no native seam sets the flag today (only onscrn.c's HUD does, and
 * S10 is not native on this backend), so this cannot silently substitute one texture for another. */
static void c3d_plan_stage(C3dTevStage *s, const unsigned char c[4], int alpha, int have_tex1)
{
    int cls[4], i;
    int do_single, do_multiply, do_mix;
    int func, *fsrc, *fop, *fconst;

    for (i = 0; i < 4; i++) cls[i] = alpha ? c3d_cls_a(c[i]) : c3d_cls_rgb(c[i]);
    /* `cls[i] == C3D_S_CZERO` in the C slot is the do_single form (gfx_cc.cpp: c[..][2]==SHADER_0). */
    do_single   = (cls[2] == C3D_S_CZERO);
    do_multiply = (cls[1] == C3D_S_CZERO && cls[3] == C3D_S_CZERO);
    do_mix      = (cls[1] == cls[3]);

    if (alpha) { func = 0; fsrc = s->a_src; fop = s->a_op; fconst = &s->a_const; }
    else       { func = 0; fsrc = s->rgb_src; fop = s->rgb_op; fconst = &s->rgb_const; }

    if (do_single)        func = GPU_REPLACE;
    else if (do_multiply) func = GPU_MODULATE;
    else if (do_mix)      func = GPU_INTERPOLATE;
    else                  func = GPU_MODULATE;   /* (a-b)*c+d -> MODULATE(a,c); b,d dropped */

    {   int pick[3] = { 0, 0, 0 };
        if (do_single)        pick[0] = 3;
        else if (do_multiply) { pick[0] = 0; pick[1] = 2; }
        else if (do_mix)      { pick[0] = 0; pick[1] = 1; pick[2] = 2; }
        else                  { pick[0] = 0; pick[1] = 2; }
        /* ★ todo-23 F1 — a TEV function READS only its first `nread` operand slots: REPLACE samples
         * src0, MODULATE src0+src1, INTERPOLATE all three. The old loop classified cls[pick[i]] into
         * ALL THREE slots whatever the function, so a REPLACE whose pick was [3,0,0] re-classified
         * cls[0] into the two slots the function never samples — and when cls[0] was a per-draw
         * constant it folded a SECOND constant into the stage's one constant register and raised
         * `const_collide` for an operand that is never read. Perfect Dark's hardware-validated builder
         * fills every unread slot with GPU_PRIMARY_COLOR instead (`buildStage`,
         * ../perfect_dark/port/fast3d/gfx_citro3d.cpp:1677-1711);
         * this now does the same, so `const_collide` counts only collisions between constants the
         * chosen function actually reads. MEASURED over the 42x2 plan space: the collide total drops
         * 32 -> 0 (every one of the 32 was an unread slot) and need_literal 46 -> 10 (the folded
         * literal sat in an unread slot in 36 of the 46 plans). Vault:
         * 3ds6-band-owner-const-lane-unused-shade-operand ("separate register from value: check the
         * fold is READ before blaming its value"); 3ds2-tev-plan-fits-6-stages-but-14-combines-collide-on-one-constant. */
        const int nread = (func == GPU_REPLACE) ? 1 : (func == GPU_MODULATE) ? 2 : 3;
        for (i = 0; i < nread; i++) {
            int k = pick[i], cl = cls[k];
            int srcc = GPU_PRIMARY_COLOR, op = alpha ? GPU_TEVOP_A_SRC_ALPHA : GPU_TEVOP_RGB_SRC_COLOR;
            switch (cl) {
                case C3D_S_TEX0: srcc = GPU_TEXTURE0;
                                 if (!alpha && (c[k] == G_CCMUX_TEXEL0_ALPHA)) op = GPU_TEVOP_RGB_SRC_ALPHA;
                                 break;
                case C3D_S_TEX1: srcc = have_tex1 ? GPU_TEXTURE1 : GPU_TEXTURE0;
                                 if (!alpha && (c[k] == G_CCMUX_TEXEL1_ALPHA)) op = GPU_TEVOP_RGB_SRC_ALPHA;
                                 break;
                case C3D_S_PRIMARY: srcc = GPU_PRIMARY_COLOR; break;
                case C3D_S_PREV:    srcc = GPU_PREVIOUS; break;
                case C3D_S_CPRIM:
                case C3D_S_CENV: case C3D_S_CLIT: case C3D_S_CZERO:
                    srcc = GPU_CONSTANT;
                    if (cl == C3D_S_CZERO) op = alpha ? GPU_TEVOP_A_ONE_MINUS_SRC_ALPHA
                                                      : GPU_TEVOP_RGB_ONE_MINUS_SRC_COLOR;
                    /* ONE constant register per stage: first-wins, and SAY SO. */
                    if (*fconst == C3D_S_UNSUP) { *fconst = cl; }
                    else if (*fconst != cl) { s->const_collide = 1; if (alpha) s->const_collide_alpha = 1; }
                    break;
                default:
                    /* NOISE/K4/K5/LOD/centre: not modelled. Draw as the shade colour rather than
                     * as black, and SAY SO (`substituted`) instead of letting the constant-collision
                     * counter stand in for it (iter 178 — `unsupported` never counted this). */
                    s->substituted = 1;
                    srcc = GPU_PRIMARY_COLOR; break;
            }
            fsrc[i] = srcc; fop[i] = op;
        }
        /* F1: the slots the chosen function never samples (i >= nread) get the neutral PRIMARY, and
         * NEVER a folded constant — that is what keeps `const_collide` a real collision count. */
        for (; i < 3; i++) {
            fsrc[i] = GPU_PRIMARY_COLOR;
            fop[i]  = alpha ? GPU_TEVOP_A_SRC_ALPHA : GPU_TEVOP_RGB_SRC_COLOR;
        }
    }
    if (alpha) s->a_func = func; else s->rgb_func = func;
}

/* Does the material's OUTPUT ALPHA depend on the SHADE (the interpolated per-vertex colour)? That is
 * the one question that picks the fog factor's channel: if it does, PRIMARY.a is already spoken for
 * and the factor must ride the fog constant's alpha (per-draw) instead. Scans the ALPHA pipe of every
 * live cycle — the same `G_ACMUX_SHADE` the classifiers above map to C3D_S_PRIMARY. */
static int c3d_sel_alpha_uses_shade(const unsigned char sel[16], int ncyc)
{
    int cyc, i;
    for (cyc = 0; cyc < ncyc; cyc++)
        for (i = 0; i < 4; i++)
            if (sel[cyc * 8 + 4 + i] == G_ACMUX_SHADE) return 1;
    return 0;
}

/* ★ 3DS-6 (iter 129) — THE CHANNEL DECISION NEEDS TWO MORE FACTS, and without them it sent the whole
 * opaque world through the PER-DRAW constant.
 *
 * `c3d_sel_alpha_uses_shade` above answers "does the ALPHA PIPE read the shade". That is necessary, not
 * sufficient. The fog factor riding PRIMARY.a is safe when the shade alpha's value cannot reach a
 * pixel, which is two independent conditions:
 *
 *   (a) the material's OUTPUT alpha is CONSUMED — a blend reads it as a factor, an alpha test as a
 *       cutoff. An opaque, unblended, untested draw (the world terrain: `blend=0 at=0/0 zc=0` in the
 *       boot log) writes its alpha and never reads it, so a combiner that computes `alpha = SHADE`
 *       (G_CC_MODULATERGB2's cycle 2, which is EVERY `cc=12` section) constrains nothing at all.
 *   (b) the material's RGB pipe does not read the shade ALPHA (`G_CCMUX_SHADE_ALPHA`, 11) — that feeds
 *       the COLOUR, so PRIMARY.a is spoken for whatever the alpha pipe does.
 *
 * MEASURED (`warp 2000`, the first three native draws): `mat 1 cc=12 blend=0 at=0/0 zc=0 fog=2` — the
 * largest draw in the frame carried a per-DRAW average factor where the interpreter applies a per-VERTEX
 * distance gradient (`c3d_nat_fog_alpha` reduces the span to one byte). That is not a rendering bug the
 * mask can hide: it is the difference between "fog" and "a flat tint", and it is exactly the shape of
 * the residual 3DS-6 was measuring. */
static int c3d_plan_alpha_consumed(const C3dMatPlan *p) { return (p->blend || p->at_en) ? 1 : 0; }

/* ★ 3DS-6 (iter 130) — the wrap mapping is the Fast3D 3DS arm's, verbatim (`cmToPica`,
 * gfx_citro3d.cpp:1745-1756), because that is the mapping this game's textures are already rendered
 * with on this hardware:
 *   NOMIRROR|CLAMP -> CLAMP_TO_EDGE     MIRROR|WRAP -> MIRRORED_REPEAT
 *   NOMIRROR|WRAP  -> REPEAT           MIRROR|CLAMP -> MIRRORED_REPEAT  (PICA has no clamp-mirror;
 *                                                                        the reference collapses it too)
 * The GL arm derives the same three states from the same two bits (tgfx_gl.c:1459-1462). */
static int c3d_wrap_of(int mirror, int clamp)
{
    if (mirror) return (int) GPU_MIRRORED_REPEAT;
    return clamp ? (int) GPU_CLAMP_TO_EDGE : (int) GPU_REPEAT;
}

/* The RGB-pipe half of (b): the same `G_ACMUX_SHADE` id space does not apply here — the RGB selectors are
 * G_CCMUX_*, where the shade's alpha is `G_CCMUX_SHADE_ALPHA`. Scans all four slots of every live cycle
 * (slot 3, `d`, is the one the a==b / c==0 normalisation KEEPS, so it must not be skipped). */
static int c3d_sel_rgb_uses_shade_alpha(const unsigned char sel[16], int ncyc)
{
    int cyc, i;
    for (cyc = 0; cyc < ncyc; cyc++)
        for (i = 0; i < 4; i++)
            if (sel[cyc * 8 + i] == G_CCMUX_SHADE_ALPHA) return 1;
    return 0;
}

/* Append the fog stage (see the FOG block above). PICA INTERPOLATE(a,b,c) = (a-b)*c + b, so
 *   a = the fog COLOUR (the stage constant), b = PREVIOUS, c = the factor.
 * The factor's source is the whole decision: PRIMARY (op SRC_ALPHA) is per-vertex and free, while
 * CONSTANT (op SRC_ALPHA) is per-draw but keeps a shade-alpha combiner's alpha intact — both read
 * alpha, so the RGB function needs op[2] = SRC_ALPHA on whichever source carries it. The alpha pipe
 * passes PREVIOUS through untouched: the fog must not change the material's alpha. */
static void c3d_plan_fog(C3dMatPlan *p, int mode)
{
    C3dTevStage *s;
    if (mode == 0 || p->nstages >= 6) return;
    s = &p->st[p->nstages];
    memset(s, 0, sizeof *s);
    s->rgb_func = GPU_INTERPOLATE;
    s->rgb_src[0] = GPU_CONSTANT;                                  /* the fog colour */
    s->rgb_op[0]  = GPU_TEVOP_RGB_SRC_COLOR;
    s->rgb_src[1] = GPU_PREVIOUS;
    s->rgb_op[1]  = GPU_TEVOP_RGB_SRC_COLOR;
    s->rgb_src[2] = (mode == 2) ? GPU_CONSTANT : GPU_PRIMARY_COLOR; /* the factor */
    s->rgb_op[2]  = GPU_TEVOP_RGB_SRC_ALPHA;
    s->rgb_const  = C3D_S_FOG;             /* the G_FOG colour (frozen in the plan, see C3dMatPlan) */
    s->a_func     = GPU_REPLACE;
    s->a_src[0]   = GPU_PREVIOUS;
    s->a_op[0]    = GPU_TEVOP_A_SRC_ALPHA;
    s->a_src[1]   = GPU_PREVIOUS; s->a_src[2] = GPU_PREVIOUS;
    s->a_op[1]    = GPU_TEVOP_A_SRC_ALPHA; s->a_op[2] = GPU_TEVOP_A_SRC_ALPHA;
    s->a_const    = C3D_S_UNSUP;
    p->fog_stage  = p->nstages++;
    p->fog        = mode;
    if (p->nstages > 6) p->over_budget = 1;
}

/* Full plan for a material. `sel` = the 16 raw selectors (g_turok_cc_selectors[combine]).
 * `fog_mode`: 0 = no fog stage, 1 = per-vertex factor, 2 = per-draw factor (see c3d_plan_fog). */
static void c3d_plan_build(const TGfxMaterial *m, const unsigned char sel[16], int two_cyc,
                          int dp_test, int dp_write, int dp_cmp, int fog_mode,
                          int dp_srcprim, TGfxZMode dp_zmode,
                          C3dMatPlan *p)
{
    int cyc, i, ncyc = two_cyc ? 2 : 1;
    /* ★ The material's own second-tile flag, resolved ONCE (see c3d_plan_stage). */
    const int have_tex1 = (m->key.flags & TGFX_MF_TEX1) ? 1 : 0;

    memset(p, 0, sizeof *p);
    p->fog_stage = -1;
    /* 3DS-3d: freeze the fog STATE with the plan (see C3dMatPlan). Defaults make a fog-less plan harmless:
     * white colour, zero slope, zero factor — a stage that is never appended reads none of them. */
    p->fog_rgba[0] = p->fog_rgba[1] = p->fog_rgba[2] = p->fog_rgba[3] = 255;
    if (fog_mode) {
        memcpy(p->fog_rgba, s_fog_rgba, 4);
        p->fog_rgba[3] = 255;                       /* the fog stage never writes alpha (a_func=REPLACE(PREV)) */
        p->fog_mul = (float) s_fog_mul;
        p->fog_off = (float) s_fog_off;
    }
    p->fog_alpha = -1;
    for (cyc = 0; cyc < ncyc; cyc++) {
        C3dTevStage *s = &p->st[p->nstages++];
        unsigned char rgb[4], al[4];
        for (i = 0; i < 4; i++) { rgb[i] = sel[cyc * 8 + i]; al[i] = sel[cyc * 8 + 4 + i]; }
        s->rgb_const = C3D_S_UNSUP; s->a_const = C3D_S_UNSUP;
        /* Normalisation, mirrored from gfx_pc.cpp gfx_generate_cc:677-686 — (a-b)*c+d with a==b OR
         * c==0 reduces to `d`, so a, b and c are zeroed and **d is kept**.
         * ★ 3DS-3c CORRECTED THIS: the mirror used to zero slot 3 as well, which turns the reduction
         * into REPLACE(0) = BLACK. a==b is the common case, not an edge case — G_CC_PRIMITIVE,
         * G_CC_SHADE, G_CC_DECALRGBA… all write a=b=0 — so EVERY material the planner built came out
         * black, and `c3d_stage_const` folded CZERO (`cval=00000000`). Latent since 3DS-2 because
         * nothing drew through the planner until 3DS-3c's probe; found by that probe reporting the
         * folded constant instead of assuming it. */
        if (rgb[0] == rgb[1] || rgb[2] == G_CCMUX_0) { rgb[0] = rgb[1] = rgb[2] = G_CCMUX_0; }
        if (al[0] == al[1] || al[2] == G_ACMUX_0)    { al[0] = al[1] = al[2] = G_ACMUX_0; }
        c3d_plan_stage(s, rgb, 0, have_tex1);
        {   const int rgb_collide = s->const_collide;
            c3d_plan_stage(s, al, 1, have_tex1);
            /* ★ Two-constant mix split. The do_mix form (A-B)*C+B with A and B two DISTINCT
             * material constants (PRIM/ENV) cannot live in one PICA stage: the stage has ONE
             * constant register, first-wins, so it evaluated (A-A)*C+A — measured as the boss
             * bar rendering as flat ENV (193,172,106) instead of its (ENV-PRIM)*TEXEL1+PRIM
             * gradient, while the GL arm (two uniforms) rendered it correctly. Decompose into
             * two stages, each with its own constant: S0 = REPLACE(B) (the cycle's alpha pipe
             * stays here, its constant packing is independent), S1 = INTERPOLATE(A, PREVIOUS,
             * C). Restricted to A,B in {PRIM, ENV} with C non-constant (the CZERO operand
             * uses the ONE_MINUS op trick and keeps the old first-wins behaviour), and to a
             * free stage slot; anything else keeps the counted first-wins fallback. */
            if (rgb_collide && !s->const_collide_alpha && rgb[1] == rgb[3] && p->nstages < 6) {
                const int acls = c3d_cls_rgb(rgb[0]), bcls = c3d_cls_rgb(rgb[1]);
                const int ccls = c3d_cls_rgb(rgb[2]);
                if ((acls == C3D_S_CPRIM || acls == C3D_S_CENV)
                    && (bcls == C3D_S_CPRIM || bcls == C3D_S_CENV) && acls != bcls
                    && ccls != C3D_S_CPRIM && ccls != C3D_S_CENV
                    && ccls != C3D_S_CLIT && ccls != C3D_S_CZERO
                    /* ★ todo-23 F2 — S0 is REPLACE(B), which OVERWRITES PREVIOUS. If the cycle's C operand
                     * is itself COMBINED (PREV), then S1's `(A - PREVIOUS)*C + PREVIOUS` reads the value
                     * S0 just wrote (== B), i.e. it computes `(A-B)*B+B` — a FLAT colour, not the intended
                     * `(A-B)*COMBINED+B`. The split is therefore WRONG exactly when ccls == PREV, so it is
                     * excluded and the row falls back to the counted single-stage first-wins approximation.
                     * The only plan-space row this touches is cc=35 two_cyc=1 cyc1 (`(PRIM-ENV)*COMBINED+ENV`,
                     * the two-cycle half of the kind-4/5 LOD combiner), which is UNREACHABLE with shipped
                     * assets (no kind-4/5 textures in the US ROM). The exact 5-stage form (stage0 latch +
                     * REPLACE(CONST=PRIM) + SUBTRACT(PREV,CONST=ENV) + MODULATE(PREV,GPU_PREVIOUS_BUFFER) +
                     * ADD(PREV,CONST=ENV)) needs C3D_TexEnvBufUpdate, which this backend never calls, and its
                     * buffer-lag/stage-5 caveats are hardware claims (PD P14-class) — deferred, NOT_TESTED.
                     * MEASURED: splits 19 -> 18, const_collide 0 -> 1 (cc=35 cyc1 now counts its real
                     * INTERPOLATE PRIM/ENV collision instead of hiding behind the wrong split). */
                    && ccls != C3D_S_PREV) {
                    C3dTevStage *s1 = &p->st[p->nstages++];
                    memset(s1, 0, sizeof *s1);
                    /* S1: (A - PREVIOUS) * C + PREVIOUS, constant = A; alpha passes through. */
                    s1->rgb_func = GPU_INTERPOLATE;
                    s1->rgb_src[0] = GPU_CONSTANT;  s1->rgb_op[0] = GPU_TEVOP_RGB_SRC_COLOR;
                    s1->rgb_src[1] = GPU_PREVIOUS;  s1->rgb_op[1] = GPU_TEVOP_RGB_SRC_COLOR;
                    s1->rgb_src[2] = s->rgb_src[2]; s1->rgb_op[2] = s->rgb_op[2];
                    s1->rgb_const  = acls;
                    s1->a_func     = GPU_REPLACE;
                    s1->a_src[0]   = GPU_PREVIOUS;  s1->a_op[0] = GPU_TEVOP_A_SRC_ALPHA;
                    s1->a_src[1]   = GPU_PREVIOUS;  s1->a_op[1] = GPU_TEVOP_A_SRC_ALPHA;
                    s1->a_src[2]   = GPU_PREVIOUS;  s1->a_op[2] = GPU_TEVOP_A_SRC_ALPHA;
                    s1->a_const    = C3D_S_UNSUP;
                    /* S0 becomes REPLACE(B): rgb = the B constant; alpha as already planned. */
                    s->rgb_func = GPU_REPLACE;
                    s->rgb_src[0] = GPU_CONSTANT;  s->rgb_op[0] = GPU_TEVOP_RGB_SRC_COLOR;
                    s->rgb_src[1] = GPU_PREVIOUS;  s->rgb_op[1] = GPU_TEVOP_RGB_SRC_COLOR;
                    s->rgb_src[2] = GPU_PREVIOUS;  s->rgb_op[2] = GPU_TEVOP_RGB_SRC_COLOR;
                    s->rgb_const  = bcls;
                    s->const_collide = 0;
                }
            }
        }
        if (s->const_collide) p->unsupported++;
        if (s->substituted)   p->subst++;
    }
    /* (the fog STAGE is appended after the render-mode block below: whether the factor may ride the
     * shade alpha depends on `blend`/`at_en`, i.e. on state this function resolves a few lines later —
     * see c3d_plan_alpha_consumed.) */

    /* ---- render-mode state: a 1:1 mirror of the GL backend's ground truth (tgfx_gl.c:1228).
     * Two states are deliberately NOT taken from the render id:
     *   depth test/write  <- tgfx_set_depth_state() (the interpreter's live decision), and
     *   the compare func  <- the N64 z-mode, which the port seeds to GEQUAL everywhere.
     * The render id only decides BLEND, depth-WRITE (XLU vs OPA), cull and the alpha-test cutout. ---- */
    switch (m->key.render) {
        case TGFX_RM_FOG_SHADE_A_OPA_DECAL: case TGFX_RM_FOG_SHADE_A_OPA_INTER_AA:
        case TGFX_RM_FOG_SHADE_A_OPA_INTER_RA: case TGFX_RM_FOG_SHADE_A_OPA_SURF_AA:
        case TGFX_RM_FOG_SHADE_A_OPA_SURF_RA:
            p->blend = 0; p->depth_write = 1; break;
        case TGFX_RM_PASS_XLU_SURF: case TGFX_RM_FOG_SHADE_A_XLU_SURF:
        case TGFX_RM_PASS_ZB_XLU_SURF: case TGFX_RM_FOG_SHADE_A_XLU_DECAL:
        case TGFX_RM_FOG_SHADE_A_ZB_XLU_DECAL: case TGFX_RM_XLU_INTER:
        case TGFX_RM_XLU_SURF: case TGFX_RM_ZB_XLU_DECAL: case TGFX_RM_PCL_SURF_BLEND:
        case TGFX_RM_XLU_SURF_NODEPTH:
        case TGFX_RM_PASS_ZB_CLD_SURF: case TGFX_RM_ZB_CLD_SURF: case TGFX_RM_CLD_SURF:
        case TGFX_RM_FOG_SHADE_A_ZB_CLD_SURF:
        case TGFX_RM_PASS_XLU_SURF_2D: case TGFX_RM_PASS_CLD_SURF_2D:
        /* ★ todo-23 F3 — the four T2 render ids used to fall to `default:` (blend=0/depth_write=1),
         * which disagreed with the GL arm on ALL FOUR. They now have explicit cases whose semantic
         * tuple (blend, depth_write, at_en) mirrors gl/05_material.inc apply_render_state:
         *   T2_27 (game 27, 0x0F0A4000 fill/blend-only) -> GL 2D group  (1,0,0)  [05_material.inc:80-82]
         *   T2_29 (game 29, FOG_SHADE_A|0x104F50)        -> GL XLU group (1,0,0)  [05_material.inc:36,43-44]
         *   T2_30 (game 30, FOG_PRIM_A |0x104F50)        -> GL XLU group (1,0,0)  [05_material.inc:37,43-44]
         * depth-TEST is NOT taken from the id here (the interpreter's dp_test wins, see below), so the
         * GL "depth test disabled" half of T2_27 is the interpreter's to decide, exactly as for every
         * other id. The id-27 LUS-vs-GL blend divergence (todo-11, docs/decisions.md:204-211) is NOT
         * reopened: mirroring GL's blend=1 is the same choice the GL arm already made and pinned. */
        case TGFX_RM_T2_27: case TGFX_RM_T2_29: case TGFX_RM_T2_30:
            p->blend = 1; p->depth_write = 0; break;
        case TGFX_RM_FOG_SHADE_A_XLU_SURF_ZUPD:
            p->blend = 1; p->depth_write = 1; break;
        /* The cutouts. The GL shader keeps `alpha > 0.19` and makes the survivors opaque, so its blend
         * multiplies by 1; blend off plus the same threshold gives those pixels. */
        case TGFX_RM_FOG_SHADE_A_TEX_EDGE: case TGFX_RM_TEX_EDGE:
            p->blend = 0; p->depth_write = 1; p->at_en = 1; break;
        case TGFX_RM_TEX_EDGE_NODEPTH: case TGFX_RM_T2_28: case TGFX_RM_TEX_EDGE_OPAQUE_NODEPTH:
            p->blend = 0; p->depth_write = 0; p->at_en = 1; break;
        case TGFX_RM_NOOP: case TGFX_RM_VISCVG:
            p->blend = 0; p->depth_write = 0; break;
        default:
            p->blend = 0; p->depth_write = 1; break;
    }
    p->blend_src = GPU_SRC_ALPHA; p->blend_dst = GPU_ONE_MINUS_SRC_ALPHA;
    p->depth_test  = dp_test;
    if (!dp_write) p->depth_write = 0;               /* the interpreter's word wins over the id */
    /* PICA compare is a GL-style LEqual/Gequal; the port's z-mode is GEQUAL everywhere (the depth
     * clamp in tgfx_gl's apply_depth_state), so LEQUAL from N64 LESS is the only flip. */
    /* ★ 3DS-5(c): every alpha-blended plan that is not already a cutout gets the zero-coverage
     * discard (`C3dMatPlan.zero_cov`). It is a MATHEMATICAL NO-OP for a correct blend — an alpha==0
     * fragment contributes src*0 + dst*(1-0) = dst, so discarding it yields the identical pixel — so it
     * cannot harden a soft edge or erase anything that was visible; it only removes the PICA
     * wrong-opaque artifact. The exclusion the Fast3D arm carries (`!cmd->modulate`) has NO analogue
     * here yet, and that is a fact about this planner rather than an omission: every blended material
     * gets SRC_ALPHA/1-SRC_ALPHA above, so the native arm has no destination-multiply blend for the
     * discard to break. `G_MODULATE_EXT` is not in the material key at all (`gfx_pc.cpp:1981` reads it
     * from the geometry mode), so when the native arm learns modulate it must clear `zero_cov` for
     * those draws and teach the selftest assertion the case. */
    p->zero_cov = (p->blend && !p->at_en) ? 1 : 0;
    /* The GL shader's thresholds for GPU_GREATER: 0.19 * 255 = 48.45 for a cutout, and `< 8/256` for
     * ALPHA_MASK. Turok 1 cut foliage at 0xC0 against a blue rim seen on the console with blending on;
     * here 0xC0 thins the leaves (the rim is not checked on a console). */
    if (p->at_en)                               p->at_ref = 0x30;
    else if (m->key.flags & TGFX_MF_ALPHA_MASK) p->at_ref = 0x07;
    else                                        p->at_ref = 0x00;
    if (p->zero_cov || (m->key.flags & TGFX_MF_ALPHA_MASK)) p->at_en = 1;
    /* ★ 3DS-6 (iter 129) — the fog factor's channel, decided with every fact in hand (see
     * c3d_plan_alpha_consumed). Mode 1 (per-vertex, riding PRIMARY.a) is the faithful one: it is the same
     * distance gradient the interpreter interpolates. Mode 2 (per-draw constant alpha) only exists for the
     * draws that genuinely cannot spare the shade alpha. `c3d_plan_alpha_bad_channel` in the selftest
     * counts the plans that would take mode 2 without needing it, so the sweep fails at boot if a future
     * render mode or combiner re-opens this hole. */
    if (fog_mode && (c3d_sel_rgb_uses_shade_alpha(sel, ncyc)
                     || (c3d_plan_alpha_consumed(p) && c3d_sel_alpha_uses_shade(sel, ncyc))))
        fog_mode = 2;
    /* Fog applies to the FINAL combiner RGB in both PC arms - Fast3D's generated
     * shader mixes after the cycles (gfx_opengl.cpp: 'mix(texel.rgb, vFog.rgb,
     * vFog.a)' with texel = the combiner result) and the native GL shader does
     * the same ('c.rgb = mix(c.rgb, u_fogColor.rgb, v_fog)' after cc_cycle,
     * tgfx_gl.c). There is therefore NO TEXEL0 gate here: a fogged solid-color
     * material (e.g. the black blob shadow, RGB = 0) fogs toward the fog colour
     * on every arm. (This block previously gated the stage off for combiners
     * whose RGB omits TEXEL0, on a reading of the Fast3D shader that mistook
     * its output variable for the texture sample; the independent review
     * caught it by reading both PC implementations.) */
    c3d_plan_fog(p, fog_mode);
    if (p->nstages > 6) p->over_budget = 1;
    /* ★ 3DS-6 (iter 130) — the wrap pair, resolved here for the same reason as everything else in this
     * plan: replay must not read live material state (see the C3dMatPlan.wrap_s comment). */
    p->wrap_s = c3d_wrap_of((m->key.flags & TGFX_MF_MIRROR_S) ? 1 : 0,
                            (m->key.flags & TGFX_MF_CLAMP_S)  ? 1 : 0);
    p->wrap_t = c3d_wrap_of((m->key.flags & TGFX_MF_MIRROR_T) ? 1 : 0,
                            (m->key.flags & TGFX_MF_CLAMP_T)  ? 1 : 0);
    /* ★★★ 3DS-6 ROOT CAUSE (iter 128) — THE COMPARE FUNCTION WAS INVERTED. Resolved here so the plan owns
     * it (see the `depth_func` field comment for the measurement). The port's rule is the Fast3D 3DS
     * backend's: no compare → ALWAYS; otherwise LESS, because the depth buffer is cleared to FAR = 1.0 and
     * the map makes near = 0.
     * ★ The LEQUAL branch is now reproduced (it was recorded as the next refinement): the
     * staged record's z-mode/src-prim arrive via tgfx_set_depth_state, and DEC/INTER/src-prim
     * draws take LEQUAL exactly as the Fast3D arm does (gfx_citro3d.cpp:2606-2616). With
     * LESS, a translucent overlay at the same depth as its surface (the key-intro dust
     * over the temple stone) was rejected on the tie and the surface read as a black
     * rectangle; LEQUAL keeps the first fragment, as the reference does. */
    p->depth_func = !dp_cmp ? (int) GPU_ALWAYS
                  : (dp_srcprim || dp_zmode == TGFX_ZMODE_DEC || dp_zmode == TGFX_ZMODE_INTER)
                      ? (int) GPU_LEQUAL : (int) GPU_LESS;
    /* The Fast3D arm's decal near-bias (gfx_citro3d.cpp:2796): a ZMODE_DEC draw gets a
     * 0.0015 window-depth pull so a coplanar decal (blob shadow, blood pool) does not sit at
     * exactly its surface's depth under LEQUAL and flicker per-pixel as the camera moves.
     * This was 1.0 unconditionally before: the bias the field comment above describes was
     * never implemented, so native decals tied with their floor and z-fought while the
     * GBI arm did not. (A constant stored-depth offset is distance-blind - huge in world
     * terms at range, small up close; it is kept because it is the reference arm's own
     * mechanism and therefore the parity-correct one, cf. mdk-sdl ad997c4f, which chose
     * the distance-proportional pull where its oracle offered one.) */
    p->depth_zoff = (dp_zmode == TGFX_ZMODE_DEC) ? 1.0f - 0.0015f : 1.0f;
    /* As GL: a draw with CULL_BACK culls. The panel rotation keeps
     * the winding. Without the cull, the depth bias of a decal pass (the attract arrows' second pass)
     * pulls the back faces of a thin mesh in front of its front faces. */
    p->cull = (m->key.flags & TGFX_MF_CULL_BACK) ? GPU_CULL_BACK_CCW : GPU_CULL_NONE;
}

/* Do two blocks of `nwords` 32-bit words differ in any bit? The shadow tests of the native apply:
 * the same answer as memcmp() != 0 over the same bytes, without the call and its per-word branch. */
static inline u32 c3d_words_differ(const void *a, const void *b, unsigned nwords)
{
    const u32 *x = (const u32 *) a, *y = (const u32 *) b;
    u32 d = 0;
    unsigned k;
#pragma GCC unroll 4
    for (k = 0; k < nwords; k++) d |= x[k] ^ y[k];
    return d;
}

/* Apply a plan. ★ Per-draw state DEDUP, deliberately: re-issuing the SAME TEV/blend/depth register
 * writes on every draw is the documented PICA200 quirk that intermittently renders alpha==0 fragments
 * OPAQUE (CLAUDE.md "BILLBOARD/PARTICLE OPACITY BUG — redundant per-draw register-write quirk"), and
 * Turok submits long runs of same-material draws. So the last applied value is shadowed and an
 * unchanged one is not re-sent — identical state, fewer writes. `c3d_mat_invalidate()` drops the
 * shadow when anything else touches C3D state (the Fast3D path, a frame boundary). */
static struct { int valid, blend, bsrc, bdst, dtest, dwrite, cull, aten, atref, dfunc; float dzoff; } s_st;
/* Register-write counters. They exist for ONE reason: "the dedup covers the whole apply path" is a
 * claim about a hardware-only hazard (re-issuing identical state provokes the PICA opaque-alpha
 * quirk), so `tgfx_c3d_hw_selftest` measures it — apply the same plan twice, expect zero writes —
 * instead of a reader having to re-derive it from the branches below. */
static int s_wr_tev, s_wr_state;
static int s_applied_nstages = -1;
static uint32_t s_applied_env[6][5];        /* last TEV stage state, for the stage dedup (sig[4] = the constant) */

void tgfx_mat_invalidate(void) { s_st.valid = 0; s_applied_nstages = -1; }

/* Depth-only invalidation. Used where the other backend programmed ONLY depth (the mid-frame
 * viewmodel depth clear: C3D_DepthMap + C3D_DepthTest). `s_st.valid = 0` would also drop blend /
 * cull / alpha AND (via s_applied_nstages) re-issue every TEV stage — the identical-write burst is
 * the PICA opaque-alpha quirk this dedup exists to prevent, and the clear touched no TEV state. So
 * sentinel only the depth blocker: dtest forces the compare/write-mask branch, dzoff the map. Both
 * sentinels are overwritten with the real plan values on the next c3d_mat_apply. */
void tgfx_mat_invalidate_depth(void) { s_st.dtest = -1; s_st.dzoff = -1.0f; }

/* Cull-only invalidation: setupPipeline() sets C3D_CullFace(GPU_CULL_NONE) directly every frame. */
void tgfx_mat_invalidate_cull(void) { s_st.cull = -1; }

/* Alpha-test-only invalidation: the depth-clear quad writes C3D_AlphaTest(false) directly, so the shadow's
 * aten must not still claim the previous plan's GREATER-0 test is live (the PICA alpha==0 quirk fix). */
void tgfx_mat_invalidate_alpha(void) { s_st.aten = -1; }

/* ★ 3DS-3c — THE STAGE CONSTANT IS A COMBINER OPERAND, NOT A PLACEHOLDER. PICA has ONE constant
 * register per TEV stage, and the N64 combiners Turok actually ships name TWO different ones in the
 * same cycle all the time — `(PRIM-ENV)*TEXEL0+ENV` is G_CC_ROB_SELFILLUM_PSEUDO, used by half the
 * world — so `c3d_plan_stage` records the collision (`const_collide`, first-wins: the same rule the
 * Fast3D route applies at gfx_citro3d.cpp:621 `recConst`) and the VALUE here has to be the folded
 * prim/env byte quadruple rather than the white this used to hardcode. With white the whole
 * prim-coloured half of the game renders as its texture alone — visible, but only as "the world looks
 * flat", which is exactly the kind of defect a probe has to be able to name.
 *
 * ABGR8 is C3D_TexEnvColor's order (`GPU_RGBA8` in memory, 0xAABBGGRR as a word: r is the LOW byte).
 * The four classes the planner can fold in are the only constants a combiner can name that are not
 * the per-vertex shade; C3D_S_CLIT is the literal 1.0 and C3D_S_CZERO the literal 0, which the
 * classifier reaches through G_CCMUX_1 / G_CCMUX_0. */
static uint32_t c3d_const_abgr(int cls, const uint8_t *prim, const uint8_t *env)
{
    switch (cls) {
        case C3D_S_CPRIM:
            return ((uint32_t) prim[3] << 24) | ((uint32_t) prim[2] << 16)
                 | ((uint32_t) prim[1] << 8)  |  (uint32_t) prim[0];
        case C3D_S_CENV:
            return ((uint32_t) env[3] << 24) | ((uint32_t) env[2] << 16)
                 | ((uint32_t) env[1] << 8)  |  (uint32_t) env[0];
        case C3D_S_CZERO: return 0xFFFFFFFFu;   /* literal 0: the operand op is ONE_MINUS_*, so the
                                                 * register must hold all-ones (1 - 1 = 0). It folded
                                                 * 0x00000000 before this fix, which made every
                                                 * literal-0 combiner output WHITE (1 - 0 = 1):
                                                 * the blob shadow (ROB_BLACK_PRIMALPHA: RGB = 0,
                                                 * alpha = texel*prim) rendered as a white radial
                                                 * blob. The Fast3D arm spells the same trick as
                                                 * white-texture + ONE_MINUS (gfx_citro3d.cpp:688). */
        case C3D_S_CLIT:  return 0xFFFFFFFFu;   /* GPU_CONSTANT = 1.0 (no other constant-1 source) */
        default:          return 0xFFFFFFFFu;
    }
}
/* The constant a stage's EFFECTIVE state wants. RGB and alpha can name different classes in one stage
 * (that is the collision the plan records); when they do, first-wins gives the RGB pipe its source and
 * the alpha pipe is left with the same register — the documented residual, not a silent drop. */
static uint32_t c3d_stage_const(const C3dMatPlan *p, int idx, const TGfxMaterial *m, int fog_alpha)
{
    static const uint8_t white[4] = { 255, 255, 255, 255 };
    const C3dTevStage *s = &p->st[idx];
    const uint8_t *prim = m ? m->prim : white;
    const uint8_t *env  = m ? m->env  : white;
    int rc = s->rgb_const, ac = s->a_const;
    uint32_t cv, ca;
    if (rc == C3D_S_UNSUP && ac == C3D_S_UNSUP) return 0xFFFFFFFFu;   /* not read by this stage */
    if (rc == C3D_S_FOG || ac == C3D_S_FOG) {
        /* The appended fog stage: RGB = the frozen G_FOG colour; alpha = the per-DRAW factor when the
         * factor rides CONSTANT (mode 2), otherwise the fog colour's own (unused) alpha. */
        const uint8_t *f = p->fog_rgba;
        cv = ((uint32_t) 255 << 24) | ((uint32_t) f[2] << 16) | ((uint32_t) f[1] << 8) | (uint32_t) f[0];
        ca = (p->fog == 2 && fog_alpha >= 0)
               ? (((uint32_t) (fog_alpha & 0xff) << 24) | 0x00FFFFFFu)
               : cv;
        return (cv & 0x00FFFFFFu) | (ca & 0xFF000000u);
    }
    cv = c3d_const_abgr(rc != C3D_S_UNSUP ? rc : ac, prim, env);
    ca = (ac != C3D_S_UNSUP) ? c3d_const_abgr(ac, prim, env) : cv;
    return (cv & 0x00FFFFFFu) | (ca & 0xFF000000u);
}

/* `fog_alpha` is the draw's own factor for a fog-mode-2 plan (0..255, -1 = none): plans are shared
 * between draws, so the factor travels beside the plan, not in it. */
static void c3d_mat_apply(const C3dMatPlan *p, const TGfxMaterial *m, int fog_alpha)
{
    int i, any_stage = 0;
    for (i = 0; i < 6; i++) {
        if (i >= p->nstages) break;
        {   const C3dTevStage *s = &p->st[i];
            uint32_t sig[5];
            uint32_t cval;
            cval = c3d_stage_const(p, i, m, fog_alpha);

            /* Signature of the stage's EFFECTIVE state (funcs, sources, ops, constant rank). */
            sig[0] = (uint32_t) (s->rgb_func | (s->a_func << 8));
            sig[1] = (uint32_t) (s->rgb_src[0] | (s->rgb_src[1] << 8) | (s->rgb_src[2] << 16));
            sig[2] = (uint32_t) (s->a_src[0] | (s->a_src[1] << 8) | (s->a_src[2] << 16));
            sig[3] = (uint32_t) ((s->rgb_const & 0xff) | ((s->a_const & 0xff) << 8)
                                 | ((s->rgb_op[0] & 0xf) << 16) | ((s->rgb_op[1] & 0xf) << 20)
                                 | ((s->rgb_op[2] & 0xf) << 24) | ((s->a_op[0] & 0xf) << 28));
            /* The CONSTANT is part of the signature: two draws can share a combiner and differ only in
             * PRIM (a lit section next to a tinted one), and a dedup that ignored it would silently keep
             * the previous draw's colour. */
            sig[4] = cval;
            if (i >= s_applied_nstages || c3d_words_differ(sig, s_applied_env[i], 5)) {
                C3D_TexEnv env;
                C3D_TexEnvInit(&env);
#ifdef TUROK_CMDDUMP_PERTURB
                { /* CMDLIST-GATE self-test: flip one TEV constant bit in the Nth env write of the dump frame. */
                  extern int g_turok_cmddump_live; static int n_env;
                  if (!g_turok_cmddump_live) n_env = 0;
                  else if (++n_env == TUROK_CMDDUMP_PERTURB) cval ^= 0x00010000u; }
#endif
                C3D_TexEnvColor(&env, cval);
                C3D_TexEnvFunc(&env, C3D_RGB,   (GPU_COMBINEFUNC) s->rgb_func);
                C3D_TexEnvSrc (&env, C3D_RGB,   (GPU_TEVSRC) s->rgb_src[0],
                                                (GPU_TEVSRC) s->rgb_src[1], (GPU_TEVSRC) s->rgb_src[2]);
                C3D_TexEnvOpRgb(&env, (GPU_TEVOP_RGB) s->rgb_op[0],
                                      (GPU_TEVOP_RGB) s->rgb_op[1], (GPU_TEVOP_RGB) s->rgb_op[2]);
                C3D_TexEnvFunc(&env, C3D_Alpha, (GPU_COMBINEFUNC) s->a_func);
                C3D_TexEnvSrc (&env, C3D_Alpha, (GPU_TEVSRC) s->a_src[0],
                                                (GPU_TEVSRC) s->a_src[1], (GPU_TEVSRC) s->a_src[2]);
                C3D_TexEnvOpAlpha(&env, (GPU_TEVOP_A) s->a_op[0],
                                        (GPU_TEVOP_A) s->a_op[1], (GPU_TEVOP_A) s->a_op[2]);
                C3D_SetTexEnv(i, &env);
                s_wr_tev++;
                memcpy(s_applied_env[i], sig, sizeof sig);
                any_stage = 1;
            }
        }
    }
    /* (s_applied_nstages is deliberately NOT advanced here: the tail pass-through below is decided
     * against the chain the GPU was holding BEFORE this apply, and the final assignment is after it.) */
    /* ★ 3DS-3c — THE STAGES PAST THE PLAN'S LAST ONE ARE NOT "UNUSED", THEY ARE THE NEXT COMBINER.
     * PICA always evaluates all six TEV stages; the chain's end is whatever the LAST issued stage
     * leaves, and citro3d's default stage is MODULATE(TEXTURE0, PREVIOUS) — so a 1-stage plan that
     * writes only stage 0 gets multiplied by whatever unit 0 happened to hold (the scene's last
     * texture) before it reaches the framebuffer. Measured: a REPLACE(prim 64,128,255) quad rendered
     * as the scene's own (80,80,64) fog-ish colour, i.e. the plan's stage was correct and the OUTPUT
     * was not the plan's. The plan is the authority, so the tail of the chain is explicitly made a
     * pass-through (REPLACE(PREVIOUS) on both pipes).
     * Only re-written when the shadow says the GPU may hold something else. */
    if (i < 6 && (s_applied_nstages < 0 || s_applied_nstages > i)) {
        for (; i < 6; i++) {
            C3D_TexEnv env;
            C3D_TexEnvInit(&env);
            C3D_TexEnvSrc (&env, C3D_Both, GPU_PREVIOUS, GPU_PREVIOUS, GPU_PREVIOUS);
            C3D_TexEnvFunc(&env, C3D_Both, GPU_REPLACE);
            C3D_SetTexEnv(i, &env);
            s_wr_tev++;
        }
    }
    s_applied_nstages = p->nstages;

    if (!s_st.valid || s_st.blend != p->blend || s_st.bsrc != p->blend_src || s_st.bdst != p->blend_dst) {
        if (p->blend) C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
                                     (GPU_BLENDFACTOR) p->blend_src, (GPU_BLENDFACTOR) p->blend_dst,
                                     (GPU_BLENDFACTOR) p->blend_src, (GPU_BLENDFACTOR) p->blend_dst);
        else          C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
        s_st.blend = p->blend; s_st.bsrc = p->blend_src; s_st.bdst = p->blend_dst;
        s_wr_state++;
    }
    if (!s_st.valid || s_st.dtest != p->depth_test || s_st.dwrite != p->depth_write || s_st.dfunc != p->depth_func) {
        /* ★★★ 3DS-6 ROOT CAUSE (iter 128) — THE WRITE MASK. `GPU_WRITEMASK` is a BITFIELD over the
         * buffers a fragment may write, not a "depth yes/no" flag: GPU_WRITE_COLOR = 0x0F (RGBA),
         * GPU_WRITE_DEPTH = 0x10 (depth only), GPU_WRITE_ALL = 0x1F (both),
         * `/opt/devkitpro/libctru/include/3ds/gpu/enums.h:227-231`. This used to pass GPU_WRITE_DEPTH when
         * the material wrote depth — which MASKS THE COLOUR OFF, so every depth-writing native draw wrote
         * its depth and not one pixel: the world was fully rasterized, depth-tested and TEV-evaluated, and
         * then discarded at the framebuffer merge. Fast3D passes `depthMask ? GPU_WRITE_ALL :
         * GPU_WRITE_COLOR` (gfx_citro3d.cpp:2614) and that is the rule here too.
         * MEASURED (probe mode 11, which reproduced the bug by accident): flat red TEV, cull off, depth
         * test ON / compare ALWAYS, mask GPU_WRITE_DEPTH produced a frame BIT-IDENTICAL to the failing arm
         * (483 colours, modal 72.48 %) — the compare cannot reject anything there, so the only remaining
         * term was the mask. Mode 9 / `tgfx_c3d_relax_depth` pass GPU_WRITE_ALL and paint 79 %. */
        C3D_DepthTest(p->depth_test ? true : false,
                      (GPU_TESTFUNC) p->depth_func,
                      p->depth_write ? GPU_WRITE_ALL : GPU_WRITE_COLOR);
        s_st.dtest = p->depth_test; s_st.dwrite = p->depth_write; s_st.dfunc = p->depth_func;
        s_wr_state++;
    }
    /* ★ 3DS-6 — program the depth MAP the compare reads. Until this existed the native arm inherited
     * whatever the last Fast3D draw left (normally `(1, 1)` = `z_ndc + 1`, but the mid-frame viewmodel
     * clear quad leaves `(0, 1)` = window depth 1.0 for every fragment, gfx_citro3d.cpp:3088), so the same
     * plan could compare against two different spaces depending on what preceded it. Same dedup discipline
     * as the rest: re-issuing an identical register write is the documented PICA hazard. */
    if (!s_st.valid || s_st.dzoff != p->depth_zoff) {
        C3D_DepthMap(true, 1.0f, p->depth_zoff);
        s_st.dzoff = p->depth_zoff;
        s_wr_state++;
    }
    if (!s_st.valid || s_st.cull != p->cull) {
        C3D_CullFace((GPU_CULLMODE) p->cull);
        s_st.cull = p->cull;
        s_wr_state++;
    }
    if (!s_st.valid || s_st.aten != p->at_en || s_st.atref != p->at_ref) {
        if (p->at_en) C3D_AlphaTest(true, GPU_GREATER, p->at_ref);
        else          C3D_AlphaTest(false, GPU_ALWAYS, 0);
        s_st.aten = p->at_en; s_st.atref = p->at_ref;
        s_wr_state++;
    }
    s_st.valid = 1;
}

/* Is this material fogged RIGHT NOW? The material key says the combiner is a fog-shade one; the
 * interpreter's live geom/blend-derived bits say whether the RDP had fog on for this draw. Both are
 * consulted exactly as the Fast3D path does it — a fog-shade combiner with fog disabled must render
 * UNFOGGED, not fogged-to-the-fog-colour. */
static int c3d_mat_wants_fog(const TGfxMaterial *m)
{
    if (!s_fog_valid) return 0;
    if (!(m->key.flags & TGFX_MF_FOG)) return 0;
    /* Same rule as GL (gl/05_material.inc): G_FOG set and a render mode that blends the fog in. Turok 1's
     * 3DS build tests G_FOG alone; here that fogged draws whose mode has no fog (frames 1801/2101/2403 of
     * the attract scene: mean error against the PC 13.5/10.5/18.2, now 4.2/3.9/10.0). */
    return (s_fog_geom && s_fog_draw) ? 1 : 0;
}

void tgfx_bind_material(const TGfxMaterial *m)
{
    C3dMatPlan p;
    if (!m) return;
    if (m->key.combine >= TGFX_CC_COUNT) return;
    c3d_plan_build(m, g_turok_cc_selectors[m->key.combine], s_cycle_2cyc,
                   s_dp_test, s_dp_write, s_dp_cmp,
                   c3d_mat_wants_fog(m) ? 1 : 0, s_dp_srcprim, s_dp_zmode, &p);
    c3d_mat_apply(&p, m, p.fog_alpha);
}

/* ★ 3DS-2 DEVICE INSTRUMENT — plan every combine the game can produce and report the PICA budget
 * as a NUMBER, with no GPU touched (so it runs at init, before any draw exists). This is the
 * falsifiable claim of this seam: if Turok needed more than 6 stages, or if a large fraction of its
 * combiners collide on the single per-stage constant, the 3DS leg's combiner fidelity has a ceiling
 * that must be designed around — and that is a fact to measure now, not discover on hardware later.
 * Free unless turok.cfg `debug 1`. */
/* ★ T2 item 22 (plan §3.6) — the CLIP-CLASSIFICATION sub-case. It replaces the host-only
 * `TUROK_SELFTEST=vp` net on this arm (`tgfx_vp_selftest` lives inside a
 * `#if !defined(PLATFORM_3DS)` block in tgfx_common.c, so it cannot exist here) and asserts the
 * §3.2.2 CLASSIFICATION only — no GPU call, no pixel, no queue.
 * ★ item-22 review condition 2 states the boundary precisely, because the first version of this
 *   sub-case only read the three constants and that is NOT the classification:
 *   ASSERTED (rules 1-4, constants) — the shapes the classification is spelled with:
 *     · a `w<=0 || h<=0` scissor is CLIP-ALL and is carried as a RECT, never as the NULL that
 *       `native_queue_impl` turns into GPU_SCISSOR_DISABLE (= nothing clipped, the inverted direction);
 *     · a zero `evp` is the full-target sentinel applyViewport:422-423 expands, not a 0x0 viewport;
 *     · a full-target SCISSOR is the explicit {0,0,400,240}, and must not share the viewport's
 *       spelling — that single confusion is plan §3.7 policy 3 and would clip the whole panel;
 *     · the band/screen pair passed by c3d_2d_quad is that same pair.
 *   ASSERTED (rule 5, selection path) — `c3d_pick_scissor` / `c3d_pick_viewport`, the pure helpers
 *     the world-mesh, the dynamic submit and (through it) the 2-D band fill actually route their
 *     `evp`/`esc` through: NULL scissor → the clip-all rect (never NULL), a degenerate rect is
 *     forwarded as itself (still degenerate, so it cannot silently become GPU_SCISSOR_DISABLE), a real
 *     rect is forwarded unchanged (no second conversion), and a NULL viewport becomes the zero
 *     sentinel. These are assertions about the code that runs, not about the constants alone.
 *   STILL OWED (not assertable here, todo-25 device work): that `applyViewport`
 *     (`port/fast3d/gfx_citro3d.cpp:414-454`) maps a degenerate rect to an EMPTY
 *     `GPU_SCISSOR_NORMAL` box rather than `GPU_SCISSOR_DISABLE`, and that PICA really treats an empty
 *     box as clip-all. Recorded as owed in docs/decisions.md (todo-22 §3.6 status) — this sub-case
 *     does not cover it.
 *   LINE-NUMBER PROVENANCE (item-22 review condition 3, narrowed to what was actually audited). The
 *     four `gfx_citro3d.cpp` line numbers REVISED during item 22 — `applyViewport` 414-454, its
 *     zero-viewport default 422-423, the `sc == NULL` record 540-542, the `GPU_SCISSOR_DISABLE` replay
 *     450-451 — cite the T2 VENDORED copy `port/fast3d/gfx_citro3d.cpp` (1424 lines) and were
 *     re-measured there with `grep -n`. The numbers the first version carried for those same four
 *     sites (404-444, 411-412, 530-532, 440-441) are the `../turok` reference tree's, where the
 *     function really does run 404-444 with its zero-viewport default at 412-413. NO other
 *     `gfx_citro3d.cpp` citation in this file was re-audited in item 22: they are legacy T1-derived
 *     comments; 22 of the `gfx_citro3d.cpp:N` citations in this file point past line 1424, which is
 *     where the vendored file ends, so they cannot be vendored numbering and must not be read as such
 *     (recount: `grep -n "gfx_citro3d\.cpp:[0-9]"` here, range-checked against `wc -l` of the vendored
 *     copy — the command is written out in docs/decisions.md, todo-22 line-number provenance).
 * Countable prints, PASS/FAIL per rule. NOT_TESTED: like every selftest here, `g_cfg_debug` is a
 * stub in item 22 and nothing boots, so this is proven to COMPILE, not to run. */

/* ★ todo-23 F2 gate — the mix-split must never emit a stage whose C operand is PREVIOUS after S0 has
 * overwritten it (the FLAT `(A-B)*B+B` bug). The split's S1 is INTERPOLATE(CONSTANT, PREVIOUS, C); when
 * C was itself COMBINED it became INTERPOLATE(CONSTANT, PREVIOUS, PREVIOUS) = a flat colour. After F2
 * that split is excluded, so NO plan in the whole 42x2 space may contain that signature. Swept, not
 * assumed. The one row it targets (cc=35 two_cyc=1 cyc1) is unreachable with shipped assets, so this
 * gate is a compile-only invariant, NOT_TESTED on device. */
static int c3d_splitprev_selftest(void)
{
    int comb, two, fails = 0, checks = 0;
    for (comb = 0; comb < (int) TGFX_CC_COUNT; comb++) {
        for (two = 0; two <= 1; two++) {
            TGfxMaterial m; C3dMatPlan p; int i;
            memset(&m, 0, sizeof m);
            m.key.combine = (uint16_t) comb;
            m.key.render = TGFX_RM_FOG_SHADE_A_OPA_SURF_RA;
            c3d_plan_build(&m, g_turok_cc_selectors[comb], two, 1, 1, 1, 0, 0, TGFX_ZMODE_OPA, &p);
            for (i = 0; i < p.nstages; i++) {
                const C3dTevStage *s = &p.st[i];
                checks++;
                if (s->rgb_func == GPU_INTERPOLATE &&
                    s->rgb_src[0] == GPU_CONSTANT &&
                    s->rgb_src[1] == GPU_PREVIOUS &&
                    s->rgb_src[2] == GPU_PREVIOUS) fails++;   /* the FLAT split signature */
            }
        }
    }
    { char line[160];
      snprintf(line, sizeof line,
               "[tgfx3ds] split-prev gate: checks=%d flat_splits=%d %s (F2: no split reads overwritten PREV)",
               checks, fails, fails ? "FAIL" : "PASS");
      plat3dsBootLog(line); }
    return fails;
}

/* ★ todo-23 F6 gate — the retained-float-mesh refusal contract. tgfx_mesh_format returns the slot's fmt
 * tag and the draw guard refuses anything that is not a live fmt-0 (s16) mesh. This asserts the
 * predicate the guard relies on: a non-live handle (what a not-yet-created float mesh looks like to the
 * guard) is refused, i.e. tgfx_mesh_format(m) != 0. The positive half (a LIVE fmt-1 mesh is refused) is
 * NOT_TESTED: no float creator exists in this target (deferred to todo-24). */
static int c3d_fmtrefusal_selftest(void)
{
    int fails = 0, checks = 0;
    checks++; if (tgfx_mesh_format((TGfxMesh) 0) == 0) fails++;        /* invalid handle -> refused */
    checks++; if (tgfx_mesh_format((TGfxMesh) 999999) == 0) fails++;   /* out-of-range -> refused */
    { char line[176];
      snprintf(line, sizeof line,
               "[tgfx3ds] fmt-refusal gate: checks=%d fails=%d %s (fmt!=0 refused; live-fmt1 refusal NOT_TESTED)",
               checks, fails, fails ? "FAIL" : "PASS");
      plat3dsBootLog(line); }
    return fails;
}

/* Defined after the clip helpers (it drives c3d_clip_mesh_object). */
static int c3d_nearclip_object_selftest(void);

static int c3d_clipclass_selftest(void)
{
    int fails = 0, checks = 0, pick_checks = 0, pick_fails = 0;
    const int *clip_all   = c3d_clipall;          /* the degenerate rect a CLIP-ALL input becomes */
    const int *full_sc    = c3d_fulltarget_sc;    /* the explicit whole-panel scissor */
    const int *full_vp    = c3d_fulltarget_vp;    /* applyViewport's own full-panel viewport */
    /* (1) CLIP-ALL must be representable as a rect: a NULL here would mean "no scissor at all". */
    checks++; if (clip_all == NULL) fails++;
    checks++; if (!(clip_all[2] <= 0 || clip_all[3] <= 0)) fails++;   /* must stay degenerate */
    /* (2) the full-target scissor must be a real rect that clips nothing, and must NOT be spelled
     *     like the viewport sentinel (that would be CLIP-ALL — the §3.7 policy 3 bug). */
    checks++; if (full_sc == NULL) fails++;
    checks++; if (!(full_sc[2] > 0 && full_sc[3] > 0)) fails++;
    checks++; if (full_sc[2] == full_vp[2] && full_sc[3] == full_vp[3]) fails++;
    /* (3) the full-target VIEWPORT must be the zero sentinel (size-agnostic, a151accc's idiom). */
    checks++; if (!(full_vp[2] <= 0 && full_vp[3] <= 0)) fails++;
    /* (4) the pair a QUADS_NDC / band fill carries is exactly (2)+(3), and the executor forwards
     *     `esc` unchanged, so a degenerate `esc` cannot silently become GPU_SCISSOR_DISABLE. */
    checks++; if (!(c3d_fulltarget_vp[0] == 0 && c3d_fulltarget_vp[1] == 0)) fails++;
    checks++; if (!(c3d_fulltarget_sc[0] == 0 && c3d_fulltarget_sc[1] == 0)) fails++;
    /* (5) the SELECTION PATH itself — the same two helpers the three draw paths call. A planted
     *     inversion here (e.g. `return esc ? c3d_clipall : esc`) fails these checks, which the
     *     constant-only rules above cannot see. */
    {   const int deg[4]  = { 0, 0,   0,   0 };   /* a zeroed record's scissor: a CLIP-ALL input  */
        const int band[4] = { 0, 0, 400, 240 };  /* the band pair's scissor: a real full-target  */
        const int *sel;
        int out[4];
        pick_checks++; sel = c3d_pick_scissor(NULL);
        if (sel == NULL) pick_fails++;                                /* NULL is banned on this path */
        if (sel != c3d_clipall) pick_fails++;                         /* must be the clip-all rect  */
        /* EVERY dereference of a helper RETURN VALUE in this rule is guarded on `sel != NULL`, and
         * each guard is paired with an identity check just above it (`sel == c3d_clipall`, `== deg`,
         * `== band`) that already counts a NULL as a failure — so a guard can skip the value test
         * without ever hiding a defect. A selftest that runs at boot must report FAIL with a count,
         * never crash the boot it is diagnosing (measured: the unguarded form segfaulted under a
         * NULL-returning `c3d_pick_scissor` before printing anything). Audited for item-22 review
         * condition 1 — the band row below was the ONE unguarded deref this comment claimed did not
         * exist. Rules 1-4 above need no such guard: they dereference `c3d_clipall`,
         * `c3d_fulltarget_sc` and `c3d_fulltarget_vp`, addresses of file-scope arrays, which cannot
         * be NULL (their `== NULL` checks are belt-and-braces, not live paths). */
        if (sel != NULL && !(sel[2] <= 0 || sel[3] <= 0)) pick_fails++; /* and must stay degenerate  */
        pick_checks++; sel = c3d_pick_scissor(deg);
        if (sel != deg) pick_fails++;          /* a degenerate rect is forwarded AS ITSELF, not dropped */
        if (sel != NULL && !(sel[2] <= 0 || sel[3] <= 0)) pick_fails++;
        pick_checks++; sel = c3d_pick_scissor(band);
        if (sel != band) pick_fails++;         /* a real rect is forwarded UNCHANGED — no 2nd conversion */
        if (sel != NULL && !(sel[2] == 400 && sel[3] == 240)) pick_fails++;
        pick_checks++; c3d_pick_viewport(NULL, out);
        if (!(out[0] == 0 && out[1] == 0 && out[2] == 0 && out[3] == 0)) pick_fails++;
        pick_checks++; c3d_pick_viewport(full_vp, out);
        if (!(out[2] <= 0 && out[3] <= 0)) pick_fails++;   /* the full-target vp stays the sentinel */
        pick_checks++; c3d_pick_viewport(band, out);
        if (!(out[0] == 0 && out[1] == 0 && out[2] == 400 && out[3] == 240)) pick_fails++;
    }
    {   char line[160];
        snprintf(line, sizeof line,
                 "[tgfx3ds] clip class: checks=%d fails=%d %s  clipall={%d,%d,%d,%d} as_rect=1 "
                 "fullsc={%d,%d,%d,%d} fullvp={%d,%d,%d,%d}",
                 checks, fails, fails ? "FAIL" : "PASS",
                 clip_all[0], clip_all[1], clip_all[2], clip_all[3],
                 full_sc[0], full_sc[1], full_sc[2], full_sc[3],
                 full_vp[0], full_vp[1], full_vp[2], full_vp[3]);
        plat3dsBootLog(line);
    }
    {   char line[160];
        snprintf(line, sizeof line,
                 "[tgfx3ds] clip pick: checks=%d fails=%d %s  null_sc=clipall deg_sc=fwd real_sc=fwd "
                 "null_vp=sentinel (mesh+dyn+2d selection path)",
                 pick_checks, pick_fails, pick_fails ? "FAIL" : "PASS");
        plat3dsBootLog(line);
    }
    return fails + pick_fails;
}

void tgfx_c3d_mat_selftest(void)
{
    extern int g_cfg_debug;
    int comb, maxst = 0, ncoll = 0, nlit = 0, over = 0, two = 0, subst = 0;
    /* T2 item 22 (plan §3.6): per-id substituted / constant-collided rows. The T1 print collapsed the
     * whole sweep into one `unsup=` total, which could not say WHICH combine ids are unlowered — and
     * the new T2 ids (TGFX_CC_T2_35..41, plus render ids TGFX_RM_T2_27..30) all land in that bucket
     * until the TEV-lowering item gives them a PICA recipe. Per-id rows are what that item starts
     * from. The two events are DIFFERENT and are counted separately: a constant collision is the
     * classifier running out of per-stage constants (`p.unsupported`), a substitution is an operand it
     * could not name at all (`p.subst`).
     * ★ item-22 review condition 2 (UNITS). `p.unsupported` and `p.subst` are both STAGE counts —
     *   c3d_plan_build increments them once per stage (this file, the `s->const_collide` /
     *   `s->substituted` pair) — so every counter here ACCUMULATES them (`+=`). The two stage
     *   totals name their own unit (`const_collide_stages=`, `subst_stages=`); `over_budget` and
     *   `need_literal` are PLAN counts (one plan = one combine x one cycle type) and deliberately
     *   carry NO `_stages` suffix — the ABSENCE of the suffix is the unit marker, not a missing
     *   label, so no printed column claims to be a stage total that is not one. The first
     *   version incremented the per-id rows ONCE PER CYCLE TYPE while labelling those columns
     *   `_stages`, and the summary summed `subst += p.subst` (stages) next to `ncoll++` (plans), so
     *   the two lines could not be reconciled. They now can, and the identity is ASSERTED rather than
     *   claimed: sum(subst_id)==subst and sum(collide_id)==ncoll, printed as `per_id_sum=`. */
    int subst_id[TGFX_CC_COUNT], collide_id[TGFX_CC_COUNT];
    memset(subst_id, 0, sizeof subst_id);
    memset(collide_id, 0, sizeof collide_id);
    if (!g_cfg_debug) return;
    for (comb = 0; comb < TGFX_CC_COUNT; comb++) {
        for (two = 0; two <= 1; two++) {
            TGfxMaterial m;
            C3dMatPlan p;
            int i, haslit = 0;
            memset(&m, 0, sizeof m);
            m.key.combine = (uint16_t) comb;
            m.key.render = TGFX_RM_FOG_SHADE_A_OPA_SURF_RA;
            c3d_plan_build(&m, g_turok_cc_selectors[comb], two, 1, 1, 1, 0, 0, TGFX_ZMODE_OPA, &p);
            if (p.nstages > maxst) maxst = p.nstages;
            if (p.over_budget) over++;
            ncoll += p.unsupported;   collide_id[comb] += p.unsupported;
            /* `subst` is the SEPARATE event iter 178 named: an operand the classifier could not name
             * was drawn as the shade. It is not a constant collision and was never counted by
             * `unsupported`; both are summed as STAGES here and split per id below. */
            subst += p.subst;         subst_id[comb] += p.subst;
            for (i = 0; i < p.nstages; i++) {
                if (p.st[i].rgb_const == C3D_S_CLIT || p.st[i].rgb_const == C3D_S_CZERO
                    || p.st[i].a_const == C3D_S_CLIT || p.st[i].a_const == C3D_S_CZERO) haslit = 1;
            }
            if (haslit) nlit++;
        }
    }
    {   char line[224];
        int ssum = 0, csum = 0, idsum_ok;
        for (comb = 0; comb < TGFX_CC_COUNT; comb++) { ssum += subst_id[comb]; csum += collide_id[comb]; }
        /* The per-id split must account for the WHOLE summary in the SAME unit — if it does not, a
         * per-id row can name an id that never had the event or omit one that did, which is exactly
         * the defect review condition 2 fixed. Asserted, not assumed. */
        idsum_ok = (ssum == subst && csum == ncoll);
        snprintf(line, sizeof line,
                 "[tgfx3ds] tev plan: combines=%d (x2 cycle types) maxstages=%d over_budget=%d "
                 "const_collide_stages=%d need_literal=%d subst_stages=%d per_id_sum=%s",
                 (int) TGFX_CC_COUNT, maxst, over, ncoll, nlit, subst, idsum_ok ? "ok" : "MISMATCH");
        plat3dsBootLog(line);
    }
    /* Per-id rows, for every id that substituted OR collided on a constant (keeps the boot log short
     * while naming every unlowered id). The T2-only ids are 35..41. Both counters are printed so a row
     * states WHICH event it is reporting, and both are STAGE totals summed over that id's cycle
     * types — `subst_stages` substituted operands, `collide_stages` constant collisions, each 0 when
     * that event did not happen. The column sums ARE the summary line's `subst_stages=` /
     * `const_collide_stages=`, which is the identity `per_id_sum=` checks. */
    for (comb = 0; comb < TGFX_CC_COUNT; comb++) {
        if (subst_id[comb] || collide_id[comb]) {
            char line[96];
            snprintf(line, sizeof line, "[tgfx3ds] tev per-id: cc=%d subst_stages=%d collide_stages=%d",
                     comb, subst_id[comb], collide_id[comb]);
            plat3dsBootLog(line);
        }
    }
    c3d_clipclass_selftest();
    c3d_splitprev_selftest();
    c3d_fmtrefusal_selftest();
    c3d_nearclip_object_selftest();
    /* ★ FOG BOX INSTRUMENT — the same sweep WITH the fog stage appended, over the fog-shade render
     * modes only (the only ones the fog stage can apply to). What this is allowed to claim, and
     * nothing more: (a) does any fogged combiner exceed the 6 stages, (b) how many of them need the
     * per-DRAW factor because their alpha depends on the shade, (c) does c3d_fog_factor() agree with
     * the reference formula the Fast3D per-vertex path bakes. 3DS-2 left the fog path to 3DS-3/4 on
     * the strength of "4 stages are free"; this is that number, stated. */
    {   int fmax = 0, fover = 0, fdraw = 0, fperv = 0, nfog = 0, reclaim = 0, risky = 0;
        int rmx;
        for (rmx = 0; rmx < (int) TGFX_RM_COUNT; rmx++)
        for (comb = 0; comb < TGFX_CC_COUNT; comb++) {
            for (two = 0; two <= 1; two++) {
                TGfxMaterial m;
                C3dMatPlan p;
                memset(&m, 0, sizeof m);
                m.key.combine = (uint16_t) comb;
                /* ★ iter 129: swept over EVERY render mode, not just the opaque one — whether the shade
                 * alpha is SPOKEN FOR depends on whether the material consumes its alpha at all, so an
                 * opaque-only sweep cannot reach the branch it is meant to protect. */
                m.key.render  = (uint16_t) rmx;
                c3d_plan_build(&m, g_turok_cc_selectors[comb], two, 1, 1, 1, 1, 0, TGFX_ZMODE_OPA, &p);
                if (p.fog == 0) continue;
                nfog++;
                if (p.nstages > fmax) fmax = p.nstages;
                if (p.over_budget) fover++;
                if (p.fog == 2) fdraw++; else fperv++;
                /* ★ 3DS-6 (iter 129) — WHAT THE CHANNEL RULE IS WORTH, as a number over the game's
                 * whole (combine x render x cycle) matrix, not as an argument:
                 *   `reclaimed` = plans the OLD rule (alpha pipe reads SHADE, full stop) sent to the
                 *     per-DRAW constant and the new one keeps per-vertex — the fog gradient the
                 *     interpreter interpolates. This is the quantity the fix moves.
                 *   `risky` = a per-VERTEX plan whose RGB pipe reads the shade alpha (G_CCMUX_SHADE_ALPHA),
                 *     i.e. a plan that would paint with a fog factor where the combiner wants a
                 *     coverage alpha. MUST be 0 — that is the direction in which this rule can hurt. */
                if (p.fog == 1 && c3d_sel_alpha_uses_shade(g_turok_cc_selectors[comb], two ? 2 : 1)) reclaim++;
                if (p.fog == 1 && c3d_sel_rgb_uses_shade_alpha(g_turok_cc_selectors[comb], two ? 2 : 1)) risky++;
            }
        }
        {   char line[224];
            /* factor check: zw = 0 -> fo, zw = huge -> 255, and the mid case vs the formula. */
            s_fog_valid = 1; s_fog_mul = 400; s_fog_off = -100;
            snprintf(line, sizeof line,
                     "[tgfx3ds] fog plan: fogged=%d maxstages=%d over_budget=%d perdraw=%d "
                     "pervertex=%d reclaimed=%d risky=%d %s factor(zw=0)=%.3f factor(zw=0.5)=%.3f "
                     "factor(zw=1e9)=%.3f",
                     nfog, fmax, fover, fdraw, fperv, reclaim, risky,
                     risky ? "FAIL" : "PASS",
                     (double) c3d_fog_factor(0.0f), (double) c3d_fog_factor(0.5f),
                     (double) c3d_fog_factor(1e9f));
            plat3dsBootLog(line);
            s_fog_valid = 0; s_fog_mul = 0; s_fog_off = 0;
        }
    }
}

/* ==================== 3DS-5(c): HARDWARE-ONLY RULES, ASSERTED WHERE THEY CAN BE ====================
 *
 * The emulator is not a hardware oracle. This file contains two decisions that REAL PICA silicon makes
 * for itself and that Mandarine cannot disagree with, so neither can be verified where it is developed:
 *
 *  A. ZERO-COVERAGE DISCARD (`C3dMatPlan.zero_cov`). On hardware, an alpha==0 fragment of a
 *     SRC_ALPHA-blended draw intermittently renders OPAQUE; in the emulator it always blends away. The
 *     plan therefore enables the alpha test on every blended draw, and the sweep below is what keeps
 *     that true for the WHOLE game — a new blended render mode added without the discard shows up as
 *     `NO_DISCARD>0` at boot instead of as a flickering quad on a console, months later.
 *  B. WRITE-FREQUENCY DEDUP. The same quirk is provoked by re-ISSUING identical register state, which
 *     is why `c3d_mat_apply` shadows it. That shadow is only worth having if it covers the whole path,
 *     so it is measured: apply one plan, then apply it again, and require ZERO GPU writes.
 *
 * Both are falsifiable without a GPU, which is the entire point of putting them here rather than in a
 * note. What this CANNOT say is that hardware renders correctly — that is a device run, and the class
 * is recorded in the hardware-oracle register (docs/gbi-free/HW_ORACLE.md).
 *
 * Free unless `turok.cfg debug 1` (like every other 3DS-side instrument), because part B issues real
 * register writes and a normal boot should keep its hands off the GPU. */
void tgfx_c3d_hw_selftest(void)
{
    extern int g_cfg_debug;
    int rm, comb, two, nblend = 0, ndisc = 0, ncut = 0, nodisc = 0, dedup_wr = -1;
    if (!g_cfg_debug) return;

    /* ---- A. the sweep: every (render mode x combine x cycle count) the game can produce. */
    for (rm = 0; rm < (int) TGFX_RM_COUNT; rm++) {
        for (comb = 0; comb < TGFX_CC_COUNT; comb++) {
            for (two = 0; two <= 1; two++) {
                TGfxMaterial m;
                C3dMatPlan p;
                memset(&m, 0, sizeof m);
                m.key.combine = (uint16_t) comb;
                m.key.render  = (uint16_t) rm;
                c3d_plan_build(&m, g_turok_cc_selectors[comb], two, 1, 1, 1, 0, 0, TGFX_ZMODE_OPA, &p);
                if (!p.blend) continue;
                nblend++;
                if (p.zero_cov) ndisc++;
                else if (p.at_en) ncut++;
                else nodisc++;
            }
        }
    }

    /* ---- B. the dedup, measured. An XLU material is the case the hardware quirk hit first. */
    {   TGfxMaterial m;
        C3dMatPlan p;
        int w0;
        memset(&m, 0, sizeof m);
        m.key.combine = TGFX_CC_SELFILLUM_PSEUDO_SHADEALPHA_PASS2;   /* id 0: the species/particle combine */
        m.key.render  = TGFX_RM_XLU_SURF;
        c3d_plan_build(&m, g_turok_cc_selectors[TGFX_CC_SELFILLUM_PSEUDO_SHADEALPHA_PASS2], 0, 1, 1, 1, 0, 0, TGFX_ZMODE_OPA, &p);
        tgfx_mat_invalidate();
        c3d_mat_apply(&p, &m, p.fog_alpha);       /* first apply: fills the shadow */
        w0 = s_wr_tev + s_wr_state;
        c3d_mat_apply(&p, &m, p.fog_alpha);       /* identical plan: must write nothing */
        dedup_wr = (s_wr_tev + s_wr_state) - w0;
        tgfx_mat_invalidate();                    /* leave no shadow for the first real frame */
    }

    {   char line[224];
        snprintf(line, sizeof line,
                 "[tgfx3ds] hw oracle: blended=%d discard=%d cutout=%d NO_DISCARD=%d "
                 "dedup_rewrites=%d -> %s",
                 nblend, ndisc, ncut, nodisc, dedup_wr,
                 (nodisc == 0 && dedup_wr == 0) ? "PASS" : "FAIL");
        plat3dsBootLog(line);
    }
    /* The dedup count is also a *witness*: 0 rewrites on a second identical apply means the shadow
     * really covers the TEV stages AND the five state blocks. Raise it here if a future field is added
     * to the plan and applied without a shadow. */
    s_wr_tev = 0; s_wr_state = 0;
}
/* ==================== 3DS-3: the draw ====================
 *
 * The transform contract, and the ONE thing a native draw cannot inherit from the GL arm. On PC the
 * GL vertex shader receives the interpreter's `mp` UNCHANGED (`glUniformMatrix4fv(..., GL_FALSE, mp)`),
 * because GL's clip space is the N64's: y up, z in [-w, +w]. PICA is not: the top panel is rotated
 * and its clip z is [-w, 0]. The Fast3D/3DS route solves that with `buildTransform`
 * (gfx_citro3d.cpp:2432) applied to CPU-transformed clip-space geometry; the native path applies the
 * SAME matrix one stage earlier, composed with mp, so the vertex shader stays a single dp4 per row.
 *
 * `mp` is the interpreter's column-major MP_matrix (gfx_pc.cpp gfx_sp_vertex: out.x = mp[0]*x +
 * mp[4]*y + mp[8]*z + mp[12]*w), i.e. GL row i = (mp[i], mp[4+i], mp[8+i], mp[12+i]).
 *
 * ★★ 3DS-5(a) — THE NATIVE STAGE IS `tf x mp`, AND `tf` IS THE FRAME'S OWN PER-EYE TRANSFORM.
 * The Fast3D arm's vertex shader computes `out_i = dot(tf.r[i], c)` where `c = mp * v` is the GL clip
 * position gfx_pc already produced, and `tf` is buildTransform() (gfx_citro3d.cpp:2461) for THIS eye,
 * THIS frame — panel rotation, the stereo shear, and the warp zoom, all live in its rows. So the native
 * arm is exact by construction when it composes the same matrix one stage earlier:
 *     mvp = tf * G          (G = mp re-read as GL rows; out_i = dot(tf.r[i], c))
 * and NOT a re-derived copy of `tf`'s rows.
 * ★ WHAT THE RE-DERIVED COPY COST (found here, not in the probe): this function used to hardcode
 *     out.x = G.row1, out.y = -G.row0, out.z = (G.row2 - G.row3) * 0.5, out.w = G.row3
 * — a snapshot of buildTransform(eyeSign 0, zoom 1) taken when the native path had no stereo. It had
 * DRIFTED on shear and warp zoom, which it carried no terms for at all, and that is what passing `tf` in
 * removes: there is one definition of the transform, in the file that owns the frame.
 *
 * ★★ 3DS-6 CORRECTION — THE DEPTH TERM IT ALSO DROPPED WAS NOT REDUNDANT, AND THAT COST THE WHOLE WORLD.
 * 3DS-5a removed `0.5*(row2-row3)` on the reasoning that gfx_pc already emits the FINAL pre-perspective
 * `z = (z_orig - w)/2` on the CPU for PLATFORM_3DS (gfx_pc.cpp:2132-2138) and tf.r[2] is a pass-through,
 * so re-applying it would compress native depth twice. That holds for the vertices Fast3D's OWN shader
 * receives — they are the CPU-remapped ones. The native arm receives the opposite input: gfx_citro3d
 * replays a queued native cmd with the RAW object/world-space mesh vertices plus `mp`, and the shader does
 * `dp4 mvp[i], inpos` (tgfx_native.v.pica:97-100), so its `c.z` is GL-range `z_orig` in [-w, +w], NOT
 * PICA-range. Feed that to a pass-through tf and z/w lands in [-1, +1] while PICA's clip volume is [-1, 0]:
 * the hardware depth-clips everything past the mid-plane. At Turok's near=4/far=1024 (the draw-distance
 * slider's 1x setting) the mid-plane is about 8 world units out, so essentially the entire level is clipped
 * away and the native world arm draws nothing — the measured 3DS-6 residual (mae 13.71 / bad_pct 51.09 %,
 * 7396 colours collapsing to 485). The probes did not catch it because a probe quad sits at z = 0, i.e.
 * exactly on the far clip edge, where it still rasterizes.
 *
 * THE FIX IS ONE STAGE EARLIER THAN THE OLD COPY HAD IT: remap the INTERPRETER's clip z to PICA range on the
 * INPUT to `tf`, not on the output. `tf` is not only a rotation — its r[1].z carries the stereo shear
 * coefficient, which multiplies `c.z`, and Fast3D's own shader multiplies it by the ALREADY-remapped z
 * (gfx_citro3d.cpp:2497 `m->r[1].z = eyeSign * sEyeSwap * sShearZ * level`). Remapping after the multiply
 * would shear by the un-remapped depth and desync the two eyes' parallax; remapping `g[2]` before the
 * compose makes the native arm bit-for-bit the Fast3D arm's arithmetic.
 *
 * ★ WHY THIS IS ALSO THE REPLAY-SAFETY ANSWER (3DS-5a, vault
 * `citro3d-display-list-stereo-replay-non-fast3d`): the queued native cmd stores RAW object-space
 * vertices + `mp`, never a baked clip-space result, so re-entering it for the second eye with that eye's
 * `tf` is correct by construction. Had the MVP been baked at RECORD time the right eye would have drawn
 * the left eye's parallax. */
static void c3d_native_mvp(C3D_Mtx *out, const float *mp, const C3D_Mtx *tf)
{
    float g[4][4];   /* g[row][col] = the GL matrix's row `row` */
    int i, j;
    for (i = 0; i < 4; i++)
        for (j = 0; j < 4; j++) g[i][j] = mp[j * 4 + i];
    /* ★★ 3DS-6: the interpreter's clip z -> PICA clip z, on the INPUT side of `tf` (see the header note).
     * c.z' = (c.z - c.w)/2 is the same expression gfx_pc.cpp:2132-2138 evaluates per vertex for the Fast3D
     * arm; here it folds into row 2 of G, so the vertex shader still costs one dp4 per row. c.w is
     * untouched and rows 0/1 are untouched, which is what keeps the shear term exact. */
    for (j = 0; j < 4; j++) g[2][j] = 0.5f * (g[2][j] - g[3][j]);
    /* out = tf * g: out row i, COMPONENT j (the one multiplying v[j]) = sum_m tf.r[i].m * g[m][j].
     * Checked by tgfx_c3d_stereo_selftest — which caught this composition being written the other way
     * round (sum_m tf.r[i].m * g[0][m]): symmetric for the identity `mp` the probes use, wrong for every
     * real matrix, i.e. undetectable by any probe that draws from an identity MVP. */
    {
        for (i = 0; i < 4; i++) {
            C3D_FVec r;
            r.x = tf->r[i].x * g[0][0] + tf->r[i].y * g[1][0] + tf->r[i].z * g[2][0] + tf->r[i].w * g[3][0];
            r.y = tf->r[i].x * g[0][1] + tf->r[i].y * g[1][1] + tf->r[i].z * g[2][1] + tf->r[i].w * g[3][1];
            r.z = tf->r[i].x * g[0][2] + tf->r[i].y * g[1][2] + tf->r[i].z * g[2][2] + tf->r[i].w * g[3][2];
            r.w = tf->r[i].x * g[0][3] + tf->r[i].y * g[1][3] + tf->r[i].z * g[2][3] + tf->r[i].w * g[3][3];
            out->r[i] = r;
        }
    }
}

/* buildTransform(eyeSign 0, level 0, zoom 1) as a constant — gfx_citro3d.cpp:2481 with the two
 * normalised fullscreen remap constants (kGX/kGY = -1..1, so sxf=syf=1 and oxf=oyf=0) folded in.
 * `r[2]` stays a pass-through because the PICA depth remap now happens to the interpreter's clip z on the
 * INPUT side of the compose (see the note above c3d_native_mvp) — so this constant matches the frame's own
 * `tf` row for row, and the two cannot drift.
 * ★ 3DS-3c: the ONLY callers now are `tgfx_c3d_apply_native_draw`'s `tfm == NULL` fallback and the
 * selftest below. The replay path is HANDED the frame's own `tf`, so a drift between this matrix and
 * buildTransform can never reach the GPU on the path that actually renders. */
static void c3d_native_tf_mono(C3D_Mtx *m)
{
    Mtx_Zeros(m);
    m->r[0].y = 1.0f;      /* out.x =  c.y   (270 deg panel rotation) */
    m->r[1].x = -1.0f;     /* out.y = -c.x */
    m->r[2].z = 1.0f;      /* out.z =  c.z   (PICA-range on the way in, see c3d_native_mvp) */
    m->r[3].w = 1.0f;      /* out.w =  c.w                          */
}

/* Upload every per-draw uniform of the native program. Split out so the probe and the world path
 * cannot drift: both call this, and a term added for one is added for both. `uvx` is passed whole
 * (3 vec4s: uv scale/bias, the integer-texel quantizer, the texgen affine) because the shader selects
 * between them with its own `ifu`s — the CPU only has to fill the lanes the material actually uses.
 *
 * ★ C3D_FVec's component MEMORY order is (w,z,y,x) — PICA's own layout (types.h "Matches PICA
 * layout"). Never memset/float-cast a matrix into it: build each row with FVec4_New(x,y,z,w), which
 * places each component in the slot the hardware reads it from.
 *
 * ★ lights[] is NINE vec4s but C3D_Mtx holds four rows, so it is uploaded from a C3D_FVec[9] through
 * the Nx4 form (contiguous C3D_FVecs == the register block the GPU expects); the same for tgv[2].
 *
 * ★★ 3DS-6 — THE FOG UNIFORMS ARE IN THE SHADER'S OWN DEPTH UNITS, NOT THE PLAN'S. `fog_mul`/`fog_off`
 * arrive RAW (the N64's `fm`/`fo`, and the reference expression `clamp(zw*fm + fo, 0, 255)/255` is indexed
 * by the GL/N64-range `zw` in [-1,+1]). Since 3DS-6 the shader's `r0.z/r0.w` is PICA-range [-1,0] — the
 * range the hardware needs. WHICH side carries the compensation depends on the arm: the SHIPPED arm keeps
 * that range in the shader and folds the remap into this pair ((2*fm, fm+fo)), while the `fogwinv` lever
 * un-remaps in the shader to the raw clip z and therefore takes the raw pair (see the branch below). The
 * plan itself always carries the reference's units, so the selftest's CPU model of the reference expression
 * is unchanged. */
/* Uniform-block dedup: this ran 19 float vectors + 5 bool uniforms into the command
 * stream for EVERY native draw, including the 9 light vectors for draws whose plan
 * has lighting off. Consecutive draws overwhelmingly share uvx/tgv (same texture
 * transform), the whole light block (same light set), the fog pair, and the bools;
 * only the MVP genuinely changes per draw. A shadow of the last-uploaded blocks
 * skips the re-emission when the bytes are unchanged. Safety: citro3d keeps a
 * per-program uniform shadow and re-sends it when a program is re-configured, and
 * this function is the only writer of the native program's uniforms - so a skipped
 * upload always leaves citro3d holding exactly the values the draw needs. The
 * shadow is process-global (not per-eye): eye changes flow through the MVP, which
 * is never deduped. */
static float s_upl_uv[5][4];
static float s_upl_lights[9][4];
static float s_upl_fogv[2];
static int   s_upl_bools = -1, s_upl_valid = 0;

/* Plan item 37 step 2: the native program's uniforms are not handed to citro3d's dirty flags.
 * The values still live in citro3d's own arrays (C3D_FVUnif, C3D_BoolUnifs: its public record, so
 * whatever citro3d re-sends later is current), but which blocks changed is kept here, and the draw
 * (tgfx_c3d_native_draw_arrays) writes them itself instead of citro3d scanning 96 flags per shader
 * stage per draw. s_ublk is the float blocks in ascending register order, as citro3d's scan meets
 * them; bit i of s_unif_dirty is block i, C3D_UB_BOOL the bool register. */
enum { C3D_UB_MVP, C3D_UB_UVX, C3D_UB_TGV, C3D_UB_LIGHTS, C3D_UB_FOGV, C3D_UB_COUNT, C3D_UB_BOOL = C3D_UB_COUNT };
static struct { uint8_t reg, n; } s_ublk[C3D_UB_COUNT];
static uint8_t  s_ubit[C3D_UB_COUNT];   /* block kind -> its bit in s_unif_dirty */
static unsigned s_unif_dirty;

/* Called once the uniform locations are known. */
static void c3d_unif_blocks_init(void)
{
    const int reg[C3D_UB_COUNT] = { s_nat_u.mvp, s_nat_u.uvx, s_nat_u.tgv, s_nat_u.lights, s_nat_u.fogv };
    static const uint8_t n[C3D_UB_COUNT] = { 4, 3, 2, 9, 1 };   /* vec4s c3d_native_upload writes per block */
    int i, j;
    for (i = 0; i < C3D_UB_COUNT; i++) {
        int pos = 0;
        for (j = 0; j < C3D_UB_COUNT; j++) if (reg[j] < reg[i]) pos++;
        s_ublk[pos].reg = (uint8_t) reg[i];
        s_ublk[pos].n = n[i];
        s_ubit[i] = (uint8_t) (1u << pos);
    }
}

static inline void c3d_bool_put(int id, int value)   /* C3D_BoolUnifSet without its dirty flag */
{
    if (value) C3D_BoolUnifs[GPU_VERTEX_SHADER] |= (u16) BIT(id - 0x68);
    else       C3D_BoolUnifs[GPU_VERTEX_SHADER] &= (u16) ~BIT(id - 0x68);
}

/* The draw's MVP is composed in place: c3d_native_mvp writes these four registers. */
static inline C3D_Mtx *c3d_unif_mvp(void)
{
    return (C3D_Mtx *) &C3D_FVUnif[GPU_VERTEX_SHADER][s_nat_u.mvp];
}

static void c3d_native_upload(const float uvx[3][4], const float tgv[2][4],
                              const float lights[9][4], float fog_mul, float fog_off,
                              int uv_quant, int texgen_en, int light_en, int fog_en, int eye3d)
{
    C3D_FVec *a;
    int i;
    s_unif_dirty |= s_ubit[C3D_UB_MVP];          /* the caller wrote it through c3d_unif_mvp() */
    if (!s_upl_valid || (c3d_words_differ(s_upl_uv, uvx, 3 * 4) | c3d_words_differ(s_upl_uv + 3, tgv, 2 * 4))) {
        a = &C3D_FVUnif[GPU_VERTEX_SHADER][s_nat_u.uvx];
        for (i = 0; i < 3; i++) a[i] = FVec4_New(uvx[i][0], uvx[i][1], uvx[i][2], uvx[i][3]);
        a = &C3D_FVUnif[GPU_VERTEX_SHADER][s_nat_u.tgv];
        for (i = 0; i < 2; i++) a[i] = FVec4_New(tgv[i][0], tgv[i][1], tgv[i][2], tgv[i][3]);
        s_unif_dirty |= s_ubit[C3D_UB_UVX] | s_ubit[C3D_UB_TGV];
        memcpy(s_upl_uv, uvx, 3 * sizeof(float[4]));
        memcpy(s_upl_uv + 3, tgv, 2 * sizeof(float[4]));
    }
    if (!s_upl_valid || c3d_words_differ(s_upl_lights, lights, 9 * 4)) {
        a = &C3D_FVUnif[GPU_VERTEX_SHADER][s_nat_u.lights];
        for (i = 0; i < 9; i++) a[i] = FVec4_New(lights[i][0], lights[i][1], lights[i][2], lights[i][3]);
        s_unif_dirty |= s_ubit[C3D_UB_LIGHTS];
        memcpy(s_upl_lights, lights, sizeof s_upl_lights);
    }
    /* The shader keeps the remapped z/w and reads (2*fm, fm+fo): the fold that makes
     * 2*fm*z'/w + (fm+fo) equal the reference's fm*(z/w) + fo. */
    { float f0 = 2.0f * fog_mul;
      float f1 = fog_mul + fog_off;
      int bools = (uv_quant ? 1 : 0) | (texgen_en ? 2 : 0) | (light_en ? 4 : 0)
                | (fog_en ? 8 : 0) | (eye3d ? 32 : 0)
                | (light_en > 1 ? 64 : 0);   /* light_en: 1 = one directional light, 2 = more */
      if (!s_upl_valid || s_upl_fogv[0] != f0 || s_upl_fogv[1] != f1) {
          C3D_FVUnif[GPU_VERTEX_SHADER][s_nat_u.fogv] = FVec4_New(f0, f1, 0.0f, 0.0f);
          s_unif_dirty |= s_ubit[C3D_UB_FOGV];
          s_upl_fogv[0] = f0; s_upl_fogv[1] = f1;
      }
      if (!s_upl_valid || (bools & 79) != (s_upl_bools & 79)) {
          c3d_bool_put(s_nat_u.uv_quant,  uv_quant);
          c3d_bool_put(s_nat_u.texgen_en, texgen_en);
          c3d_bool_put(s_nat_u.light_en,  light_en);
          c3d_bool_put(s_nat_u.fog_en,    fog_en);
          c3d_bool_put(s_nat_u.light_more, light_en > 1);
          s_unif_dirty |= 1u << C3D_UB_BOOL;
      }
      if (!s_upl_valid || (bools & 32) != (s_upl_bools & 32)) {
          c3d_bool_put(s_nat_u.eye3d, eye3d);
          s_unif_dirty |= 1u << C3D_UB_BOOL;
      }
      s_upl_bools = bools; }
    s_upl_valid = 1;
}

/* ---- Plan item 37 DIRECT-CMD: a native draw writes its own PICA command words -------------------
 * Every packet below is transcribed from the vendored citro3d (lib/citro3d/source, v1.7.1) and from
 * libctru's GPUCMD_Add layout: first parameter, header, the remaining parameters, and one zero pad
 * word when the parameter count is even. CMDLIST-GATE (tools/pica_cmd_diff.py) compares the result
 * with citro3d's own words. */
#define C3D_HDR(reg, mask)  ((u32) GPUCMD_HEADER(0, (mask), (reg)))   /* GPUCMD_AddMaskedWrite */
#define C3D_HDR_INC(reg)    ((u32) GPUCMD_HEADER(1, 0xF, (reg)))      /* GPUCMD_AddIncrementalWrites */

/* A packet of the state tables below: its header and how many consecutive parameter words it takes. */
typedef struct { u32 hdr; u32 n; } C3dPkt;

/* Append the packets of `t`, their parameters taken in order from `par`, in GPUCMD_Add's layout:
 * first parameter, header with (n - 1) in bits 20-27, the other parameters, and a zero pad word when
 * n is even. Returns the next free word. Every call names a constant table and count, and both loops
 * are unrolled, so a block compiles to its stores: the table is where the registers are written
 * down, not something walked per draw. */
static inline __attribute__((always_inline)) u32 *c3d_put(u32 *restrict p, const C3dPkt *t, const int npkt,
                                                          const u32 *restrict par)
{
    int i;
#pragma GCC unroll 16
    for (i = 0; i < npkt; i++) {
        const u32 n = t[i].n;
        u32 k;
        p[0] = par[0];
        p[1] = t[i].hdr | ((n - 1) << 20);
#pragma GCC unroll 8
        for (k = 1; k < n; k++) p[1 + k] = par[k];
        p += 1 + n;
        if (!(n & 1)) *p++ = 0;
        par += n;
    }
    return p;
}

/* The state blocks of C3Di_UpdateContext (lib/citro3d/source/base.c) a native draw can have pending,
 * each as the packets citro3d's bind function writes for it. */
/* viewport: GPUCMD_AddIncrementalWrites(GPUREG_VIEWPORT_WIDTH, ctx->viewport, 4) + GPUREG_VIEWPORT_XY */
static const C3dPkt s_pkt_viewport[2] = {
    { C3D_HDR_INC(GPUREG_VIEWPORT_WIDTH), 4 }, { C3D_HDR(GPUREG_VIEWPORT_XY, 0xF), 1 },
};
/* scissor: GPUCMD_AddIncrementalWrites(GPUREG_SCISSORTEST_MODE, ctx->scissor, 3) */
static const C3dPkt s_pkt_scissor[1] = { { C3D_HDR_INC(GPUREG_SCISSORTEST_MODE), 3 } };
/* C3Di_EffectBind (effect.c); the parameters come from c3d_ctx_effect_params in the same order */
static const C3dPkt s_pkt_effect[14] = {
    { C3D_HDR(GPUREG_DEPTHMAP_ENABLE, 0xF), 1 },   { C3D_HDR(GPUREG_FACECULLING_CONFIG, 0xF), 1 },
    { C3D_HDR_INC(GPUREG_DEPTHMAP_SCALE), 2 },     { C3D_HDR_INC(GPUREG_FRAGOP_ALPHA_TEST), 4 },
    { C3D_HDR(GPUREG_GAS_DELTAZ_DEPTH, 0x8), 1 },  { C3D_HDR(GPUREG_BLEND_COLOR, 0xF), 1 },
    { C3D_HDR(GPUREG_BLEND_FUNC, 0xF), 1 },        { C3D_HDR(GPUREG_LOGIC_OP, 0xF), 1 },
    { C3D_HDR(GPUREG_COLOR_OPERATION, 7), 1 },     { C3D_HDR(GPUREG_FRAGOP_SHADOW, 0xF), 1 },
    { C3D_HDR(GPUREG_EARLYDEPTH_TEST1, 1), 1 },    { C3D_HDR(GPUREG_EARLYDEPTH_TEST2, 0xF), 1 },
    { C3D_HDR(GPUREG_EARLYDEPTH_FUNC, 1), 1 },     { C3D_HDR(GPUREG_EARLYDEPTH_DATA, 0x7), 1 },
};
/* The per-unit and per-stage blocks have one shape each and differ in their registers only, so
 * their tables hold the headers (parameter count included) and the shape is written out once. */
#define C3D_HDR_INC_N(reg, n)  (C3D_HDR_INC(reg) | (((n) - 1u) << 20))
/* C3Di_SetTex (texture.c), a 2-D texture: border colour, dimensions, parameters, LOD and address as
 * five incremental writes, then the format */
static const u32 s_hdr_tex[3][2] = {
    { C3D_HDR_INC_N(GPUREG_TEXUNIT0_BORDER_COLOR, 5), C3D_HDR(GPUREG_TEXUNIT0_TYPE, 0xF) },
    { C3D_HDR_INC_N(GPUREG_TEXUNIT1_BORDER_COLOR, 5), C3D_HDR(GPUREG_TEXUNIT1_TYPE, 0xF) },
    { C3D_HDR_INC_N(GPUREG_TEXUNIT2_BORDER_COLOR, 5), C3D_HDR(GPUREG_TEXUNIT2_TYPE, 0xF) },
};
/* C3Di_TexEnvBind (texenv.c): a stage's five words; stages 4 and 5 sit two register blocks further up */
static const u32 s_hdr_texenv[6] = {
    C3D_HDR_INC_N(GPUREG_TEXENV0_SOURCE, 5), C3D_HDR_INC_N(GPUREG_TEXENV1_SOURCE, 5),
    C3D_HDR_INC_N(GPUREG_TEXENV2_SOURCE, 5), C3D_HDR_INC_N(GPUREG_TEXENV3_SOURCE, 5),
    C3D_HDR_INC_N(GPUREG_TEXENV4_SOURCE, 5), C3D_HDR_INC_N(GPUREG_TEXENV5_SOURCE, 5),
};
/* Words the blocks come to when every one is pending: viewport 8, scissor 4, effect 34, three texture
 * units of 8, the texture-status block's three single writes, six stages of 6. */
enum { C3D_STATE_MAX_WORDS = 8 + 4 + 34 + 3 * 8 + 3 * 2 + 6 * 6 };

/* C3D_DrawArrays' own packets (lib/citro3d/source/drawArrays.c, after its C3Di_UpdateContext call):
 * eleven single-parameter writes, as (parameter, header) pairs. The vertex count and the first
 * vertex are patched into the copy. */
enum { C3D_DRAW_WORDS = 22, C3D_DRAW_W_COUNT = 6, C3D_DRAW_W_FIRST = 8 };
static const u32 s_draw_words[C3D_DRAW_WORDS] = {
    GPU_TRIANGLES, C3D_HDR(GPUREG_PRIMITIVE_CONFIG, 2),      /* primitive type */
    1,             C3D_HDR(GPUREG_RESTART_PRIMITIVE, 0xF),   /* start a new primitive */
    0x80000000,    C3D_HDR(GPUREG_INDEXBUFFER_CONFIG, 0xF),  /* unused by an array draw, still required */
    0,             C3D_HDR(GPUREG_NUMVERTICES, 0xF),         /* [C3D_DRAW_W_COUNT] */
    0,             C3D_HDR(GPUREG_VERTEX_OFFSET, 0xF),       /* [C3D_DRAW_W_FIRST] */
    1,             C3D_HDR(GPUREG_GEOSTAGE_CONFIG2, 1),      /* array drawing mode on */
    0,             C3D_HDR(GPUREG_START_DRAW_FUNC0, 1),      /* drawing mode */
    1,             C3D_HDR(GPUREG_DRAWARRAYS, 0xF),          /* trigger */
    1,             C3D_HDR(GPUREG_START_DRAW_FUNC0, 1),      /* configuration mode */
    0,             C3D_HDR(GPUREG_GEOSTAGE_CONFIG2, 1),      /* array drawing mode off */
    1,             C3D_HDR(GPUREG_VTX_FUNC, 0xF),            /* clear the post-vertex cache */
};

/* The dirty native uniforms, as C3D_UpdateUniforms(GPU_VERTEX_SHADER) writes them
 * (lib/citro3d/source/uniforms.c): per run of consecutive dirty registers one
 * GPUREG_VSH_FLOATUNIFORM_CONFIG write (0x80000000 | first register: 32-bit float mode) and one
 * GPUREG_VSH_FLOATUNIFORM_DATA packet of four words per register, in ascending register order;
 * then the bool register. A run joins adjacent blocks exactly when citro3d's register scan would.
 * Appends at `p` and returns the next free word; the caller has made room for C3D_UNIF_MAX_WORDS. */
enum { C3D_UNIF_VEC4S = 4 + 3 + 2 + 9 + 1,       /* the blocks' sizes, as c3d_unif_blocks_init lists them */
       C3D_UNIF_MAX_WORDS = C3D_UB_COUNT * 4 + C3D_UNIF_VEC4S * 4 + 2 };   /* every block its own run, + the bool write */
_Static_assert(C3D_UNIF_VEC4S * 4 <= 256, "one run fits one GPUCMD_Add packet (256 parameters)");
static u32 *c3d_unif_emit(u32 *p)
{
    const unsigned m = s_unif_dirty;
    int i = 0;
    s_unif_dirty = 0;
    while (i < C3D_UB_COUNT) {
        unsigned reg, end, nw, k;
        const u32 *restrict src;
        u32 *restrict d;
        if (!(m & (1u << i))) { i++; continue; }
        reg = s_ublk[i].reg;
        end = reg + s_ublk[i].n;
        for (i++; i < C3D_UB_COUNT && (m & (1u << i)) && s_ublk[i].reg == end; i++) end += s_ublk[i].n;
        nw = (end - reg) * 4;                      /* a multiple of 4: the packet ends in one pad word */
        src = (const u32 *) &C3D_FVUnif[GPU_VERTEX_SHADER][reg];
        d = p;
        d[0] = 0x80000000 | reg;
        d[1] = C3D_HDR(GPUREG_VSH_FLOATUNIFORM_CONFIG, 0xF);
        d[2] = src[0];
        d[3] = C3D_HDR(GPUREG_VSH_FLOATUNIFORM_DATA, 0xF) | ((nw - 1) << 20);
        d[4] = src[1]; d[5] = src[2]; d[6] = src[3];
        for (k = 4; k < nw; k += 4) {              /* the remaining registers, a vec4 per pass */
            d[3 + k] = src[k];     d[4 + k] = src[k + 1];
            d[5 + k] = src[k + 2]; d[6 + k] = src[k + 3];
        }
        d[3 + nw] = 0;
        p += 4 + nw;
    }
    if (m & (1u << C3D_UB_BOOL)) {
        p[0] = 0x7FFF0000 | C3D_BoolUnifs[GPU_VERTEX_SHADER];
        p[1] = C3D_HDR(GPUREG_VSH_BOOLUNIFORM, 0xF);
        p += 2;
    }
    return p;
}

/* Hand the dirty native uniforms to citro3d instead: its next context update writes them, merged
 * with whatever else it has pending. */
static __attribute__((noinline)) void c3d_unif_to_citro(void)
{
    const unsigned m = s_unif_dirty;
    int i, k;
    s_unif_dirty = 0;
    for (i = 0; i < C3D_UB_COUNT; i++)
        if (m & (1u << i))
            for (k = 0; k < s_ublk[i].n; k++) C3D_FVUnifDirty[GPU_VERTEX_SHADER][s_ublk[i].reg + k] = true;
    if (m & (1u << C3D_UB_BOOL)) C3D_BoolUnifsDirty[GPU_VERTEX_SHADER] = true;
}

/* The pending state blocks of citro3d's context, written as C3Di_UpdateContext writes them and in
 * its order: viewport, scissor, effect, texture units and their status, combiner stages. `*pf` is the
 * context's flag word; the served bits are cleared in it. citro3d's setters stay the record of this
 * state (the native apply and the replay still call them); only the flush is here.
 * Returns the next free word, or NULL, with nothing changed, when a unit to be re-sent holds a
 * texture that is not 2-D (C3Di_SetTex writes six addresses for a cube): that draw is citro3d's. */
static inline u32 *c3d_state_emit(u32 *restrict p, u32 *pf)
{
    const C3dCtx *const cx = &g_c3d_ctx;
    u32 f = *pf;
    int i;
    if (f & C3DCTX_F_VIEWPORT) p = c3d_put(p, s_pkt_viewport, 2, cx->viewport);
    if (f & C3DCTX_F_SCISSOR)  p = c3d_put(p, s_pkt_scissor, 1, cx->scissor);
    if (f & C3DCTX_F_EFFECT) {
        u32 fx[C3DCTX_FX_PARAMS];
        c3d_ctx_effect_params(fx);
        p = c3d_put(p, s_pkt_effect, 14, fx);
    }
    if (f & C3DCTX_F_TEXALL) {
        u32 units = 0, cfg;
        for (i = 0; i < 3; i++) {
            C3D_Tex *const t = cx->tex[i];
            if (!t) continue;
            units |= BIT(i);
            if (f & (C3DCTX_F_TEX0 << i)) {
                if (C3D_TexGetType(t) != GPU_TEX_2D) return NULL;
                p[0] = t->border;
                p[1] = s_hdr_tex[i][0];
                p[2] = t->dim;
                p[3] = t->param;
                p[4] = t->lodParam;
                p[5] = osConvertVirtToPhys(t->data) >> 3;
                p[6] = t->fmt;
                p[7] = s_hdr_tex[i][1];
                p += 8;
            }
        }
        /* Enable the bound units and ask for a texture-cache clear, as base.c does; the clear goes
         * out after the unit configuration, and the record keeps the word without the request. */
        cfg = (*cx->texConfig & ~(7u | BIT(16))) | units;
        *cx->texConfig = cfg;
        p[0] = cfg | BIT(16);
        p[1] = C3D_HDR(GPUREG_TEXUNIT_CONFIG, 0xB);
        p[2] = BIT(16);
        p[3] = C3D_HDR(GPUREG_TEXUNIT_CONFIG, 0x4);
        p[4] = *cx->texShadow;
        p[5] = C3D_HDR(GPUREG_TEXUNIT0_SHADOW, 0xF);
        p += 6;
    } else if (f & C3DCTX_F_TEXSTATUS) {
        /* The status block alone: the unit word, the cache clear if the record asks for one, the shadow word. */
        const u32 cfg = *cx->texConfig;
        p[0] = cfg;
        p[1] = C3D_HDR(GPUREG_TEXUNIT_CONFIG, 0xB);
        p += 2;
        if (cfg & BIT(16)) {
            *cx->texConfig = cfg & ~BIT(16);
            p[0] = BIT(16);
            p[1] = C3D_HDR(GPUREG_TEXUNIT_CONFIG, 0x4);
            p += 2;
        }
        p[0] = *cx->texShadow;
        p[1] = C3D_HDR(GPUREG_TEXUNIT0_SHADOW, 0xF);
        p += 2;
    }
    if (f & C3DCTX_F_TEXENVALL)
        for (i = 0; i < 6; i++)
            if (f & (C3DCTX_F_TEXENV0 << i)) {
                const u32 *const e = (const u32 *) &cx->texEnv[i];
                p[0] = e[0];
                p[1] = s_hdr_texenv[i];
                p[2] = e[1];
                p[3] = e[2];
                p[4] = e[3];
                p[5] = e[4];
                p += 6;
            }
    *pf = f & ~(C3DCTX_F_VIEWPORT | C3DCTX_F_SCISSOR | C3DCTX_F_EFFECT | C3DCTX_F_TEXALL
                | C3DCTX_F_TEXSTATUS | C3DCTX_F_TEXENVALL);
    return p;
}

/* Every flag C3Di_UpdateContext acts on that c3d_state_emit does not serve means the draw is
 * citro3d's: a render-target or program switch, the attribute or buffer record, the fog unit's
 * registers, procedural textures, gas, the light environment. */
#define C3D_NAT_FLAGS (C3DCTX_F_ACTIVE | C3DCTX_F_DRAWUSED | C3DCTX_F_VIEWPORT | C3DCTX_F_SCISSOR | C3DCTX_F_EFFECT \
                       | C3DCTX_F_TEXALL | C3DCTX_F_TEXSTATUS | C3DCTX_F_TEXENVALL | C3DCTX_F_FOGLUT)

/* Can this draw's context update be written here? Only when everything citro3d has pending is one
 * of the blocks above and the native uniforms. The tests follow C3Di_UpdateContext line by line:
 *  - a flag outside C3D_NAT_FLAGS;
 *  - a queued fog table while the fog unit is on (with the unit off citro3d leaves it queued), or
 *    the unit in gas mode, which citro3d updates on every draw;
 *  - a bound light environment (updated on every draw) or a dirty fixed attribute;
 *  - uniform words of citro3d's own: a program bind queues the program's constants and the bool
 *    register (C3Di_LoadShaderUniforms sets C3D_BoolUnifsDirty on every bind, which is the test),
 *    and the compatibility program's transform shares registers with the native MVP. That is the
 *    first native draw after any compatibility draw and the first of every replayed range; citro3d
 *    then merges the native blocks into its own runs as it always did. Nothing else writes a
 *    citro3d uniform between two native draws: tgfx_c3d_native_eye's callers flush it with
 *    C3Di_UpdateContext or start a range;
 *  - less than a draw's worth of room in the command buffer, so that a full buffer is met by
 *    GPUCMD_Add's own test. */
static inline int c3d_draw_is_native(u32 f)
{
    const C3dCtx *const cx = &g_c3d_ctx;
    const u32 fog = *cx->texEnvBuf & 7;
    if (f & ~(u32) C3D_NAT_FLAGS) return 0;
    if (fog == GPU_GAS || ((f & C3DCTX_F_FOGLUT) && fog != GPU_NO_FOG)) return 0;
    if (*cx->lightEnv || *cx->fixedAttribDirty) return 0;
    if (C3D_BoolUnifsDirty[GPU_VERTEX_SHADER]) return 0;
    if (!gpuCmdBuf || gpuCmdBufOffset + C3D_STATE_MAX_WORDS + C3D_UNIF_MAX_WORDS + C3D_DRAW_WORDS > gpuCmdBufSize)
        return 0;
    return 1;
}

/* C3D_DrawArrays(GPU_TRIANGLES, first, count) for a native draw. What citro3d's context update would
 * write for this draw is written here from citro3d's own record, in its order - the pending state
 * blocks, then the native uniforms (the last thing a context update writes) - followed by the draw
 * packets from the table. No dirty-flag scan, no GPUCMD_Add call chain. C3D_DrawArrays also marks
 * the context "draw used"; C3Di_SplitFrame and a render-target switch read that mark to flush the
 * framebuffer caches, so it is set here the same way.
 * A draw c3d_draw_is_native or c3d_state_emit refuses goes to citro3d whole, native uniforms
 * included: nothing has been written or changed for it at that point. */
void tgfx_c3d_native_draw_arrays(uint32_t first, uint32_t count)
{
    u32 f = *g_c3d_ctx.flags;
    u32 *p = NULL;
    if (c3d_draw_is_native(f)) p = c3d_state_emit(&gpuCmdBuf[gpuCmdBufOffset], &f);
    if (!p) {
        c3d_unif_to_citro();
        C3D_DrawArrays(GPU_TRIANGLES, (int) first, (int) count);
        return;
    }
    p = c3d_unif_emit(p);
    {   u32 *restrict d = p;
        int k;
#pragma GCC unroll 22
        for (k = 0; k < C3D_DRAW_WORDS; k++) d[k] = s_draw_words[k];
        d[C3D_DRAW_W_COUNT] = count;
        d[C3D_DRAW_W_FIRST] = first;
    }
    gpuCmdBufOffset = (u32) (p + C3D_DRAW_WORDS - gpuCmdBuf);
    *g_c3d_ctx.flags = f | C3DCTX_F_DRAWUSED;
}

/* Set the per-eye clip-y delta the shader adds to 3-D draws: y += dz * z + dw * w. Zero for the left
 * eye and for mono; the right eye's replay of the left eye's command list sets it once. */
void tgfx_c3d_native_eye(float dz, float dw)
{
    if (s_nat_ready) C3D_FVUnifSet(GPU_VERTEX_SHADER, s_nat_u.eye, 0.0f, 0.0f, dz, dw);
}

/* ★ 3DS-3c REMOVED the direct-draw entry that used to live here (`c3d_native_draw_mesh`, which swapped
 * citro3d's GLOBAL AttrInfo/BufInfo mid-frame and drew a retained mesh with DrawElements). Every world
 * draw now goes through tgfx_draw_mesh_mvp -> the replay queue below, so this backend has exactly ONE
 * native draw path and it runs against the single attribute layout gfx_citro3d_init installs once. The
 * retained per-mesh C3D_BufInfo in C3dMesh is now unused by the draw (kept: it is what proved the PICA
 * attribute layout in 3DS-3, and `bi_ok` is still the readiness gate). */


/* ★ GBI-free 3DS-3c — the backend's queue entry (defined in gfx_citro3d.cpp). `matIdx` names a
 * material this file retained for the frame (`c3d_native_stage_mat`), 0 = a probe with no material.
 * Declared HERE, above its first use, because the world record path below is what fills it. */
extern int gfx_citro3d_native_queue(const void *v, int vf, int nverts, const float *mp,
                                   uint32_t color, uint32_t flags, const void *tex, float us, float vs,
                                   int vpX, int vpY, int vpW, int vpH, const int *sc, int matIdx);
/* VBO-RETAIN: same, but the TGFX3DS_VF_MESH span is already resident at vertex index `first` of the
 * linear heap. */
extern int gfx_citro3d_native_queue_retained(uint32_t first, int nverts, const float *mp,
                                   uint32_t color, uint32_t flags, const void *tex, float us, float vs,
                                   int vpX, int vpY, int vpW, int vpH, const int *sc, int matIdx);

/* ==================== 3DS-3c: THE MATERIAL, RETAINED PER NATIVE CMD ====================
 *
 * Until now the C3D world draw was unreachable for a second, ordering-independent reason: the plan was
 * applied at the ONLY place tgfx_bind_material is called (record time), while the draw executes at
 * REPLAY time, and gfx_citro3d ALSO replays the frame twice per eye. Applying the plan at record time
 * therefore programs state for whatever the LAST record call was, not for the cmd being replayed — and
 * the vertex/uv uniforms cannot be written at record time at all (replayRange uploads the eye's own
 * transform). So the material travels WITH the cmd: `c3d_native_stage_mat` freezes a plan (the plan
 * depends on live per-draw interpreter state — cycle type, depth, fog — which is only valid now) plus a
 * copy of the TGfxMaterial (so the folded PRIM/ENV constant is the one THIS draw was staged with), and
 * `tgfx_c3d_apply_native_draw` applies both at replay time.
 *
 * ★ WHY A COPY OF THE MATERIAL AND NOT JUST ITS PRIM/ENV: the caller's TGfxMaterial lives on the game
 * thread's stack (tgfx_common.c stages one per draw), so retaining a pointer would be a use-after-scope
 * the moment the frame's staging loop advanced. The struct is ~48 B; the array is reset per frame.
 * ★ WHY THE PLAN IS FROZEN AND NOT REBUILT AT REPLAY: rebuilding needs s_cycle_2cyc / s_dp_* / s_fog_*,
 * which the interpreter publishes per DRAW at the marker; by replay time the next frame's values may
 * already be in them (the second eye replays after the whole record phase). Freeze at record = the same
 * decision the Fast3D arm makes, made once.
 * The per-draw UV quantizer and bias, the reflect-map (TEXGEN) axes, the LIGHT set and the fog uniforms
 * are recorded (`tgfx_native_set_lights`/`set_lookat`) and uploaded with the material at replay time, in
 * the units the PICA program documents (see tgfx_c3d_apply_native_draw). */
/* The per-draw fog factor (plan fog mode 2). A material whose combiner already spends the shade alpha
 * (foliage `texel.a * shade.a`, the shade-alpha blends) cannot carry the fog factor there, so the factor
 * rides the appended fog stage's constant alpha. A TEV constant is per draw, so this reduces the draw's
 * vertices (format `vf`, TGFX3DS_VF_*) to one byte at record time; replay stays a pure playback. The
 * transform is the mono one: the byte is shared by both eyes, whose z/w differ only by the stereo shear.
 * Sampling every k-th vertex bounds the cost at 32 vertices.
 * Out of line: only fog mode 2 draws call it, and c3d_native_stage_mat runs for every draw. */
static __attribute__((noinline)) int c3d_nat_fog_alpha(const void *v, int vf, int n, const float *mp)
{
    C3D_Mtx mvp, mono;
    float sum = 0.0f;
    int i, cnt = 0, step, out;
    if (!v || n <= 0 || !mp) return -1;
    c3d_native_tf_mono(&mono);
    c3d_native_mvp(&mvp, mp, &mono);
    step = (n > 32) ? (n / 32) : 1;
    for (i = 0; i < n; i += step) {
        float x, y, z, cw, cz;
        if (vf == TGFX3DS_VF_MESH) {
            const TGfxVtxN64 *p = &((const TGfxVtxN64 *) v)[i];
            x = (float) p->x; y = (float) p->y; z = (float) p->z;
        } else {
            const TGfxVtxDyn *p = &((const TGfxVtxDyn *) v)[i];
            x = p->x; y = p->y; z = p->z;
        }
        cw = mvp.r[3].x * x + mvp.r[3].y * y + mvp.r[3].z * z + mvp.r[3].w;
        cz = mvp.r[2].x * x + mvp.r[2].y * y + mvp.r[2].z * z + mvp.r[2].w;
        if (cw == 0.0f) continue;
        /* ★ 3DS-6: c3d_native_mvp now yields PICA-range z/w ([-1,0]); c3d_fog_factor is the REFERENCE
         * expression, which indexes fog with the GL/N64-range z/w ([-1,+1], near=-1 far=+1). Convert
         * back so this per-draw reduction scores the same factor the per-vertex Fast3D arm bakes. */
        sum += c3d_fog_factor(2.0f * (cz / cw) + 1.0f) * 255.0f;
        cnt++;
    }
    if (!cnt) return -1;
    out = (int) (sum / (float) cnt + 0.5f);
    if (out < 0) out = 0;
    if (out > 255) out = 255;
    return out;
}

#define MAX_NAT_MATS 256         /* initial record capacity; grows on demand */
#define MAX_NAT_MATS_HARD 16384  /* growth ceiling: the command queue's own (MAX_DRAW_CMDS) */
/* ★★★ 3DS-6 (iter 156) — THE LIGHT SET IS MODELVIEW-DEPENDENT, SO IT MUST BE FROZEN WITH THE DRAW.
 * `tgfx_native_set_lights` publishes `rsp.current_lights_coeffs`, and those coeffs are NOT the light's
 * stored direction: `calculate_normal_dir` transforms `light->dir` by the CURRENT modelview and
 * normalises (gfx_pc.cpp:1435-1440), recomputed whenever a MODELVIEW matrix lands (:1534,
 * `rsp.lights_changed = 1`). So the object-space light direction a draw must be shaded with belongs to
 * THAT draw's transform, and it is published at the record-time marker.
 * The two arms then differ in WHEN they consume it: the GL arm applies the staged draw inline, inside the
 * `gfx_flush()` that follows the marker (tgfx_common.c:902 <- gfx_pc.cpp marker handler), so it reads the
 * coeffs of its own draw; this backend is record/REPLAY, so `tgfx_c3d_apply_native_draw` runs at the end
 * of the frame (gfx_citro3d.cpp:3139) and every native draw would read the LAST marker's coeffs — i.e. one
 * object's rotation applied to every other object. With `thelight` = ambient 0x38 + white 0xFF directional
 * (dlists.c:24), shade is `56 + 255*max(n.l,0)` clamped, so a wrongly-rotated direction does not perturb a
 * lit part by a few levels: it flips it between the ambient-only 0.22 and 1.0 — a ±200-level step whose
 * SIGN depends on which way that part's normals face. That is the measured shape of the `cc=13`
 * (SHADE-using) outliers (findings/3ds6-the-covering-set-is-refuted-...-§4), and it is why the unlit
 * `cc=12` world is not affected at all. Same argument for the reflect-map axes (TEXGEN), which the marker
 * publishes from the same modelview.
 * Frozen at RECORD like the plan, for the same reason the plan is (see the staging comment). */
typedef struct {
    int   n;              /* s_light_n at record (includes the ambient slot at n-1) */
    float dir[4][3];      /* object-space direction coeffs, already /127 + normalised */
    float col[4][3];      /* 0..255 */
    float amb[3];         /* 0..255 */
    int   lk_valid;       /* the reflect-map axes were live at record */
    float lk[2][3];
} C3dLitSet;
/* ---- the plan pool ----
 * A plan is a pure function of the material key and of the draw state c3d_plan_build reads
 * (C3dPlanKey), so it is built once and kept across frames. No draw looks one up: a mesh remembers the
 * pool slot of its previous draw (C3dMesh.pm), the dynamic transport remembers its own (s_dyn_pm), and
 * a draw whose key equals that slot's key uses the slot as it is. Only a draw whose key changed asks
 * the pool (c3d_plan_intern). Records name slots by index: the pool may move when it grows. */
typedef struct {
    uint16_t combine, render;            /* TGfxMaterialKey */
    uint32_t flags;
    int      fogm;                       /* the fog mode asked of the planner, 0 = none */
    uint8_t  cy2, dt, du, dc;            /* 2-cycle; depth test, write, compare */
    uint8_t  dsp, zm;                    /* depth source prim; z mode */
    uint8_t  fog_rgb[3], pad[3];         /* fog colour, then slope and offset: zero unless fogm */
    int16_t  fmul, foff;
} C3dPlanKey;
_Static_assert(sizeof(C3dPlanKey) == 28, "C3dPlanKey is compared and hashed as 7 words, no padding");
typedef struct { C3dPlanKey key; C3dMatPlan plan; } C3dPlanSlot;
#include "tgfx_matreg.h"
#define C3D_PLAN_MAX  512         /* pool ceiling (power of two); a draw that needs slot 513 is rejected */
_Static_assert(C3D_PLAN_MAX < 0xFFFF, "a pool slot index (+1) fits s_plan_tab, C3dPlanMemo.plan and C3dNatMat.plan_i (uint16_t)");
#define C3D_PLAN_TRIM 256         /* a pool above this is emptied at the frame boundary */
static C3dPlanSlot *s_plans;
static int          s_nplans, s_capplans;
static uint16_t     s_plan_tab[C3D_PLAN_MAX * 2];   /* open addressing over s_plans: slot + 1, 0 = empty */
static uint32_t     s_plan_gen = 1;      /* a memo of another generation is dead */
static C3dPlanMemo  s_dyn_pm;            /* the dynamic transport's previous plan */
static C3dPlanMemo  s_shell_pm;          /* the same for the near shell of a mesh */

static void c3d_plan_pool_reset(void)
{
    s_nplans = 0;
    memset(s_plan_tab, 0, sizeof s_plan_tab);
    s_plan_gen++;
}

/* The fog mode a draw of `m` asks of the planner: the material and the draw's fog bits decide. */
static int c3d_plan_fogm(const TGfxMaterial *m)
{
    return c3d_mat_wants_fog(m) ? 1 : 0;
}

/* c3d_plan_build for a draw of `m` under the state published for it. */
static void c3d_plan_build_now(const TGfxMaterial *m, int fogm, C3dMatPlan *p)
{
    c3d_plan_build(m, g_turok_cc_selectors[m->key.combine], s_cycle_2cyc,
                   s_dp_test, s_dp_write, s_dp_cmp, fogm,
                   s_dp_srcprim, s_dp_zmode, p);
}

/* Find or build the pool slot for `k`. Returns its index, or -1 when the pool is full or the heap
 * refuses. Runs only for a draw whose key differs from its memo's. */
/* #25 diagnostic: why a plan was refused, and the largest pool seen. A refusal at the ceiling and a refusal
 * because the heap would not grow were indistinguishable from a record-table refusal in the log. */
static unsigned s_plan_refused_cap, s_plan_refused_heap, s_plan_peak;
static __attribute__((noinline)) int c3d_plan_intern(const C3dPlanKey *k, const TGfxMaterial *m)
{
    const unsigned mask = C3D_PLAN_MAX * 2 - 1;
    unsigned slot = matreg_finish(matreg_hash_words(MATREG_SEED, k, sizeof *k), 0) & mask;
    C3dPlanSlot *s;
    for (; s_plan_tab[slot]; slot = (slot + 1) & mask)
        if (memcmp(&s_plans[s_plan_tab[slot] - 1].key, k, sizeof *k) == 0) return (int) s_plan_tab[slot] - 1;
    if (s_nplans >= s_capplans) {
        int nc = s_capplans ? s_capplans * 2 : 32;
        C3dPlanSlot *np;
        if (nc > C3D_PLAN_MAX) nc = C3D_PLAN_MAX;
        if (s_nplans >= nc) { s_plan_refused_cap++; return -1; }
        np = (C3dPlanSlot *) realloc(s_plans, (size_t) nc * sizeof *np);
        if (!np) { s_plan_refused_heap++; return -1; }
        s_plans = np; s_capplans = nc;
    }
    s = &s_plans[s_nplans];
    memcpy(&s->key, k, sizeof *k);
    c3d_plan_build_now(m, k->fogm, &s->plan);
    s_plan_tab[slot] = (uint16_t) (s_nplans + 1);
    if ((unsigned) s_nplans + 1u > s_plan_peak) s_plan_peak = (unsigned) s_nplans + 1u;
    return s_nplans++;
}

/* The pool slot holding the plan for a draw of `m` (the canonical material) under the state published
 * for it, or -1. `pm` is the memo of the draw's source. */
static int c3d_plan_get(C3dPlanMemo *pm, const TGfxMaterial *m)
{
    C3dPlanKey k;
    int pi;
    memset(&k, 0, sizeof k);
    k.combine = m->key.combine; k.render = m->key.render; k.flags = m->key.flags;
    k.fogm = c3d_plan_fogm(m);
    k.cy2 = (uint8_t) (s_cycle_2cyc ? 1 : 0);
    k.dt = (uint8_t) (s_dp_test ? 1 : 0); k.du = (uint8_t) (s_dp_write ? 1 : 0);
    k.dc = (uint8_t) (s_dp_cmp ? 1 : 0);
    k.dsp = (uint8_t) (s_dp_srcprim ? 1 : 0); k.zm = (uint8_t) s_dp_zmode;
    if (k.fogm) {
        k.fog_rgb[0] = s_fog_rgba[0]; k.fog_rgb[1] = s_fog_rgba[1]; k.fog_rgb[2] = s_fog_rgba[2];
        k.fmul = (int16_t) s_fog_mul; k.foff = (int16_t) s_fog_off;
    }
    if (pm->gen == s_plan_gen && memcmp(&s_plans[pm->plan].key, &k, sizeof k) == 0) {
        pi = pm->plan;
    } else {
        pi = c3d_plan_intern(&k, m);
        if (pi < 0) return -1;
        pm->gen = s_plan_gen; pm->plan = (uint16_t) pi;
    }
    return pi;
}

/* One record per queued native draw: the pool slot of its plan, its own fog factor, the canonical
 * material and the light set it was staged with. Nothing is keyed or shared: the apply shadows GPU
 * state by value (c3d_mat_apply, c3d_native_upload), so equal records emit the same commands whether
 * or not they are one record. */
typedef struct {
    uint16_t     plan_i;      /* pool slot of the draw's plan */
    int16_t      fog_alpha;   /* the draw's factor for a fog-mode-2 plan (0..255), else -1 */
    TGfxMaterial mat;         /* canonical */
    C3dLitSet    lit;         /* written for a lit or texgen material */
} C3dNatMat;
#define C3D_NM_PLAN(e) (&s_plans[(e)->plan_i].plan)
/* The table grows geometrically to MAX_NAT_MATS_HARD; beyond that draws are rejected and counted
 * (s_nat_mat_rejects), never silently dropped. */
static C3dNatMat *s_nat_mats;
static int       s_nat_mat_count;
static int       s_nat_mat_cap;
static unsigned  s_nat_mat_rejects;
/* Per-frame ordinal of the staged draw (1-based) and the cap on the "NO PLAN" boot-log line; both
 * are cleared at the frame boundary so a debug line names this frame's draws. */
static int       s_frame_draw;
static int       s_noplan_log;
/* The near-plane leg (see tgfx_draw_mesh_mvp): draws dropped / counted, cleared per frame.
 * ★ todo-23 F5 nit resolved: `s_near_skip` / `s_near_strad` count DRAWS, not triangles. The triangle
 * count the clipper already computed was being thrown away (`behind_tris` written, never read), so it now
 * lands in `s_near_btri` and is printed on the census line — the two units are named separately rather
 * than one counter silently meaning two things. `s_near_skip` and `s_near_strad` are DISJOINT: a draw whose
 * straddle cut leaves nothing surviving is counted in `s_near_skip` only (todo-23 verifier fix — the mesh
 * path used to credit `s_near_strad` before the cut, so such a draw landed in both columns). */
static int       s_near_skip, s_near_strad, s_near_btri;

/* The port's RENDER frame index (port/src/turok_gfx.c) — the index `turok.cfg capture_frame` and the
 * PC `TUROK_CAPTURE_FRAME` are both keyed to, so a per-frame instrument can name the captured frame. */
extern int turokGfxRenderFrame(void);

/* Called by gfx_citro3d.cpp beside `sNatDrawCount = 0`: the material records are per frame. */
/* Frame-scoped texture owner: staged draws adopt their textures under this token so a texture named by
 * a queued draw keeps a reference while its cmds can still run. The owner flush (tgfx_native_end_frame)
 * runs after C3D_FrameEnd, while the GPU executes this frame. The token is released by this reset, after
 * the next C3D_FrameBegin(SYNCDRAW) has waited for that frame, and the release is only QUEUED; the refs
 * drop at the following owner flush, after that frame's staged draws have re-adopted what they still
 * use. tgfx_tex_release defers an image held in the current generation (c3d_tex_free_image). */
static const char s_frame_tex_owner_token;
#define C3D_FRAME_TEX_OWNER ((const void *) &s_frame_tex_owner_token)
/* Advanced each time the frame owner is released. The ledger keeps one record per (owner, handle), so
 * once the frame owner holds a texture every further adopt until that release finds the record and
 * changes nothing: a texture stamped with the current value needs no ledger call. A texture slot is
 * zeroed when it is created, and 0 is never the current value. */
static uint32_t s_tex_hold = 1;

/* Does the GL arm sample this material through a mip chain (gl/05_material.inc, tgfx_bind_material)? */
static int c3d_mat_mips(const TGfxMaterial *m) { return !(m->key.flags & (TGFX_MF_NO_MIP | TGFX_MF_TEX_POINT)); }
/* Give `t` a mip chain, at the first draw that wants one: most draws set NO_MIP and the chain costs a
 * third more linear memory. Without the memory the texture keeps level 0. */
static void c3d_tex_mips(C3dTex *t)
{
    C3D_Tex full;
    if (t->mips || !t->ok || t->w != t->pw || t->h != t->ph || C3D_TexCalcMaxLevel(t->pw, t->ph) < 1) return;
    if (!c3d_tex_retire_reserve() || !C3D_TexInitMipmap(&full, (u16) t->pw, (u16) t->ph, GPU_RGBA8)) {
        t->mips = -1;    /* not again on every draw; the next upload of the image tries once more */
        return;
    }
    memcpy(full.data, t->tex.data, t->tex.size);
    C3D_TexGenerateMipmap(&full, GPU_TEXFACE_2D);
    C3D_TexFlush(&full);
    c3d_tex_retire(t);
    t->tex = full;
    t->mips = full.maxLevel;
    tgfx_resid_set_bytes(TGFX_RK_TEX, c3d_tex_slot(t), TGFX_HEAP_GPU, C3D_TexCalcTotalSize(full.size, full.maxLevel));
    tgfx_c3d_texbind_invalidate();
}
/* A queued draw names texture `h`: keep it resident and alive until the frame's cmds have executed.
 * Only a handle naming a live backend slot is held. */
static void c3d_tex_hold(TGfxTex h)
{
    int ti = (int) h - 1;
    C3dTex *t;
    if (ti < 0 || ti >= s_ntex || !s_textures[ti].used) return;
    t = &s_textures[ti];
    tgfx_resid_use(TGFX_RK_TEX, ti, s_texpool_frame);   /* a texture a queued draw names is never evicted */
    if (t->held != s_tex_hold) {
        t->held = s_tex_hold;
        if (tgfx_owner_adopt_as(C3D_FRAME_TEX_OWNER, TGFX_RES_TEX, (uint32_t) h)) t->refs++;
    }
}

void tgfx_c3d_native_frame_reset(void)
{
    HWI_COUNT(mats, s_nat_mat_count);       /* read before the clear below */
    HWI_COUNT(behind, s_near_skip);
    tgfx_owner_release(C3D_FRAME_TEX_OWNER);
    s_tex_hold++;
    c3d_texpool_frame();
    c3d_ret_reclaim();
    /* A draw refused by the record table or the plan pool (ceiling or heap) is
     * counted in s_nat_mat_rejects and otherwise leaves only a capped NO PLAN line.
     * Report every change in the rejection total at the frame boundary (the
     * boot log itself is debug-gated, so play builds stay silent). */
    { static unsigned s_rej_reported, s_plan_reported_pk, s_plan_reported_rf;
      if (s_nat_mat_rejects != s_rej_reported) {
          char lb[160];
          snprintf(lb, sizeof lb, "[tgfx3ds] natmat rejects=%u cap=%d live=%d",
                   s_nat_mat_rejects, s_nat_mat_cap, s_nat_mat_count);
          plat3dsBootLog(lb);
          s_rej_reported = s_nat_mat_rejects;
      }
      /* #25: report a new pool peak (in steps of 64) or any plan refusal; silent otherwise */
      if ((s_plan_peak >= s_plan_reported_pk + 64u) || (s_plan_refused_cap + s_plan_refused_heap) != s_plan_reported_rf) {
          char lb[160];
          snprintf(lb, sizeof lb, "[tgfx3ds] plans peak=%u refusedCap=%u refusedHeap=%u (ceiling %d)",
                   s_plan_peak, s_plan_refused_cap, s_plan_refused_heap, C3D_PLAN_MAX);
          plat3dsBootLog(lb);
          s_plan_reported_pk = s_plan_peak; s_plan_reported_rf = s_plan_refused_cap + s_plan_refused_heap;
      } }
    s_nat_mat_count = 0;
    /* No record names a pool slot here, so this is where the pool may be emptied when it has
     * outgrown C3D_PLAN_TRIM (fog fades mint keys every frame). */
    if (s_nplans > C3D_PLAN_TRIM) c3d_plan_pool_reset();
    /* ★ todo-23 F5 — NEAR-CLIP CENSUS (the CPU straddle clip is now IMPLEMENTED, plan §8 F5 option a).
     * Both native transports classify against the interpreter's eye plane with the SHARED guard-band
     * predicate `D = z + w*(1+TGFX_NEAR_GB) >= 0` (tgfx_mesh_near_state / c3d_clip_*_object ->
     * tgfx_common.c, the same clipper the GL arm and the T1/T2 TUROK_CLIPCENSUS use — that census is
     * UNCHANGED by this item):
     *   BEHIND  (mesh: all 8 AABB corners fail; dyn: wholly behind after the cut) -> dropped, counted
     *           in s_near_skip. The mesh AABB drop is EXACT, not conservative.
     *   STRADDLE (mixed) -> CUT on the CPU in object space (c3d_clip_mesh_object / c3d_clip_dyn_object)
     *           and the survivors re-submitted; counted in s_near_strad, with the wholly-behind
     *           triangles it dropped counted in s_near_btri (see the census line: strad/behind are DRAWS,
     *           btri is TRIANGLES dropped inside a clipped draw). This is the parity leg with the
     *           GL arm's build_clipped (gl/07_draw_mesh.inc:113-197): the affine transform reproduces the
     *           clip-space cut vertex in exact float (the s16 mesh transport then requantizes it, so the
     *           submitted mesh vertex is a bounded APPROXIMATION — see the F5 block below), so NO new
     *           PICA attribute variant or shader change is needed (the
     *           clip-space submission variant GL uses — a float-x4 attribute + a `pre_xform` shader bool,
     *           TGFX3DS_VF_MESHF-class — is deliberately NOT taken here; it lives in gfx_citro3d.cpp +
     *           tgfx_native.v.pica + turok_gfx.h, outside this item's file set, and is unnecessary for
     *           object-space clipping). The count makes "this frame clipped a straddler" a logged fact.
     *           The counters count DRAWS (strad/behind) plus the triangles dropped inside a clipped
     *           draw (btri); they are not a triangle census of the frame and must not be read as one.
     *           strad and behind are DISJOINT (todo-23 verifier fix): a straddling draw whose cut leaves
     *           nothing is counted in s_near_skip ONLY — it used to be counted in both, because strad was
     *           credited before the cut — and s_near_btri is credited before that survival test, so no
     *           dropped triangle is lost by the reclassification.
     * compile-only / NOT_TESTED: no device, no link; the cut geometry is proven by the host model
     * clip_model.py and the boot selftest c3d_nearclip_object_selftest. */
    { extern int g_cfg_debug;
      if (g_cfg_debug && (s_near_strad || s_near_skip)) {
          char lb[128];
          snprintf(lb, sizeof lb,
                   "[tgfx3ds] near: strad=%d behind=%d btri=%d (draws; btri=tris dropped in clipped draws)",
                   s_near_strad, s_near_skip, s_near_btri);
          plat3dsBootLog(lb);
      } }
    s_near_skip = 0; s_near_strad = 0; s_near_btri = 0;
    s_frame_draw = 0; s_noplan_log = 0;
}

/* Grow the record table. Records are addressed by index, so a move is safe at any point of the frame.
 * Returns 0 (and counts the rejection) at the ceiling or when the heap refuses. */
static int c3d_nat_mats_grow(void)
{
    int nc = s_nat_mat_cap ? s_nat_mat_cap * 2 : MAX_NAT_MATS;
    C3dNatMat *nm;
    if (nc > MAX_NAT_MATS_HARD) nc = MAX_NAT_MATS_HARD;
    if (s_nat_mat_count >= nc) { s_nat_mat_rejects++; return 0; }
    nm = (C3dNatMat *) realloc(s_nat_mats, (size_t) nc * sizeof(C3dNatMat));
    if (!nm) { s_nat_mat_rejects++; return 0; }
    s_nat_mats = nm; s_nat_mat_cap = nc;
    { static int s_growlog; if (s_growlog++ < 8) { char lb[128];
        snprintf(lb, sizeof lb, "[tgfx3ds] natmat records grew to %d entries", nc);
        plat3dsBootLog(lb); } }
    return 1;
}

/* Build the material record of a queued native draw. Returns its 1-based index (0 = not stageable),
 * which is what the queued cmd carries. `v`/`n`/`mp` are the draw's vertices (format `vf`,
 * TGFX3DS_VF_*) and matrix: the per-draw fog factor is a function of them. */
static int c3d_native_stage_mat(C3dPlanMemo *pm, const TGfxMaterial *m, const void *v, int vf, int n,
                                const float *mp)
{
    C3dNatMat *e;
    const C3dMatPlan *p;
    int i, pi;
    if (!m || m->key.combine >= TGFX_CC_COUNT) return 0;
    if (s_nat_mat_count >= s_nat_mat_cap && !c3d_nat_mats_grow()) return 0;
    e = &s_nat_mats[s_nat_mat_count];
    /* The canonical material: fields are copied one by one into a zeroed record. Producers build
     * TGfxMaterial on the stack and may leave tex1 and the padding after prim_lod unset; tex1 survives
     * only when TGFX_MF_TEX1 says the combiner samples TEXEL1, so stack residue never becomes an
     * owner-ledger handle or a unit-1 binding. */
    memset(&e->mat, 0, sizeof e->mat);
    e->mat.key = m->key;
    e->mat.tex = m->tex;
    e->mat.tex1 = (m->key.flags & TGFX_MF_TEX1) ? m->tex1 : TGFX_NULL;
    memcpy(e->mat.prim, m->prim, sizeof e->mat.prim);
    memcpy(e->mat.env, m->env, sizeof e->mat.env);
    e->mat.prim_lod = m->prim_lod;
    e->mat.tex_scale_s = m->tex_scale_s;
    e->mat.tex_scale_t = m->tex_scale_t;
    e->mat.tex_q_s = m->tex_q_s;
    e->mat.tex_q_t = m->tex_q_t;
    m = &e->mat;
    pi = c3d_plan_get(pm, m);
    if (pi < 0) { s_nat_mat_rejects++; return 0; }
    e->plan_i = (uint16_t) pi;
    p = &s_plans[pi].plan;
    /* The per-draw fog factor, only for the plan that needs it (fog mode 2). */
    e->fog_alpha = -1;
    if (p->fog == 2) e->fog_alpha = (int16_t) c3d_nat_fog_alpha(v, vf, n, mp);
    /* The light set and the reflect-map axes published for this draw: they depend on its modelview,
     * so they are frozen here (see C3dLitSet). The apply reads them only under these two flags. */
    if (m->key.flags & (TGFX_MF_LIGHTING | TGFX_MF_TEXGEN)) {
        e->lit.n = s_light_n;
        e->lit.amb[0] = s_lit_amb[0]; e->lit.amb[1] = s_lit_amb[1]; e->lit.amb[2] = s_lit_amb[2];
        for (i = 0; i < 4; i++) {
            e->lit.dir[i][0] = s_lit_coeff[i][0]; e->lit.dir[i][1] = s_lit_coeff[i][1];
            e->lit.dir[i][2] = s_lit_coeff[i][2];
            e->lit.col[i][0] = s_lit_col[i][0];   e->lit.col[i][1] = s_lit_col[i][1];
            e->lit.col[i][2] = s_lit_col[i][2];
        }
        e->lit.lk_valid = s_lookat_valid;
        memcpy(e->lit.lk, s_lookat, sizeof e->lit.lk);
    }
    s_nat_mat_count++;
    /* Hold this draw's textures until the queued cmds have executed (see C3D_FRAME_TEX_OWNER): a
     * texture whose creating owner is evicted between staging and execution would otherwise be freed
     * and the draw would sample nothing. */
    if (m->tex > TGFX_NULL) {
        c3d_tex_hold(m->tex);
        if (c3d_mat_mips(m) && (int) m->tex <= s_ntex) c3d_tex_mips(&s_textures[(int) m->tex - 1]);
    }
    if ((m->key.flags & TGFX_MF_TEX1) && m->tex1 > TGFX_NULL) c3d_tex_hold(m->tex1);
    return s_nat_mat_count;
}

/* Apply a retained material and upload this draw's vertex uniforms. Called by replayRange at REPLAY
 * time with the frame's render target bound and this cmd's viewport already set.
 * `tfm` is the eye transform of the pass being replayed (3DS-5a). */
/* ★ 3DS-7c — "this replayed draw is 2-D". Set by the replay (gfx_citro3d.cpp) immediately before
 * `tgfx_c3d_apply_native_draw` for a cmd carrying TGFX3DS_NATF_2D, cleared right after. It exists
 * instead of a fourth parameter because the ONE thing it changes inside the material apply is the
 * half-texel centre bias lane, and threading a flag through the signature for a single
 * `bs = bt = 0` would make every caller state a 2-D-ness it may not have. Reset to 0 at the end
 * of every apply, so a later 3-D draw can never inherit it. */
static int s_nd2d;
void tgfx_c3d_native_draw_2d(int on) { s_nd2d = on ? 1 : 0; }

/* Per-draw texture-bind dedup (the Forsaken draw-dedupe pattern, 0b5f1726 there):
 * consecutive native draws that bind the same unit-0 texture with the same
 * wrap/filter/LOD re-assert nothing - the GPU holds the binding, and the wrap/
 * filter values live on the shared texture object, which only the bind site in
 * tgfx_c3d_apply_native_draw writes. The replay drops this shadow wherever a
 * non-native draw may have bound unit 0 (tgfx_c3d_texbind_invalidate, called
 * from gfx_citro3d's replay at pass start and after every Fast3D draw).
 * Measured on the appliance temple scene: staging 358 -> 258 ms (same frame
 * #94 A/B); the saving is the skipped TexBind command traffic plus the
 * unconditional TexSetWrap/TexSetFilter writes this replaces. */
static const void *s_bind0_tex;
static int s_bind0_ws, s_bind0_wt, s_bind0_f, s_bind0_mips;
void tgfx_c3d_texbind_invalidate(void) { s_bind0_tex = NULL; }

/* Explicit vertex-program ownership, shared by this backend and the replay in
 * gfx_citro3d.cpp. Until now every native apply called C3D_BindProgram
 * unconditionally. Citro3D avoids the shader-code reconfigure for a same-program
 * bind, but still reloads embedded float constants and re-dirties bool uniforms:
 * host measurement with the assembled shaders put a redundant bind at 98 -> 42
 * words, a 224-byte saving per repeated native draw per eye. The replay already
 * keeps the native program selected across consecutive draws; this owner makes
 * the native side obey the same rule. Compatibility selections made by the
 * replay must call the note function so the next native draw re-selects once. */
static int s_prog_native;
void tgfx_c3d_program_bind_native(void)
{
    if (!s_prog_native) {
        C3D_BindProgram(&s_nat_prog);
        s_prog_native = 1;
    }
}
void tgfx_c3d_program_note_compat(void) { s_prog_native = 0; }
int tgfx_c3d_program_is_native(void) { return s_prog_native; }

/* Make the next native draws re-send everything they read: material state, every uniform block and
 * the program. The stereo replay records the left eye's command list once and submits it again for
 * the right eye, so that list must not depend on GPU state written before it. The caller selects the
 * compatibility program next, which leaves a program switch pending whichever program draws first.
 * Returns 0 when the native program is not ready. */
int tgfx_c3d_native_list_begin(void)
{
    if (!s_nat_ready) return 0;
    tgfx_mat_invalidate();
    s_upl_valid = 0;
    C3D_BindProgram(&s_nat_prog);
    s_prog_native = 1;
    return 1;
}

int tgfx_c3d_apply_native_draw(int matIdx, const float *mp, const void *tfm)
{
    C3D_Mtx mono;
    float uvx[3][4], tgv[2][4], lights[9][4];
    const C3dNatMat *nm;
    const C3dMatPlan *pl;
    const void *gtex = NULL;
    float us = 1.0f, vs = 1.0f, bs = 0.0f, bt = 0.0f;
    float qs, qt, ss, st;
    int uv_quant = 0, texgen_en = 0, light_en = 0, fog_en = 0, ti;
    if (!s_nat_ready || !mp) return 0;
    if (matIdx <= 0 || matIdx > s_nat_mat_count) return 0;
    nm = &s_nat_mats[matIdx - 1];
    pl = C3D_NM_PLAN(nm);
    /* Explicit required-texture policy: a material that names a texture but has
     * no GPU image (permanent rejection, transient OOM, not yet hydrated) must
     * not be drawn against whatever texture happens to remain bound on unit 0.
     * Return 0 before touching GPU state and let the replay skip the draw -
     * the same missing-texture = no-show rule the Fast3D arm states. */
    if (nm->mat.tex > TGFX_NULL) {
        const void *needtex = NULL; float nus = 1.0f, nvs = 1.0f;
        if (!tgfx_c3d_tex_gpu(nm->mat.tex, &needtex, &nus, &nvs) || !needtex) {
            s_nd2d = 0;
            s_texpool_untex++;
            return 0;
        }
    }
    if (!tfm) { c3d_native_tf_mono(&mono); tfm = &mono; }
    /* TEV + blend/depth/cull/alpha from the material's own plan (3DS-2), with the folded constant. */
    c3d_mat_apply(pl, &nm->mat, nm->fog_alpha);
    ti = (int) nm->mat.tex - 1;
    if (nm->mat.tex > TGFX_NULL) tgfx_c3d_tex_gpu(nm->mat.tex, &gtex, &us, &vs);
    if (gtex) {
        /* Bind dedup: same texture + wrap + filter as the previous native draw means the
         * GPU already holds this binding and the shared texture object already carries these
         * params (only this site writes them) - skip the re-assert and the TexBind entirely. */
        GPU_TEXTURE_FILTER_PARAM fbind = (nm->mat.key.flags & TGFX_MF_TEX_POINT)
                                     ? (GPU_TEXTURE_FILTER_PARAM) GPU_NEAREST
                                     : (GPU_TEXTURE_FILTER_PARAM) GPU_LINEAR;
        const int mips = c3d_mat_mips(&nm->mat) && s_textures[ti].mips > 0 ? s_textures[ti].mips : 0;
        int bind_stale = (gtex != s_bind0_tex || pl->wrap_s != s_bind0_ws || mips != s_bind0_mips
                          || pl->wrap_t != s_bind0_wt || (int) fbind != s_bind0_f);
        if (bind_stale) {
        /* ★ 3DS-6 (iter 130) — re-assert THIS draw's wrap BEFORE the bind, because the parameter lives on
         * the shared (content-hash keyed) texture object and the previous draw may have left its own
         * there. Unconditional rather than deduped, exactly like the Fast3D arm's replay re-assert
         * (gfx_citro3d.cpp:2775): the shadow would have to be keyed by (texture, wrapS, wrapT) and the
         * mutation is a couple of ALU ops on a word, so a shadow here buys nothing and can go stale. */
        C3D_TexSetWrap((C3D_Tex *) gtex, (GPU_TEXTURE_WRAP_PARAM) pl->wrap_s,
                                        (GPU_TEXTURE_WRAP_PARAM) pl->wrap_t);
        /* ★ 3DS-6 (iter 181) — THE PER-DRAW SAMPLER FILTER (`nativepoint 1`). Same site and same reason
         * as the wrap pair directly above: the filter is a property of the
         * shared `C3D_Tex`, so the material's `TGFX_MF_TEX_POINT` cannot live at create time — whichever
         * draw wrote it last would own it. The reference resolves the bit per draw from `other_mode_h`
         * and re-applies it before its own bind (gfx_citro3d.cpp:1809-1814).
         * ★ ARMED ⇒ ASSERTED FOR BOTH STATES: skipping the LINEAR case would leave a point draw's
         * GPU_NEAREST on the texture for the next linear draw — the same shared-object trap the wrap
         * comment names.
         * ★ The flag-driven assert is now UNCONDITIONAL (it was gated on the `nativepoint` cfg
         * lever): both reference arms resolve this bit per draw with no off switch — GL from the
         * material flag at bind (tgfx_gl.c, `TGFX_MF_TEX_POINT` => NEAREST), the GBI Citro3D arm
         * from `other_mode_h` before its bind (gfx_citro3d.cpp:2700) — so a native build that
         * sampled a point material LINEARLY by default could never match either on the HUD/font
         * draws that carry the flag. The lever global is left in config for the boot-log record;
         * it no longer gates the assert. */
        {
            GPU_TEXTURE_FILTER_PARAM f = (nm->mat.key.flags & TGFX_MF_TEX_POINT)
                                         ? (GPU_TEXTURE_FILTER_PARAM) GPU_NEAREST
                                         : (GPU_TEXTURE_FILTER_PARAM) GPU_LINEAR;
            C3D_TexSetFilter((C3D_Tex *) gtex, f, f);
            C3D_TexSetFilterMipmap((C3D_Tex *) gtex, GPU_LINEAR);
            ((C3D_Tex *) gtex)->maxLevel = (u8) mips;
        }
        C3D_TexBind(0, (C3D_Tex *) gtex);
        s_bind0_tex = gtex; s_bind0_ws = pl->wrap_s; s_bind0_wt = pl->wrap_t;
        s_bind0_f = (int) fbind; s_bind0_mips = mips;
        }
    }
    /* ★ 3DS-7c — UNIT 1, the second TILE. Until now this backend bound unit 0 only, so a material that
     * named `TEXEL1` had to be mapped onto unit 0 (see the `c3d_plan_stage` note at :1349) — correct for
     * the world, whose `G_CC_TRILERP` names a tile it does not have, and WRONG for the one seam that
     * genuinely uses two tiles: the HUD's two-unit glyph combiner (`G_CC_MULTIBIT_ALPHA`, staged by
     * onscrn.c as `TGFX_CC_MULTIBIT_ALPHA_PASS2` + `TGFX_MF_TEX1`). S10 becomes native on this backend in
     * this change, so the bind lands with it — the vertex stage already writes `outtc1` (same uv, exactly
     * as the RDP drives both tiles from one s/t) and `c3d_plan_stage` already resolves a `C3D_S_TEX1`
     * selector to `GPU_TEXTURE1`, so the missing half was this one register write. The per-draw wrap
     * re-assert is unconditional for the same reason as unit 0's: the parameters live on a texture object
     * shared by content hash. A material without `TEX1` leaves unit 1 alone — its plan never reads
     * `GPU_TEXTURE1`, so a stale binding there cannot substitute a texture. */
    if ((nm->mat.key.flags & TGFX_MF_TEX1) && nm->mat.tex1 > TGFX_NULL) {
        const void *gtex1 = NULL;
        float us1 = 1.0f, vs1 = 1.0f;
        tgfx_c3d_tex_gpu(nm->mat.tex1, &gtex1, &us1, &vs1);
        if (gtex1) {
            C3D_TexSetWrap((C3D_Tex *) gtex1, (GPU_TEXTURE_WRAP_PARAM) pl->wrap_s,
                                        (GPU_TEXTURE_WRAP_PARAM) pl->wrap_t);
            /* Same per-draw point/linear assert as unit 0 (the GBI arm asserts filt1 too). */
            {
                GPU_TEXTURE_FILTER_PARAM f = (nm->mat.key.flags & TGFX_MF_TEX_POINT)
                                             ? (GPU_TEXTURE_FILTER_PARAM) GPU_NEAREST
                                             : (GPU_TEXTURE_FILTER_PARAM) GPU_LINEAR;
                C3D_TexSetFilter((C3D_Tex *) gtex1, f, f);
            }
            C3D_TexBind(1, (C3D_Tex *) gtex1);
        }
    }
    memset(uvx, 0, sizeof uvx); memset(tgv, 0, sizeof tgv); memset(lights, 0, sizeof lights);
    /* ---- 3DS-3d: the UV path, transcribed from tgfx_gl.c:1362-1395 so the two arms are ONE function ----
     * scale  = the material's u_texScale (multU/multV folded with the tile SHIFT) x the padded-dimension
     *          correction (us/vs = w/pw, h/ph), exactly as the 3DS-4 probe does it;
     * bias   = the half-TEXEL centre offset the interpreter adds before dividing by the texture size
     *          (gfx_pc.cpp:2072-2079). In padded-normalised texture space 0.5/w x (w/pw) == 0.5/pw, so the
     *          bias lane is 0.5/pw directly and needs no second correction.
     * quant  = Fast3D's integer-texel truncation: floor(s * q) * (tex_scale/q). q == 0 on either axis
     *          means "no quantizer" (the GL arm requires BOTH, so this arm must too). */
    uvx[0][0] = nm->mat.tex_scale_s * us;
    uvx[0][1] = nm->mat.tex_scale_t * vs;
    if (gtex && ti >= 0 && ti < s_ntex) {
        if (s_textures[ti].pw > 0) bs = 0.5f / (float) s_textures[ti].pw;
        if (s_textures[ti].ph > 0) bt = 0.5f / (float) s_textures[ti].ph;
    }
    /* ★ 3DS-7c — the 2-D (texrect twin) convention: NO half-texel centre bias. The interpreter builds a
     * texrect's four verts straight from the U10.2 coordinates and samples the texel corner
     * (gfx_pc.cpp gfx_dp_texture_rectangle; the GL arm zeroes its uvBias for the same draw class at
     * tgfx_gl.c:2785). A 3-D draw keeps the bias — its texcoords are continuous and the half-texel
     * centre is what the reference's `+0.5f` corner->centre correction produces there. */
    if (s_nd2d) { bs = 0.0f; bt = 0.0f; }
    uvx[0][2] = bs;
    uvx[0][3] = bt;
    qs = nm->mat.tex_q_s; qt = nm->mat.tex_q_t;
    if (qs != 0.0f && qt != 0.0f) {
        uv_quant = 1;
        ss = (nm->mat.tex_scale_s / qs) * us;      /* == 1/(32*width) in image space, then padded */
        st = (nm->mat.tex_scale_t / qt) * vs;
        uvx[1][0] = qs; uvx[1][1] = qt;
        uvx[1][2] = ss; uvx[1][3] = st;
    }
    /* ---- TEXGEN: the interpreter's live lookat axes + the material's reflect-map affine ----
     * GL: `(dot(n,axis)/127 + 1) * 0.25 * texScale * 65536 + bias`, and the 65536 is load-bearing (the
     * reflect path has no `>>16` in the interpreter — tgfx_gl.c:349-368). The PICA shader takes Ks/Kt and
     * the intercept as uvx[2].xyz/w, so K already carries the 0.25/65536/scale product and the padded
     * correction, and the intercept is the same half-texel bias as the ordinary path. */
    if ((nm->mat.key.flags & TGFX_MF_TEXGEN) && nm->lit.lk_valid) {
        texgen_en = 1;
        uvx[2][0] = 0.25f * nm->mat.tex_scale_s * 65536.0f * us;
        uvx[2][1] = 0.25f * nm->mat.tex_scale_t * 65536.0f * vs;
        uvx[2][2] = bs;
        uvx[2][3] = bt;
        tgv[0][0] = nm->lit.lk[0][0]; tgv[0][1] = nm->lit.lk[0][1]; tgv[0][2] = nm->lit.lk[0][2];
        tgv[1][0] = nm->lit.lk[1][0]; tgv[1][1] = nm->lit.lk[1][1]; tgv[1][2] = nm->lit.lk[1][2];
    }
    /* ---- LIGHTS: ambient (index 0), then 4 direction/colour pairs, in the shader's 0..255 units ----
     * ★★★ 3DS-6 (iter 156): read from the draw's FROZEN set (`nm->lit`), never the live globals — those
     * hold the last marker's modelview-transformed directions by replay time (see C3dLitSet). */
    if ((nm->mat.key.flags & TGFX_MF_LIGHTING) && nm->lit.n > 1) {
        int i, ndir = nm->lit.n - 1;
        if (ndir > 4) ndir = 4;              /* the program has registers for 4 lights */
        /* 2 = lights 1..3 are present and the program runs them; absent ones stay zero below and
         * would add exactly 0, so with one light the program skips them. */
        light_en = (ndir > 1) ? 2 : 1;
        lights[0][0] = nm->lit.amb[0]; lights[0][1] = nm->lit.amb[1]; lights[0][2] = nm->lit.amb[2];
        for (i = 0; i < ndir; i++) {
            lights[1 + i][0] = nm->lit.dir[i][0];
            lights[1 + i][1] = nm->lit.dir[i][1];
            lights[1 + i][2] = nm->lit.dir[i][2];
            lights[5 + i][0] = nm->lit.col[i][0];
            lights[5 + i][1] = nm->lit.col[i][1];
            lights[5 + i][2] = nm->lit.col[i][2];
        }
    }
    /* ---- FOG: the factor the plan chose, with the fm/fo + colour FROZEN with the plan ----
     * mode 1 -> the shader writes the factor into the shade alpha (PRIMARY.a), so fog_en = 1;
     * mode 2 -> the factor is the stage constant's alpha (see c3d_nat_fog_alpha), so the shader must leave
     *           the vertex's own alpha alone (fog_en = 0) or the TEV would read a per-vertex factor from a
     *           channel that material is using for coverage. */
    if (pl->fog == 1) fog_en = 1;
    c3d_native_mvp(c3d_unif_mvp(), mp, (const C3D_Mtx *) tfm);
    tgfx_c3d_program_bind_native();
    c3d_native_upload((const float (*)[4]) uvx, (const float (*)[4]) tgv,
                      (const float (*)[4]) lights, pl->fog_mul, pl->fog_off,
                      uv_quant, texgen_en, light_en, fog_en, !s_nd2d);
    s_nd2d = 0;   /* 3DS-7c: the flag is per DRAW — never let the next replayed draw inherit it */
    return 1;
}

/* The de-index scratch of a mesh draw that has no resident span: the queue copies from it into the
 * streaming buffer. */
static TGfxVtxN64 *s_exp;
static int    s_exp_cap;
static int    s_exp_bad;

/* ==================== todo-23 F5 — CPU NEAR-PLANE STRADDLE CLIP (object space) ====================
 * A mesh or dynamic triangle list whose vertices cross the interpreter's eye plane cannot be
 * submitted whole: a behind-the-eye vertex projects to a point at infinity and the surviving front
 * vertices plus it smear a wedge across the screen. The GL arm cuts such triangles on the CPU and
 * re-submits the survivors as CLIP-SPACE vertices under an identity MVP (build_clipped,
 * gl/07_draw_mesh.inc:113-197). This arm cuts them the SAME way but keeps the result in OBJECT space,
 * so it needs NO new PICA attribute variant and NO shader change:
 *
 *   The Sutherland-Hodgman cut vertex on an edge is a convex combination lerp(a,b,t) of the two edge
 *   endpoints. The model transform is affine, so mvp(lerp(objA,objB,t)) == lerp(mvp(objA),mvp(objB),t):
 *   lerping the OBJECT endpoints with the SAME t reproduces the clip-space cut vertex exactly IN EXACT
  *   FLOAT ARITHMETIC, and the shader re-derives the same clip x/y/z/w (hence the same NDC, depth and
 *   fog) FROM THAT FLOAT POINT. The float identity is what this path is built on; the SUBMITTED vertex
  *   is a quantized approximation of it on the s16 mesh transport — see "WHAT THIS PATH IS NOT" below. (vault
 *   30-architecture/patterns/near-plane-clamp-in-object-space-is-projective-not-positional: a clip-space
 *   edit on an object-space pipeline is a projective move; a straddle cut is the bounded
 *   convex-combination case — no renormalisation, so that note's magnifier / catastrophic-cancellation
 *   repairs do NOT apply here, unlike a clamp-to-near of wholly-behind geometry.)
 *
 * The plane is the SHARED predicate D = z + w*(1+TGFX_NEAR_GB) >= 0 (tgfx_clip_near_tri, tgfx_common.c)
 * — the same one the GL arm, the T1/T2 TUROK_CLIPCENSUS and the nearclip selftest use, so a native
 * draw is cut where Fast3D cuts it.
 *
 * DIRECTION OF THE GUARD BAND, stated exactly (TWO earlier drafts of this comment were wrong: the first
 * claimed the cut landed "strictly inside" the volume; the second called the outside side "BEHIND /
 * FARTHER from the eye". It is neither). On the cut plane D = 0, hence
 *     z / w  =  -(1 + TGFX_NEAR_GB)      and therefore      z + w  =  -TGFX_NEAR_GB * w  < 0   (w > 0)
 * z/w is MORE negative than the near boundary's -1, and because w = -z_view GROWS WITH DISTANCE from the
 * eye, that is the side CLOSER TO THE EYE: the cut plane is OUTSIDE the hardware near boundary (z + w = 0)
 * on the CAMERA / NEAR side of it, displaced off the boundary by GB*w of clip z + w. MEASURED on T2's own
 * projection (near 16, far 1024, a=(n+f)/(n-f), b=2nf/(n-f), w=-z_view): D = 0 solves to an eye distance
 * of 15.9992132, i.e. 0.0007868 IN FRONT OF the near plane at 16 — NOT behind it. In world units the
 * displacement is GB*w/(1-a) = 1.6e-3/2.03175, not GB*w itself. D evaluated AT the hardware near plane is
 * +1.598e-3 > 0, so the near plane itself is KEPT by the predicate. (Host check guardband_dist.c: 12
 * checks, 0 failures, three projections.) A cut vertex is therefore NOT inside the clip volume — it is
 * OUTSIDE it, on the eye side, and the PICA hardware clipper removes the thin guard-band sliver between
 * the cut plane and z + w = 0, exactly as GL lets its own clipper remove its guard-band sliver. That is
 * the SAFE direction and it is the vault note's rule applied correctly (30-architecture/patterns/
 * near-plane-clamp-in-object-space-is-projective-not-positional rule 2: never construct geometry exactly
 * ON a hardware clip boundary, because the boundary side is re-derived downstream in reduced precision):
 * the cut vertex is placed off the boundary on the side the hardware DECIDES TO DROP, so a downstream
 * rounding flip can only remove a sliver the CPU already meant to discard — it can never lose a triangle
 * the cut meant to keep. The PREDICATE CODE itself (D = z + w*(1+TGFX_NEAR_GB) >= 0 -> tgfx_clip_near_tri)
 * is CORRECT and is NOT changed by this note; only this comment's direction wording was wrong.
 *
 * WHAT THIS PATH IS NOT: a bit-identical reproduction of the GL arm's build_clipped (gl/07_draw_mesh.inc:
 * 113-197). The float identity above is exact, but the s16 mesh transport cannot CARRY the result
 * exactly: c3d_cut_lerp_n64 REQUANTIZES the cut vertex's x/y/z/s/t back to int16 (round half away from
 * zero), so the submitted position differs from GL's float clip-space cut vertex by up to 0.5 object
 * units in x/y/z and 0.5 of a 10.5 unit (= 1/64 texel) in s/t. The error is zero at the edge endpoints
 * (t<=0 / t>=1 copy the source bytes verbatim) and, because the lerp is a convex combination of two
 * in-range int16 values, it cannot overflow the s16 slot — the float->int16 overflow class that vault
 * 30-architecture/patterns/x87-float-to-int16-saturates-where-mips-and-arm-wrap guards does not arise
 * here. The FLOAT dyn path (c3d_cut_lerp_dyn) has NO requantization and is float-equal to GL's cut
 * vertex. So: dyn = float-equal, mesh = int16-quantized APPROXIMATION of the same cut. The residual is
 * MEASURED, not assumed: the host model clip_model.py and c3d_nearclip_object_selftest both bound every
 * submitted cut vertex's plane residual by 0.5*(|dD/dx|+|dD/dy|+|dD/dz|) and print the worst value. The
 * on-device pixel effect of that residual is NOT_TESTED (no hardware, no link).
 *
 * All-BEHIND triangles are dropped (the whole-mesh BEHIND drop in tgfx_draw_mesh_mvp already caught
 * wholly-behind meshes; this is the per-triangle case inside a straddling mesh). A straddling triangle
 * fans to 3 or 4 verts via tgfx_clip_fan_indices (a 4-vert quad MUST become two triangles).
 *
 * Attributes ride in the object-space slots unchanged: a kept vertex copies its source bytes; a cut
 * vertex lerps position + texcoord + colour/normal with the same t. Because the cut vertex stays in the
 * SAME attribute slot as its sources, a LIT mesh keeps cn as a NORMAL (the shader re-lights it) rather
 * than GL's clip-space copy of cn.rgba into the colour slot — the PLAN §7 "do not copy the
 * colour-as-normal blindly" caveat does not arise on this path.
 *
 * SIGNED-NORMAL BYTE-LERP CAVEAT (a known defect, recorded not hidden): `cn` is a UNION
 * (`uint8_t rgba[4]` OR `int8_t nrm[3]`, turok_gfx.h:40-42) and c3d_cut_lerp_n64 lerps it through the
 * UNSIGNED `rgba` view. For an UNLIT mesh (cn = colour) that is the intended byte lerp, same arithmetic
 * as GL's clipv_lerp. For a LIT mesh (cn = SIGNED normal) it is wrong in two ways: (a) across the sign
 * bit it walks the biased byte, so lerping nrm=-64 (0xC0) toward +64 (0x40) passes through 0x80 (-128)
 * instead of through 0; (b) even within one sign it interpolates the biased byte, so the result is not a
 * sensible interpolation of the normal. The damage is bounded (one byte, cut vertices of a straddling
 * LIT mesh only) and fixing it means lerping `cn.nrm[0..2]` as int8 — a device-visible behaviour change
 * outside this item's "preserve behaviour" scope. Left as-is and recorded as NOT_TESTED / open; the
 * selftest asserts the byte lerp is DETERMINISTIC and in range, not that it is a correct normal.
 *
 * compile-only: nothing here runs without a device; the geometry result is proven by the host model
 * clip_model.py and the boot selftest c3d_nearclip_object_selftest (both pure math). */
static TGfxVtxN64 *s_clipn64; static int s_clipn64_cap;
static TGfxVtxDyn   *s_clipdyn; static int s_clipdyn_cap;

/* Object -> clip with the draw's mp, the SAME expression as GL build_clipped and the native shader's
 * dp4 rows (mp is row-major float[4][4] flattened, mp[c*4+r] == MP[c][r]), so the plane test matches
 * both arms and the shader bit-for-bit. */
static void c3d_clip_xform(float out[4], const float *mp, float x, float y, float z)
{
    out[0] = x*mp[0] + y*mp[4] + z*mp[8]  + mp[12];
    out[1] = x*mp[1] + y*mp[5] + z*mp[9]  + mp[13];
    out[2] = x*mp[2] + y*mp[6] + z*mp[10] + mp[14];
    out[3] = x*mp[3] + y*mp[7] + z*mp[11] + mp[15];
}
/* The S-H edge walk of tgfx_clip_near_tri / GL clipv_tri, expressed as a recipe: each output vertex is
 * lerp(src[a],src[b],t) (a kept vertex has a==b,t==0; a cut vertex has the crossing's a,b,t). Same
 * predicate, same t = d[e]/(d[e]-d[e2]) as the shared clipper, so the cut cannot drift. */
typedef struct { int a, b; float t; } C3dCutVert;
static int c3d_clip_tri_sh(const float d[3], C3dCutVert out[4])
{
    int np = 0, e;
    for (e = 0; e < 3; e++) {
        const int e2 = (e + 1) % 3;
        const int ine = (d[e] >= 0.0f), ine2 = (d[e2] >= 0.0f);
        if (ine) { out[np].a = e; out[np].b = e; out[np].t = 0.0f; np++; }
        if (ine != ine2) {
            const float t = d[e] / (d[e] - d[e2]);
            out[np].a = e; out[np].b = e2; out[np].t = t; np++;
        }
    }
    return (np >= 3) ? np : 0;
}
static int s_cut_lit;       /* the mesh being cut is lit: cn holds a signed normal and an alpha */
static int c3d_round_i(float v) { return (int)(v + (v >= 0.0f ? 0.5f : -0.5f)); }
static void c3d_cut_lerp_n64(TGfxVtxN64 *o, const TGfxVtxN64 *a, const TGfxVtxN64 *b, float f)
{
    int k;
    if (f <= 0.0f) { *o = *a; return; }
    if (f >= 1.0f) { *o = *b; return; }
    o->x = (int16_t) c3d_round_i((float)a->x + f * (float)(b->x - a->x));
    o->y = (int16_t) c3d_round_i((float)a->y + f * (float)(b->y - a->y));
    o->z = (int16_t) c3d_round_i((float)a->z + f * (float)(b->z - a->z));
    o->s = (int16_t) c3d_round_i((float)a->s + f * (float)(b->s - a->s));
    o->t = (int16_t) c3d_round_i((float)a->t + f * (float)(b->t - a->t));
    for (k = 0; k < 4; k++) {
        if (s_cut_lit && k < 3)
            o->cn.nrm[k] = (int8_t) c3d_round_i((float)a->cn.nrm[k] + f * (float)(b->cn.nrm[k] - a->cn.nrm[k]));
        else
            o->cn.rgba[k] = (uint8_t)((float)a->cn.rgba[k] + f * ((float)b->cn.rgba[k] - (float)a->cn.rgba[k]) + 0.5f);
    }
    o->flag = 1;
}
static void c3d_cut_lerp_dyn(TGfxVtxDyn *o, const TGfxVtxDyn *a, const TGfxVtxDyn *b, float f)
{
    int k;
    if (f <= 0.0f) { *o = *a; return; }
    if (f >= 1.0f) { *o = *b; return; }
    o->x = a->x + f * (b->x - a->x);
    o->y = a->y + f * (b->y - a->y);
    o->z = a->z + f * (b->z - a->z);
    o->u = a->u + f * (b->u - a->u);
    o->v = a->v + f * (b->v - a->v);
    for (k = 0; k < 4; k++)
        o->rgba[k] = (uint8_t)((float)a->rgba[k] + f * ((float)b->rgba[k] - (float)a->rgba[k]) + 0.5f);
}
/* Clip a de-indexed mesh triangle list (exp = ni TGfxVtxN64, triangles are 3 consecutive verts) into
 * `out` (capacity outcap, sized ni*2+6 for the all-quad worst case). Returns vertices written (a
 * multiple of 3); *out_behind_tris gets the count of wholly-behind triangles dropped. */
static int c3d_clip_mesh_object(TGfxVtxN64 *out, int outcap, const TGfxVtxN64 *exp, int ni,
                                const float *mp, float margin, int *out_behind_tris)
{
    int t, n = 0, behind = 0;
    for (t = 0; t + 2 < ni; t += 3) {
        const TGfxVtxN64 *v = &exp[t];
        float c[3][4], d[3];
        C3dCutVert cv[4];
        int idx[6], nf, k, np;
        for (k = 0; k < 3; k++) {
            c3d_clip_xform(c[k], mp, (float)v[k].x, (float)v[k].y, (float)v[k].z);
            d[k] = c[k][2] + c[k][3] * (1.0f + TGFX_NEAR_GB) - margin;
        }
        if (d[0] < 0.0f && d[1] < 0.0f && d[2] < 0.0f) { behind++; continue; }
        if (d[0] >= 0.0f && d[1] >= 0.0f && d[2] >= 0.0f) {
            if (n + 3 > outcap) break;
            out[n++] = v[0]; out[n++] = v[1]; out[n++] = v[2];
            continue;
        }
        np = c3d_clip_tri_sh(d, cv);
        if (np < 3) { behind++; continue; }
        nf = tgfx_clip_fan_indices(np, idx);
        if (n + nf > outcap) break;
        for (k = 0; k < nf; k++)
            c3d_cut_lerp_n64(&out[n++], &v[cv[idx[k]].a], &v[cv[idx[k]].b], cv[idx[k]].t);
    }
    if (out_behind_tris) *out_behind_tris = behind;
    return n;
}
/* Would any vertex of this float triangle list fall behind the eye plane? One transform per vertex;
 * the common all-in-front dyn draw is submitted unchanged on a false return. */
static int c3d_dyn_any_behind(const TGfxVtxDyn *v, int nv, const float *mp)
{
    int k;
    for (k = 0; k < nv; k++) {
        float c[4];
        c3d_clip_xform(c, mp, v[k].x, v[k].y, v[k].z);
        if (c[2] + c[3] * (1.0f + TGFX_NEAR_GB) < 0.0f) return 1;
    }
    return 0;
}
static int c3d_clip_dyn_object(TGfxVtxDyn *out, int outcap, const TGfxVtxDyn *v, int nv,
                               const float *mp, int *out_behind_tris)
{
    int t, n = 0, behind = 0;
    for (t = 0; t + 2 < nv; t += 3) {
        const TGfxVtxDyn *p = &v[t];
        float c[3][4], d[3];
        C3dCutVert cv[4];
        int idx[6], nf, k, np;
        for (k = 0; k < 3; k++) {
            c3d_clip_xform(c[k], mp, p[k].x, p[k].y, p[k].z);
            d[k] = c[k][2] + c[k][3] * (1.0f + TGFX_NEAR_GB);
        }
        if (d[0] < 0.0f && d[1] < 0.0f && d[2] < 0.0f) { behind++; continue; }
        if (d[0] >= 0.0f && d[1] >= 0.0f && d[2] >= 0.0f) {
            if (n + 3 > outcap) break;
            out[n++] = p[0]; out[n++] = p[1]; out[n++] = p[2];
            continue;
        }
        np = c3d_clip_tri_sh(d, cv);
        if (np < 3) { behind++; continue; }
        nf = tgfx_clip_fan_indices(np, idx);
        if (n + nf > outcap) break;
        for (k = 0; k < nf; k++)
            c3d_cut_lerp_dyn(&out[n++], &p[cv[idx[k]].a], &p[cv[idx[k]].b], cv[idx[k]].t);
    }
    if (out_behind_tris) *out_behind_tris = behind;
    return n;
}

/* The part of a dynamic list between the eye and the near plane. The RDP and the PC context (GL_DEPTH_CLAMP)
 * draw it at near depth; PICA cuts it off. Cuts each triangle to D < 0 and w >= TGFX_EYE_W in object space;
 * the caller draws the result with a matrix that puts z just behind the near plane. Returns the vertices written. */
static int c3d_clip_dyn_shell(TGfxVtxDyn *out, int outcap, const TGfxVtxDyn *v, int nv, const float *mp)
{
    int t, n = 0;
    for (t = 0; t + 2 < nv; t += 3) {
        TGfxVtxDyn poly[2][5];
        int np = 3, pass, k;
        memcpy(poly[0], &v[t], 3 * sizeof *v);
        for (pass = 0; pass < 2 && np >= 3; pass++) {
            const TGfxVtxDyn *in = poly[pass & 1];
            TGfxVtxDyn *o = poly[!(pass & 1)];
            float d[5];
            int m = 0;
            for (k = 0; k < np; k++) {
                float c[4];
                c3d_clip_xform(c, mp, in[k].x, in[k].y, in[k].z);
                d[k] = pass ? c[3] - TGFX_EYE_W : -(c[2] + c[3] * (1.0f + TGFX_NEAR_GB));
            }
            for (k = 0; k < np; k++) {
                const int k2 = (k + 1) % np;
                if (d[k] >= 0.0f) o[m++] = in[k];
                if ((d[k] >= 0.0f) != (d[k2] >= 0.0f))
                    c3d_cut_lerp_dyn(&o[m++], &in[k], &in[k2], d[k] / (d[k] - d[k2]));
            }
            np = m;
        }
        if (n + 3 * (np - 2) > outcap) break;
        for (k = 1; k + 1 < np; k++) {   /* two passes: the result is back in poly[0] */
            out[n++] = poly[0][0]; out[n++] = poly[0][k]; out[n++] = poly[0][k + 1];
        }
    }
    return n;
}

/* The same part of a mesh, in the mesh's own s16 format, so that lighting and texgen stay the shader's. Rounding a cut
 * vertex to s16 can move its w by up to half a unit per axis: the eye plane moves out by that much, and no vertex ends up
 * behind the eye. */
static int c3d_clip_mesh_shell(TGfxVtxN64 *out, int outcap, const TGfxVtxN64 *v, int nv, const float *mp, float margin)
{
    const float eye = TGFX_EYE_W + 0.5f * (fabsf(mp[3]) + fabsf(mp[7]) + fabsf(mp[11]));
    int t, n = 0;
    for (t = 0; t + 2 < nv; t += 3) {
        TGfxVtxN64 poly[2][5];
        int np = 3, pass, k;
        memcpy(poly[0], &v[t], 3 * sizeof *v);
        for (pass = 0; pass < 2 && np >= 3; pass++) {
            const TGfxVtxN64 *in = poly[pass & 1];
            TGfxVtxN64 *o = poly[!(pass & 1)];
            float d[5];
            int m = 0;
            for (k = 0; k < np; k++) {
                float c[4];
                c3d_clip_xform(c, mp, (float) in[k].x, (float) in[k].y, (float) in[k].z);
                d[k] = pass ? c[3] - eye : margin - (c[2] + c[3] * (1.0f + TGFX_NEAR_GB));
            }
            for (k = 0; k < np; k++) {
                const int k2 = (k + 1) % np;
                if (d[k] >= 0.0f) o[m++] = in[k];
                if ((d[k] >= 0.0f) != (d[k2] >= 0.0f))
                    c3d_cut_lerp_n64(&o[m++], &in[k], &in[k2], d[k] / (d[k] - d[k2]));
            }
            np = m;
        }
        if (n + 3 * (np - 2) > outcap) break;
        for (k = 1; k + 1 < np; k++) {
            out[n++] = poly[0][0]; out[n++] = poly[0][k]; out[n++] = poly[0][k + 1];
        }
    }
    return n;
}
/* The matrix that draws such a part: z = -0.9 w, not -w, because the shader's 24-bit floats cannot keep a vertex exactly on
 * the near plane. */
static void c3d_shell_mvp(float out[16], const float *mp)
{
    int k;
    memcpy(out, mp, 16 * sizeof *out);
    for (k = 0; k < 4; k++) out[k * 4 + 2] = -0.9f * mp[k * 4 + 3];
}

/* Plane residual of an OBJECT vertex under mp — the same expression the clipper uses, so a residual
 * measured here is the residual the clipper saw. */
static float c3d_clip_plane_d(const float *mp, float x, float y, float z)
{
    float c[4];
    c3d_clip_xform(c, mp, x, y, z);
    return c[2] + c[3] * (1.0f + TGFX_NEAR_GB);
}
/* The requantization tolerance of the s16 cut path: D is AFFINE in the object position (both clip z and
 * w are), so a cut vertex requantized to int16 moves at most 0.5 per axis and its D moves at most
 * 0.5*(|dD/dx|+|dD/dy|+|dD/dz|). Gradients come from finite differences of the affine functional itself,
 * so the bound is derived from the draw's own matrix rather than assumed. */
static float c3d_clip_requant_tol(const float *mp)
{
    const float d0 = c3d_clip_plane_d(mp, 0.0f, 0.0f, 0.0f);
    const float gx = c3d_clip_plane_d(mp, 1.0f, 0.0f, 0.0f) - d0;
    const float gy = c3d_clip_plane_d(mp, 0.0f, 1.0f, 0.0f) - d0;
    const float gz = c3d_clip_plane_d(mp, 0.0f, 0.0f, 1.0f) - d0;
    return 0.5f * (fabsf(gx) + fabsf(gy) + fabsf(gz));
}

/* ★ todo-23 F5 gate — the object-space straddle clip on fixed vectors, BOTH transports:
 * c3d_clip_mesh_object (s16) AND c3d_clip_dyn_object / c3d_cut_lerp_dyn (float). Identity mp makes
 * clip = (x,y,z,1), so D = z + (1+GB) — which puts the plane at object z = -1, an INTEGER, and that is
 * a trap: the previous version of this gate wrote `in[9].z = (int16_t)(-(1.0f + TGFX_NEAR_GB))`, which
 * TRUNCATES to -1 and so tested D = +GB (strictly in front), never the boundary it claimed. Two matrices
 * fix that and are both used here:
 *   mpq — mp[14] = -GB, so an object z = -1 lands on D = (-1-GB) + 1*(1+GB) = 0 EXACTLY, with no int16
 *          truncation anywhere. This is the true D = 0 boundary vector.
 *   mpo — mp[14] = -0.37f, so the plane sits at object z = -0.6301, OFF the int16 grid. The mesh cut
 *          vertex must then requantize and its D residual is what the int16 tolerance bound has to
 *          cover; the dyn cut vertex has no requantization and must stay float-tight.
 * Asserted: all-in (byte-for-byte copy), all-behind (drop), 2-in/1-behind straddle (quad fan — 6 verts,
 * correct fan geometry, shared cut edge), 1-in/2-behind straddle (tri fan — 3 verts), the true D=0
 * vertex is KEPT, the most-negative plane residual over all submitted vertices stays inside its
 * transport's bound (mesh: the int16 requantization bound; dyn: float-tight) AND is measurably non-zero
 * on the mesh path, which is the requantization being shown rather than asserted, the cut vertex's s/t
 * and colour bytes stay between their edge endpoints, `flag` survives, and the output is always a
 * multiple of 3 (a 4-vert quad into a triangle list is corruption).
 * NOT covered here (and not claimed): real MVPs, real assets, the shader's re-derivation of clip z/w,
 * the int16 requantization's PIXEL effect, or anything on hardware — compile-only / NOT_TESTED. The
 * float-side parity and the requantization bound are measured by the host model clip_model.py. */
static int c3d_nearclip_object_selftest(void)
{
    float mpq[16], mpo[16], tol, minD_m, minD_d, minD_dm, minD_dd;
    TGfxVtxN64 in[15], out[96];
    TGfxVtxDyn din[15], dout[96];
    int k, nc, dnc, nc2, dnc2, mb = -1, db = -1, fails = 0, checks = 0;
    const int want_out  = 3 + 0 + 6 + 3 + 3;   /* mpq: tri4's on-plane vertex is KEPT -> a full triangle */
    const int want_out2 = 3 + 0 + 6 + 3 + 6;   /* mpo: tri4's z=-1 vertex is now BEHIND -> straddle quad */

    memset(mpq, 0, sizeof mpq);
    mpq[0] = mpq[5] = mpq[10] = mpq[15] = 1.0f;
    mpq[14] = -TGFX_NEAR_GB;                       /* plane at object z = -1 exactly (D = 0 there) */
    memcpy(mpo, mpq, sizeof mpo);
    mpo[14] = -0.37f;                              /* plane at object z = -0.6301: off the int16 grid */
    tol = c3d_clip_requant_tol(mpo);

    /* EVERY field of both vertex types is initialised, `flag` and the `cn` union included — the
     * previous version left `flag` (and everything memset() did not touch) uninitialised and then
     * asserted on buffers that could contain it. */
    for (k = 0; k < 15; k++) {
        memset(&in[k], 0, sizeof in[k]);
        in[k].x = (int16_t) k;      in[k].y = (int16_t) (2 * k);
        in[k].flag = 1;                            /* the retained s16 convention (the position's w) */
        in[k].s = (int16_t) (32 * k); in[k].t = (int16_t) (64 * k);
        in[k].cn.rgba[0] = (uint8_t) (16 * k);
        in[k].cn.rgba[1] = (uint8_t) (8 * k);
        in[k].cn.rgba[2] = 64;      in[k].cn.rgba[3] = 255;
        memset(&din[k], 0, sizeof din[k]);
        din[k].x = (float) k;       din[k].y = (float) (2 * k);
        din[k].u = (float) (32 * k); din[k].v = (float) (64 * k);
        din[k].rgba[0] = (uint8_t) (16 * k); din[k].rgba[1] = (uint8_t) (8 * k);
        din[k].rgba[2] = 64;        din[k].rgba[3] = 255;
    }
    /* tri0 all-in -> 3 | tri1 all-behind -> 0 | tri2 2-in/1-behind -> quad -> 6
       tri3 1-in/2-behind -> tri -> 3 | tri4 the true D = 0 vertex -> 3 (kept: D >= 0 keeps) */
    in[0].z = 0;   in[1].z = 0;   in[2].z = 0;
    in[3].z = -5;  in[4].z = -5;  in[5].z = -5;
    in[6].z = 0;   in[7].z = 0;   in[8].z = -5;
    in[9].z = 0;   in[10].z = -5; in[11].z = -5;
    in[12].z = -1; in[13].z = 0;  in[14].z = 0;    /* in[12] is EXACTLY on D = 0 under mpq */
    for (k = 0; k < 15; k++) din[k].z = (float) in[k].z;

    /* ---- pass 1: mpq — counts, drop, fan geometry, the true D = 0 boundary ---- */
    nc  = c3d_clip_mesh_object(out,  96, in,  15, mpq, 0.0f, &mb);
    dnc = c3d_clip_dyn_object(dout, 96, din, 15, mpq, &db);
    checks += 6;
    if (nc  != want_out) fails++;                  /* mesh counts */
    if (dnc != want_out) fails++;                  /* dyn counts (same geometry, float path) */
    if (mb != 1 || db != 1) fails++;               /* exactly one wholly-behind triangle */
    if (nc % 3 != 0 || dnc % 3 != 0) fails++;      /* a flat triangle list, never a bare quad */
    /* tri0 (all-in) is copied byte-for-byte on both transports. */
    if (nc >= 3 && (out[0].z != in[0].z || out[1].z != in[1].z || out[2].z != in[2].z)) fails++;
    if (dnc >= 3 && (dout[0].z != din[0].z || dout[1].z != din[1].z || dout[2].z != din[2].z)) fails++;
    /* tri4's on-plane vertex (D = 0 exactly) must be KEPT, i.e. tri4 contributes a full triangle. */
    checks++;
    if (nc >= want_out && out[want_out - 3].z != -1) fails++;
    /* tri2 fan geometry. tgfx_clip_fan_indices(4) emits [0,1,2, 0,2,3] over the S-H recipe list
     * cv = [keep0, keep1, cut(1->2), cut(2->0)], so the two triangles are (keep0, keep1, cutA) and
     * (keep0, cutA, cutB): output pos 0 == pos 3 (the shared kept vertex), pos 2 == pos 4 (the SHARED
     * CUT EDGE vertex — the seam must be one vertex, not two near-duplicates), pos 5 is the OTHER cut and
     * must differ from both. A quad emitted as four vertices, or a seam split into two vertices, fails
     * here rather than showing up as a hairline crack on a device that cannot be run. */
    checks += 4;
    if (nc >= 9) {
        const int b = 3;
        if (out[b+0].x != out[b+3].x || out[b+0].y != out[b+3].y || out[b+0].z != out[b+3].z) fails++;
        if (out[b+2].x != out[b+4].x || out[b+2].y != out[b+4].y || out[b+2].z != out[b+4].z) fails++;
        if (out[b+2].x == out[b+0].x && out[b+2].y == out[b+0].y && out[b+2].z == out[b+0].z) fails++;
        if (out[b+5].x == out[b+2].x && out[b+5].y == out[b+2].y && out[b+5].z == out[b+2].z) fails++;
    } else fails++;
    /* The cut vertex on tri2's edge 1->2 keeps its lerped attributes between the endpoints, and every
     * output vertex carries the retained `flag`. (The colour lerp goes through the UNSIGNED view of the
     * `cn` union — see the signed-normal caveat above; this asserts the RED byte (rgba[0]) lerp is in
     * range and monotone, NOT that it is a correct interpolated normal or that rgba[1..3] are checked.) */
    checks += 4;
    if (nc >= 9) {
        const int b = 3;                           /* out[b+2] = lerp(in[7], in[8], t) */
        if (!(out[b+2].s >= in[7].s && out[b+2].s <= in[8].s)) fails++;
        if (!(out[b+2].t >= in[7].t && out[b+2].t <= in[8].t)) fails++;
        if (!(out[b+2].cn.rgba[0] >= in[7].cn.rgba[0] && out[b+2].cn.rgba[0] <= in[8].cn.rgba[0])) fails++;
        for (k = 0; k < nc; k++) if (out[k].flag != 1) { fails++; break; }
    } else fails++;
    /* dyn: the same cut vertex is float, so its u sits strictly inside the endpoint interval. */
    checks++;
    if (dnc >= 9 && !(dout[5].u > din[7].u && dout[5].u < din[8].u)) fails++;

    /* ---- pass 2: mpo — nothing may be submitted meaningfully BEHIND the cut plane ----
     * The invariant is one-sided on purpose: a KEPT vertex may sit arbitrarily FAR in front of the plane,
     * so what is bounded is the most-negative residual any submitted vertex carries. The mesh path is
     * allowed the int16 requantization bound; the dyn path has no requantization and must be float-tight.
     * The two minima are also the measurement of the difference between the transports: the dyn cut lands
     * ON the plane (minD ~ 0) and the mesh cut lands a whole int16 step off it (minD ~ -0.37 here), which
     * is exactly why this path is an APPROXIMATION of GL's float cut and not bit-identical to it. */
    nc2  = c3d_clip_mesh_object(out,  96, in,  15, mpo, 0.0f, &mb);
    dnc2 = c3d_clip_dyn_object(dout, 96, din, 15, mpo, &db);
    checks += 8;
    if (nc2 != want_out2) fails++;
    if (dnc2 != want_out2) fails++;
    minD_m = minD_d = 0.0f;                        /* 0 is the plane: the min is over kept AND cut verts */
    minD_dm = minD_dd = 0.0f;
    for (k = 0; k < nc2; k++) {
        const float d = c3d_clip_plane_d(mpo, (float) out[k].x, (float) out[k].y, (float) out[k].z);
        if (d < minD_m) minD_m = d;
        if (fabsf(d) < 1.0f && d < minD_dm) minD_dm = d;   /* near-plane verts only: the cut verts */
    }
    for (k = 0; k < dnc2; k++) {
        const float d = c3d_clip_plane_d(mpo, dout[k].x, dout[k].y, dout[k].z);
        if (d < minD_d) minD_d = d;
        if (fabsf(d) < 1.0f && d < minD_dd) minD_dd = d;
    }
    if (!(minD_m >= -tol))    fails++;             /* mesh: inside the int16 requantization bound */
    if (!(minD_d >= -1e-3f))  fails++;             /* dyn: float-tight */
    if (!(minD_dm < 0.0f))    fails++;             /* the int16 residual is REAL, not claimed-and-unmeasured */
    if (nc2 % 3 != 0 || dnc2 % 3 != 0) fails++;
    if (nc2 < 3 || dnc2 < 3) fails++;              /* this geometry must produce survivors */
    if (mb != 1 || db != 1) fails++;               /* the drop count is matrix-independent */

    /* Buffer sized by measurement, not by guess (todo-23 verifier condition 5). The format needs
     * 187 chars for the values this gate actually prints today, so the old char line[192] had only 4
     * bytes of headroom over the 191 it could write; a pessimistic case (7-digit counts, |value| < 1e6)
     * needs 260 and WOULD have been silently truncated. 320 covers both with margin. The theoretical
     * INT_MIN / DBL_MAX bound is 1811 and is unreachable here — these are vertex counts and bounded
     * plane residuals — so the buffer is sized to the reachable range, not to that bound.
     * Measured with /tmp/phase7_impl4/linefmt.c (host, gcc -Wall -Wextra clean). */
    { char line[320];
      snprintf(line, sizeof line,
               "[tgfx3ds] nearclip-object gate: mesh=%d/%d dyn=%d/%d want=%d/%d behind=%d/%d "
               "minD m=%.5f d=%.7f cutD m=%.5f d=%.7f tol=%.5f checks=%d %s (F5 cut; mesh=int16 approx)",
               nc, nc2, dnc, dnc2, want_out, want_out2, mb, db,
               (double) minD_m, (double) minD_d, (double) minD_dm, (double) minD_dd,
               (double) tol, checks, fails ? "FAIL" : "PASS");
      plat3dsBootLog(line); }
    return fails;
}

/* T2 item 22 (plan §3.2.2 row 1) — the record's EFFECTIVE clip arrives as parameters instead of
 * being read from the build-time store. `evp`/`esc` are `native_effective_clip`'s output
 * (`tgfx_common.c:2034-2047`), already in the panel's logical 400x240 draw-area space, so they go to
 * the queue as they are: re-running `tgfx_adjust_rect` on them would double-scale (plan §3.7).
 * The executor must NOT write `s_vp`/`s_sc` (`turok_gfx.h:936-937`) — those belong to the camera. */
void tgfx_draw_mesh_mvp(TGfxMesh m, const TGfxMaterial *mat, const float *mp,
                        const int evp[4], const int esc[4])
{
    int idx = (int)m - 1, mi, ni;
    int didx;
    const C3dMesh *me;
    if (!mp || !s_nat_ready) return;
    didx = ++s_frame_draw;   /* iter 157: this draw's ordinal within the frame (0 resets it) */
    if (idx < 0 || idx >= s_nmesh || !s_meshes[idx].used) {
        /* TEMP 3DS-6 diagnostic: a staged draw whose handle is no longer live is exactly the
         * "marker replaced the display list, then nothing drew" failure. Log a few, with the
         * slot state, so the reason is observed instead of inferred. */
        static int s_bad;
        extern int g_cfg_debug;
        if (g_cfg_debug && s_bad < 8) {
            char line[160];
            snprintf(line, sizeof line,
                     "[tgfx3ds] native draw INVALID mesh=%d idx=%d nmesh=%d used=%d",
                     (int)m, idx, s_nmesh,
                     (idx >= 0 && idx < s_nmesh) ? s_meshes[idx].used : -1);
            plat3dsBootLog(line);
            s_bad++;
        }
        return;
    }
    me = &s_meshes[idx];
    /* T2 item 22 (plan §3.2 G3) / todo-23 F6: the record-build site asks the backend for the slot's
     * vertex format instead of assuming it (`turok_gfx.h:563-566`, lift/turok-hal.md C-06). This backend
     * builds s16 meshes ONLY. The retained FLOAT path is NOT implemented here, and the missing pieces
     * are named so the next item does not re-derive them:
     *   - `tgfx_mesh_create_f` (float creator), its `tgfx_mesh_update_verts` float twin, the float
     *     `tgfx_mesh_near_state` AABB recompute, and the retained-VBO attribute variant
     *     `TGFX3DS_VF_MESHF` (FLOAT x3 / FLOAT x2 / UBYTE x4) — none are part of the imported set.
     * A fmt != 0 mesh here would hand the s16 streaming path float bytes to read as TGfxVtxN64, so the
     * refusal is the DOCUMENTED BOUNDARY (todo-19 C-06 handoff), NOT a speculative mirror: the float
     * attribute variant is deferred to the attribute/TEV + heap item (todo-24). The guard stays so a
     * future float creator cannot silently render garbage. Host refusal gate: c3d_fmtrefusal_selftest()
     * (compile-only) asserts the contract this guard enforces. NOT_TESTED on device: unreachable while
     * nothing in the 3DS target can create a fmt 1 mesh. */
    if (tgfx_mesh_format(m) != 0) {
        static int s_fmt_bad;
        if (!s_fmt_bad++) {
            plat3dsBootLog("[tgfx3ds] native mesh: UNSUPPORTED VERTEX FORMAT (retained float) - dropped");
        }
        return;
    }
    ni = me->ni;
    if (ni <= 0 || !me->idx || !me->verts) return;
    /* ★ 3DS-6 (iter 137) — THE NEAR-PLANE LEG THE OTHER NATIVE ARM ALREADY CONSUMES.
     * tgfx_gl's native draw classifies the mesh against the interpreter's eye plane and DROPS
     * `TGFX_NEAR_BEHIND` outright (tgfx_gl.c:2479-2483); this backend stored the same per-mesh AABB
     * "for the near-plane straddle test" (C3dMesh.mn/mx) and never called it, so a section wholly
     * behind the eye was expanded and submitted every frame. The measured size of that class is not
     * a corner case: `findings/pd-revision-3-native-near-clip.md` §census has warp 6000 at
     * **35/126 draws fully behind** (and 12/126 straddling), warp 2000 at 0 behind / 1 straddle.
     *
     * BEHIND is EXACT, not conservative: all 8 AABB corners lie behind the EYE plane (w < TGFX_EYE_W), and w is
     * linear over the box, so nothing in it can be seen. What lies between the eye and the near plane is drawn (D-33-1).
     *
     * STRADDLE is now CUT on the CPU (todo-23 F5), not merely counted. The straddling triangles are cut
     * on the same plane and re-submitted in OBJECT space (c3d_clip_mesh_object, above) — the affine
     * transform reproduces the clip-space cut vertex in exact float, so no new attribute variant or
     * shader change is needed. The submitted s16 vertex is that point REQUANTIZED to int16 (bounded by
     * 0.5 object unit per axis), i.e. an APPROXIMATION of GL's build_clipped result, not bit-identical
     * to it. The retained span is not used for a
     * clipped draw (the cut vertices are per-draw scratch). The count makes "this frame clipped a
     * straddler" a logged fact; the census print in tgfx_c3d_native_frame_reset reports it. */
    int straddle = 0;
    switch (tgfx_mesh_near_state(m, mp)) {
        case TGFX_NEAR_BEHIND:   s_near_skip++;  return;
        case TGFX_NEAR_STRADDLE: straddle = 1;   break;
        default: break;
    }
    /* The expansion is a pure function of the mesh (object-space raw values; the vertex shader does
     * transform/lighting/fog per draw), so a static mesh keeps it resident in the linear heap and is
     * drawn from there. Invalidation happens at the only points the source can change:
     * tgfx_mesh_update_verts (morph destinations rewrite the retained verts through that API),
     * tgfx_mesh_release, and slot reuse (create memsets the record). A mesh without a resident span
     * is expanded into the shared scratch below, which produces the same bytes for this draw. */
    const TGfxVtxN64 *exp = me->exp;
    if (!exp && !me->noretain) {
        C3dMesh *mw = (C3dMesh *) me;
        TGfxVtxN64 *ne = c3d_exp_alloc_lin(mw, ni);
        if (ne) {
            c3d_expand(ne, me, ni);
            GSPGPU_FlushDataCache(ne, (size_t) ni * sizeof *ne);
            mw->exp = ne; exp = ne;
        }
    }
    if (exp) tgfx_resid_use(TGFX_RK_SPAN, (int) (me - s_meshes), s_texpool_frame);
    if (!exp) {
        if (ni > s_exp_cap) {
            TGfxVtxN64 *ne = (TGfxVtxN64 *) realloc(s_exp, (size_t) ni * sizeof *ne);
            if (!ne) { if (!s_exp_bad++) plat3dsBootLog("[tgfx3ds] native mesh: expansion alloc FAILED"); return; }
            s_exp = ne; s_exp_cap = ni;
        }
        c3d_expand(s_exp, me, ni);
        exp = s_exp;
    }
    /* 3DS-3d: the plan is staged AFTER the expansion because the per-draw fog factor (plan mode 2) is a
     * function of this draw's own vertices and mp — the material alone cannot produce it. */
    { static int s_mplog; extern int g_cfg_debug;
      if (g_cfg_debug && s_mplog < 3) {
          char lb[256];
          snprintf(lb, sizeof(lb),
                   "[tgfx3ds] native mp[%d]: %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f",
                   s_mplog, mp[0],mp[1],mp[2],mp[3], mp[4],mp[5],mp[6],mp[7],
                   mp[8],mp[9],mp[10],mp[11], mp[12],mp[13],mp[14],mp[15]);
          plat3dsBootLog(lb); s_mplog++;
      } }
    /* ★ todo-23 F5 — CPU straddle clip (see c3d_clip_mesh_object). A straddling mesh is cut on the
     * shared eye plane and the survivors re-submitted in object space; the retained span is NOT used
     * for a clipped draw (the cut vertices are per-draw scratch). A wholly-behind-after-cut mesh
     * (nothing survived) is dropped like a BEHIND draw. The fog-mode-2 per-draw factor is computed from
     * the SUBMITTED vertices, so the clipped array is what the plan stages. */
    const TGfxVtxN64 *submit = exp;
    int nsubmit = ni, use_retained = (me->exp != NULL);
    if (straddle) {
        int behind_tris = 0, nc, want = ni * 3 + 6;     /* the shell part: up to 5 corners a triangle */
        /* Both pieces are cut this far in front of the near plane: a cut vertex rounded to s16 must not land behind it,
         * or the PICA clips it off the main piece and a crack shows between the two. */
        const float margin = c3d_clip_requant_tol(mp);
        s_cut_lit = mat && (mat->key.flags & TGFX_MF_LIGHTING) != 0;
        if (want > s_clipn64_cap) {
            TGfxVtxN64 *cp = (TGfxVtxN64 *) realloc(s_clipn64, (size_t) want * sizeof *cp);
            if (!cp) { if (!s_exp_bad++) plat3dsBootLog("[tgfx3ds] native mesh: clip alloc FAILED"); return; }
            s_clipn64 = cp; s_clipn64_cap = want;
        }
        /* the part between the eye and the near plane (D-33-1), pinned to near depth */
        nc = c3d_clip_mesh_shell(s_clipn64, s_clipn64_cap, exp, ni, mp, margin);
        if (nc >= 3) {
            float shell[16];
            int vp4[4], smi;
            c3d_shell_mvp(shell, mp);
            smi = c3d_native_stage_mat(&s_shell_pm, mat, s_clipn64, TGFX3DS_VF_MESH, nc, shell);
            c3d_pick_viewport(evp, vp4);
            if (smi && !gfx_citro3d_native_queue(s_clipn64, TGFX3DS_VF_MESH, nc, shell, 0xFFFFFFFFu, TGFX3DS_NATF_WORLD, NULL, 1.0f, 1.0f,
                                                 vp4[0], vp4[1], vp4[2], vp4[3], c3d_pick_scissor(esc), smi)
                && !s_exp_bad++) plat3dsBootLog("[tgfx3ds] native mesh: QUEUE REJECTED (near shell)");
        }
        nc = c3d_clip_mesh_object(s_clipn64, s_clipn64_cap, exp, ni, mp, margin, &behind_tris);
        /* ★ todo-23 verifier fix — COUNTER UNITS, NO OVERLAP. `btri` is credited BEFORE the survival test,
         * so every wholly-behind triangle the cut dropped is counted even when the whole draw then drops
         * (that is the number the clipper already computed and the code used to throw away). `strad` is
         * credited ONLY when the cut actually produced a submitted draw (nc >= 3), exactly like the dyn
         * transport below. BEFORE this fix `strad` was incremented up-front, before the cut, and `skip` was
         * ALSO incremented when nc < 3 — so one straddling draw that lost every triangle was counted in
         * BOTH draw columns. Now strad and behind are disjoint: a straddling draw whose cut survives is
         * strad, one whose cut survives nothing is behind, never both. */
        s_near_btri += behind_tris;              /* wholly-behind tris dropped INSIDE this straddling draw */
        if (nc < 3) { s_near_skip++; return; }   /* nothing survived the cut -> counted as BEHIND only */
        s_near_strad++;                          /* counted only when the clipped draw is really submitted */
        submit = s_clipn64; nsubmit = nc; use_retained = 0;
    }
    HWI_ZONE_BEGIN(mat);
    mi = c3d_native_stage_mat(&((C3dMesh *) me)->pm, mat, submit, TGFX3DS_VF_MESH, nsubmit, mp);
    HWI_ZONE_END(mat);
    if (!mi) {
        extern int g_cfg_debug;
        if (g_cfg_debug && s_noplan_log < 8) {
            char line[160];
            snprintf(line, sizeof line,
                     "[tgfx3ds] native draw NO PLAN d=%d f=%d combine=%u matcount=%d",
                     didx, turokGfxRenderFrame(), (unsigned) mat->key.combine, s_nat_mat_count);
            plat3dsBootLog(line);
            s_noplan_log++;
        }
        return;
    }
    /* ★★★ 3DS-6 (iter 132) — THE CLIP RECT IS THE GAME'S, NOT THE FULL PANEL.
     * This queued `0,0,0,0` (= applyViewport's full-panel default) while every Fast3D cmd in the same
     * replay pass carried the RDP viewport/scissor — the last named per-draw divergence left in the 3DS-6
     * residual, and its shape (interior exact, border bands 10-20) is what a wrong clip rect looks like.
     * The seam to fix it already existed on BOTH arms and was fed by the game (`camera.c:1160-1166`, S4:
     * `tgfx_set_viewport`/`tgfx_set_scissor` with the interpreter's OWN N64->backend conversion,
     * `gfx_pc.cpp:2524` `turok_gfx_viewport_rect`); `tgfx_gl.c:2540-2542` consumes it at draw time, and
     * `tgfx_c3d.c` stored it and consumed nothing. Now it consumes it, identically — and the 3DS A/B mask
     * has to carry `s4` for the game to publish it at all (a mask without S4 leaves these at zero, which
     * falls back to the previous full-panel behaviour, so the arm cannot change silently). */
    {
        /* ★ T2 item 22 (plan §3.2.2) — THE CLIP-ALL DIRECTION.
         * T1 wrote `sc = (s_sc[2] > 0 && s_sc[3] > 0) ? s_sc : NULL`, and on this transport
         * `sc == NULL` means `scissorOn = false` (`gfx_citro3d.cpp:540-542`) which replays as
         * `C3D_SetScissor(GPU_SCISSOR_DISABLE, …)` (`:450-451`) — i.e. NOTHING is clipped. T2's
         * contract for a `w<=0 || h<=0` scissor is the exact opposite: CLIP-ALL, realized on the GL
         * arm as an ENABLED EMPTY box (`gl/07_draw_mesh.inc:375-381`). So `NULL` is banned here and
         * `esc` is passed as a rect in every case, including the degenerate one: a zero rect falls
         * out of `applyViewport` as `C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 400, 0, 400)`, an empty
         * box (`x∈[0,0)`, `y∈[400,400)`), which is the PICA analogue of `glScissor(0,0,0,0)` — the
         * geometry is still submitted and graded in the command stream, nothing rasterizes.
         * NOT_TESTED: that PICA really treats an empty box as clip-all (no device in item 22); the
         * documented fallback is to drop the draw here instead of queueing it.
         * The old `vpw <= 0` collapse is GONE: `native_effective_clip` already applied the
         * full-target fallback at the computation boundary (`tgfx_common.c:2043-2046`), so doing it
         * again here would be a second, differently-spelled policy on the same value. */
        int vp4[4], vpx, vpy, vpw, vph;
        const int *sc;
        c3d_pick_viewport(evp, vp4);               /* the one selection point — see its comment */
        vpx = vp4[0]; vpy = vp4[1]; vpw = vp4[2]; vph = vp4[3];
        sc = c3d_pick_scissor(esc);                /* never NULL: NULL would disable the scissor */
        { extern int g_cfg_debug; static int s_vplog;
          if (g_cfg_debug && s_vplog < 1) {
              char lb[160];
              snprintf(lb, sizeof lb, "[tgfx3ds] natvp vp=%d,%d,%d,%d sc=%d,%d,%d,%d clipall=%d (rec)",
                       vpx, vpy, vpw, vph, sc[0], sc[1], sc[2], sc[3],
                       (sc[2] <= 0 || sc[3] <= 0));
              plat3dsBootLog(lb); s_vplog++;
          } }
        int queued;
        if (use_retained) {
            queued = gfx_citro3d_native_queue_retained(me->exp_first, ni, mp, 0xFFFFFFFFu, TGFX3DS_NATF_WORLD, NULL, 1.0f, 1.0f,
                                                       vpx, vpy, vpw, vph, sc, mi);
        } else {
            queued = gfx_citro3d_native_queue(submit, TGFX3DS_VF_MESH, nsubmit, mp, 0xFFFFFFFFu, TGFX3DS_NATF_WORLD, NULL, 1.0f, 1.0f,
                                              vpx, vpy, vpw, vph, sc, mi);
        }
        if (!queued) {
            if (!s_exp_bad++) plat3dsBootLog("[tgfx3ds] native mesh: QUEUE REJECTED (cmd/vbo budget)");
        } else {
            static int s_ok;
            extern int g_cfg_debug;
            if (g_cfg_debug && s_ok < 8) {
                char line[160];
                snprintf(line, sizeof line,
                         "[tgfx3ds] native draw QUEUED mesh=%d nv=%d ni=%d mat=%d",
                         (int) m, me->nv, ni, mi);
                plat3dsBootLog(line);
                s_ok++;
            }
        }
    }
}

/* ==================== 3DS-5(a): STEREO / REPLAY SELFTEST ====================
 *
 * Pure CPU (no GPU, no draw), run at tgfx_init on device AND in the emulator — like the 3DS-2 and 3DS-4
 * selftests, and for the same reason: it is the only part of the stereo arm the emulator can reach.
 * `gfx_3ds.c:200` arms the right eye only when the 3D slider reports > 0, and Mandarine reports garbage
 * which the port clamps to 0 (measured, not assumed) — so NO emulator run can ever show the stereo arm,
 * no matter which cfg key is set. What remains verifiable off-hardware is the arithmetic, and that is
 * exactly what a per-eye draw gets wrong.
 *
 *  A. MONO IS THE Fast3D TRANSFORM. out == tf(0) * c, explicitly out.z == c.z and out.w == c.w. The
 *     re-derived matrix this replaced got exactly this wrong: it applied the `(z - w)/2` PICA remap a
 *     second time (gfx_pc.cpp:2138 already did it) — invisible to date only because both device probes
 *     ran with the depth test OFF.
 *  B. THE SHEAR IS THE Fast3D SHEAR. Adding buildTransform's two clip-space shear terms to row 1 must move
 *     out.y by exactly `sz*c.z + sw*c.w` (the definition of the shear) and must leave x, z, w alone.
 *  C. EYE ANTISYMMETRY. Negating the shear terms negates the y delta exactly, i.e. the two eyes differ by
 *     the parallax term and nothing else. This is the property that makes a QUEUED native draw
 *     replay-safe: the cmd stores raw object-space vertices + `mp`, so re-entering it for the second eye
 *     with that eye's tf yields the other eye. Baking the MVP at record time would freeze one eye's
 *     parallax into both.
 *
 * One boot line, raw numbers, pass/fail per assertion — a probe that can fail is the whole point. */
static void c3d_fvec_apply(const C3D_Mtx *m, const float *v, float *out)
{
    int i;
    for (i = 0; i < 4; i++)
        out[i] = m->r[i].x * v[0] + m->r[i].y * v[1] + m->r[i].z * v[2] + m->r[i].w * v[3];
}

void tgfx_c3d_stereo_selftest(void)
{
    /* Column-major `mp` (the interpreter's layout) times an off-centre test vertex: every row's
     * contribution is non-zero, c.z stays inside [-c.w, +c.w] like a real in-frustum vertex, and c.w
     * differs from c.z so a row-2/row-3 mix-up cannot pass by symmetry. */
    static const float mp[16] = { 0.90f, 0.00f, 0.00f, 0.00f,
                                  0.00f, 1.20f, 0.00f, 0.00f,
                                  0.00f, 0.00f, 1.05f, 0.10f,
                                  0.00f, 0.00f, -1.00f, 3.00f };
    const float v[4] = { 0.40f, -0.75f, 2.00f, 1.00f };
    const float sz = 0.075f, sw = 0.004f;   /* magnitudes in buildTransform's own units */
    C3D_Mtx tm, ts, tl, mm, ms, ml;
    float c[4], om[4], os[4], ol[4];
    float dA, dB, dC, want;
    int i;

    c3d_native_tf_mono(&tm);
    ts = tm; ts.r[1].z += sz; ts.r[1].w += sw;   /* this eye */
    tl = tm; tl.r[1].z -= sz; tl.r[1].w -= sw;   /* the other eye */
    c3d_native_mvp(&mm, mp, &tm);
    c3d_native_mvp(&ms, mp, &ts);
    c3d_native_mvp(&ml, mp, &tl);
    /* c = mp * v, computed here independently of both transforms. */
    for (i = 0; i < 4; i++) c[i] = mp[0 * 4 + i] * v[0] + mp[1 * 4 + i] * v[1]
                                 + mp[2 * 4 + i] * v[2] + mp[3 * 4 + i] * v[3];
    c3d_fvec_apply(&mm, v, om);
    c3d_fvec_apply(&ms, v, os);
    c3d_fvec_apply(&ml, v, ol);

    /* A — mono: rotation on x/y, the PICA depth remap on z, pass-through on w. The remap is asserted
     * here (3DS-6): the native arm applies `mp` to raw mesh vertices in the shader, so it never sees
     * gfx_pc's CPU-side `z = (z_orig - w)/2`, and without it PICA's [-w, 0] depth clip removes the world. */
    const float czp = 0.5f * (c[2] - c[3]);   /* the interpreter's clip z, in PICA range */
    dA = fabsf(os[0] - om[0]) + fabsf(os[2] - om[2]) + fabsf(os[3] - om[3]);
    dA += fabsf(om[0] - c[1]) + fabsf(om[1] + c[0]) + fabsf(om[2] - czp) + fabsf(om[3] - c[3]);
    /* B — the shear moves out.y by sz*c.z + sw*c.w read from the REMAPPED z (the same lane Fast3D's
     * own shader multiplies), and only out.y. */
    want = sz * czp + sw * c[3];
    dB = fabsf((os[1] - om[1]) - want) + fabsf(os[0] - om[0]) + fabsf(os[2] - om[2])
       + fabsf(os[3] - om[3]);
    /* C — the other eye is the exact mirror of that delta. */
    dC = fabsf((ol[1] - om[1]) + (os[1] - om[1]));
    {
        char line[224];
        const float tol = 1e-4f;
        snprintf(line, sizeof line,
                 "[tgfx3ds] stereo selftest (3DS-5a): mono=%.1e shear dy=%.6f want=%.6f mouth=%.1e "
                 "asym=%.1e -> %s",
                 (double) dA, (double) (os[1] - om[1]), (double) want, (double) dB, (double) dC,
                 (dA <= tol && dB <= tol && dC <= tol) ? "PASS" : "FAIL");
        plat3dsBootLog(line);
    }
}

/* The interpreter's live light set (see turok_gfx.h). `n` includes the ambient light at index n-1;
 * 0..n-2 are directional. Stored with the SAME normalisation the GL arm uses so the two arms cannot
 * disagree about a lit section's shade. */
void tgfx_native_set_lights(int n, const float *dir_coeffs, const unsigned char *cols) {
    int i, ndir;
    if (n < 0) n = 0;
    if (n > 8) n = 8;
    s_light_n = n;
    ndir = (n > 0) ? n - 1 : 0;
    for (i = 0; i < ndir; i++) {
        s_lit_coeff[i][0] = dir_coeffs ? dir_coeffs[i * 3 + 0] : 0.0f;
        s_lit_coeff[i][1] = dir_coeffs ? dir_coeffs[i * 3 + 1] : 0.0f;
        s_lit_coeff[i][2] = dir_coeffs ? dir_coeffs[i * 3 + 2] : 0.0f;
        s_lit_col[i][0] = cols ? (float) cols[i * 3 + 0] : 0.0f;
        s_lit_col[i][1] = cols ? (float) cols[i * 3 + 1] : 0.0f;
        s_lit_col[i][2] = cols ? (float) cols[i * 3 + 2] : 0.0f;
    }
    for (; i < 8; i++) {
        s_lit_coeff[i][0] = s_lit_coeff[i][1] = s_lit_coeff[i][2] = 0.0f;
        s_lit_col[i][0] = s_lit_col[i][1] = s_lit_col[i][2] = 0.0f;
    }
    if (n > 0 && cols) {
        int a = (n - 1) * 3;
        s_lit_amb[0] = (float) cols[a + 0];
        s_lit_amb[1] = (float) cols[a + 1];
        s_lit_amb[2] = (float) cols[a + 2];
    } else {
        s_lit_amb[0] = s_lit_amb[1] = s_lit_amb[2] = 0.0f;
    }
}
/* The interpreter's live reflect-map axes (tgfx_gl.c's tgfx_native_set_lookat, same contract). */
void tgfx_native_set_lookat(int enabled, const float coeffs[2][3]) {
    if (!enabled || !coeffs) { s_lookat_valid = 0; return; }
    memcpy(s_lookat, coeffs, sizeof s_lookat);
    s_lookat_valid = 1;
}
/* ★ 3DS-7c — the interpreter's live X aspect operands, published at every native marker
 * (gfx_pc.cpp:3522) with the SAME four values tgfx_gl.c consumes. The 2-D HUD needs them: the reference
 * builds a texrect's NDC with `(ofs*w + x) * scale / ratio` and then the widescreen pillarbox, so a 2-D
 * quad that skipped them would be offset/wider than the arm it is replacing. Stored, not consumed by a
 * CPU pre-projection (the C3D transport hands `mp` to the shader); `tgfx_hud_ndc` is the consumer. */
static float s_ar_ofs, s_ar_scale = 1.0f, s_ar_ratio = 1.0f;
static int   s_ar_fb;
void tgfx_native_set_aspect(float ofs, float scale, float ratio, int fb_active) {
    s_ar_ofs = ofs; s_ar_scale = scale;
    s_ar_ratio = (ratio != 0.0f) ? ratio : 1.0f;   /* the interpreter divides by it; never 0 there */
    s_ar_fb = fb_active ? 1 : 0;
}
/* gfx_pc.cpp:1458-1461 verbatim (a render-to-texture pass skips it). */
static inline float c3d_aspect_adjust_x(float x, float w) {
    if (s_ar_fb) return x;
    return (s_ar_ofs * w + x) * s_ar_scale / s_ar_ratio;
}
/* gfx_pc.cpp:1676-1682 verbatim (`gfx_ws_pillarbox`): scale a clip-space X into the CENTRED 4:3 region so
 * 2-D content stays undistorted on a wide output. The interpreter applies it to every vertex of a 2-D
 * (ortho) projection (`gfx_pc.cpp:1728`), i.e. the HUD texrects, the menu ortho tris and the automap's
 * line endpoints alike — so both of this backend's 2-D consumers share ONE spelling of it here. */
static inline float c3d_ws_pillarbox(float x) {
    extern int g_cfg_widescreen;
    extern float g_turok_aspect;
    if (g_cfg_widescreen && g_turok_aspect > 1.3334f) return x * (4.0f / 3.0f) / g_turok_aspect;
    return x;
}

/* ★ S10 (HUD/2D) — an N64 screen PIXEL -> device NDC, the C3D half of tgfx_gl.c:877. Same three steps the
 * reference's texrect build uses (gfx_pc.cpp gfx_dp_texture_rectangle): `x/160 - 1`, `-(y/120) + 1`, the
 * interpreter's X aspect adjustment, then the widescreen 2-D pillarbox. This function is the game's ONLY
 * source of the staged 2-D quad's coordinates (onscrn.c:3591/3775), so if the two backends disagree here
 * the whole HUD moves — it is not a per-element offset. */
void tgfx_hud_ndc(float px, float py, float *ox, float *oy) {
    /* The divisor is HALF the screen (the interpreter's `x / (4*HALF_SCREEN_WIDTH) - 1` with
     * SCREEN_WIDTH = 320, i.e. `x / 160 - 1`); dividing by 320 would shrink the HUD toward the centre. */
    float x = px * (1.0f / 160.0f) - 1.0f;
    float y = 1.0f - py * (1.0f / 120.0f);
    x = c3d_aspect_adjust_x(x, 1.0f);
    x = c3d_ws_pillarbox(x);
    if (ox) *ox = x;
    if (oy) *oy = y;
}

/* ============================ dynamic geometry ============================ */
/* Every dynamic consumer stages through `tgfx_native_stage_dyn_state` (which COPIES into the frame
 * pool) and replays through `tgfx_draw_dyn_mvp`. The shared dynamic submit (3DS-7c) lives below with
 * the transport it belongs to. */
/* T2 item 22 (plan §3.2.2 row 2): the effective clip is a parameter, not a read of the build-time
 * store — see `tgfx_draw_mesh_mvp` for the contract and §3.2.2 for the CLIP-ALL direction. */
static void c3d_dyn_submit(const TGfxVtxDyn *v, int nv, const TGfxMaterial *mat,
                           const float *mp, int is2d, const int evp[4], const int esc[4]);

/* ★ 3DS-7d (S11) — the automap's gspL3DEX segments.
 *
 * Turok draws the map with the line microcode: each `gSPLine3D` is rasterised by the RDP as a SCREEN-SPACE
 * segment of width (1.5 + wd/2) N64 pixels, and the interpreter reproduces that by expanding the segment
 * into a quad in NDC (`gfx_sp_line3d`, cited via T1's comment at `../turok/port/src/tgfx_c3d.c:3905` —
 * the cited `gfx_pc.cpp:2488-2523` DOES exist in `../perfect_dark/port/fast3d/gfx_pc.cpp` (and its
 * byte-identical review copy at `../perfect-dark-native/run-data/reviews/p1-b04/gfx_pc.cpp`, md5
 * c6a1baf5a36e671779645bd91e76a8ce), but those lines are TEXGEN-lattice code (`PD_TEXGEN_EXACT_K` /
 * `sCapTgLat`), NOT a LINE3D / `gfx_sp_line3d` rasteriser — consistent with the F4 width note below).
 * The expansion cannot happen at the emit site — the map's MVP is only live when the NOOP marker
 * replays — so it happens here, in the same place and
 * with the same formula the GL arm uses (`expand_lines_ndc`, gl/08_draw_dyn.inc:88-148). Keeping the formula rather
 * than inventing one is what makes the two native arms agree with the reference: the endpoints are the
 * PROJECTED ones (`x/w`), the perpendicular is taken in screen-PIXEL space so the line has a uniform width
 * in any direction, and the two triangles are the interpreter's own (0,1,2)+(1,3,2).
 *
 * ★ TWO THINGS THIS BACKEND DOES THAT THE GL ARM DOES NOT: the X aspect adjustment and the 2-D pillarbox
 * are applied to the CLIP-SPACE x of every vertex of a 2-D projection BEFORE the divide, so the map lines
 * land in the centred 4:3 band on a 5:3 panel with widescreen on. The AUTHORITY for that is this backend's
 * OWN code plus the GL arm's, not a reference citation: `c3d_aspect_adjust_x` / `c3d_ws_pillarbox` (this
 * file) are fed by `tgfx_native_set_aspect` from the record's st_ao/st_asc/st_arat/st_afb, and the GL arm's
 * `expand_lines_ndc` (gl/08_draw_dyn.inc:125-126) divides immediately with no such step. An earlier draft
 * of this paragraph cited `gfx_pc.cpp:1724-1728` as the reference that mandates the adjustment; that
 * citation is RETRACTED and was never checked — see the F4 block below for why and what stands in its
 * place. What is therefore CLAIMED is only that the two arms differ on this axis and this arm keeps the
 * adjustment; that the adjustment is what the reference does is NOT claimed, and neither arm's map-line
 * placement has a shipped pixel behind it (the path is dead in both arms).
 *
 * `wd` is 0 at every Turok call site, so the width is the constant 1.5 N64 px scaled with the viewport
 * height exactly like the reference. Returns vertices written (a multiple of 6), 0 = nothing to draw.
 *
 * ★ todo-23 F4 — AUTHORITY AND LIVE STATUS OF THIS PATH (recorded so the next reader does not re-litigate it):
 *   - VIEWPORT SOURCE: now the record's `evp` (item 22 decision 2), matching the GL arm. Fixed.
 *   - ASPECT / PILLARBOX: the C3D arm applies `c3d_aspect_adjust_x` + `c3d_ws_pillarbox` to clip x before
 *     the divide (this file, the two helpers above); the GL arm does NOT — gl/08_draw_dyn.inc:125-126 is
 *     `ax /= aw; ... bx /= bw;` with nothing before it. So on this axis the two arms differ and C3D keeps
 *     its adjustment. (An earlier draft cited a reference `gfx_pc.cpp:1724-1728` for the C3D side; that
 *     citation STAYS RETRACTED, but the correction that retracted it gave the wrong reason and is itself
 *     corrected here. `../perfect-dark-native/port/fast3d/gfx_pc.cpp` does NOT exist — that part holds —
 *     but `../perfect_dark/port/fast3d/gfx_pc.cpp` DOES (1,671,872 B / 26,606 lines), and the review copy
 *     at `../perfect-dark-native/run-data/reviews/p1-b04/gfx_pc.cpp` is byte-identical to it (md5
 *     c6a1baf5a36e671779645bd91e76a8ce), so "the only local gfx_pc.cpp is a review snapshot" was false.
 *     The retraction never depended on the path: in the real PD file :1724-1728 is texture-upload code
 *     (tile width/height/line_size_bytes), the file has NO `LINE3D` / `gfx_sp_line3d` line rasteriser
 *     anywhere (0 matches), and its aspect step is `gfx_adjust_x_for_aspect_ratio` at :19479 (applied in
 *     the vertex transform at :19919), not a line-path pillarbox. So the cited lines carry no line/aspect
 *     implementation in ANY local tree. The divergence is therefore recorded from the two arms' own code,
 *     and NOTHING here claims which arm matches the reference on this axis.) Neither is a double-apply:
 *     the C3D mvp does not
 *     fold aspect (it is applied per-vertex only here).
 *   - LIVE STATUS: the runtime line path is DEAD in Turok 2 for BOTH arms — `T2R_DrawLine3D` has zero
 *     callers and the automap expands to quads at the emit site under TARGET_PORT
 *     (src/us/vm1/AutomapDraw/AutomapDraw.c:251-282); the GL gate is gl/08_draw_dyn.inc:197-201. Only host
 *     code exercises TGFX_PRIM_LINES (the vp selftest, tgfx_common.c:2590; port/tests/t2_vp_harness.c:293).
 *     So the cross-arm agreement above is settled on the two arms' code, not on a shipped pixel. Host
 *     line-agreement gate: a one-off host model (line_agree.py, kept in the round's scratch dir, not
 *     shipped) mirrors both expansions on a fixed segment set under one evp. It mirrors the two C3D helpers
 *     with their DEFAULT state (st_ao=0, st_asc=1, st_arat=1, st_afb=0, widescreen off), i.e. an identity
 *     aspect and an identity pillarbox, so what its PASS actually proves is that the two expansions agree
 *     WHEN THE C3D ASSESSMENT IS IDENTITY — it is a shared-arithmetic check, not a cross-arm parity proof,
 *     and it does not measure the aspect/pillarbox divergence at all (compile-only / NOT_TESTED on device).
 *   - WIDTH FORMULA: `(1.5 + wd/2)` is inherited from T1's comment (the `gfx_sp_line3d` citation
 *     `gfx_pc.cpp:2488-2523` traces to `../turok/port/src/tgfx_c3d.c:3905`; in the real PD file those
 *     lines are the TEXGEN lattice, not a line rasteriser). `G_LINE3D` IS DEFINED — opcode 0x08 in the
 *     L3DEX/F3DEX2 table and `G_IMMFIRST-10` in the F3DEX table, with `gsSPLine3D` display-list macros
 *     (libultraship `include/libultraship/libultra/gbi.h:80,107,2036-2059`; `F3DEX2_G_LINE3D` at
 *     `include/fast/f3dex2.h:30`) — but it has NO local rasteriser implementation in any local tree to
 *     re-derive it from (the interpreter has no handler: docs/port/LIBULTRASHIP.md:222,
 *     docs/port/GBI.md:140), so the 1.5 constant is UNVERIFIED against a local reference — recorded, not
 *     claimed. */
static TGfxVtxDyn *s_lnv; static int s_lncap;
static int c3d_expand_lines(const TGfxVtxDyn *v, int nv, const float *mp, float width_px,
                            const int evp[4])
{
    /* ★ todo-23 F4 — the record's EFFECTIVE viewport, not the build-time s_vp store. Item 22 decision 2
     * (docs/decisions.md todo-22) forbids the executor from reading the build-time s_vp/s_sc store; the
     * GL arm already reads the draw's evp (gl/08_draw_dyn.inc:88-92, the todo-16 fix) and this arm was
     * the one still out of contract. c3d_pick_viewport maps a NULL evp to the full-target sentinel
     * {0,0,0,0}; a sentinel (size 0) falls back to the DEVICE panel (400x240), which is what the
     * interpreter would use for a mask that carries no S4 viewport. */
    int vp4[4];
    c3d_pick_viewport(evp, vp4);
    const float vw = (vp4[2] > 0) ? (float) vp4[2] : 400.0f;
    const float vh = (vp4[3] > 0) ? (float) vp4[3] : 240.0f;
    const float hw = vw * 0.5f, hh = vh * 0.5f;
    const float n64_px = (width_px > 0.0f) ? width_px : 1.5f;   /* gfx_sp_line3d's (1.5 + wd/2), wd == 0 */
    const float half_px = n64_px * 0.5f * (vh / 240.0f);
    extern int g_turok_proj_is_2d;
    const int is2d = (g_turok_proj_is_2d != 0);
    int i, n = 0;

    if (nv < 2) return 0;
    if (((nv / 2) * 6) > s_lncap) {
        const int nc = (nv / 2) * 6 + 64;
        TGfxVtxDyn *nd = (TGfxVtxDyn *) realloc(s_lnv, (size_t) nc * sizeof(*nd));
        if (!nd) return 0;
        s_lnv = nd; s_lncap = nc;
    }
    for (i = 0; i + 1 < nv; i += 2) {
        const TGfxVtxDyn *ea = &v[i], *eb = &v[i + 1];
        float ax, ay, az, aw, bx, by, bz, bw, dx, dy, len, nx, ny;
        /* The four corners live in their OWN array: the fan-out below writes s_lnv[n..n+5], so an
         * aliased corner would be overwritten before it is read (the S11 "half-width lines" bug
         * tgfx_gl.c documents at its q[4] — same trap, same fix). */
        TGfxVtxDyn q[4];
        static const float sgn[4] = { 1.0f, -1.0f, 1.0f, -1.0f };
        static const int   tri[6] = { 0, 1, 2, 1, 3, 2 };
        int k;

        ax = ea->x*mp[0] + ea->y*mp[4] + ea->z*mp[8]  + mp[12];
        ay = ea->x*mp[1] + ea->y*mp[5] + ea->z*mp[9]  + mp[13];
        az = ea->x*mp[2] + ea->y*mp[6] + ea->z*mp[10] + mp[14];
        aw = ea->x*mp[3] + ea->y*mp[7] + ea->z*mp[11] + mp[15];
        bx = eb->x*mp[0] + eb->y*mp[4] + eb->z*mp[8]  + mp[12];
        by = eb->x*mp[1] + eb->y*mp[5] + eb->z*mp[9]  + mp[13];
        bz = eb->x*mp[2] + eb->y*mp[6] + eb->z*mp[10] + mp[14];
        bw = eb->x*mp[3] + eb->y*mp[7] + eb->z*mp[11] + mp[15];
        if (aw <= 0.0f || bw <= 0.0f) continue;       /* behind the eye (gfx_sp_line3d) */
        /* The interpreter applied these two to the vertex's clip x before projecting it, so the
         * divide must happen AFTER them (see the note above). */
        ax = c3d_aspect_adjust_x(ax, aw); if (is2d) ax = c3d_ws_pillarbox(ax);
        bx = c3d_aspect_adjust_x(bx, bw); if (is2d) bx = c3d_ws_pillarbox(bx);
        ax /= aw; ay /= aw; az /= aw;
        bx /= bw; by /= bw; bz /= bw;

        dx = (bx - ax) * hw; dy = (by - ay) * hh;
        len = sqrtf(dx * dx + dy * dy);
        if (len < 1e-6f) continue;                    /* degenerate segment */
        nx = (-dy / len) * half_px / hw;
        ny = ( dx / len) * half_px / hh;

        for (k = 0; k < 4; k++) {
            const TGfxVtxDyn *src = (k < 2) ? ea : eb;
            const float px = (k < 2) ? ax : bx, py = (k < 2) ? ay : by, pz = (k < 2) ? az : bz;
            q[k] = *src;
            q[k].x = px + sgn[k] * nx;
            q[k].y = py + sgn[k] * ny;
            q[k].z = pz;
        }
        for (k = 0; k < 6; k++) s_lnv[n + k] = q[tri[k]];
        n += 6;
    }
    return n;
}

/* ==================== the dynamic transport ====================
 *
 * A dynamic draw has no retained mesh: the game hands float vertices that change every frame. It shares
 * everything downstream of the vertex source with the world path (tgfx_draw_mesh_mvp): the same native
 * program, the same material plan staged at the same record-time marker and the same `NATF_WORLD` cmd,
 * so replay has one code path and a dynamic draw lands in stream order and per eye like a world section.
 * Only the vertex format differs: a TGfxVtxDyn is what the GPU reads (TGFX3DS_VF_DYN: float position
 * and texcoord, u8 colour), where a mesh vertex is TGFX3DS_VF_MESH.
 *
 * Units shared with the world path: the texcoord is the raw 10.5 value as a float (the material's
 * tex_scale carries `mult/65536/32/texW`), which is what a section's `TGfxVtxN64.s` holds, so the same
 * uv scale, half-texel bias and integer quantiser in `tgfx_c3d_apply_native_draw` serve both.
 *
 * Primitives: a triangle list. Quads and lines are fanned or expanded to triangles by the callers below;
 * any other primitive is refused, because a TRIANGLES draw of it would render garbage.
 *
 * Near-plane: a per-frame float list has no AABB, so there is no whole-draw BEHIND drop, but the
 * WORLD-space triangle branch now cuts straddling triangles on the CPU (todo-23 F5, c3d_clip_dyn_object)
 * exactly like the mesh path; the screen-space QUADS_NDC / LINES branches (identity mp) are not clipped.
 * compile-only / NOT_TESTED. */
/* The shared submit of every dynamic consumer (world-space triangles, screen-space quads and lines):
 * stage the material plan and queue the caller's vertices as they are. The one place that decides the
 * viewport/clip rect and the queue flags, like the world mesh path.
 * `is2d` marks a screen-space draw: its vertices are already clip-space (so `mp` is the identity) and the
 * replay must use the MONO transform, not the eye's (TGFX3DS_NATF_2D). */
static void c3d_dyn_submit(const TGfxVtxDyn *v, int nv, const TGfxMaterial *mat,
                           const float *mp, int is2d, const int evp[4], const int esc[4])
{
    int mi, vpx, vpy, vpw, vph;
    const int *sc;
    /* As GL: a screen-space quad or line has no back. */
    TGfxMaterial flat;
    if (is2d && (mat->key.flags & TGFX_MF_CULL_BACK)) {
        flat = *mat;
        flat.key.flags &= ~TGFX_MF_CULL_BACK;
        mat = &flat;
    }
    /* Same request as the world path, same reason: the per-draw fog factor (plan mode 2) is a function
     * of this draw's vertices and mp. */
    s_frame_draw++;          /* keep the frame's draw ordinal unique across both transports */
    HWI_ZONE_BEGIN(mat);
    mi = c3d_native_stage_mat(&s_dyn_pm, mat, v, TGFX3DS_VF_DYN, nv, mp);
    HWI_ZONE_END(mat);
    if (!mi) {
        { extern int g_cfg_debug; static int s_nm;
          if (g_cfg_debug && s_nm < 4) {
              char lb[128];
              snprintf(lb, sizeof lb, "[tgfx3ds] native dyn: NO PLAN cc=%u verts=%d",
                       (unsigned) mat->key.combine, nv);
              plat3dsBootLog(lb); s_nm++;
          } }
        return;
    }
    /* The record's effective clip, identically to the world path: `evp`/`esc` are already in the
     * panel's logical 400x240 draw-area space, `sc` is `esc` in EVERY case (a degenerate rect is
     * CLIP-ALL; NULL would switch the scissor off — see the long note in tgfx_draw_mesh_mvp), and
     * the zero-viewport collapse is not repeated here because native_effective_clip already ran it. */
    { int vp4[4]; c3d_pick_viewport(evp, vp4);      /* the one selection point — see its comment */
      vpx = vp4[0]; vpy = vp4[1]; vpw = vp4[2]; vph = vp4[3]; }
    sc = c3d_pick_scissor(esc);
    if (!gfx_citro3d_native_queue(v, TGFX3DS_VF_DYN, nv, mp, 0xFFFFFFFFu,
                                  TGFX3DS_NATF_WORLD | (is2d ? TGFX3DS_NATF_2D : 0u),
                                  NULL, 1.0f, 1.0f, vpx, vpy, vpw, vph, sc, mi)) {
        if (!s_exp_bad++) plat3dsBootLog("[tgfx3ds] native dyn: QUEUE REJECTED (cmd/vbo budget)");
        return;
    }
    HWI_COUNT(dyn, 1);
    { extern int g_cfg_debug; static int s_ok;
      if (g_cfg_debug && s_ok < 8) {
          char lb[160];
          snprintf(lb, sizeof lb, "[tgfx3ds] native dyn QUEUED nv=%d mat=%d cc=%u%s",
                   nv, mi, (unsigned) mat->key.combine, is2d ? " 2d" : "");
          plat3dsBootLog(lb); s_ok++;
      } }
}

/* T2 item 22 (plan §3.2.2 row 3): T2's signature carries the record's effective viewport/scissor;
 * both are forwarded unchanged to every internal submit below (the QUADS_NDC fan, the LINES
 * expansion and the plain triangle path) so no branch silently falls back to the build-time store. */
void tgfx_draw_dyn_mvp(const TGfxVtxDyn *v, int nv, const TGfxMaterial *mat,
                       const float *mp, int prim, const int evp[4], const int esc[4])
{
    /* ★ 3DS-7d: LINES take PAIRS, so the minimum is 2, not 3. The S11 map stages one vertex per
     * segment ENDPOINT (map.c MAP_LINE appends two), and a scope that happens to carry a single
     * segment (a two-region map) is legal — the shared `nv < 3` guard silently dropped it. Every
     * other primitive below still refuses fewer than 3 at its own branch. */
    if (!s_nat_ready || !v || !mat || !mp || nv < 2) return;
    /* ★★ 3DS-7c (S10/S13) — SCREEN-SPACE QUADS. The caller's 4 verts are ALREADY clip-space
     * (`ul, ll, ur, lr`; the game builds them with `tgfx_hud_ndc`), so the GL arm draws them under an
     * IDENTITY MVP with culling off and no uv bias (tgfx_gl.c:2785-2805). PICA has no quad primitive in
     * this transport — the replay issues GPU_TRIANGLES — so the quad is fanned into the interpreter's own
     * two triangles ((ul,ll,ur) + (ll,lr,ur), gfx_pc.cpp gfx_dp_texture_rectangle) here, at RECORD time,
     * and submitted as a 6-vertex list. The identity `mp` is passed through to the queue so the replay's
     * `c3d_native_mvp` composes `tf x I` = the panel transform alone, exactly like a Fast3D texrect whose
     * verts are handed to buildTransform. */
    if (prim == TGFX_PRIM_QUADS_NDC) {
        static const int tri[6] = { 0, 1, 2, 1, 3, 2 };
        TGfxVtxDyn six[6];
        float id[16];
        int k;
        if (nv < 4) return;
        for (k = 0; k < 6; k++) six[k] = v[tri[k]];
        memset(id, 0, sizeof id);
        id[0] = id[5] = id[10] = id[15] = 1.0f;   /* column-major identity (the same either way up) */
        c3d_dyn_submit(six, 6, mat, id, 1, evp, esc);
        return;
    }
    if (prim == TGFX_PRIM_LINES) {
        /* ★ 3DS-7d (S11) — the automap. Expand the segments to screen-space quads with the
         * interpreter's own formula (c3d_expand_lines), then submit the resulting triangle list as a
         * SCREEN-SPACE (2-D) draw: identity MVP, the MONO transform on replay and no half-texel bias,
         * exactly like the QUADS_NDC branch above — a line quad has no facing and no parallax, and the
         * Fast3D arm flattens the same draws (the map's projection is ortho, gfx_citro3d.cpp:2586). */
        float id[16];
        const int n = c3d_expand_lines(v, nv, mp, 0.0f, evp);   /* wd == 0 at every Turok call site */
        { extern int g_cfg_debug; static int s_ll;
          /* ★ 3DS-7d acceptance — BOTH MATRIX SCOPES. The map stages one LINES batch per scope
           * (map.c:1007 the mMap region/player/enemy batch, :1054 the mIdent compass batch), so a
           * boot with `forcemap 1` must show a PER-FRAME pair of these lines with very different
           * segment counts (hundreds vs six). One number would be a half-transport (the iter-132
           * clip-rect class), so this is the observation the box asks for, not a guess. */
          if (g_cfg_debug && s_ll < 16) {
              char lb[160];
              snprintf(lb, sizeof lb, "[tgfx3ds] native lines QUEUED segs=%d nv=%d quads=%d 2d",
                       nv / 2, nv, n / 6);
              plat3dsBootLog(lb); s_ll++;
          } }
        if (n < 3 || !mat) return;
        memset(id, 0, sizeof id);
        id[0] = id[5] = id[10] = id[15] = 1.0f;
        c3d_dyn_submit(s_lnv, n, mat, id, 1, evp, esc);
        return;
    }
    if (prim != TGFX_PRIM_TRIS) {
        /* Refuse rather than draw a strip/quad/line list as independent triangles (garbage). */
        { extern int g_cfg_debug;
          static int s_pl;
          if (g_cfg_debug && s_pl < 3) {
              char lb[128];
              snprintf(lb, sizeof lb, "[tgfx3ds] native dyn: prim=%d not implemented (draw skipped)", prim);
              plat3dsBootLog(lb); s_pl++;
          } }
        return;
    }
    /* ★ todo-23 F5 — CPU straddle clip on the WORLD-space dynamic triangles (skinned parts, particles).
     * The QUADS_NDC / LINES branches above are screen-space (identity mp) and are NOT clipped. A float
     * list has no AABB, so there is no whole-draw BEHIND drop; the cut is per triangle. If no vertex is
     * behind the plane (the common case) the draw is submitted unchanged; otherwise the survivors are
     * cut in object space (c3d_clip_dyn_object) and re-submitted, and the part between the eye and the
     * near plane follows at near depth (c3d_clip_dyn_shell). */
    if (c3d_dyn_any_behind(v, nv, mp)) {
        int behind_tris = 0, nc, ns, want = nv * 3;   /* the shell part: up to 5 corners a triangle */
        float shell[16];
        if (want > s_clipdyn_cap) {
            TGfxVtxDyn *cp = (TGfxVtxDyn *) realloc(s_clipdyn, (size_t) want * sizeof *cp);
            if (!cp) { if (!s_exp_bad++) plat3dsBootLog("[tgfx3ds] native dyn: clip alloc FAILED"); return; }
            s_clipdyn = cp; s_clipdyn_cap = want;
        }
        nc = c3d_clip_dyn_object(s_clipdyn, s_clipdyn_cap, v, nv, mp, &behind_tris);
        /* Counter order the mesh path now matches: btri first (counts every dropped tri, even if the whole
         * draw then drops), skip on nc < 3, strad ONLY when a clipped draw is actually submitted, so the
         * two draw counters cannot both claim one draw. */
        s_near_btri += behind_tris;              /* wholly-behind tris dropped INSIDE this straddling draw */
        if (nc >= 3) {
            s_near_strad++;                      /* a straddling dyn draw, now clipped */
            c3d_dyn_submit(s_clipdyn, nc, mat, mp, 0, evp, esc);
        } else s_near_skip++;                    /* nothing past the near plane */
        ns = c3d_clip_dyn_shell(s_clipdyn, s_clipdyn_cap, v, nv, mp);
        if (ns < 3) return;
        c3d_shell_mvp(shell, mp);
        c3d_dyn_submit(s_clipdyn, ns, mat, shell, 0, evp, esc);
        return;
    }
    c3d_dyn_submit(v, nv, mat, mp, 0, evp, esc);
}

/* ============================ 2D ============================ */
/* ★ 3DS-7c — the HAL's immediate 2-D path, mirroring tgfx_gl.c's `tgfx_2d_begin`/`emit_quad`: the caller
 * supplies N64 SCREEN PIXELS under the ortho that `tgfx_2d_begin(w,h)` declares, and the backend turns
 * each rect into the same screen-space quad the staged S10 consumer stages. (The game's HUD does NOT use
 * this path — it stages through `tgfx_native_stage_dyn_state` so its draws replay at their DL marker; the
 * frame-clear bands below are its caller.) */
static int s_2d_w = 320, s_2d_h = 240;
void tgfx_2d_begin(int w, int h) { if (w > 0) s_2d_w = w; if (h > 0) s_2d_h = h; }
static void c3d_2d_quad(TGfxTex t, float x, float y, float w, float h,
                        float u0, float v0, float u1, float v1, const uint8_t rgba[4], TGfxRender rm)
{
    TGfxVtxDyn q[4];
    TGfxMaterial m;
    const float x1 = x + w, y1 = y + h;
    const float hw = 0.5f * (float) s_2d_w, hh = 0.5f * (float) s_2d_h;
    /* the tgfx_2d_begin ortho (pixel -> NDC), evaluated on the CPU because the transport's 2-D branch
     * takes clip-space vertices and an identity `mp`. */
    q[0].x = x / hw - 1.0f;  q[0].y = 1.0f - y / hh;   q[0].u = u0; q[0].v = v0; q[0].z = 0.0f;
    q[1].x = x / hw - 1.0f;  q[1].y = 1.0f - y1 / hh;  q[1].u = u0; q[1].v = v1; q[1].z = 0.0f;
    q[2].x = x1 / hw - 1.0f; q[2].y = 1.0f - y / hh;   q[2].u = u1; q[2].v = v0; q[2].z = 0.0f;
    q[3].x = x1 / hw - 1.0f; q[3].y = 1.0f - y1 / hh;  q[3].u = u1; q[3].v = v1; q[3].z = 0.0f;
    memset(&m, 0, sizeof m);
    m.key.render = (uint16_t) rm;
    /* T2 item 22: T1 used TGFX_CC_MODULATERGBA, which is libultra id 35. T2 renamed that enum slot
     * to TGFX_CC_T2_35 (`turok_gfx.h:131`, pinned by `_Static_assert(... == 35)` at `:930`) and
     * documents id 35 as the kind-4/5 two-tile LOD blend, NOT a modulate (`:116-129`) — so
     * TGFX_CC_MODULATERGB is arguably the closer combiner for a 2-D tint fill. Item 22 takes the
     * slot-preserving id 35 and hands the semantic question to the TEV-lowering item: neither id
     * is TEV-lowered yet, so nothing here is pixel-visible in item 22. The no-texture branch
     * keeps TGFX_CC_PRIMITIVE exactly as T1 had it. */
    /* ★ todo-23 (item-22 :4145 question RESOLVED) — the textured T2_35 branch below is DEAD in the
     * shipped tree: its ONLY caller is `tgfx_2d_fill` (this file), and that caller passes `TGFX_NULL` for
     * `t` unconditionally, so the live 2-D fill path is ALWAYS `TGFX_CC_PRIMITIVE` (the untextured tint
     * fill T1 used). No caller passes a non-NULL texture, so the `TGFX_CC_T2_35` (kind-4/5 two-tile LOD
     * blend) arm is never taken here. Decision: keep the branch (harmless, and correct if a textured 2-D
     * fill is ever wired) but record that it is unreached; the semantic question item 22 deferred (id 35 vs
     * MODULATERGB for a 2-D tint) is moot while the arm is dead. GATE, restated to match what it actually
     * prints (an earlier draft claimed the grep returns "one line" — it does not):
     * `grep -n 'c3d_2d_quad(' port/src/tgfx_c3d.c` matches the static definition, every mention inside
     * this comment block, and exactly ONE CALL SITE — the `c3d_2d_quad(TGFX_NULL, x, y, w, h, ...)` in
     * `tgfx_2d_fill`. The gate is ONE CALL SITE, NOT one grep line. The call is the only match that is
     * neither a definition nor a `*` comment line, so the self-verifying form is
     *   grep -n 'c3d_2d_quad(' port/src/tgfx_c3d.c | grep -v '^[0-9]*: *\*' | grep -v 'static void'
     * which leaves exactly that one line (verified: 1 line). */
    m.key.combine = (t != TGFX_NULL) ? (uint16_t) TGFX_CC_T2_35 : (uint16_t) TGFX_CC_PRIMITIVE;
    m.key.flags = (t != TGFX_NULL) ? (uint32_t) (TGFX_MF_CLAMP_S | TGFX_MF_CLAMP_T) : 0u;
    m.tex = t;
    m.tex1 = TGFX_NULL;
    memcpy(m.prim, rgba, 4);
    m.env[0] = m.env[1] = m.env[2] = m.env[3] = 255;
    m.prim_lod = 0;
    m.tex_scale_s = 1.0f; m.tex_scale_t = 1.0f;
    m.tex_q_s = 0.0f; m.tex_q_t = 0.0f;
    { int i; for (i = 0; i < 4; i++) memcpy(q[i].rgba, rgba, 4); }
    /* ★ P5 STEP 6 (iter 309) — `tgfx_draw_dyn_mvp` rejects a NULL `mp` (its top guard), so the old
     * `(const float *) 0` here made every tgfx_2d_fill a silent NO-OP on C3D. The
     * QUADS_NDC branch never reads `mp` (it uses its own identity), so pass an explicit identity to
     * satisfy the guard. This is what lets the P5 letterbox band clear reuse this fill path. */
    /* T2 item 22 (plan §3.2.2 row 4, §3.7 policy 4) — a 2-D fill has NO clip parameter to inherit:
     * this function is static and `tgfx_2d_fill`, its only caller, has the HAL-fixed signature at
     * `turok_gfx.h:972`. So the pair is supplied HERE, and it is the one pair this plan uses for
     * every band/screen fill:
     *   evp {0,0,0,0}     the backend's own full-panel sentinel (applyViewport:422-423 turns it into
     *                     C3D_SetViewport(0,0,240,400)); size-agnostic, which is why the vault
     *                     prefers it over restating 400x240.
     *   esc {0,0,400,240} the EXPLICIT full-target scissor. {0,0,0,0} here would be CLIP-ALL.
     * The band rects themselves are already in the geometry through the `s_2d_w/s_2d_h` ortho above,
     * which is N64 pixel space (TGFX_SCREEN_WD/HT) and must never reach a clip rect (plan §3.7
     * policy 1) — that is the letterbox bug the reference fixed in `a151accc` and generalised in
     * `35f5f72a`, neither of which is an ancestor of the imported tree. */
    { static const float ident[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
      tgfx_draw_dyn_mvp(q, 4, &m, ident, TGFX_PRIM_QUADS_NDC,
                        c3d_fulltarget_vp, c3d_fulltarget_sc); }
}
void tgfx_2d_fill(float x, float y, float w, float h, const uint8_t rgba[4], TGfxRender rm) {
    c3d_2d_quad(TGFX_NULL, x, y, w, h, 0.0f, 0.0f, 0.0f, 0.0f, rgba, rm);
}

/* ★★ P5 STEP 6 (iter 309) — the LETTERBOX band transport. `C3D_FrameBufClear` (what
 * C3D_RenderTargetClear inlines) is a `GX_MemoryFill` over the framebuffer's backing memory, so it
 * ignores the scissor and cannot clear a band (measured: findings/p5-the-c3d-depth-reset-has-its-
 * executor-and-the-band-clear-cannot-be-a-scissored-clear.md). For a letterboxed frame the fog wash is
 * 2-3 bands (black bar / fog band / black bar), so draw each band as an OPAQUE screen-space quad through
 * the same dynamic transport S10/S13 use, STAGED at record time (this runs from tgfx_frame_clear_apply at
 * frame-open) so the quads land in sCmds BEFORE the world's first draw — the stream position the reference
 * arm's fill rects occupied. The frame owner still clears the whole target black first; the quads paint the
 * fog band over it. The black bars need no quad (the clear is already black) but are drawn anyway so the
 * native arm matches the reference's clear-all-bands behaviour exactly.
 *
 * ★ The 2-D render modes disable depth on GL (tgfx_gl.c:1317-1320) but `c3d_plan_build` otherwise takes
 * depth from the interpreter's LIVE word (`s_dp_test`), which at frame-open still holds the PREVIOUS
 * frame's last draw — so depth is forced off here and restored. The band is opaque (alpha 255), so even
 * though PASS_CLD_SURF_2D leaves blending on, src_alpha*1 + dst*0 == the band colour exactly (a
 * mathematical no-op, not a coverage compromise).
 *
 * ★ T2 item 22 (plan §3.2.2 row 5, §3.7 policies 1/4) — the viewport/scissor staging is GONE. T1
 * wrote `s_vp = {0,0,TGFX_SCREEN_WD,TGFX_SCREEN_HT}` and `s_sc = {0,0,0,0}` around the band loop
 * because `c3d_dyn_submit` used to read the build-time store. Two things are wrong with that under
 * T2's contract: an executor must not write the store the camera feeds
 * (`turok_gfx.h:936-937`), and `s_vp` is in the panel's logical 400x240 units, so 320x240 covered
 * PICA vp 0,80,240,320 and left columns 320..400 on the black clear — the letterbox bug the
 * reference fixed in `a151accc` and generalised in `35f5f72a` (vault
 * 10-projects/turok/findings/3ds-cinematic-letterbox-band-clear-filled-320-of-400-columns.md and
 * 2d-rects-take-the-full-target-not-the-camera-viewport.md; neither commit is an ancestor of the
 * imported tree, so this is an adoption of their SEMANTICS). The clip pair now travels per draw as
 * the explicit `evp {0,0,0,0}` / `esc {0,0,400,240}` inside `c3d_2d_quad`. `tgfx_2d_begin` STAYS:
 * that is the ortho the band rects are built in (N64 pixel space), not a viewport. The depth/cycle
 * save/restore is unrelated and stays too. */
static void c3d_stage_frame_clear_bands(void)
{
    int i;
    int sv_t = s_dp_test, sv_w = s_dp_write, sv_c = s_cycle_2cyc;
    if (!s_nat_ready || s_fcbandn <= 0) return;
    s_dp_test = 0; s_dp_write = 0; s_cycle_2cyc = 0;   /* a fill rect is 1-cycle, like the reference */
    tgfx_2d_begin(TGFX_SCREEN_WD, TGFX_SCREEN_HT);
    for (i = 0; i < s_fcbandn; i++) {
        uint32_t a8 = c3d_fill5551_to_rgba8(s_fcbands[i].fill5551);
        uint8_t rgba[4];
        rgba[0] = (uint8_t) ((a8 >> 24) & 0xff);
        rgba[1] = (uint8_t) ((a8 >> 16) & 0xff);
        rgba[2] = (uint8_t) ((a8 >>  8) & 0xff);
        rgba[3] = 255;
        tgfx_2d_fill((float) s_fcbands[i].x0, (float) s_fcbands[i].y0,
                     (float) (s_fcbands[i].x1 - s_fcbands[i].x0),
                     (float) (s_fcbands[i].y1 - s_fcbands[i].y0),
                     rgba, TGFX_RM_PASS_CLD_SURF_2D);
    }
    s_dp_test = sv_t; s_dp_write = sv_w; s_cycle_2cyc = sv_c;
}
void tgfx_2d_end(void) { }

/* ============================ render targets / queries ============================ */

#endif /* PLATFORM_3DS */
