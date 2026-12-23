/*
 * tgfx_common.c — platform-agnostic part of the native renderer HAL (port/include/turok_gfx.h):
 * the code both backends (tgfx_gl.c, tgfx_c3d.c) share, plus the boot-time HAL self-tests.
 */
#include "turok_gfx.h"
#include "turok_statetrace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "turok_hwinstr.h"
#include "turok_env.h"
#include "tgfx_resid.h"
#include "gfx_api.h"   /* gfx_current_dimensions: the full render target (todo 12 selftest rect
                       * mapping; todo 16 effective clip). Platform-neutral header, same include
                       * tgfx_frame.c uses. */
#if !defined(PLATFORM_3DS)
#include <malloc.h>
#endif

/* The game-space resolution the depth-clear rects are given in (480x360 at runtime,
 * gResolution=1). Defined by the game (src/us/vm1/Video/Video.c:168-169); same extern pattern as
 * tgfx_frame.c:16 / t2native_render.c. */
extern int32_t gScreenWidth, gScreenHeight;
/* ★ NOTE: <math.h> is deliberately NOT included. The game tree force-includes its own math
 * declarations and several TUs in this port have been bitten by an IMPLICITLY DECLARED float fn
 * (a bare `fabsf`/`fmodf` becomes `int f()` => garbage return, see CLAUDE.md's fmodf lesson).
 * The self-tests below therefore use explicit comparisons, never a libm call. */

static int s_init_done = 0;

static int tgfx_nearclip_selftest(void);   /* PD-revision 3 (defined below) */
int tgfx_frameclear_selftest(void);        /* S4 frame-clear bands (defined below) */
#if !defined(PLATFORM_3DS)
int tgfx_depthclear_selftest(void);        /* todo 12 depth-clear rect mapping (defined below) */
int tgfx_vp_selftest(void);                /* todo 16 per-record viewport/scissor + effective clip (defined below) */
#endif

void tgfx_native_init(void)
{
    if (s_init_done) return;
    s_init_done = 1;

    /* The near-clip self-test runs before anything else so a broken clipper is caught without a
     * GPU, a capture or a device. */
    if (turokEnvHasWord(TENV_SELFTEST, "clip"))
        tgfx_nearclip_selftest();
    /* The frame-clear band decomposition, same rule. */
    if (turokEnvHasWord(TENV_SELFTEST, "frame"))
        tgfx_frameclear_selftest();
#if !defined(PLATFORM_3DS)
    /* Todo 12: the mid-frame depth-clear rect mapping + the record-carrying check, same rule.
     * Runs here (before gfx_init and before the first frame is staged): it drives the mapping at
     * a pinned geometry it saves/restores, and stages two probe records it rewinds. */
    if (turokEnvHasWord(TENV_SELFTEST, "dcr"))
        tgfx_depthclear_selftest();
    /* Todo 16: the per-record viewport/scissor capture and the effective-clip classification
     * (screen-space full-target vs 3D viewport), same pure rule. It drives the helper at a pinned
     * geometry it saves/restores and stages probe records it rewinds. */
    if (turokEnvHasWord(TENV_SELFTEST, "vp"))
        tgfx_vp_selftest();
    /* Todo 20 S6: the TUROK_NATIVE_LITZERO zero-length coefficient guard. Pure light-state math,
     * same rule; the CPU-shade / texgen-grid half of the same `lit` word lives in the game bridge TU
     * (T2R_LightSelftest, dispatched from T2NativeApp_Init) because it drives statics there. */
    if (turokEnvHasWord(TENV_SELFTEST, "lit"))
        tgfx_lightzero_selftest();
#endif
}

/* ============================ PD-revision 3: near-clip ============================
 * Mirrors the interpreter's §29 Sutherland-Hodgman pass (port/fast3d/gfx_pc.cpp:1679-1736) so a
 * native draw is cut on exactly the plane Fast3D cuts on. The interpreter keeps its inserted
 * vertices on the plane and fans the result into two triangles; this returns the polygon and
 * lets the caller fan it. Pure float math, no backend state — shared so the GL path, the C3D
 * path and the self-test below cannot drift.
 *
 * ★ WHY THE PLANE IS `z + w*(1+GB)` AND NOT `z >= 0`: Turok 2's clip space is N64/guPerspective
 * (src/us/code/libultra/gu/perspective/perspective.c:61-79 - NOT the old lib/ultralib/... path this
 * comment used to cite: m[2][3] = -1, so with N64's ROW-vector convention w = -z_view > 0 in front
 * of the eye; m[2][2] = (n+f)/(n-f), m[3][2] = 2nf/(n-f), and checking z_view = -n and -f gives clip
 * z = -w at NEAR and +w at FAR, i.e. the ordinary GL/PICA clip volume -w <= z <= w). `-w <= z` is
 * therefore the near plane and this predicate is it with the interpreter's guard band; the earlier
 * wording in this comment ("near at z = +w") was simply wrong. No vertex inside the volume is cut,
 * so only the guard band's tolerance changes. Keep the two quantities apart: the EXACT residual is
 * q = z + w, the PREDICATE value is D = z + w*(1+GB) = q + GB*w, so a vertex exactly on the near
 * plane has q = 0 but D = +GB*w (+1.6e-3 at T2's near = 16) - the cut plane sits GB*w BEHIND near.
 * guPerspectiveF scales the whole matrix by its `scale` argument (perspective.c:77-79; T2 passes
 * 1 - zoomBlend*0.95 at CCamera.c:1220), which multiplies z and w alike and cancels in z + w, so
 * the plane does not move with the zoom. T2's near is 16 (CCamera.c:1220), far 1024 base
 * (:533) + zoomBlend*1024 (:966) and 7168 for the on-screen projection (:1322).
 *
 * ★ PD's warning, ported: do NOT "clamp z" instead of clipping. §44.95 row 7 / 44.96
 * (../perfect_dark/docs/gbi_removal/44_kill_the_gbi_log.md) is a shipped, hardware-confirmed
 * regression from `z = max(z,-w)`: for w<0 that is a huge POSITIVE value, and it corrupts depth
 * and the clip crossing. The clamp is only safe AFTER a software near-clip has removed every
 * w<0 vertex — its precondition, which is this function. */
int tgfx_clip_near_tri(const TGfxClipPos in[3], TGfxClipPos out[4])
{
    float d[3];
    int np = 0, e;

    for (e = 0; e < 3; e++)
        d[e] = in[e].z + in[e].w * (1.0f + TGFX_NEAR_GB);

    for (e = 0; e < 3; e++) {
        const int e2 = (e + 1) % 3;
        const int ine  = (d[e]  >= 0.0f);
        const int ine2 = (d[e2] >= 0.0f);
        if (ine) out[np++] = in[e];
        if (ine != ine2) {
            /* edge crosses the plane: insert the intersection (t = 0 at this vertex) */
            const float t = d[e] / (d[e] - d[e2]);
            out[np].x = in[e].x + t * (in[e2].x - in[e].x);
            out[np].y = in[e].y + t * (in[e2].y - in[e].y);
            out[np].z = in[e].z + t * (in[e2].z - in[e].z);
            out[np].w = in[e].w + t * (in[e2].w - in[e].w);
            np++;
        }
    }
    return (np >= 3) ? np : 0;
}

int tgfx_clip_fan_indices(int np, int idx[6])
{
    if (np < 3) return 0;
    idx[0] = 0; idx[1] = 1; idx[2] = 2;
    if (np == 3) return 3;
    /* a quad MUST become two triangles; emitting 4 vertices into a triangle list is a
     * corruption bug, not a seam (see the declaration comment in turok_gfx.h). */
    idx[3] = 0; idx[4] = 2; idx[5] = 3;
    return 6;
}

/* ============================ TUROK_CLIPCENSUS: near-plane drop census ============================
 * The instrument behind the D3 question (docs/decisions.md, todo-10): does the native BEHIND drop
 * throw away geometry the baselines would have rendered at near depth? PD's rule (§44.97) is that a
 * drop counter which cannot separate legitimate culling from pathological loss is not an instrument,
 * so every drop is bucketed by the sign pattern of the SAME predicate the clipper uses, and the
 * three drop SITES are counted apart (a mesh can die at stage time, or at draw time, or triangle by
 * triangle inside a straddling mesh). Everything here is inert unless TUROK_CLIPCENSUS is set: no
 * counter is touched, nothing is printed, and no draw decision changes. See turok_gfx.h for the
 * bucket definitions. */
static int s_census = -1;
static int s_census_samples[3][3];      /* [source][bucket]: tri / draw / stage, each its own budget */
#define TGFX_CENSUS_SRC_TRI   0
#define TGFX_CENSUS_SRC_DRAW  1
#define TGFX_CENSUS_SRC_STAGE 2
/* Per VERTEX FORMAT (todo-19 D-P3-9): [fmt][...] with fmt 0 = s16 static mesh, 1 = retained float
 * (skinned) mesh, so skinned straddles are separable from static ones, not aggregate-only. Any fmt
 * other than 1 (including -1 dead) counts as 0. */
static unsigned long long s_census_tri[2][3];       /* [fmt][bucket] per source triangle, straddle clip path */
static unsigned long long s_census_mesh[2][2][3];   /* [fmt][stage_time][bucket] whole-mesh drops */
#define TGFX_CENSUS_FMT(f) (((f) == 1) ? 1 : 0)
static const char *const s_census_name[3] = { "straddle", "shell", "behind" };

int tgfx_clipcensus_on(void)
{
    if (s_census < 0) {
        const char *v = turokEnv(TENV_CLIPCENSUS);
        const int n = (v && *v) ? atoi(v) : 0;
        s_census = (v && *v) ? 1 : 0;
        /* The value doubles as the MP-sample budget: 1 (or anything <= 1) means the default 4. Each
         * SOURCE gets its own budget, or the per-triangle samples would consume a bucket before a
         * whole-mesh drop could ever print a sample from it. */
        {
            int src;
            for (src = 0; src < 3; src++)
                s_census_samples[src][0] = s_census_samples[src][1] = s_census_samples[src][2] = (n > 1) ? n : 4;
        }
    }
    return s_census;
}

/* Evidence line: the bucket, the mesh/triangle that fell in it, and the draw's own MP, so a shell or
 * behind count can be traced back to the transform that produced it. Budget-limited per bucket. */
static void tgfx_clipcensus_dump(int src, const char *srcname, int bucket, int mesh_i, int tri_i,
                                 const float d[3], const float w[3], const float *mp, int fmt)
{
    int k;
    if (s_census_samples[src][bucket] <= 0) return;
    s_census_samples[src][bucket]--;
    fprintf(stderr, "[clipcensus] SAMPLE %s %s mesh=%d tri=%d fmt=%d", srcname, s_census_name[bucket], mesh_i, tri_i, fmt);
    if (d) fprintf(stderr, " d=%.6g,%.6g,%.6g w=%.6g,%.6g,%.6g",
                   (double) d[0], (double) d[1], (double) d[2],
                   (double) w[0], (double) w[1], (double) w[2]);
    fprintf(stderr, " mp=");
    for (k = 0; k < 16; k++) fprintf(stderr, "%s%.6g", k ? "," : "", mp ? (double) mp[k] : 0.0);
    fprintf(stderr, "\n");
}

void tgfx_clipcensus_tri(const float d[3], const float w[3], const float *mp, int mesh_i, int tri_i, int fmt)
{
    int neg = 0, shell = 1, b;
    if (!tgfx_clipcensus_on()) return;
    for (b = 0; b < 3; b++) {
        if (d[b] < 0.0f) neg++;
        if (w[b] <= 0.0f) shell = 0;
    }
    if (neg == 0) return;                       /* fully in front: no drop, no bucket */
    b = (neg < 3) ? TGFX_CENSUS_STRADDLE : (shell ? TGFX_CENSUS_SHELL : TGFX_CENSUS_BEHIND);
    s_census_tri[TGFX_CENSUS_FMT(fmt)][b]++;
    tgfx_clipcensus_dump(TGFX_CENSUS_SRC_TRI, "tri", b, mesh_i, tri_i, d, w, mp, TGFX_CENSUS_FMT(fmt));
}

void tgfx_clipcensus_meshdrop(int stage_time, TGfxMesh m, const float *mp)
{
    const float *mn, *mx;
    int c, shell = 1, b;
    if (!tgfx_clipcensus_on()) return;
    if (tgfx_mesh_bounds(m, &mn, &mx) <= 0 || !mp) return;
    /* The caller already decided every corner is behind the plane; the only question left is whether
     * any corner is behind the EYE, which is what separates the parity-safe drop from the shell. */
    for (c = 0; c < 8; c++) {
        const float x = (c & 1) ? mx[0] : mn[0], y = (c & 2) ? mx[1] : mn[1], z = (c & 4) ? mx[2] : mn[2];
        if (x * mp[3] + y * mp[7] + z * mp[11] + mp[15] <= 0.0f) shell = 0;
    }
    b = shell ? TGFX_CENSUS_SHELL : TGFX_CENSUS_BEHIND;
    {   /* the backend knows the slot's format (todo-19 D-P3-9): derive it, no extra plumbing */
        const int f = TGFX_CENSUS_FMT(tgfx_mesh_format(m));
        s_census_mesh[f][stage_time ? 1 : 0][b]++;
        tgfx_clipcensus_dump(stage_time ? TGFX_CENSUS_SRC_STAGE : TGFX_CENSUS_SRC_DRAW,
                             stage_time ? "stage" : "draw", b, (int) m, -1, (const float *) 0,
                             (const float *) 0, mp, f);
    }
}

/* One line per replayed frame, next to [drawstats]; resets the frame's counters. Host-only: the call
 * site is inside the host block of tgfx_native_end_frame, so the 3DS build must not define it. */
#if !defined(PLATFORM_3DS)
static void tgfx_clipcensus_report(unsigned frame_no, unsigned ndraws)
{
    int b, f;
    if (!tgfx_clipcensus_on() || !ndraws) return;   /* same gate as [drawstats]: drawn frames only */
    /* one line per vertex format (todo-19 D-P3-9): fmt=0 static s16, fmt=1 retained float. The
     * fmt=1 line is all zeros until the skinned mesh path (T2_SKIN_MESH=1) draws anything. */
    for (f = 0; f < 2; f++)
        fprintf(stderr, "[clipcensus] f=%u fmt=%d tri(straddle=%llu shell=%llu behind=%llu)"
                        " drawBEHIND(shell=%llu behind=%llu) stageNEAR(shell=%llu behind=%llu)\n",
                frame_no, f,
                (unsigned long long) s_census_tri[f][TGFX_CENSUS_STRADDLE],
                (unsigned long long) s_census_tri[f][TGFX_CENSUS_SHELL],
                (unsigned long long) s_census_tri[f][TGFX_CENSUS_BEHIND],
                (unsigned long long) s_census_mesh[f][0][TGFX_CENSUS_SHELL],
                (unsigned long long) s_census_mesh[f][0][TGFX_CENSUS_BEHIND],
                (unsigned long long) s_census_mesh[f][1][TGFX_CENSUS_SHELL],
                (unsigned long long) s_census_mesh[f][1][TGFX_CENSUS_BEHIND]);
    for (f = 0; f < 2; f++)
        for (b = 0; b < 3; b++) { s_census_tri[f][b] = 0; s_census_mesh[f][0][b] = 0; s_census_mesh[f][1][b] = 0; }
}
#endif

/* ---- self-test (TUROK_SELFTEST=clip): falsifiable, no GPU needed ----
 * The four properties the C3D clip depends on:
 *   (1) a fully-in-front triangle comes back UNTOUCHED (the fast path must be free);
 *   (2) every returned vertex is on or in front of the plane (the PICA precondition);
 *   (3) an inserted vertex lands ON the plane (t exact) so the cut edge cannot re-clip;
 *   (4) w > 0 for every returned vertex — the property d >= 0 is supposed to imply, and the one
 *       that makes "straddle => clip" sufficient (a vertex with w <= 0 must never survive).
 * The original corpus (cases 0-5) uses a guPerspective-like z/w at near 4 / far 1024 and
 * section-sized world coordinates; it is kept as-is so the historical cases stay pinned. The T2 arms
 * added under todo item 10 (V1..V6) run Turok 2's OWN numbers instead: near 16, far 1024/7168 and
 * the zoom scales 1 / 0.81 / 0.335 (CCamera.c:533,966,1220,1322; CPlayer.c:617,619), plus the
 * guard-band boundary, the eye->near shell, the S-H duplicate semantics and the degenerates. */
/* Small numeric helpers for the self-test, written without libm (see the <math.h> note at the top
 * of this file): a compare that is PURELY relative to the reference value, and a finiteness test
 * that does not need isfinite(). There is deliberately NO floor on |b|. The guard-band probes pass
 * b = GB*w, which is 1.6e-3 at T2's near = 16; flooring |b| at 1.0 turned rel = 0.05 into an
 * ABSOLUTE 5e-2, thirty times the whole guard band - exactly the looseness these probes exist to
 * catch. A caller wanting an absolute tolerance passes it as rel*|b|; b == 0 asks for an exact match.
 * The per-vertex checks use the same scale: 0.05*GB*w at the vertex itself, never a constant. */
static int clip_close(float a, float b, float rel)
{
    const float diff = a - b;
    const float mag = (b < 0.0f) ? -b : b;
    return (diff <= rel * mag) && (diff >= -rel * mag);
}

static int clip_finite(float x)
{
    return (x == x) && (x < 1e30f) && (x > -1e30f);
}

static int tgfx_nearclip_selftest(void)
{
    static const float kNear = 4.0f, kFar = 1024.0f;
    const float a = (kNear + kFar) / (kNear - kFar);        /* m[2][2] */
    const float b = (2.0f * kNear * kFar) / (kNear - kFar); /* m[3][2] */
    int fails = 0, cases = 0;   /* `cases` is the NEXT label: a block prints `cases`, then increments */

    /* corner: clip-space position of a world-space xyz through a view translation (z_view = z - camz)
     * with the real projection — w = -z_view, z = a*z_view + b. */
    #define MK(p, X, Y, Zv) do { p.x = (X); p.y = (Y); p.w = -(Zv); p.z = a * (Zv) + b; } while (0)

    /* The same construction for T2's OWN projection numbers at arbitrary (near, far, zoom scale):
     * guPerspectiveF multiplies every matrix entry by `scale` (perspective.c:77-79), so
     * w = s*(-z_view) and z = s*(a*z_view + b). */
    #define MKT(p, X, Y, Zv, n, f, s) do { \
        const float a_ = ((n) + (f)) / ((n) - (f)), b_ = (2.0f * (n) * (f)) / ((n) - (f)); \
        (p).x = (X); (p).y = (Y); (p).w = (-(Zv)) * (s); (p).z = (a_ * (Zv) + b_) * (s); } while (0)

    /* Build a vertex from its PREDICATE value directly: D = z + w*(1+GB) by construction, so a probe
     * can sit exactly on the plane (D = 0) or exactly half a guard band either side of it. */
    #define MKD(p, X, Y, Dval, Wval) do { \
        (p).x = (X); (p).y = (Y); (p).w = (Wval); (p).z = (Dval) - (Wval) * (1.0f + TGFX_NEAR_GB); } while (0)

    /* case table: z_view of each vertex; negative = IN FRONT of the eye (camera looks down -z),
     * so w = -z_view > 0. Positive = behind the eye. */
    static const float cases_zv[5][3] = {
        { -50.0f, -60.0f, -45.0f },   /* all in front            -> 3, untouched  */
        {   5.0f, -60.0f, -45.0f },   /* one behind the eye      -> 4 (quad)    */
        {  30.0f,  10.0f, -45.0f },   /* two behind              -> 3            */
        {  10.0f,   8.0f,   6.0f },   /* all behind              -> 0 (drop)     */
        {   0.0f, -60.0f, -45.0f },   /* exactly at the eye plane-> 4, degenerate t=1 */
    };

    for (int c = 0; c < 5; c++) {
        TGfxClipPos in[3], out[4];
        int np; float mind = 1e9f, maxw = -1e9f; int on_plane = 0;
        cases++;
        for (int i = 0; i < 3; i++) {
            MK(in[i], 100.0f * (float)(i + 1), 40.0f * (float)(i - 1), cases_zv[c][i]);
        }
        np = tgfx_clip_near_tri(in, out);
        if (np == 3 && cases_zv[c][0] < 0.0f && cases_zv[c][1] < 0.0f && cases_zv[c][2] < 0.0f) {
            /* (1) untouched fast path */
            for (int i = 0; i < 3; i++)
                if (out[i].x != in[i].x || out[i].y != in[i].y || out[i].z != in[i].z || out[i].w != in[i].w) {
                    fprintf(stderr, "[cliptest] case %d: in-front triangle was MODIFIED\n", c); fails++;
                }
        }
        if (cases_zv[c][0] > 0.0f && cases_zv[c][1] > 0.0f && cases_zv[c][2] > 0.0f) {
            if (np != 0) { fprintf(stderr, "[cliptest] case %d: all-behind returned np=%d (want 0)\n", c, np); fails++; }
            fprintf(stderr, "[cliptest] case %d np=%d (all behind the eye -> drop)\n", c, np);
            continue;
        }
        for (int i = 0; i < np; i++) {
            const float d = out[i].z + out[i].w * (1.0f + TGFX_NEAR_GB);
            /* The tolerance is a FRACTION of the guard offset GB*w at that vertex, never an absolute
             * 1e-3: at T2's near = 16 the whole guard offset is 1.6e-3, so an absolute 1e-3 would
             * pass a vertex most of a guard band BEHIND the plane. */
            float tol = 0.05f * TGFX_NEAR_GB * out[i].w;
            if (tol < 0.0f) tol = -tol;          /* a non-positive w is reported by the check itself */
            if (d < mind) mind = d;
            if (out[i].w > maxw) maxw = out[i].w;
            if (d <= tol) on_plane = 1;
            /* (2)+(4) */
            if (d < -tol || out[i].w <= 0.0f) {
                fprintf(stderr, "[cliptest] case %d vert %d: d=%.8g w=%.4f tol=%.3g (want d>=-tol, w>0)\n",
                        c, i, (double) d, (double) out[i].w, (double) tol);
                fails++;
            }
        }
        /* (3) at least one vertex sits on the plane for a straddling case */
        if (np > 3 && !on_plane) {
            fprintf(stderr, "[cliptest] case %d: np=%d but no inserted vertex on the plane (mind=%.8g)\n", c, np, (double) mind);
            fails++;
        }
        fprintf(stderr, "[cliptest] case %d np=%d mind=%.5f maxw=%.2f\n", c, np, mind, maxw);
    }

    /* ---- (5) THE FAN — the property that was WRONG in the GL consumer. A clip result is a
     * POLYGON; a triangle-list draw needs a FAN of it. The GL path used to append the polygon's
     * 4 vertices verbatim into a GL_TRIANGLES list, which (a) drops half of every quad and
     * (b) shifts every FOLLOWING triangle's vertex alignment by one, so the rest of a straddling
     * mesh rasterises as garbage. Falsifiable here without a GPU: the fanned triangles' total area
     * must equal the polygon's own area, and the emitted count must be a multiple of 3. ---- */
    {
        TGfxClipPos in[3], poly[4];
        int idx[6], np, ni, k, ntri = 0, fails_fan = 0;
        double a_poly = 0.0, a_tri = 0.0;
        /* x/y from a real section-sized face; z from the projection. The third vertex is pushed
         * past the plane (z+w < 0) so the cut produces a QUAD - the case the fan must handle. */
        MK(in[0], -300.0f, -100.0f, -50.0f);
        MK(in[1],  250.0f, -120.0f, -60.0f);
        MK(in[2],   40.0f,  320.0f,   5.0f);
        /* keep w > 0 (no libm here: see the include note above) */
        if (in[2].w < 0.0f) in[2].w = -in[2].w;

        np = tgfx_clip_near_tri(in, poly);
        ni = tgfx_clip_fan_indices(np, idx);
        if (np != 4) { fprintf(stderr, "[cliptest] fan: clip returned np=%d (want 4, a quad)\n", np); fails_fan++; }
        if (ni % 3 != 0 || ni != (np == 4 ? 6 : 3)) {
            fprintf(stderr, "[cliptest] fan: emitted %d indices for np=%d (want a multiple of 3)\n", ni, np);
            fails_fan++;
        }
        for (k = 0; k < ni; k++)
            if (idx[k] < 0 || idx[k] >= np) { fprintf(stderr, "[cliptest] fan: index %d out of range\n", idx[k]); fails_fan++; }
        if (np >= 3) {
            /* shoelace in NDC x/y (these verts all have comparable w, so the divide is monotone) */
            for (k = 0; k < np; k++) {
                const int k2 = (k + 1) % np;
                a_poly += (double) poly[k].x / poly[k].w * poly[k2].y / poly[k2].w
                        - (double) poly[k2].x / poly[k2].w * poly[k].y / poly[k].w;
            }
            a_poly = (a_poly < 0.0) ? -a_poly : a_poly;
            a_poly *= 0.5;
            for (k = 0; k + 2 < ni; k += 3) {
                const TGfxClipPos *p0 = &poly[idx[k]], *p1 = &poly[idx[k + 1]], *p2 = &poly[idx[k + 2]];
                double t = (double) p0->x / p0->w * p1->y / p1->w - (double) p1->x / p1->w * p0->y / p0->w
                         + (double) p1->x / p1->w * p2->y / p2->w - (double) p2->x / p2->w * p1->y / p1->w
                         + (double) p2->x / p2->w * p0->y / p0->w - (double) p0->x / p0->w * p2->y / p2->w;
                a_tri += (t < 0.0 ? -t : t) * 0.5;
                ntri++;
            }
            if (ntri != (np == 4 ? 2 : 1)) { fprintf(stderr, "[cliptest] fan: %d triangles for np=%d\n", ntri, np); fails_fan++; }
            const double adiff = (a_poly - a_tri < 0.0) ? (a_tri - a_poly) : (a_poly - a_tri);
            if (a_poly > 1e-6 && adiff > 1e-3 * a_poly) {
                fprintf(stderr, "[cliptest] fan: area %.4f != polygon area %.4f (uncovered %.1f%%)\n",
                        a_tri, a_poly, 100.0 * (a_poly - a_tri) / a_poly);
                fails_fan++;
            }
        }
        fprintf(stderr, "[cliptest] case %d fan np=%d indices=%d tris=%d area %.4f/%.4f -> %s\n",
                cases, np, ni, ntri, a_tri, a_poly, fails_fan ? "FAIL" : "OK");
        fails += fails_fan;
        cases++;
    }

    /* ================= T2-shaped arms (todo item 10) =================
     * The corpus above predates the re-derivation and runs at near 4 / far 1024, which is NOT
     * Turok 2. T2's camera calls guPerspectiveF with near = 16 and far = 1024 + zoomBlend*1024
     * (CCamera.c:533,966,1220); the on-screen projection uses far = 7168 (:1322); the zoom scale is
     * 1 - zoomBlend*0.95 and the weapon-zoom targets are 0.2 and 0.7 (CPlayer.c:617,619), so the
     * scale lives in [0.335, 1]. These arms use those numbers. */

    /* V1 — ZOOM SCALE INVARIANCE. guPerspectiveF scales the whole matrix, so the scale multiplies z
     * and w alike and cancels in z + w: D_s == s*D_1 (to the float rounding of the products, which is
     * nothing like the cancellation-dominated D itself) and the clip topology is identical. */
    {
        static const float kS[3]  = { 1.0f, 0.81f, 0.335f };   /* zoomBlend 0 / 0.2 / 0.7 */
        static const float kF[2]  = { 1024.0f, 7168.0f };      /* CCamera.c:533 base, :1322 on-screen */
        static const float kZV[3] = { -8.0f, -60.0f, -45.0f }; /* one vert inside near -> a quad */
        for (int fi = 0; fi < 2; fi++) {
            TGfxClipPos v1[3], o1[4], vs[3], os[4];
            float d1[3];
            int np1, nps, i, si;
            for (i = 0; i < 3; i++) MKT(v1[i], 100.0f * (float)(i + 1), 40.0f * (float)(i - 1), kZV[i], 16.0f, kF[fi], 1.0f);
            np1 = tgfx_clip_near_tri(v1, o1);
            for (i = 0; i < 3; i++) d1[i] = v1[i].z + v1[i].w * (1.0f + TGFX_NEAR_GB);
            for (si = 1; si < 3; si++) {
                const float sc = kS[si];
                for (i = 0; i < 3; i++) MKT(vs[i], 100.0f * (float)(i + 1), 40.0f * (float)(i - 1), kZV[i], 16.0f, kF[fi], sc);
                nps = tgfx_clip_near_tri(vs, os);
                if (nps != np1) {
                    fprintf(stderr, "[cliptest] case %d V1 f=%.0f s=%.3f: np=%d but np(s=1)=%d (scale must not change topology)\n",
                            cases, (double) kF[fi], (double) sc, nps, np1);
                    fails++;
                }
                for (i = 0; i < 3; i++) {
                    const float ds = vs[i].z + vs[i].w * (1.0f + TGFX_NEAR_GB);
                    /* D is a cancellation of two ~|z| terms, so the tolerance is scaled by the TERMS,
                     * not by D: 1e-5 * s * (|z| + |w|) bounds the rounding without hiding a real move. */
                    const float mag = ((v1[i].z < 0.0f ? -v1[i].z : v1[i].z)
                                     + (v1[i].w < 0.0f ? -v1[i].w : v1[i].w)) * sc;
                    const float diff = ds - sc * d1[i];
                    if (diff > 1e-5f * mag || diff < -1e-5f * mag) {
                        fprintf(stderr, "[cliptest] case %d V1 f=%.0f s=%.3f vert %d: D=%.8g != s*D1=%.8g\n",
                                cases, (double) kF[fi], (double) sc, i, (double) ds, (double) (sc * d1[i]));
                        fails++;
                    }
                    if ((ds >= 0.0f) != (d1[i] >= 0.0f)) {
                        fprintf(stderr, "[cliptest] case %d V1 f=%.0f s=%.3f vert %d: sign flipped (D1=%.8g D=%.8g)\n",
                                cases, (double) kF[fi], (double) sc, i, (double) d1[i], (double) ds);
                        fails++;
                    }
                }
            }
            fprintf(stderr, "[cliptest] case %d V1 f=%.0f np=%d scale-invariant over s=1,0.81,0.335\n", cases, (double) kF[fi], np1);
            cases++;
        }
    }

    /* V2 — THE GUARD BAND IS A POSITIVE OFFSET, so "on the near plane" and "D == 0" are NOT the same
     * test. The exact residual is q = z + w; the predicate value is D = q + GB*w. Probes at
     * z_view = -16 (T2's near) with the other two vertices deep in front:
     *   q = 0            -> D = +GB*w      kept, fast path untouched (D is +1.6e-3, NOT 0)
     *   q = -0.5*GB*w    -> D = +0.5*GB*w  inside the band -> kept
     *   D = -0.5*GB*w    (q = -1.5*GB*w)   outside the band -> cut, result is a quad */
    {
        TGfxClipPos v[3], out[4];
        int np;
        MKT(v[0], 100.0f, 40.0f, -16.0f, 16.0f, 1024.0f, 1.0f);
        MKT(v[1], 200.0f, -40.0f, -60.0f, 16.0f, 1024.0f, 1.0f);
        MKT(v[2], 300.0f, 80.0f, -45.0f, 16.0f, 1024.0f, 1.0f);
        {
            const float w0 = v[0].w, gb = TGFX_NEAR_GB * w0;
            const float q0 = v[0].z + v[0].w, D0 = v[0].z + v[0].w * (1.0f + TGFX_NEAR_GB);
            np = tgfx_clip_near_tri(v, out);
            if (np != 3 || out[0].x != v[0].x || out[0].y != v[0].y || out[0].z != v[0].z || out[0].w != v[0].w) {
                fprintf(stderr, "[cliptest] case %d V2a: np=%d, on-plane triangle was MODIFIED\n", cases, np);
                fails++;
            }
            if (!clip_close(D0, gb, 0.05f) || D0 <= 0.0f) {
                fprintf(stderr, "[cliptest] case %d V2a: D=%.8g, want +GB*w=%.8g (q=%.8g) - a vertex ON near is NOT at D=0\n",
                        cases, (double) D0, (double) gb, (double) q0);
                fails++;
            }
            fprintf(stderr, "[cliptest] case %d V2a q=%.8g D=%.8g (GB*w=%.8g) -> kept\n", cases, (double) q0, (double) D0, (double) gb);
        }
        cases++;
        MKT(v[0], 100.0f, 40.0f, -16.0f, 16.0f, 1024.0f, 1.0f);
        v[0].z = -0.5f * TGFX_NEAR_GB * v[0].w - v[0].w;      /* q = -0.5*GB*w */
        {
            const float gb = TGFX_NEAR_GB * v[0].w;
            const float D0 = v[0].z + v[0].w * (1.0f + TGFX_NEAR_GB);
            np = tgfx_clip_near_tri(v, out);
            if (np != 3) { fprintf(stderr, "[cliptest] case %d V2b: np=%d, want 3 (inside the band -> kept)\n", cases, np); fails++; }
            if (!clip_close(D0, 0.5f * gb, 0.05f)) {
                fprintf(stderr, "[cliptest] case %d V2b: D=%.8g, want +0.5*GB*w=%.8g\n", cases, (double) D0, (double) (0.5f * gb));
                fails++;
            }
            fprintf(stderr, "[cliptest] case %d V2b D=%.8g (+0.5 GB*w=%.8g) -> kept\n", cases, (double) D0, (double) (0.5f * gb));
        }
        cases++;
        MKT(v[0], 100.0f, 40.0f, -16.0f, 16.0f, 1024.0f, 1.0f);
        v[0].z = -1.5f * TGFX_NEAR_GB * v[0].w - v[0].w;      /* D = -0.5*GB*w */
        {
            const float gb = TGFX_NEAR_GB * v[0].w;
            const float D0 = v[0].z + v[0].w * (1.0f + TGFX_NEAR_GB);
            float mind = 1e9f;
            np = tgfx_clip_near_tri(v, out);
            if (np != 4) { fprintf(stderr, "[cliptest] case %d V2c: np=%d, want 4 (outside the band -> cut to a quad)\n", cases, np); fails++; }
            for (int i = 0; i < np; i++) {
                const float d = out[i].z + out[i].w * (1.0f + TGFX_NEAR_GB);
                if (d < mind) mind = d;
                if (d < -0.05f * TGFX_NEAR_GB * out[i].w || out[i].w <= 0.0f) {
                    fprintf(stderr, "[cliptest] case %d V2c vert %d: D=%.8g w=%.6g survived outside the plane\n", cases, i, (double) d, (double) out[i].w);
                    fails++;
                }
            }
            if (!clip_close(D0, -0.5f * gb, 0.05f)) {
                fprintf(stderr, "[cliptest] case %d V2c: D=%.8g, want -0.5*GB*w=%.8g\n", cases, (double) D0, (double) (-0.5f * gb));
                fails++;
            }
            fprintf(stderr, "[cliptest] case %d V2c D=%.8g (-0.5 GB*w=%.8g) -> cut, np=%d mind=%.8g\n", cases, (double) D0, (double) (-0.5f * gb), np, (double) mind);
        }
        cases++;
    }

    /* V3 — THE EYE->NEAR SHELL: every vertex in front of the eye (w > 0) but inside the near distance
     * (every D < 0). The clipper drops it (np == 0). The baselines RENDER this class at near depth
     * (RDP z-clamp / GL_DEPTH_CLAMP), so this line documents the open D3 gap; whether it costs pixels
     * is TUROK_CLIPCENSUS's question, and no near-pin is implemented on an unmeasured guess. */
    {
        TGfxClipPos v[3], out[4];
        int np;
        MKT(v[0], 100.0f, 40.0f, -15.0f, 16.0f, 1024.0f, 1.0f);
        MKT(v[1], 200.0f, -40.0f, -12.0f, 16.0f, 1024.0f, 1.0f);
        MKT(v[2], 300.0f, 80.0f, -3.0f, 16.0f, 1024.0f, 1.0f);
        np = tgfx_clip_near_tri(v, out);
        if (np != 0) { fprintf(stderr, "[cliptest] case %d V3: shell triangle returned np=%d (want 0)\n", cases, np); fails++; }
        for (int i = 0; i < 3; i++) {
            const float d = v[i].z + v[i].w * (1.0f + TGFX_NEAR_GB);
            if (!(d < 0.0f) || !(v[i].w > 0.0f)) {
                fprintf(stderr, "[cliptest] case %d V3 vert %d: D=%.8g w=%.6g is not shell (want D<0, w>0)\n", cases, i, (double) d, (double) v[i].w);
                fails++;
            }
        }
        fprintf(stderr, "[cliptest] case %d shell-drop np=%d (D3 gap: baselines render at near depth; census decides)\n", cases, np);
        cases++;
    }

    /* V4 — S-H DUPLICATE SEMANTICS, pinned not "fixed". A vertex exactly ON the plane counts as
     * inside, so the walk emits BOTH the on-plane endpoint and an inserted vertex at t = 0 (identical
     * to it), and the closing edge inserts at t = 1 (the other endpoint again). The clipper therefore
     * returns np == 4 WITH duplicated vertices - not np == 3 with a clean cut - for these two sign
     * patterns:
     *     D = [0,0,-1] -> np=4, out[2] == in[1] (t=0) and out[3] == in[0] (t=1)
     *     D = [0,1,-1] -> np=4, out[3] == in[0] (t=1)
     * After the fan the duplicates are zero-area triangles that rasterise to nothing, the fan
     * contract (case 5) still holds, and baseline parity does not require changing this, so the real
     * behaviour is asserted here rather than an idealised one - a future rewrite cannot silently
     * change the vertex count or the duplication without failing this case. */
    {
        TGfxClipPos v[3], out[4];
        int np, f0;
        f0 = fails;
        MKD(v[0], 100.0f, 10.0f, 0.0f, 7.5f);
        MKD(v[1], 150.0f,  9.0f, 0.0f, 7.5f);
        MKD(v[2], 200.0f,  8.0f, -1.0f, 7.5f);
        np = tgfx_clip_near_tri(v, out);
        if (np != 4) { fprintf(stderr, "[cliptest] case %d V4a: np=%d, want 4 (on-plane verts duplicate)\n", cases, np); fails++; }
        else if (!(clip_close(out[2].x, v[1].x, 1e-6f) && clip_close(out[2].y, v[1].y, 1e-6f)
                && clip_close(out[2].z, v[1].z, 1e-6f) && clip_close(out[2].w, v[1].w, 1e-6f)
                && clip_close(out[3].x, v[0].x, 1e-6f) && clip_close(out[3].y, v[0].y, 1e-6f)
                && clip_close(out[3].z, v[0].z, 1e-6f) && clip_close(out[3].w, v[0].w, 1e-6f))) {
            fprintf(stderr, "[cliptest] case %d V4a: duplicates not at in[1]/in[0] (out2=%.6g,%.6g out3=%.6g,%.6g)\n",
                    cases, (double) out[2].x, (double) out[2].y, (double) out[3].x, (double) out[3].y);
            fails++;
        }
        fprintf(stderr, "[cliptest] case %d V4a D=[0,0,-1] np=%d duplicates in[1],in[0] -> %s\n",
                cases, np, (fails == f0) ? "OK" : "FAIL");
        cases++;
        f0 = fails;
        MKD(v[0], 100.0f, 10.0f, 0.0f, 7.5f);
        MKD(v[1], 150.0f,  9.0f, 1.0f, 7.5f);
        MKD(v[2], 200.0f,  8.0f, -1.0f, 7.5f);
        np = tgfx_clip_near_tri(v, out);
        if (np != 4) { fprintf(stderr, "[cliptest] case %d V4b: np=%d, want 4\n", cases, np); fails++; }
        else if (!(clip_close(out[3].x, v[0].x, 1e-6f) && clip_close(out[3].y, v[0].y, 1e-6f)
                && clip_close(out[3].z, v[0].z, 1e-6f) && clip_close(out[3].w, v[0].w, 1e-6f))) {
            fprintf(stderr, "[cliptest] case %d V4b: out[3] is not the duplicated in[0] (%.6g,%.6g vs %.6g,%.6g)\n",
                    cases, (double) out[3].x, (double) out[3].y, (double) v[0].x, (double) v[0].y);
            fails++;
        }
        fprintf(stderr, "[cliptest] case %d V4b D=[0,1,-1] np=%d duplicates in[0] -> %s\n", cases, np, (fails == f0) ? "OK" : "FAIL");
        cases++;
    }

    /* V5 — DEGENERATE / COINCIDENT: the lerp denominator is d[e] - d[e2], which cannot vanish while
     * the two endpoints sit on opposite sides, so no NaN or Inf can reach the GPU even for a triangle
     * with two coincident vertices across the plane (and none for the all-coincident cases). */
    {
        TGfxClipPos v[3], out[4];
        int np, allf = 1, c5;
        c5 = cases;
        MKT(v[0], 120.0f, 30.0f, -6.0f, 16.0f, 1024.0f, 1.0f);   /* coincident pair: -6 is BETWEEN the
                                                                   * eye (0) and near (-16), i.e. in the
                                                                   * eye->near shell (w>0, D<0), and the
                                                                   * third vert is in front -> straddle */
        MKT(v[1], 120.0f, 30.0f, -6.0f, 16.0f, 1024.0f, 1.0f);
        MKT(v[2], 300.0f, 80.0f, -45.0f, 16.0f, 1024.0f, 1.0f);
        np = tgfx_clip_near_tri(v, out);
        for (int i = 0; i < np; i++)
            if (!(clip_finite(out[i].x) && clip_finite(out[i].y) && clip_finite(out[i].z) && clip_finite(out[i].w)))
                allf = 0;
        if (!allf) { fprintf(stderr, "[cliptest] case %d V5a: non-finite output (np=%d)\n", cases, np); fails++; }
        cases++;
        allf = 1;
        MKT(v[0], 120.0f, 30.0f, -6.0f, 16.0f, 1024.0f, 1.0f);   /* all three coincident, in the shell */
        MKT(v[1], 120.0f, 30.0f, -6.0f, 16.0f, 1024.0f, 1.0f);
        MKT(v[2], 120.0f, 30.0f, -6.0f, 16.0f, 1024.0f, 1.0f);
        np = tgfx_clip_near_tri(v, out);
        if (np != 0) { fprintf(stderr, "[cliptest] case %d V5b: np=%d, want 0\n", cases, np); fails++; }
        MKT(v[0], 120.0f, 30.0f, -60.0f, 16.0f, 1024.0f, 1.0f);  /* all three coincident, in front */
        MKT(v[1], 120.0f, 30.0f, -60.0f, 16.0f, 1024.0f, 1.0f);
        MKT(v[2], 120.0f, 30.0f, -60.0f, 16.0f, 1024.0f, 1.0f);
        np = tgfx_clip_near_tri(v, out);
        for (int i = 0; i < np; i++)
            if (!(clip_finite(out[i].x) && clip_finite(out[i].y) && clip_finite(out[i].z) && clip_finite(out[i].w)))
                allf = 0;
        if (!allf || np != 3) { fprintf(stderr, "[cliptest] case %d V5c: np=%d finite=%d, want 3/1\n", cases, np, allf); fails++; }
        fprintf(stderr, "[cliptest] case %d..%d V5 coincident/degenerate -> all finite\n", c5, cases);
        cases++;
    }

    /* V6 — THE WEDGE SHAPE WITH T2 NUMBERS: the warp-0 mesh-8 case (wmin = -153.8, see the header of
     * port/src/gl/07_draw_mesh.inc) through T2's own projection. Property (4) must hold at T2's near:
     * every returned vertex has w > 0, which is what makes "straddle => clip" sufficient. */
    {
        TGfxClipPos v[3], out[4];
        int np, ok = 1;
        MKT(v[0], 100.0f, 40.0f, 153.8f, 16.0f, 1024.0f, 1.0f);
        MKT(v[1], 200.0f, -40.0f, -60.0f, 16.0f, 1024.0f, 1.0f);
        MKT(v[2], 300.0f, 80.0f, -45.0f, 16.0f, 1024.0f, 1.0f);
        np = tgfx_clip_near_tri(v, out);
        for (int i = 0; i < np; i++) if (!(out[i].w > 0.0f)) ok = 0;
        if (!ok || np < 3) {
            fprintf(stderr, "[cliptest] case %d V6: np=%d ok=%d, want np>=3 with every w>0\n", cases, np, ok);
            fails++;
        }
        fprintf(stderr, "[cliptest] case %d V6 wedge(z_view=+153.8) np=%d all w>0 -> %s\n", cases, np, ok ? "OK" : "FAIL");
        cases++;
    }

    #undef MKT
    #undef MKD
    #undef MK
    fprintf(stderr, "[cliptest] %d cases, %d failures -> %s\n", cases, fails, fails ? "FAIL" : "PASS");
    return fails;
}


/* ============================ PD-revision 4: resource ownership ============================
 * The ledger behind turok_gfx.h's owner API: every mesh/texture create records (owner, kind,
 * handle) while an owner is current; evicting that owner's cart-cache entry moves its records to
 * a pending list that tgfx_owner_flush() drains at END of frame. See the header comment for why
 * frees are deferred and why the handles are refcounted (the backends own the refcounts). */
typedef struct { const void *owner; uint32_t handle; uint16_t kind; } TGfxOwnerRef;

static TGfxOwnerRef *s_ownrefs;  static int s_nown, s_capown;
static int s_ndead;               /* tombstoned ledger entries (owner == NULL) below s_nown */
static TGfxOwnerRef *s_pending;  static int s_npending, s_cappending;
static const void   *s_cur_owner;
static int           s_level_pending;   /* a level reset's releases are queued: the boundary is the next flush */

static int own_push(const void *owner, uint32_t handle, int kind)
{
    TGfxOwnerRef **arr = &s_pending;
    int *n = &s_npending, *cap = &s_cappending;
    TGfxOwnerRef *a;
    if (*n == *cap) {
        int nc = *cap ? *cap * 2 : 256;
        a = (TGfxOwnerRef *) realloc(*arr, (size_t) nc * sizeof(**arr));
        if (!a) return 0;
        *arr = a; *cap = nc;
    }
    (*arr)[*n].owner  = owner;
    (*arr)[*n].handle = handle;
    (*arr)[*n].kind   = (uint16_t) kind;
    (*n)++;
    return 1;
}

/* OWNER-O1: open-addressed (linear probe) set of ledger indices keyed on (owner, kind, handle).
 * Stores ledger index + 1 (0 = empty). Entries are only ever added at the tail (sref_push) or the
 * whole ledger is compacted (tgfx_owner_release), which rebuilds the set, so no tombstones. The
 * table doubles whenever the ledger reaches half its size (starts 2048 x uint16 = 4 KB). It used
 * to be fixed at 2048 and ABANDON itself past 1024 entries, after which every adopt was a linear
 * scan of the whole ledger: 2000-5000 entries in a real session, ~0.3 ms per draw late on the
 * 3DS. It now stops only at OIDX_MAX (uint16 index limit), far past any measured ledger. */
#define OIDX_MIN 2048                      /* power of two (R11: mask, not %) */
#define OIDX_MAX 65536
static unsigned short s_oidx_min[OIDX_MIN];
static unsigned short *s_oidx = s_oidx_min;
static unsigned s_oidx_n = OIDX_MIN;
static int s_oidx_ok = 1;
static unsigned oidx_slot(const void *owner, uint32_t handle, int kind)
{
    unsigned x = (unsigned)(size_t) owner >> 3;
    x ^= handle * 0x9E3779B1u;
    x ^= (unsigned) kind * 0x85EBCA6Bu;
    x ^= x >> 15;
    x *= 0x2C1B3C6Du;
    x ^= x >> 13;
    return x & (s_oidx_n - 1);
}
static void oidx_ins(int idx)
{
    unsigned h = oidx_slot(s_ownrefs[idx].owner, s_ownrefs[idx].handle, s_ownrefs[idx].kind);
    while (s_oidx[h]) h = (h + 1) & (s_oidx_n - 1);
    s_oidx[h] = (unsigned short)(idx + 1);
}
static void oidx_add(int idx)
{
    if (!s_oidx_ok) return;
    if ((unsigned) idx >= s_oidx_n / 2) {
        unsigned nn = s_oidx_n * 2;
        unsigned short *t = nn <= OIDX_MAX ? (unsigned short *) calloc(nn, sizeof *t) : NULL;
        int i;
        if (!t) { s_oidx_ok = 0; return; }
        if (s_oidx != s_oidx_min) free(s_oidx);
        s_oidx = t; s_oidx_n = nn;
        for (i = 0; i < idx; i++) if (s_ownrefs[i].owner) oidx_ins(i);   /* tombstones are not members */
    }
    oidx_ins(idx);
}
static int oidx_has(const void *owner, uint32_t handle, int kind)
{
    unsigned h = oidx_slot(owner, handle, kind);
    unsigned e;
    while ((e = s_oidx[h]) != 0) {
        const TGfxOwnerRef *r = &s_ownrefs[e - 1];
        if (r->owner == owner && r->handle == handle && r->kind == (uint16_t) kind) return 1;
        h = (h + 1) & (s_oidx_n - 1);
    }
    return 0;
}
/* Remove ledger entry `idx` from the set (it must be present). Linear-probe backward-shift deletion:
 * every later entry of the probe cluster that may no longer be reachable past the hole is moved into
 * it, so the table stays tombstone-free and lookups see exactly the remaining set. Must run while
 * s_ownrefs[idx] still holds its key. */
static void oidx_del(int idx)
{
    const unsigned mask = s_oidx_n - 1;
    unsigned h = oidx_slot(s_ownrefs[idx].owner, s_ownrefs[idx].handle, s_ownrefs[idx].kind);
    unsigned j, k;
    while (s_oidx[h] != (unsigned short)(idx + 1)) {
        if (s_oidx[h] == 0) return;      /* not indexed: nothing to remove */
        h = (h + 1) & mask;
    }
    s_oidx[h] = 0;
    for (j = (h + 1) & mask; s_oidx[j] != 0; j = (j + 1) & mask) {
        const TGfxOwnerRef *r = &s_ownrefs[s_oidx[j] - 1];
        k = oidx_slot(r->owner, r->handle, r->kind);
        /* the entry at j stays iff its home k lies cyclically in (h, j] */
        if (h <= j ? (h < k && k <= j) : (h < k || k <= j)) continue;
        s_oidx[h] = s_oidx[j];
        s_oidx[j] = 0;
        h = j;
    }
}
static void oidx_rebuild(void)
{
    int i;
    memset(s_oidx, 0, s_oidx_n * sizeof *s_oidx);
    s_oidx_ok = 1;
    for (i = 0; i < s_nown && s_oidx_ok; i++) if (s_ownrefs[i].owner) oidx_add(i);
}

static int sref_push(const void *owner, uint32_t handle, int kind)
{
    TGfxOwnerRef *a;
    if (s_nown == s_capown) {
        int nc = s_capown ? s_capown * 2 : 512;
        a = (TGfxOwnerRef *) realloc(s_ownrefs, (size_t) nc * sizeof(*s_ownrefs));
        if (!a) return 0;
        s_ownrefs = a; s_capown = nc;
    }
    s_ownrefs[s_nown].owner  = owner;
    s_ownrefs[s_nown].handle = handle;
    s_ownrefs[s_nown].kind   = (uint16_t) kind;
    s_nown++;
    oidx_add(s_nown - 1);
    return 1;
}

void tgfx_owner_begin(const void *owner) { s_cur_owner = owner; }
void tgfx_owner_end(void) { s_cur_owner = NULL; }

/* Record `handle` as owned by the current owner, ONCE per (owner, handle, kind). Returns 1 when
 * this is the first time THIS owner holds the handle (the caller then bumps the backend refcount),
 * 0 when it already does (a re-create of the same content: no new reference). */
int tgfx_owner_adopt(int kind, uint32_t handle)
{
    int i;
    if (handle == TGFX_NULL || s_cur_owner == NULL) return 0;
    {
        int found;
        if (s_oidx_ok) {
            found = oidx_has(s_cur_owner, handle, kind);
        } else {
            found = 0;
            for (i = 0; i < s_nown; i++)
                if (s_ownrefs[i].owner == s_cur_owner && s_ownrefs[i].handle == handle &&
                    s_ownrefs[i].kind == (uint16_t) kind) { found = 1; break; }
        }
        if (found) return 0;
    }
    /* On a ledger allocation failure report 1 (leak) rather than 0 (an unbalanced decrement
     * that could destroy an object another owner still references). */
    sref_push(s_cur_owner, handle, kind);
    return 1;
}

int tgfx_owner_adopt_as(const void *owner, int kind, uint32_t handle)
{
    const void *saved = s_cur_owner;
    int first;
    s_cur_owner = owner;
    first = tgfx_owner_adopt(kind, handle);
    s_cur_owner = saved;
    return first;
}

/* BURST-FIX: a release TOMBSTONES the owner's entries (owner = NULL) and unlinks each from the set
 * in place, instead of compacting the ledger and rebuilding the whole set on every call. The rebuild
 * was O(ledger) hashing per release - the ledger reaches 4000+ entries in a session - and two paths
 * release every frame: the 3DS frame-hold owner (tgfx_c3d_native_frame_reset), and the HUD's 96-slot
 * texture registry, which recycles a slot (and releases its owner) on every miss. A HUD element
 * whose tint/alpha changes per frame (the weapon-select barrel: the selected icon's pulse and the
 * spin/fade alphas, onscrn.c DrawWeaponSelectItem) misses on every block of every icon, ~15
 * releases per frame for the 1-3 s it is on screen: the Old-3DS "slowdown when enemies die" bursts
 * (HUD 40-90 ms per frame, growing with the ledger over the session).
 * Observable behaviour is unchanged: the live entries keep their relative order (tombstones are
 * skipped), so the pending-release queue is filled in exactly the order the compacting version
 * used, and the set answers adopt() exactly as before. Tombstones are trimmed off the tail at once
 * and compacted away (one rebuild) only when they outnumber the live entries, so the rebuild cost
 * is amortised over at least as many releases as there are live entries. */
/* One line per level reset: the residency peaks of the level being left (debug 1 on the 3DS, TUROK_MEMW
 * on the host). */
static void resid_level_log(void)
{
    TGfxResStats rs;
    char b[200];
#if defined(PLATFORM_3DS)
    extern void plat3dsBootLog(const char *);
#else
    if (!turokEnv(TENV_MEMW)) return;
#endif
    tgfx_resid_stats(&rs);
    snprintf(b, sizeof b, "[memlvl] n=%u texPkKB=%u meshPkKB=%u spanPkKB=%u liveTex=%d liveMesh=%d ledger=%d",
             rs.levels, (unsigned) (rs.peak[TGFX_RK_TEX][TGFX_HEAP_GPU] >> 10),
             (unsigned) (rs.peak[TGFX_RK_MESH][TGFX_HEAP_GPU] >> 10),
             (unsigned) (rs.peak[TGFX_RK_SPAN][TGFX_HEAP_GPU] >> 10),
             rs.live[TGFX_RK_TEX], rs.live[TGFX_RK_MESH], s_nown - s_ndead);
#if defined(PLATFORM_3DS)
    plat3dsBootLog(b);
#else
    fprintf(stderr, "%s\n", b);
#endif
}

/* Release every owner whose address lies in [lo, hi). */
static void owner_release_span(uintptr_t lo, uintptr_t hi)
{
    int i, kept, n = 0;
    if (lo == 0 || s_nown == 0) return;
    for (i = 0; i < s_nown; i++) {
        const uintptr_t o = (uintptr_t) s_ownrefs[i].owner;
        if (o >= lo && o < hi) {
            own_push(s_ownrefs[i].owner, s_ownrefs[i].handle, s_ownrefs[i].kind);
            if (s_oidx_ok) oidx_del(i);
            s_ownrefs[i].owner = NULL;
            n++;
        }
    }
    if (!n) return;
    s_ndead += n;
    /* tail tombstones are not in the set: dropping them shifts no index */
    while (s_nown > 0 && s_ownrefs[s_nown - 1].owner == NULL) { s_nown--; s_ndead--; }
    if (s_ndead > 64 && s_ndead > s_nown - s_ndead) {
        for (i = 0, kept = 0; i < s_nown; i++)
            if (s_ownrefs[i].owner != NULL) s_ownrefs[kept++] = s_ownrefs[i];
        s_nown = kept;
        s_ndead = 0;
        oidx_rebuild();   /* OWNER-O1: indices shifted by the compaction */
    }
    /* With the set abandoned (OIDX_MAX) adopt() scans the ledger, where a tombstone never matches. */
}
void tgfx_owner_release(const void *owner)
{
    owner_release_span((uintptr_t) owner, (uintptr_t) owner + 1u);
}
/* The level reset constructs a new cart cache over the old one's entry table without emptying it (the
 * N64 re-initialises its pool), so the previous scene's entries never reach tgfx_owner_release. The cache
 * releases its whole entry table here instead; without it every level visited stays resident for the
 * session. The frees are deferred to the end of the frame like any other owner release.
 * (vault: turok/findings/level-reset-orphans-cart-owned-resources) */
void tgfx_owner_release_span(const void *lo, const void *hi)
{
    if (!s_level_pending) resid_level_log();   /* one line per boundary, however many resets it spans */
    owner_release_span((uintptr_t) lo, (uintptr_t) hi);
    s_level_pending = 1;
}

void tgfx_owner_stats(int *live, int *cap)
{
    if (live) *live = s_nown - s_ndead;
    if (cap) *cap = s_capown;
}

/* Drain the queued releases. Runs at END of frame, after every stereo eye has replayed the
 * staged draws (PD: never free mid-frame, ../perfect_dark/port/fast3d/gfx_pc.cpp:8324). */
static void retire_bit_clear(uint32_t handle);   /* retire-dedup bitset (defined with tgfx_tex_retire) */

static void tgfx_owner_flush(void)
{
    int i;
    if (s_npending == 0) return;
    for (i = 0; i < s_npending; i++) {
        /* A drained retire entry ends the handle's pending window: clear its retire-dedup bit so a
         * later create reusing this slot can be retired again (see tgfx_tex_retire). */
        if (s_pending[i].kind == TGFX_RES_TEX) retire_bit_clear((uint32_t) s_pending[i].handle);
        if (s_pending[i].kind == TGFX_RES_TEX) tgfx_tex_release((TGfxTex) s_pending[i].handle);
        else                                   tgfx_mesh_release((TGfxMesh) s_pending[i].handle);
    }
    s_npending = 0;
    if (s_level_pending) { s_level_pending = 0; tgfx_resid_level(); }
}

/* The public retire list (turok_gfx.h): defer a texture release to the end-of-frame flush, reusing
 * the owner ledger's pending queue and its drain point (tgfx_native_end_frame, after the replay of
 * every staged draw). PD render-api §5.8 / lift turok-hal §4 P6: never free a texture mid-frame —
 * staged dynamic draws hold bare handles, and a handle freed during the build phase binds dead at
 * replay. Null/dead handles are skipped: own_push would queue them blindly, and a dead slot can be
 * reused by a new create before the flush, so releasing it then would free the NEW occupant.
 *
 * DUPLICATE-SAFE: a handle already pending is never queued twice. Without this, a double-retire of
 * a refs>1 handle (the same handle dropped through two paths inside one pending window — e.g. a
 * skipped-frame build that retires the handle again after a dedup re-create) would queue two
 * releases and drive refs below the remaining owners. The dedup is a byte bitset keyed by handle
 * id (t-1), grown on demand (a few KB even at 60k handles), cleared per entry as the flush drains
 * it — O(1) per retire, no scan of the pending array (which holds tens of thousands of entries
 * across a T2_DRAW_FROM skip run). A handle cannot be freed while its bit is set (only the flush
 * frees, and the flush clears the bit of every TEX entry it drains), so a set bit can never name
 * a recycled slot. On bitset OOM the dedup is skipped (old behavior: a second release of an
 * already-freed handle is a no-op in tgfx_tex_release) rather than losing the retire itself, and
 * a failed own_push (queue realloc OOM) clears the bit again so the handle is not permanently
 * stranded as "pending" with nothing pending — a later retire can still queue it.
 *
 * OWNER-RELEASE COLLISION (accepted by design): the bitset dedups RETIRE-origin pushes only —
 * tgfx_owner_release entries never consult the bit (each owner must be able to drop its own
 * reference on a shared handle), and the flush clears the bit while draining ANY tex entry, so an
 * owner-origin entry can clear a retire bit whose own retire entry is still in the same drain.
 * That is safe: the flush is atomic (tgfx_tex_release cannot re-enter tgfx_tex_retire, so no new
 * retire can slip between the early bit clear and the retire entry's release), both entries
 * release exactly once and the refcount decides when the object dies, and the invariant that
 * t2_tex_drop_ref never retires owner-owned or HUD-cached handles means a retire-origin push and
 * an owner-origin push for one handle only ever differ by the unowned material reference — at
 * most one retire bit per handle per window, which is exactly what the bit enforces. Covered by
 * ownertest check 14 (retire + owner_release of one shared handle free it exactly once). */
static unsigned char *s_retire_bits;    /* one bit per texture handle id (t-1): release pending */
static unsigned s_retire_bits_n;        /* bytes allocated */

static void retire_bit_set(uint32_t handle)
{
    unsigned idx = handle - 1;
    if (idx / 8u >= s_retire_bits_n) {
        unsigned n = s_retire_bits_n ? s_retire_bits_n : 1024u;
        unsigned char *nb;
        while (idx / 8u >= n) n *= 2u;
        nb = (unsigned char *) realloc(s_retire_bits, n);
        if (nb == NULL) return;
        memset(nb + s_retire_bits_n, 0, n - s_retire_bits_n);
        s_retire_bits = nb; s_retire_bits_n = n;
    }
    s_retire_bits[idx / 8u] |= (unsigned char) (1u << (idx & 7u));
}

static int retire_bit_test(uint32_t handle)
{
    unsigned idx = handle - 1;
    if (handle == 0 || idx / 8u >= s_retire_bits_n) return 0;
    return (s_retire_bits[idx / 8u] & (unsigned char) (1u << (idx & 7u))) != 0;
}

static void retire_bit_clear(uint32_t handle)
{
    unsigned idx = handle - 1;
    if (handle == 0 || idx / 8u >= s_retire_bits_n) return;
    s_retire_bits[idx / 8u] &= (unsigned char) ~(1u << (idx & 7u));
}

void tgfx_tex_retire(TGfxTex t)
{
    if (t == TGFX_NULL || !tgfx_tex_alive(t)) return;
    if (retire_bit_test((uint32_t) t)) return;   /* already pending: one release per pending window */
    retire_bit_set((uint32_t) t);
    if (!own_push(NULL, (uint32_t) t, TGFX_RES_TEX))
        retire_bit_clear((uint32_t) t);          /* queue OOM: undo the bit, do not strand the handle */
}

/* ---- PD-revision 4 self-test (TUROK_SELFTEST=owner) ----
 * The ownership contract, made falsifiable without a capture:
 *   (1) a created resource is owned (adopt), and a SECOND owner of the same content-hash shares
 *       it (live count unchanged) rather than duplicating it;
 *   (2) releasing ONE of two owners must NOT destroy the shared object (refcount), releasing the
 *       second must;
 *   (3) re-adopting the same handle for the SAME owner (the per-frame texture re-select) must not
 *       inflate the refcount - otherwise the object is immortal and the ledger grows forever
 *       (measured: 24 re-adopts/frame at warp 0 before this rule).
 * Needs a live backend (a GL/C3D context), so it is called from turokGfxInit after gfx_init(). */
static int own_fail;
#define OWN_CHECK(cond, fmt, ...) do { if (!(cond)) { fprintf(stderr, "[ownertest] " fmt "\n", __VA_ARGS__); own_fail++; } } while (0)

int tgfx_owner_selftest(void)
{
    static const uint64_t kTexHash  = 0x0000dead0000beefULL;
    static const uint64_t kMeshHash = 0x0000feed0000cafeULL;
    static const uint16_t idx[3]    = { 0, 1, 2 };
    static TGfxVtxN64 vtx[3];
    static char kOwnerA = 1, kOwnerB = 2;   /* two distinct, stable owner addresses */
    int m0 = 0, t0 = 0, m1 = 0, t1 = 0;

    tgfx_resource_stats(&m0, &t0);

    /* (1) two owners, one object */
    tgfx_owner_begin(&kOwnerA);
    tgfx_tex_create(1, 1, TGFX_TF_RGBA32, vtx, kTexHash);
    tgfx_owner_end();
    tgfx_owner_begin(&kOwnerB);
    tgfx_tex_create(1, 1, TGFX_TF_RGBA32, vtx, kTexHash);
    tgfx_owner_end();
    tgfx_resource_stats(&m1, &t1);
    OWN_CHECK(t1 - t0 == 1, "dedup: 2 creates of one hash -> %d texture(s), want 1", t1 - t0);

    /* (2) one owner gone, the object must survive; the last one takes it down */
    tgfx_owner_release(&kOwnerA);
    tgfx_owner_flush();
    tgfx_resource_stats(&m1, &t1);
    OWN_CHECK(t1 - t0 == 1, "refcount: releasing 1 of 2 owners destroyed it (%d left, want 1)", t1 - t0);
    tgfx_owner_release(&kOwnerB);
    tgfx_owner_flush();
    tgfx_resource_stats(&m1, &t1);
    OWN_CHECK(t1 == t0, "refcount: releasing the last owner left %d texture(s)", t1 - t0);

    /* (3) re-adoption by the SAME owner must not inflate the count */
    tgfx_owner_begin(&kOwnerA);
    tgfx_mesh_create(vtx, 3, idx, 3, kMeshHash);
    tgfx_mesh_create(vtx, 3, idx, 3, kMeshHash);   /* the per-frame re-select */
    tgfx_mesh_create(vtx, 3, idx, 3, kMeshHash);
    tgfx_owner_end();
    tgfx_resource_stats(&m1, &t1);
    OWN_CHECK(m1 - m0 == 1, "re-adopt: 3 creates by one owner -> %d mesh(es), want 1", m1 - m0);
    tgfx_owner_release(&kOwnerA);
    tgfx_owner_flush();
    tgfx_resource_stats(&m1, &t1);
    OWN_CHECK(m1 == m0 && t1 == t0, "re-adopt: after release %d mesh / %d tex left (want 0/0)",
              m1 - m0, t1 - t0);

    /* (4) a span release (the level reset) takes every owner inside the span and no other */
    {   static char kSpan[3];
        tgfx_owner_begin(&kSpan[0]); tgfx_tex_create(1, 1, TGFX_TF_RGBA32, vtx, kTexHash); tgfx_owner_end();
        tgfx_owner_begin(&kSpan[2]); tgfx_mesh_create(vtx, 3, idx, 3, kMeshHash); tgfx_owner_end();
        tgfx_owner_begin(&kOwnerB); tgfx_tex_create(1, 1, TGFX_TF_RGBA32, vtx, kTexHash ^ 1u); tgfx_owner_end();
        tgfx_owner_release_span(&kSpan[0], &kSpan[3]);
        tgfx_owner_flush();
        tgfx_resource_stats(&m1, &t1);
        OWN_CHECK(m1 == m0 && t1 - t0 == 1, "span: after the span release %d mesh / %d tex left (want 0/1)",
                  m1 - m0, t1 - t0);
        tgfx_owner_release(&kOwnerB);
        tgfx_owner_flush();
        tgfx_resource_stats(&m1, &t1);
        OWN_CHECK(t1 == t0, "span: the owner outside the span left %d tex after its release", t1 - t0);
    }

    /* (5) the retire list (tgfx_tex_retire): deferred, deduped, refcount-honest */
    {
        TGfxTex rt, ct;
        int np0;
        /* unowned create (the material-loader shape: s_cur_owner == NULL, refs == 1) */
        rt = tgfx_tex_create(1, 1, TGFX_TF_RGBA32, vtx, kTexHash ^ 7u);
        OWN_CHECK(rt != TGFX_NULL && tgfx_tex_alive(rt), "retire: test texture not created (%d)", 0);
        np0 = s_npending;
        tgfx_tex_retire(TGFX_NULL);            /* null: ignored */
        tgfx_tex_retire(rt + 99999u);          /* never-created (dead) handle: ignored, no growth */
        tgfx_tex_retire(rt);                   /* queue one release */
        tgfx_tex_retire(rt);                   /* double-retire while pending: must NOT queue a second */
        OWN_CHECK(s_npending - np0 == 1, "retire: null/dead/double-retire queued %d pending entries, want 1",
                  s_npending - np0);
        tgfx_owner_flush();
        OWN_CHECK(!tgfx_tex_alive(rt), "retire: the single pending release did not free the handle (%d)", 0);
        tgfx_resource_stats(&m1, &t1);
        OWN_CHECK(t1 == t0, "retire: after flush %d tex(es) left over (want 0)", t1 - t0);
        /* refs>1: retire drops exactly ONE reference; the other owner keeps the object alive */
        tgfx_owner_begin(&kOwnerA);
        rt = tgfx_tex_create(1, 1, TGFX_TF_RGBA32, vtx, kTexHash ^ 8u);
        tgfx_owner_end();
        tgfx_owner_begin(&kOwnerB);
        (void) tgfx_tex_create(1, 1, TGFX_TF_RGBA32, vtx, kTexHash ^ 8u);   /* dedup hit: refs -> 2 */
        tgfx_owner_end();
        tgfx_tex_retire(rt);
        tgfx_owner_flush();
        tgfx_resource_stats(&m1, &t1);
        OWN_CHECK(t1 - t0 == 1 && tgfx_tex_alive(rt), "retire: refs>1 handle died (%d, want alive refs 2->1)", t1 - t0);
        tgfx_owner_release(&kOwnerA);
        tgfx_owner_release(&kOwnerB);
        tgfx_owner_flush();
        tgfx_resource_stats(&m1, &t1);
        OWN_CHECK(t1 == t0, "retire: refs>1 leftovers after both owners released (%d, want 0)", t1 - t0);
        /* (6) retire-bitset vs owner-release collision in ONE pending window: the owner-origin
         * push must NOT be suppressed by the retire bit (per-owner releases are never deduped). */
        ct = tgfx_tex_create(1, 1, TGFX_TF_RGBA32, vtx, kTexHash ^ 9u);   /* unowned ref: refs 1 */
        tgfx_owner_begin(&kOwnerA);
        (void) tgfx_tex_create(1, 1, TGFX_TF_RGBA32, vtx, kTexHash ^ 9u); /* owner dedup hit: refs 2 */
        tgfx_owner_end();
        tgfx_tex_retire(ct);
        tgfx_owner_release(&kOwnerA);   /* owner-origin push for the SAME handle, bit set */
        tgfx_owner_flush();             /* exactly 2 releases: refs 2 -> 0, freed once */
        OWN_CHECK(!tgfx_tex_alive(ct), "collide: retire+owner_release did not free the shared handle (%d)",
                  tgfx_tex_alive(ct));
        tgfx_resource_stats(&m1, &t1);
        OWN_CHECK(t1 == t0, "collide: %d tex(es) left over (want 0)", t1 - t0);
    }

    fprintf(stderr, "[ownertest] 15 checks, %d failure(s) -> %s\n", own_fail, own_fail ? "FAIL" : "PASS");
    return own_fail;
}

/* The light state is dirty whenever the modelview changed (the interpreter's `lights_changed`
 * flag, gfx_pc.cpp:1828-1834): the light coefficients are DERIVED from the modelview, so they must
 * be recomputed before the next draw. */
static int    s_nat_mtx_dirty = 1;

/* CAP-ONCE (item 40). s_nat_pub_valid: s_nat_pub_* already hold what turok_native_publish_lights
 * would write and the backend already received those values; cleared by every write of an input
 * of the publish. s_nat_mp_valid: s_nat_mp is modelview * projection of the current stack top;
 * cleared by every write to the matrix stack, its depth or the projection. */
static int    s_nat_pub_valid;
static float  s_nat_mp[16];
static int    s_nat_mp_valid;
#if !defined(PLATFORM_3DS)
static int    s_caponce_check = -1;      /* TUROK_CAPONCE_CHECK=1: self-check the skips */
static unsigned s_caponce_bad;
unsigned tgfx_native_frame_no(void);
#endif

/* ============================ the native path's own modelview stack ============================
 * The GBI-free replacement for the RSP's modelview stack. Until this existed the native path
 * read the interpreter's LIVE `rsp.MP_matrix` at the S2 marker (gfx_pc.cpp's G_NOOP handler),
 * which made the GBI interpreter LOAD-BEARING for the native renderer: delete the interpreter
 * and every native draw loses its transform.
 *
 * ★ WHY A SHADOW STACK AND NOT THE BACKENDS' STACK: the backends carry a modelview stack of
 * their own, but it is fed by the game's OTHER, unrelated calls (the camera's projection and the
 * world instance's orientation) and is READ by the 2-D/HUD path. Feeding the game's matrix ops
 * into it would change what the HUD draws. This stack is the native path's OWN, and it is fed
 * only by the mirror.
 *
 * ★ THE SEMANTICS ARE THE RSP's EXACTLY (gfx_pc.cpp gfx_sp_matrix / gfx_sp_pop_matrix):
 *   - MODELVIEW|LOAD  replaces the top of the stack;
 *   - MODELVIEW|MUL   top = matrix * top (the matrix on the LEFT — gfx_pc.cpp:1706-1707 computes
 *                      `gfx_matrix_mul(stack[top], matrix, stack[top])`);
 *   - G_MTX_PUSH      duplicates the top and descends one level;
 *   - POPMTX          ascends one level, floored at the base (the RSP refuses to pop the camera
 *                      matrix away).
 *   - PROJECTION|LOAD replaces the projection matrix.
 * The base is level 0 and holds the camera/modelview matrix — the interpreter's `gfx_sp_reset`
 * sets its stack SIZE to 1 (one level of base) and the base's CONTENT survives across frames, so
 * this stack's base also survives.
 *
 * ★ THE ARITHMETIC IS THE INTERPRETER'S, IN THE INTERPRETER'S LAYOUT. The interpreter's matrices
 * are `float[4][4]` row-major and its `gfx_matrix_mul(res, a, b)` computes res = a*b in that
 * layout (gfx_pc.cpp:1627). So this stack stores the matrices the same way (out[i*4+j] == M[i][j])
 * and composes the same way — which makes the composed MP the SAME FLAT BYTES the interpreter
 * hands the native path (`rsp.MP_matrix` flattened), so the native draw submits byte-identical
 * data to the reference. VERIFIED: an element-by-element comparison against the interpreter's
 * live MP matched on every draw.
 */
#define TGFX_NATIVE_MTX_DEPTH 64   /* the interpreter's MODELVIEW_STACK_DEPTH (gfx_pc.cpp:153) */
static float s_nmtx_stack[TGFX_NATIVE_MTX_DEPTH][16];
static int   s_nmtx_depth = 0;
static float s_nmtx_proj[16];

/* The N64 Mtx decode — ONE implementation, shared with the backends (see the header). */
void turok_n64mtx_to_float(const void *mtx, float out[16])
{
    const int32_t *addr = (const int32_t *)mtx;
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j += 2) {
            int32_t  int_part  = addr[i * 2 + j / 2];
            uint32_t frac_part = (uint32_t)addr[8 + i * 2 + j / 2];
            /* The `int_part << 16` is SIGNED in the interpreter (a left shift of a negative int is
             * UB in C, but it is what the original code does and what the numbers were composed
             * against), so it is reproduced here SIGNED. */
            int32_t v0 = (int32_t)((int_part & 0xffff0000) | (frac_part >> 16));
            int32_t v1 = (int32_t)(((int_part << 16) | (frac_part & 0xffff)));
            out[i * 4 + j]     = (float) v0 / 65536.0f;
            out[i * 4 + j + 1] = (float) v1 / 65536.0f;
        }
    }
}

/* out = a * b, row-major, the interpreter's `gfx_matrix_mul` (gfx_pc.cpp:1627). */
static void turok_nmtx_mul(float *out, const float *a, const float *b)
{
    /* Unrolled so the four independent column sums of a row overlap in the VFP pipeline (the rolled
     * loop was one 64-long dependent vmla chain on the ARM11). Bit-identical to the rolled loop: every
     * output keeps the same left-to-right order (((0 + a0*b0) + a1*b1) + a2*b2) + a3*b3, the `0.0f +`
     * is kept (it turns a -0.0 first product into +0.0 exactly as the old `float s = 0.0f; s += ...`
     * did), and all 16 results are formed before any store because `out` may alias `a` or `b`. */
    float t[16];
#define NMUL_ROW(i)                                                                              \
    do {                                                                                         \
        const float a0 = a[(i)*4], a1 = a[(i)*4 + 1], a2 = a[(i)*4 + 2], a3 = a[(i)*4 + 3];     \
        t[(i)*4 + 0] = (((0.0f + a0 * b[0]) + a1 * b[4]) + a2 * b[8]) + a3 * b[12];             \
        t[(i)*4 + 1] = (((0.0f + a0 * b[1]) + a1 * b[5]) + a2 * b[9]) + a3 * b[13];             \
        t[(i)*4 + 2] = (((0.0f + a0 * b[2]) + a1 * b[6]) + a2 * b[10]) + a3 * b[14];            \
        t[(i)*4 + 3] = (((0.0f + a0 * b[3]) + a1 * b[7]) + a2 * b[11]) + a3 * b[15];            \
    } while (0)
    NMUL_ROW(0); NMUL_ROW(1); NMUL_ROW(2); NMUL_ROW(3);
#undef NMUL_ROW
    memcpy(out, t, sizeof t);
}

/* The RSP's G_MTX_* flags (F3DEX, not F3DEX2) — asserted against the build's own gbi.h by
 * tools/check_gbi_flags.sh, so a GBI variant change cannot silently desync the mirror. */
#define TUROK_G_MTX_PROJECTION 0x01
#define TUROK_G_MTX_LOAD       0x02
#define TUROK_G_MTX_PUSH       0x04

/* ★ THE STACK IS FED BY THE DISPLAY-LIST WALK, NOT BY A BUILD-TIME MIRROR.
 *
 * A build-time mirror (the game calling a `turokMatrix` wrapper that also updated this stack)
 * looks equivalent and is NOT, for two measured reasons:
 *
 *   1. THE RSP READS A MATRIX'S CONTENTS WHEN THE LIST IS WALKED, not when the command was
 *      emitted (`gSPMatrix` is a MOVEWORD that carries the matrix's ADDRESS). The game rebuilds
 *      its matrices every frame, so an emit-time copy can be a frame stale.
 *   2. THE GAME'S DISPLAY LISTS ARE NESTED. A section's own display list carries its `gSPMatrix`
 *      commands, and the interpreter applies them when it descends into that list — a call-site
 *      mirror in the game's own code NEVER SEES THEM. Measured: a build-time mirror diverged from
 *      the interpreter on 62% of the draws.
 *
 * So the native stack is fed by the SAME walk that applies the interpreter's, at the SAME point,
 * with the matrix ALREADY DECODED (so the decode is not duplicated). The feed is a pair of calls
 * from the walker's matrix/pop handlers.
 *
 * The semantics are the RSP's EXACTLY (gfx_pc.cpp gfx_sp_matrix / gfx_sp_pop_matrix):
 *   - MODELVIEW|LOAD  replaces the top of the stack;
 *   - MODELVIEW|MUL   top = matrix * top (the matrix on the LEFT);
 *   - G_MTX_PUSH      duplicates the top and descends one level;
 *   - POPMTX          ascends one level, floored at the base;
 *   - PROJECTION|LOAD replaces the projection matrix.
 * and the ARITHMETIC is the interpreter's, in the interpreter's flat layout (out[i*4+j] == M[i][j]),
 * so the composed MP is the same flat bytes as `rsp.MP_matrix`. */
/* Build-time matrix feed for DL=0: decode the game's N64 Mtx NOW (a copy, at the emit
 * moment) and feed the native stack. Paired with stage-time MP capture below, this is
 * not the stale build-time mirror the findings retired: that mirror captured the MP at
 * REPLAY time from a stack whose tops had moved on; here each staged draw snapshots its
 * MP at stage time, in stream order. */
void turok_native_walk_matrix_n64(int flags, const void *mtx)
{
    float f[16];
    turok_n64mtx_to_float(mtx, f);
    turok_native_walk_matrix(flags, f);
}
void turok_native_walk_lookat_pair(const void *la)
{
    /* gSPLookAt: X record at la+0 -> index 0, Y record at la+16 -> index 1
     * (the interpreter's !((index-G_MV_LOOKATY)/2) mapping, G_MV_LOOKATY=0x82). */
    turok_native_walk_lookat(0, la);
    turok_native_walk_lookat(1, (const char *) la + 16);
}
void turok_native_walk_lights1(const void *lights1)
{
    /* Lights1 = { Ambient a (8B); Light l[1] (12B) }: NUMLIGHT counts ambient+l = 2,
     * directional at index 0, ambient record at index 1 (same layout the MOVEMEM feed
     * produces; the 12-byte read of the ambient mirrors the interpreter's). */
    const char *b = (const char *) lights1;
    turok_native_walk_num_lights(2);
    turok_native_walk_light(0, b + 8);
    turok_native_walk_light(1, b);
}
void turok_native_walk_matrix(int flags, const float m[16])
{
    if (flags & TUROK_G_MTX_PUSH) {
        if (s_nmtx_depth + 1 < TGFX_NATIVE_MTX_DEPTH) {
            s_nat_mp_valid = 0;
            memcpy(s_nmtx_stack[s_nmtx_depth + 1], s_nmtx_stack[s_nmtx_depth], sizeof s_nmtx_stack[0]);
            s_nmtx_depth++;
        }
    }
    if (flags & TUROK_G_MTX_PROJECTION) {
        memcpy(s_nmtx_proj, m, sizeof s_nmtx_proj);
        s_nat_mp_valid = 0;
        {   /* The interpreter's 2D-ortho classification (gfx_pc.cpp:1701): the perspective
             * column's L1 norm; the native C3D arm reads g_turok_proj_is_2d for its
             * pillarbox decision, and at DL=0 this walk is its only source. */
            extern int g_turok_proj_is_2d;
            float p0 = s_nmtx_proj[3], p1 = s_nmtx_proj[7], p2 = s_nmtx_proj[11];
            float persp = (p0 < 0 ? -p0 : p0) + (p1 < 0 ? -p1 : p1) + (p2 < 0 ? -p2 : p2);
            g_turok_proj_is_2d = (persp < 0.5f) ? 1 : 0;
        }
        /* ★ A PROJECTION op does NOT dirty the lights: the interpreter sets `lights_changed`
         * only in the MODELVIEW branch (gfx_pc.cpp:1719), so the light coefficients it keeps
         * CACHED stay cached across a projection change. Dirtying here would recompute the
         * coefficients from a newer modelview than the interpreter's cached ones, and the two
         * would disagree on every draw after a projection op. */
    } else {
        s_nat_mp_valid = 0;
        s_nat_pub_valid = 0;
        if (flags & TUROK_G_MTX_LOAD) {
            memcpy(s_nmtx_stack[s_nmtx_depth], m, 16 * sizeof(float));
        } else {
            /* MUL: top = matrix * top (the matrix on the LEFT). */
            turok_nmtx_mul(s_nmtx_stack[s_nmtx_depth], m, s_nmtx_stack[s_nmtx_depth]);
        }
        /* The modelview changed, so the light coefficients derived from it must be recomputed —
         * the native counterpart of the interpreter's `lights_changed` flag. */
        s_nat_mtx_dirty = 1;
    }
}

void turok_native_walk_pop(void)
{
    /* The RSP floors a POP at the base (gfx_sp_pop_matrix refuses to pop the camera away). */
    if (s_nmtx_depth > 0) { s_nmtx_depth--; s_nat_mp_valid = 0; }
    /* ★ A POP DOES DIRTY THE CACHED COEFFICIENTS (todo-20 D6/S7). An earlier version of this
     * comment claimed the opposite — that the interpreter's POP does NOT set `lights_changed`, and
     * that matching the baseline meant NOT dirtying here. That claim was FACTUALLY WRONG:
     * `Interpreter::GfxSpPopMatrix` sets `mRsp->lights_changed = true` UNCONDITIONALLY, after the pop
     * loop, so it dirties even when nothing was popped
     * (/tmp/t2base_build/_deps/libultraship-src/src/fast/interpreter.cpp:1457-1467, the assignment at
     * :1466). The port now matches: the modelview changed, so the cached coefficients are stale and
     * must be recomputed from the POST-pop modelview.
     * PIXEL-NEUTRAL IN T2 BY CONSTRUCTION: `turok_native_walk_pop` has NO caller anywhere in this
     * tree — `grep -rn walk_pop` returns only this definition, the turok_gfx.h declaration, one line
     * of docs/inventory/turok-renderer.md and the docs/decisions.md todo-20 S6 / uncalled notes — i.e. no POPMTX emission reaches the native walk at
     * all, so no draw can observe the difference. Independently, the game writes NUMLIGHT before
     * every lit draw (turok_native_walk_num_lights dirties it), so the coefficient is refreshed per
     * draw regardless of the pop. The alignment is here so a future POPMTX emitter cannot silently
     * inherit a divergent cache. */
    s_nat_mtx_dirty = 1;
}

/* The native modelview stack's current depth (the RSP's level index). */
int turok_native_mtx_depth(void) { return s_nmtx_depth; }

/* The MP that applies to the draw being staged: modelview * projection, in the interpreter's flat
 * layout (so the bytes are identical to the interpreter's `rsp.MP_matrix`). */
static void turok_native_mtx_get_mp(float out[16])
{
    if (s_nat_mp_valid) {
#if !defined(PLATFORM_3DS)
        if (s_caponce_check < 0) s_caponce_check = turokEnv(TENV_CAPONCE_CHECK) ? 1 : 0;
        if (s_caponce_check) {
            float chk[16];
            turok_nmtx_mul(chk, s_nmtx_stack[s_nmtx_depth], s_nmtx_proj);
            if (memcmp(chk, s_nat_mp, sizeof chk) && s_caponce_bad++ < 8)
                fprintf(stderr, "[caponce] MP mismatch f=%u\n", tgfx_native_frame_no());
        }
#endif
        memcpy(out, s_nat_mp, sizeof s_nat_mp);
        return;
    }
    turok_nmtx_mul(s_nat_mp, s_nmtx_stack[s_nmtx_depth], s_nmtx_proj);
    s_nat_mp_valid = 1;
    memcpy(out, s_nat_mp, sizeof s_nat_mp);
}

/* ============================ the native path's own light set ============================
 * The RSP transforms each light's direction by the LIVE modelview and normalises it
 * (gfx_pc.cpp calculate_normal_dir), and shades every vertex with the result. The native path
 * read the interpreter's computed coefficients at the S2 marker, which made the interpreter
 * load-bearing for the native renderer's LIGHTING exactly as it was for its transform.
 *
 * ★ THE LIGHT STATE IS FED BY THE DISPLAY-LIST WALK, AND IT IS THE INTERPRETER'S OWN STATE.
 * `gSPLight(pkt, &name.l[0], n)` is a MOVEMEM that carries the light record's ADDRESS; the RSP
 * copies the record's bytes out of that address when the list is WALKED, and the game rebuilds its
 * light every frame (`CScene__SetupRealTimeLight`, `CEngineApp__UpdateSpiritMode`). So the native
 * path copies from the same address at the same moment — it does not re-derive the light set, and
 * it does not guess where the ambient is.
 *
 * The block layout is read BYTE-SIZED so the port does not depend on the N64 header's struct
 * padding: the RSP's own in-memory layout is what the display list encodes and therefore what the
 * interpreter reads (its MOVEMEM handler memcpy's `sizeof(Light_t)` bytes out of the block).
 *
 *   Light_t  = { col[3], pad1, colc[3], pad2, dir[3], pad3 }   -> 12 bytes (MEASURED, not assumed)
 *   Ambient_t= { col[3], pad1, colc[3], pad2 }                 ->  8 bytes
 *   Lights1  = { Ambient a; Light l[1]; }
 *   Lights2  = { Ambient a; Light l[2]; }
 *
 * ★ The SIZES are the N64's, MEASURED with a sizeof probe: the display list carries the RSP's
 * layout, so reading the block with the host's idea of the struct size reads the WRONG bytes for
 * the second light.
 */
#define TUROK_N64_LIGHT_SZ   12
#define TUROK_N64_AMBIENT_SZ  8
#define TUROK_NATIVE_MAX_LIGHTS 8

static int    s_nat_num_lights = 2;      /* the interpreter's `current_num_lights` (ambient included) */
/* The CACHED light coefficients and lookat axes — recomputed only when the modelview (or the
 * light set) changed, exactly as the interpreter's `lights_changed` flag does. */
static float  s_nat_lit_coeff[TUROK_NATIVE_MAX_LIGHTS][3];
static float  s_nat_lookat_coeff[2][3];
static uint8_t s_nat_lit_col[TUROK_NATIVE_MAX_LIGHTS][3];
static uint8_t s_nat_light[TUROK_NATIVE_MAX_LIGHTS][TUROK_N64_LIGHT_SZ];
static uint8_t s_nat_lookat[2][TUROK_N64_LIGHT_SZ];
static int    s_nat_lookat_enabled = 0;

/* TUROK_NATIVE_LITZERO (todo-20 S6) — parsed once and cached. turokEnv() is already a cached table
 * read, but this sits on the per-draw coefficient path, so the word match is not repeated per draw.
 * ★ PARSE RULE, unlike the four `T2_*` todo-20 arms: this one goes through
 * `turokEnvHasWord(TENV_NATIVE_LITZERO, "1")`, which splits the value on commas and arms when ANY comma-separated word equals "1" -- so "1" or "1,2" arm it, while unset, "0",
 * "2", "7" and garbage all leave it OFF (there is no `turokEnvValue` and no strtol here --
 * `turokEnvHasWord` matches a whole comma-separated word, not a substring and not the whole value). The `T2_*` arms use
 * `t2_env_value_parse` (strtol, any nonzero arms). Both are OFF by default; they are not the same
 * rule and the docs must not describe them as one. On 3DS turokEnvHasWord() is a stub returning 0,
 * so the guard is inert there by construction. */
static int s_nat_litzero = -1;
static int turok_native_litzero(void)
{
    if (s_nat_litzero < 0) s_nat_litzero = turokEnvHasWord(TENV_NATIVE_LITZERO, "1") ? 1 : 0;
    return s_nat_litzero;
}

static void turok_normalize3(float v[3])
{
    /* The interpreter's `gfx_normalize_vector` (gfx_pc.cpp:1598) — `sqrtf`, NO zero guard.
     *
     * ★ `__builtin_sqrtf`, NOT `sqrtf`: this file deliberately does not include <math.h> (see the
     * note at the top — an IMPLICITLY DECLARED float function becomes `int f()` and returns
     * garbage). The first version of this code called `sqrtf` and got `int f()`, so the root was
     * truncated and the coefficients came out as inf/NaN — the light set silently wrong for every
     * draw. The builtin is the same IEEE single-precision sqrt the interpreter's `sqrtf` performs,
     * with no header and no implicit declaration. */
    float s = __builtin_sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    /* ★ TUROK_NATIVE_LITZERO (todo-20 S6, default OFF, C3D-readiness NOT a parity fix). A
     * zero-length direction makes `s` exactly 0 and the three divides publish NaN coefficients — the
     * baseline `NormalizeVector` (interpreter.cpp:1368-1373) is the SAME three divides with no zero
     * guard, so the DEFAULT arm here is not a divergence at all: port and baseline both publish NaN.
     * ARMING the guard is the deliberate divergence — it writes an exact zero where the baseline
     * leaves NaN, which is a C3D-readiness change, NOT an agreement with the interpreter, and must
     * never be described as closing a parity gap. On GL the NaN is harmless
     * because every consumer gates on `d > 0.0`, which is false for NaN. Boot/menu frames do hit it
     * (zero light dir -> 0/0; the state trace shows `lc0 = -nan` there). On PICA a NaN in a
     * fixed-function lighting coefficient is not something to inherit, so the guard exists to be
     * ARMED before the C3D backend lands. Armed, a zero direction publishes a ZERO coefficient,
     * which contributes nothing on GL exactly like the NaN does today — so arming it must be
     * pixel-neutral on GL, and the selftest pins that. Default OFF keeps the golden byte-identical.
     * Scope: this covers the PUBLISHED coefficient and look-at path (both go through
     * turok_native_calculate_normal_dir below). The mode-0 CPU shade in t2_skin_vertex already
     * guards zero itself (`clen > 0.0001f`) and is deliberately untouched. */
    if (s == 0.0f && turok_native_litzero()) { v[0] = v[1] = v[2] = 0.0f; return; }
    v[0] /= s; v[1] /= s; v[2] /= s;
}

/* The interpreter's `gfx_transposed_matrix_mul` (gfx_pc.cpp:1606): each component of `a` dotted
 * with a ROW of `b`. `b` is the interpreter's float[4][4] modelview; this stack holds the SAME
 * matrix in the SAME flat layout, so row i is out[i*4 .. i*4+3]. */
static void turok_transposed_mul3(float res[3], const float a[3], const float b[16])
{
    res[0] = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    res[1] = a[0] * b[4] + a[1] * b[5] + a[2] * b[6];
    res[2] = a[0] * b[8] + a[1] * b[9] + a[2] * b[10];
}

/* The interpreter's `calculate_normal_dir` (gfx_pc.cpp:1611-1615), applied to the native stack's
 * modelview: coeffs = normalize(transpose(modelview) * (dir / 127.f)). */
static void turok_native_calculate_normal_dir(const uint8_t *light, float coeffs[3])
{
    const float d[3] = { (float)(int8_t)light[8] / 127.f,
                         (float)(int8_t)light[9] / 127.f,
                         (float)(int8_t)light[10] / 127.f };
    turok_transposed_mul3(coeffs, d, s_nmtx_stack[s_nmtx_depth]);
    turok_normalize3(coeffs);
}

/* ★ THE WALK FEEDS: the light count (the RSP's NUMLIGHT word) and the light records (the RSP's
 * MOVEMEM, which carries the record's ADDRESS and is copied at walk time). */
void turok_native_walk_num_lights(int n)
{
    s_nat_num_lights = n;
    s_nat_pub_valid = 0;
    /* The interpreter sets `lights_changed` on the NUMLIGHT moveword — F3DEX2
     * `GfxSpMovewordF3dex2` case G_MW_NUMLIGHT (interpreter.cpp:2285-2288; the F3D spelling is
     * `GfxSpMovewordF3d` at :2309-2314). This is the dirty that actually carries T2: the game emits
     * NUMLIGHT before every lit draw, so the coefficients are refreshed per draw no matter what the
     * pop / look-at sites do (todo-20 D6). */
    s_nat_mtx_dirty = 1;
}

void turok_native_walk_light(int index, const void *data)
{
    if (index < 0 || index >= TUROK_NATIVE_MAX_LIGHTS) return;
    memcpy(s_nat_light[index], data, TUROK_N64_LIGHT_SZ);
    s_nat_pub_valid = 0;
}

void turok_native_walk_lookat(int index, const void *data)
{
    if (index < 0 || index > 1) return;
    /* The interpreter copies the Light record's `l` member (gfx_pc.cpp:2757) — i.e. the Light_t
     * at the address, which is what the RSP reads. */
    memcpy(s_nat_lookat[index], data, TUROK_N64_LIGHT_SZ);
    s_nat_pub_valid = 0;
    s_nat_lookat_enabled = (index == 0) ||
        (s_nat_lookat[1][8] || s_nat_lookat[1][9]);
    /* ★ DIVERGENCE, KEPT ON PURPOSE (todo-20 D6(b)). The comment here used to claim the interpreter
     * sets `lights_changed` on the look-at MOVEMEM. It does NOT: `GfxSpMovememF3dex2`
     * (interpreter.cpp:2242-2258) and `GfxSpMovememF3d` (:2260-2282) only memcpy the record and never
     * touch the flag. So the port dirties one place the baseline does not.
     * NOT "fixed" (i.e. NOT removed) for two reasons: (1) it is unreachable in T2 — the game writes
     * NUMLIGHT before every lit draw, and that dirty (:1487+) recomputes BOTH the light and the
     * look-at coefficients in the same block, so the published look-at axes are fresh anyway; and
     * (2) removing it could only be gated on a scene whose texgen actually changes pixels. Texgen is
     * pixel-inert at the benchmark frame 13201; at attract frame 1201 it IS active (7609 px move) but the S10.5 trunc A/B there is NEGATIVE (frame MAE rises 0.217173 -> 0.217429), so that scene cannot cleanly gate this either (docs/decisions.md todo-20 S3). Recorded here so a
     * later author with a reflect-map golden can A/B it instead of guessing. */
    s_nat_mtx_dirty = 1;
}

/* Publish the light state for a draw: the interpreter's own layout — `n` counts the ambient (so
 * the directional lights are 0..n-2 and the ambient is n-1), the directional coefficients first,
 * and the ambient's COLOUR last. The interpreter's coefficients are computed for
 * 0..current_num_lights-2 (the ambient has none). */
/* The PUBLISHED light state, kept so the state oracle can report what the native draw is drawn
 * with (and so a reader can see the values without re-deriving them). */
static int     s_nat_pub_n = 0;
static float   s_nat_pub_coeff[TUROK_NATIVE_MAX_LIGHTS][3];
static uint8_t s_nat_pub_col[TUROK_NATIVE_MAX_LIGHTS][3];
static int     s_nat_pub_lookat_enabled = 0;
static float   s_nat_pub_lookat[2][3];

void turok_native_publish_lights(void)
{
    float    coeff[TUROK_NATIVE_MAX_LIGHTS][3];
    uint8_t  col[TUROK_NATIVE_MAX_LIGHTS][3];
    int      n = s_nat_num_lights, i, ndir;

    if (s_nat_pub_valid) {
#if !defined(PLATFORM_3DS)
        if (s_caponce_check < 0) s_caponce_check = turokEnv(TENV_CAPONCE_CHECK) ? 1 : 0;
        if (s_caponce_check) {   /* recompute through the full path and compare with the cache */
            int   sn = s_nat_pub_n, sl = s_nat_pub_lookat_enabled;
            float sc[TUROK_NATIVE_MAX_LIGHTS][3], sa[2][3];
            uint8_t so[TUROK_NATIVE_MAX_LIGHTS][3];
            memcpy(sc, s_nat_pub_coeff, sizeof sc); memcpy(so, s_nat_pub_col, sizeof so);
            memcpy(sa, s_nat_pub_lookat, sizeof sa);
            s_nat_pub_valid = 0;
            turok_native_publish_lights();
            if ((sn != s_nat_pub_n || sl != s_nat_pub_lookat_enabled ||
                 memcmp(sc, s_nat_pub_coeff, sizeof sc) || memcmp(so, s_nat_pub_col, sizeof so) ||
                 memcmp(sa, s_nat_pub_lookat, sizeof sa)) && s_caponce_bad++ < 8)
                fprintf(stderr, "[caponce] publish mismatch f=%u\n", tgfx_native_frame_no());
        }
#endif
        return;
    }

    /* ★ THE COEFFICIENTS ARE CACHED, AND RECOMPUTED ONLY WHEN THE MODELVIEW (OR THE LIGHT SET)
     * CHANGED — the interpreter's own `lights_changed` semantics (gfx_pc.cpp:1828-1834: recompute
     * when the flag is set, then clear it). Recomputing every time is NOT the same: the
     * interpreter's CACHED coefficients can be older than the live modelview, and a native path
     * that always recomputes disagrees with it on exactly those draws. */
    if (s_nat_mtx_dirty) {
        for (i = 0; i < s_nat_num_lights - 1 && i < TUROK_NATIVE_MAX_LIGHTS; i++)
            turok_native_calculate_normal_dir(s_nat_light[i], s_nat_lit_coeff[i]);
        if (s_nat_lookat_enabled) {
            turok_native_calculate_normal_dir(s_nat_lookat[0], s_nat_lookat_coeff[0]);
            turok_native_calculate_normal_dir(s_nat_lookat[1], s_nat_lookat_coeff[1]);
        }
        s_nat_mtx_dirty = 0;
    }
    memcpy(coeff, s_nat_lit_coeff, sizeof coeff);
    memcpy(col, s_nat_lit_col, sizeof col);
    if (n < 0) n = 0;
    if (n > TUROK_NATIVE_MAX_LIGHTS) n = TUROK_NATIVE_MAX_LIGHTS;
    ndir = n - 1;                       /* the ambient is the LAST entry */
    for (i = 0; i < n; i++) { col[i][0] = col[i][1] = col[i][2] = 0; }
    for (i = 0; i < ndir && i < TUROK_NATIVE_MAX_LIGHTS; i++) {
        col[i][0] = s_nat_light[i][0];
        col[i][1] = s_nat_light[i][1];
        col[i][2] = s_nat_light[i][2];
    }
    if (ndir > 0 && ndir < TUROK_NATIVE_MAX_LIGHTS) {
        /* The ambient's colour is the RSP's LAST Light record's `col` — the game emits it as the
         * ambient (gSPSetLights1 emits `&name.a` LAST), and the interpreter reads the ambient from
         * `current_lights[num_lights-1]`. */
        col[ndir][0] = s_nat_light[ndir][0];
        col[ndir][1] = s_nat_light[ndir][1];
        col[ndir][2] = s_nat_light[ndir][2];
    }
    /* ★ NO BACKEND WRITE HERE (perf item 2A). Every staged record snapshots what this publishes and
     * `tgfx_native_replay` hands those values to `tgfx_native_set_lights`/`set_lookat` before it
     * submits the draw, so a stage-time backend write is the same conversion twice. Nothing reads
     * the backend's light state between stage and replay: the only draws submitted there are the
     * replayed ones (each applies its own record first), `tgfx_get_published_state` is called only
     * from that same point in the replay, and the two non-staged fills (`tgfx_2d_fill` on each arm)
     * carry no LIGHTING/TEXGEN flag, so the shader's `u_lit`/`u_texgen` gates never look at them.
     * What MUST stay here is the coefficient cache above and its timing: it is keyed to the modelview
     * at the last invalidation, so skipping this call would change which draws get fresh coefficients. */
    /* Keep the published values for the oracle. */
    s_nat_pub_n = n;
    memcpy(s_nat_pub_coeff, coeff, sizeof coeff);
    memcpy(s_nat_pub_col, col, sizeof col);
    s_nat_pub_lookat_enabled = s_nat_lookat_enabled;
    if (s_nat_lookat_enabled) {
        memcpy(s_nat_pub_lookat, s_nat_lookat_coeff, sizeof s_nat_pub_lookat);
    } else {
        memset(s_nat_pub_lookat, 0, sizeof s_nat_pub_lookat);
    }
    s_nat_pub_valid = 1;
}

/* ---- todo-20 S6 self-test (TUROK_SELFTEST=lit): the TUROK_NATIVE_LITZERO zero-length guard ----
 * Drives the PUBLISHED coefficient path (turok_native_calculate_normal_dir -> turok_normalize3) with
 * a zero-length light direction under an identity modelview, and pins what the coefficient comes out
 * as for the arm that is currently armed. The switch is read once from the environment table, so the
 * two arms are covered by running the binary twice:
 *     TUROK_SELFTEST=lit                          -> baseline NaN expected
 *     TUROK_SELFTEST=lit TUROK_NATIVE_LITZERO=1   -> zero coefficient expected
 * A non-zero direction is checked in BOTH arms so the guard cannot fire on valid input.
 *
 * ★ RESTORE CONTRACT (todo-20 rev6 condition 4). The test hands the module's light state back EXACTLY
 * as it found it: the walk feeds, the modelview, the coefficient caches publish() recomputes, AND the
 * published snapshot the replay reads -- plus the dirty flag itself, byte for byte. Restoring only
 * `s_nat_pub_valid` was a defect: if the caller's publish was VALID, the next
 * turok_native_publish_lights() takes the cached early-return and hands the NEXT DRAW the selftest's
 * zero/NaN coefficients. Same "hand it back exactly as you found it" rule as the GL binding-leak fix
 * (vault 10-projects/turok/findings/s7-wedge-is-a-foreign-vbo-upload.md).
 * Pure state math: no GPU, no capture. */
int tgfx_lightzero_selftest(void)
{
    int checks = 0, fail = 0;
    uint8_t save_light[TUROK_NATIVE_MAX_LIGHTS][TUROK_N64_LIGHT_SZ];
    uint8_t save_lookat[2][TUROK_N64_LIGHT_SZ];
    float save_mv[16];
    /* the coefficient caches publish() writes while dirty, and the published snapshot the replay
     * feeds to each draw -- both are restored, not merely invalidated (see the contract above) */
    float save_coeff[TUROK_NATIVE_MAX_LIGHTS][3], save_la[2][3];
    float save_pub_coeff[TUROK_NATIVE_MAX_LIGHTS][3], save_pub_la[2][3];
    uint8_t save_pub_col[TUROK_NATIVE_MAX_LIGHTS][3];
    int   save_n = s_nat_num_lights, save_depth = s_nmtx_depth;
    int   save_dirty = s_nat_mtx_dirty, save_pub = s_nat_pub_valid;
    int   save_pub_n = s_nat_pub_n, save_pub_la_en = s_nat_pub_lookat_enabled;
    int   save_en = s_nat_lookat_enabled, armed;
    uint8_t rec[TUROK_N64_LIGHT_SZ];
#define LZ_CHECK(cond, ...) do { checks++; if (!(cond)) { fail++; \
    fprintf(stderr, "[litselftest] FAIL: " __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

    memcpy(save_light, s_nat_light, sizeof save_light);
    memcpy(save_lookat, s_nat_lookat, sizeof save_lookat);
    memcpy(save_mv, s_nmtx_stack[save_depth], sizeof save_mv);
    memcpy(save_coeff, s_nat_lit_coeff, sizeof save_coeff);
    memcpy(save_la, s_nat_lookat_coeff, sizeof save_la);
    memcpy(save_pub_coeff, s_nat_pub_coeff, sizeof save_pub_coeff);
    memcpy(save_pub_col, s_nat_pub_col, sizeof save_pub_col);
    memcpy(save_pub_la, s_nat_pub_lookat, sizeof save_pub_la);
    armed = turok_native_litzero();

    /* identity modelview: transpose(I) * (dir/127) == dir/127, so the coefficient is dir/|dir|. */
    memset(s_nmtx_stack[save_depth], 0, sizeof save_mv);
    s_nmtx_stack[save_depth][0] = s_nmtx_stack[save_depth][5] =
        s_nmtx_stack[save_depth][10] = s_nmtx_stack[save_depth][15] = 1.0f;
    s_nat_lookat_enabled = 0;
    s_nat_num_lights = 2;                       /* 1 directional + ambient */

    /* (1) a VALID direction normalizes the same in both arms (guard must not fire) */
    memset(rec, 0, sizeof rec);
    rec[8] = 0; rec[9] = 127; rec[10] = 0;      /* +Y */
    memcpy(s_nat_light[0], rec, sizeof rec);
    memset(s_nat_light[1], 0, sizeof s_nat_light[1]);
    s_nat_pub_valid = 0; s_nat_mtx_dirty = 1;
    turok_native_publish_lights();
    LZ_CHECK(s_nat_pub_coeff[0][0] == 0.0f &&
             s_nat_pub_coeff[0][1] == 1.0f &&
             s_nat_pub_coeff[0][2] == 0.0f,
             "valid +Y direction gave (%g,%g,%g) want (0,1,0) [litzero=%d]",
             (double) s_nat_pub_coeff[0][0], (double) s_nat_pub_coeff[0][1],
             (double) s_nat_pub_coeff[0][2], armed);

    /* (2) a ZERO direction: baseline publishes NaN (0/0, no guard in NormalizeVector); the armed
     *    guard publishes an exact zero. NaN is detected as `x != x` -- no <math.h> in this TU. */
    memset(rec, 0, sizeof rec);                 /* dir = (0,0,0) */
    memcpy(s_nat_light[0], rec, sizeof rec);
    s_nat_pub_valid = 0; s_nat_mtx_dirty = 1;
    turok_native_publish_lights();
    {
        float c0 = s_nat_pub_coeff[0][0], c1 = s_nat_pub_coeff[0][1], c2 = s_nat_pub_coeff[0][2];
        int allnan = (c0 != c0) && (c1 != c1) && (c2 != c2);
        int allzero = (c0 == 0.0f) && (c1 == 0.0f) && (c2 == 0.0f);
        if (armed)
            LZ_CHECK(allzero, "LITZERO armed but the zero direction gave (%g,%g,%g) -- want exact 0",
                     (double) c0, (double) c1, (double) c2);
        else
            LZ_CHECK(allnan, "LITZERO off but the zero direction gave (%g,%g,%g) -- want the "
                     "baseline 0/0 NaN (this is what the golden was captured with)",
                     (double) c0, (double) c1, (double) c2);
        /* Either way the term contributes NOTHING downstream: the shade gate is `d > 0.0`, which is
         * false for both NaN and 0. That is why arming the guard is pixel-neutral on GL. */
        LZ_CHECK(!(c0 > 0.0f) && !(c1 > 0.0f) && !(c2 > 0.0f),
                 "zero-direction coefficient must never pass the `d > 0` shade gate");
    }

    /* (3) the look-at coefficient goes through the same helper (texgen axes) */
    memset(rec, 0, sizeof rec);
    rec[8] = 127; rec[9] = 0; rec[10] = 0;      /* look-at X = +X */
    memcpy(s_nat_lookat[0], rec, sizeof rec);
    memcpy(s_nat_lookat[1], rec, sizeof rec);
    s_nat_lookat_enabled = 1;
    /* light 0 is STILL the zero-length record from step (2) -- publish runs because `n` counts the
     * directional slot, not because the record holds a usable direction, and the shade gate `d > 0`
     * is what keeps the NaN coefficient out of the result. This step exercises the LOOK-AT axes. */
    s_nat_pub_valid = 0; s_nat_mtx_dirty = 1;
    turok_native_publish_lights();
    LZ_CHECK(s_nat_pub_lookat[0][0] == 1.0f && s_nat_pub_lookat[0][1] == 0.0f,
             "valid look-at +X gave (%g,%g,%g) want (1,0,0)",
             (double) s_nat_pub_lookat[0][0], (double) s_nat_pub_lookat[0][1],
             (double) s_nat_pub_lookat[0][2]);
    memset(rec, 0, sizeof rec);
    memcpy(s_nat_lookat[0], rec, sizeof rec);
    s_nat_pub_valid = 0; s_nat_mtx_dirty = 1;
    turok_native_publish_lights();
    {
        float l0 = s_nat_pub_lookat[0][0];
        if (armed) LZ_CHECK(l0 == 0.0f, "LITZERO armed but zero look-at gave %g", (double) l0);
        else       LZ_CHECK(l0 != l0, "LITZERO off but zero look-at gave %g (want NaN)", (double) l0);
    }

    /* ★ Restore every static the test touched -- feeds, modelview, BOTH coefficient caches and the
     * whole published snapshot -- and put the dirty flag back exactly as it was. With the caches
     * restored byte-for-byte, `dirty` is consistent again either way, so no forced invalidation is
     * needed here; forcing `dirty = 1` would silently change which later draw recomputes (and left
     * `save_dirty` unused, which is how the gap went unnoticed). */
    memcpy(s_nat_light, save_light, sizeof s_nat_light);
    memcpy(s_nat_lookat, save_lookat, sizeof s_nat_lookat);
    memcpy(s_nmtx_stack[save_depth], save_mv, sizeof save_mv);
    memcpy(s_nat_lit_coeff, save_coeff, sizeof s_nat_lit_coeff);
    memcpy(s_nat_lookat_coeff, save_la, sizeof s_nat_lookat_coeff);
    memcpy(s_nat_pub_coeff, save_pub_coeff, sizeof s_nat_pub_coeff);
    memcpy(s_nat_pub_col, save_pub_col, sizeof s_nat_pub_col);
    memcpy(s_nat_pub_lookat, save_pub_la, sizeof s_nat_pub_lookat);
    s_nat_num_lights = save_n;
    s_nmtx_depth = save_depth;
    s_nat_lookat_enabled = save_en;
    s_nat_pub_valid = save_pub;
    s_nat_pub_n = save_pub_n;
    s_nat_pub_lookat_enabled = save_pub_la_en;
    s_nat_mtx_dirty = save_dirty;

#undef LZ_CHECK
    fprintf(stderr, "[litselftest] %d checks, %d failure(s) -> %s (TUROK_NATIVE_LITZERO %s)\n",
            checks, fail, fail ? "FAIL" : "PASS", armed ? "ARMED" : "off");
    fflush(stderr);
    return fail;
}

/* ===================== todo 8: fog / combiner / depth / aspect =====================
 * The native path's OWN copies of the last state the interpreter used to publish at the S2
 * marker, fed by the same walk at the same moments (the lights pattern above). The RSP
 * constants are restated locally (gbi.h values) so this TU needs no N64 header:
 *   G_ZBUFFER 0x1, G_FOG 0x10000, G_ZS_PRIM (1<<2), Z_CMP 0x10, Z_UPD 0x20,
 *   ZMODE_DEC 0xc00, cycle field shift 20 (1CYCLE=0, 2CYCLE=1), G_BL_CLR_FOG 3, G_BL_A_FOG 1. */
#define TUROK_G_ZBUFFER   0x00000001u
#define TUROK_G_FOG       0x00010000u
#define TUROK_Z_CMP       0x10u
#define TUROK_Z_UPD       0x20u
#define TUROK_ZMODE_DEC   0xc00u
#define TUROK_CYCLE_SHIFT 20u
#define TUROK_BL_CLR_FOG  3u
#define TUROK_BL_A_FOG    1u

static uint32_t s_nat_geom_mode = 0;
static uint32_t s_last_rm;   /* exact word of the most recent render-mode emit (T3 prep) */
static int      s_last_gf;   /* funnel mirrors of the geometry-mode G_FOG / G_ZBUFFER bits */
static int      s_last_zbuf;

void turok_native_walk_geometry_mode(uint32_t clear, uint32_t set)
{
    s_nat_geom_mode = (s_nat_geom_mode & ~clear) | set;
    /* T3 prep: funnel mirrors for the two geometry bits a migrated draw site needs when it
     * INHERITS its geometry state (e.g. the sky's GEOM_CLR(G_FOG) reaching the particle/fx
     * sites). Exact by construction — every geometry emit routes through here. */
    s_last_gf    = (s_nat_geom_mode & TUROK_G_FOG) ? 1 : 0;
    s_last_zbuf  = (s_nat_geom_mode & TUROK_G_ZBUFFER) ? 1 : 0;
}
void turok_native_walk_render_mode(uint32_t combined)
{
    /* T3 prep: the exact word every render-mode emit fed, kept as a global mirror so a
     * draw site that INHERITS its render mode (one emitted by another TU, or earlier in
     * this TU) can decode its own df/du/dc/zm via tgfx_drawstate_apply_rendermode without
     * reading any inherited walk state. geometry.c's TU-local s_native_staged_rm stays: it is the
     * per-site provenance for sites that emit right before staging. A migrated site may
     * rely on the global mirror only while NO render-mode emit executes between the emit
     * whose word it needs and its stage. */
    s_last_rm = combined;
}

/* ============================ native draw transport (S2) ============================
 * Platform-agnostic staging for the marker/replay draw (see turok_gfx.h). A TGfxMaterial is
 * copied by value so the record is self-contained; tgfx_native_replay() just consults it and
 * calls the backend. Kept in the shared TU so both backends (and the interpreter, which calls
 * the replay) agree on the one list. */
typedef struct {
    TGfxMesh mesh;      /* static section mesh (S1/S2), or TGFX_NULL for a dynamic draw (S6/S8) */
    TGfxMaterial mat;
    int dyn_off;   /* vertex offset into s_dynpool for a dynamic draw; -1 = use `mesh`.
                    * An OFFSET, never a pointer: the pool reallocs as it grows, and a
                    * pointer stored here would dangle for every record staged before a
                    * growth (host probe: staging 3 dyn quads across one relocation left
                    * 2 of 3 records addressing retired storage). Resolved at replay. */
    int ndyn, prim;
    uint8_t kind;       /* TGFX_STAGE_DRAW, or TGFX_STAGE_DEPTH_CLEAR (S4 mid-frame z reset) */
    /* The MP captured at STAGE (DL-build) time: modelview * projection in the INTERPRETER's flat
     * layout, so the bytes are identical to the `rsp.MP_matrix` the interpreter hands over
     * (verified element-by-element). The native modelview stack's top is this draw's modelview
     * while the draw is staged, and replay draws with this captured matrix — not a live stack read.
     * That stage-time timing is the one that agrees with the interpreter (the coefficients are a
     * CACHE, keyed to the modelview at the last invalidation, so a per-draw recomputation at replay
     * would NOT agree with it). */
    float    mp[16];
    /* Todo 8/9: fog/combiner/depth/aspect CAPTURED AT STAGE TIME from the native copies.
     * Used only in TUROK_GBI_DL=0 builds, where game sites feed the native copies directly
     * at build time (in stream order, immediately before staging) — there is no walk left
     * to publish at marker time. In DL=1 builds the marker publishes walk-fed state and
     * these fields are unused. */
    uint8_t  st_fog[4]; int16_t st_fmul, st_foff;
    uint8_t  st_gf, st_df, st_cy2, st_dt, st_du, st_dc, st_dsp, st_zm;
    float    st_ao, st_asc, st_arat; int st_afb;
    /* Todo 11: the render-mode identity CAPTURED AT STAGE time — the canonical Render.c id
     * (0xFF = none) and the exact other_mode_L word the df/du/dc/zm decode above was derived
     * from. Statetrace-only (rid=/oml=); deliberately NOT hashed by stagehash, so existing
     * stagehash goldens hold. */
    uint8_t  st_rid; uint32_t st_oml;
    /* Lights published at STAGE time (DL=0): the coefficient cache applied to the
     * build-time modelview stack, snapshotted. Replay must not recompute from the
     * final stack — per-object (glare) lights would shade with the wrong matrix.
     * The block itself lives in the side pool below; this names it. */
    uint32_t lit_i;
    /* Todo 12: the depth-clear rect CAPTURED AT STAGE time (game px x0,y0,x1,y1), used only by
     * the TGFX_STAGE_DEPTH_CLEAR record. The whole frame is staged before tgfx_native_replay_all()
     * runs, so a single backend-side rect slot would give every replayed clear the LAST rect of
     * the frame; the rect rides the record like every other stage-time fact. Draw records carry
     * zeros (turok_native_fill_state zeroes it; the clear record snapshots the pending store).
     * Deliberately NOT hashed by stagehash, like the todo-11 pair. */
    int      dcr[4];
    /* Todo 16: the viewport and scissor CAPTURED AT STAGE time (render-target units, the same
     * int[4] shape as dcr). They were backend globals (gl/01_state.inc s_vp/s_sc) read at REPLAY,
     * and CCameraPool__Draw ends with CCamera__DisplayListSetup(main) (CCamera.c:1849-1850), so at
     * replay the globals held the MAIN camera's full-target rect and every staged view replayed
     * full-target instead of its own sub-rect. turok_native_fill_state is the ONLY writer (stage
     * time, in stream order == that camera's rect); replay never re-reads the build-time globals
     * for them. A depth-clear record carries zeros (the memset below) and they are never applied.
     * Deliberately NOT hashed by stagehash, like the todo-11 pair and the todo-12 dcr — see the
     * caveat at stagehash_range. */
    int      vp[4];
    int      sc[4];
} TGfxNativeDraw;
_Static_assert(sizeof(TGfxNativeDraw) == 220,
               "staging record: 220 B with the light block in the side pool (perf item 2B), the "
               "todo-11 st_rid/st_oml pair, the todo-12 dcr[4] and the todo-16 vp[4]/sc[4]");

/* Frame-owned explicit state. tengine calls frame_init() with the frame's initial RSP state
 * (rspinit_dl: G_ZBUFFER, 1-cycle) and mirrors every frame-level feed it drives (fog, cycle,
 * depth source).
 *
 * INVARIANT (T2, updated T6): the base is valid at a stage site only while every frame-level
 * feed executed since frame_init that touches fog/cycle/depth-source has a frame mirror. That
 * is TRUE TODAY for the two world-pass sites in geometry.c by call-graph ordering — scene.c
 * stages terrain/objects/shadows BEFORE the sky's reference 1CYCLE op (its walk feed was
 * removed in T6), and the weapon z-clear re-aligns 2CYCLE (tengine.c) after the particle/fx
 * feeds — and the mirror is complete in tengine.c itself. It is NOT a global property: the
 * map/pause/fx/particle/onscrn sites derive cy2/dt/gf from their OWN ops (map clears
 * G_ZBUFFER and runs 1-cycle; the sky runs 1-cycle)
 * instead of trusting this base. */
static TGfxDrawState s_frame_state;
static uint32_t      s_frame_cycle;   /* raw 2-bit G_CYC_* index */
static int           s_frame_zbuf = 1;

static void turok_frame_recalc(void)
{
    s_frame_state.cy2 = (s_frame_cycle == 1u) ? 1 : 0;
    /* G6 note: the reference depth predicate (gfx_pc.cpp:1740, retained worktree copy) is
     * (zbuf||dsp) with NO cycle restriction — its `(other_mode_h & G_CYC_1CYCLE)==G_CYC_1CYCLE`
     * disjunct is vacuously true because G_CYC_1CYCLE==0. The cycle gate below is therefore a
     * deliberate extra restriction that is UNREACHABLE today: every explicit-state draw stages
     * at cycle raw 0/1, and after T6 no walker can move the frame cycle to FILL/COPY. If a
     * future site stages under FILL/COPY, drop the gate to match the reference. */
    s_frame_state.dt  = (((s_frame_zbuf || s_frame_state.dsp)) &&
                         (s_frame_cycle == 0u || s_frame_cycle == 1u)) ? 1 : 0;
}

void tgfx_drawstate_frame_init(void)
{
    /* rdpinit_dl resets NO depth source (guiltless-sidewalk/dlists.c:40-59), so the
     * ZS_PIXEL bit persists across frames once the viscvg cheats set it (tengine.c's two
     * G_ZS_PRIM feeds are the only writers and nothing ever clears it). The frame base must
     * persist the same way or the explicit records would say dsp=0 for every frame after a
     * cheat (adversarial review MINOR-1). */
    int dsp = s_frame_state.dsp;
    memset(&s_frame_state, 0, sizeof s_frame_state);
    s_frame_state.fog[3] = 255;
    s_frame_state.asc = 1.0f;
    s_frame_state.arat = 1.0f;
    s_frame_state.dsp = dsp;
    s_frame_cycle = 0u;   /* G_CYC_1CYCLE */
    s_frame_zbuf = 1;     /* rspinit_dl sets G_ZBUFFER */
    turok_frame_recalc();
}

void tgfx_drawstate_frame_fog(uint8_t r, uint8_t g, uint8_t b, int gf)
{
    s_frame_state.fog[0] = r; s_frame_state.fog[1] = g; s_frame_state.fog[2] = b;
    s_frame_state.fog[3] = 255;
    s_frame_state.gf = gf ? 1 : 0;
}

void tgfx_drawstate_frame_fog_position(int min, int max)
{
    /* gSPFogPosition's moveword arithmetic, verbatim (gbi.h:2704). The max == min early-out
     * leaves the previous fog position in force, whereas the retired interpreter's
     * gSPFogPosition would have divided by zero. */
    if (max == min) return;
    s_frame_state.fmul = (int16_t)(128000 / (max - min));
    s_frame_state.foff = (int16_t)(((500 - min) * 256) / (max - min));
}

void tgfx_drawstate_frame_cycle(uint32_t cyc)
{
    s_frame_cycle = (cyc >> TUROK_CYCLE_SHIFT) & 3u;
    turok_frame_recalc();
}

void tgfx_drawstate_frame_depth_source(int prim)
{
    s_frame_state.dsp = prim ? 1 : 0;
    turok_frame_recalc();
}

const TGfxDrawState *tgfx_drawstate_get_frame(void) { return &s_frame_state; }
uint32_t tgfx_drawstate_frame_cycle_raw(void) { return s_frame_cycle; }

/* The exact word of the most recent render-mode emit (see the note in
 * turok_native_walk_render_mode). Initial value 0 matches the RSP's reset other_mode_l. */
uint32_t tgfx_drawstate_last_rendermode(void) { return s_last_rm; }
/* Mirror of the game-side canonical render id (see turok_gfx.h). -1 = no id-carrying emit yet;
 * staged records store it as 0xFF (the "none" sentinel in the statetrace rid= field). */
static int s_last_rid = -1;
void turok_native_walk_render_id(int id) { s_last_rid = id; }
int  tgfx_drawstate_last_renderid(void) { return s_last_rid; }
/* Funnel mirrors of the walk's geometry-mode G_FOG / G_ZBUFFER bits (see the note in
 * turok_native_walk_geometry_mode). rspinit_dl's Set(G_ZBUFFER) rides the funnel, so the
 * zbuf mirror reads 1 from the first frame on. */
int tgfx_drawstate_last_geomfog(void) { return s_last_gf; }
int tgfx_drawstate_last_zbuf(void) { return s_last_zbuf; }

void tgfx_drawstate_apply_rendermode(TGfxDrawState *s, uint32_t word)
{
    if (s == NULL) return;
    s->df = (((word >> 30) == TUROK_BL_CLR_FOG) ||
             ((word >> 26) == TUROK_BL_A_FOG)) ? 1 : 0;
    s->du = ((word & TUROK_Z_UPD) == TUROK_Z_UPD) ? 1 : 0;
    s->dc = ((word & TUROK_Z_CMP) == TUROK_Z_CMP) ? 1 : 0;
    s->zm = (uint8_t)((word & TUROK_ZMODE_DEC) >> 10);
}

/* Fill a staged record's fog/combiner/depth/aspect fields from the explicit per-draw state. */
static void turok_native_fill_state(TGfxNativeDraw *d, const TGfxDrawState *st)
{
    memcpy(d->st_fog, st->fog, sizeof d->st_fog);
    d->st_fmul = st->fmul; d->st_foff = st->foff;
    d->st_gf = st->gf; d->st_df = st->df; d->st_cy2 = st->cy2;
    d->st_dt = st->dt; d->st_du = st->du; d->st_dc = st->dc;
    d->st_dsp = st->dsp; d->st_zm = st->zm;
    d->st_ao = st->ao; d->st_asc = st->asc; d->st_arat = st->arat; d->st_afb = st->afb;
    d->st_rid = (uint8_t) s_last_rid;   /* -1 -> 0xFF = none */
    d->st_oml = s_last_rm;
    d->dcr[0] = d->dcr[1] = d->dcr[2] = d->dcr[3] = 0;  /* todo 12: a draw carries no clear rect */
    /* Todo 16 / todo-24: capture the build-time viewport/scissor NOW (stage time, in stream order), so
     * each record carries the rect of the camera that staged it. This is the ONLY writer of the
     * record's vp/sc; replay applies the EFFECTIVE rect derived here, never a live global read.
     * ★ todo-24 flip: this used to be `#if !defined(PLATFORM_3DS)` with a 3DS arm that ZEROED d->vp/d->sc
     * (todo-16 wrote it when the getters were GL-only, gl/03_frame_state.inc:187-188). A zeroed rect is
     * esc={0,0,0,0} — value-identical to c3d_clipall (tgfx_c3d.c:750), which is what c3d_pick_scissor
     * (tgfx_c3d.c:771) hands out for a NULL esc; for a non-NULL esc it passes the rect straight
     * through. Either way applyViewport (gfx_citro3d.cpp:437-450) maps {0,0,0,0} to
     * C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 400, 0, 400): left=right=0 and top=bottom=400, so
     * top(400) > bottom-1(399) — an EMPTY box = CLIP EVERYTHING, and every 3DS draw was clipped away.
     * The getters now exist on BOTH arms (C3D pair added todo-22 at tgfx_c3d.c:795-796, reading
     * the same store-only s_vp/s_sc the C3D setters wrote), so the branch is gone and the two arms
     * cannot drift. The GL arm is byte-identical — same two calls, same getters. */
    tgfx_get_viewport(d->vp);
    tgfx_get_scissor(d->sc);
}

/* Todo 16 — the EFFECTIVE clip of one staged record (PD render-api.md §5.2 "Effective clip under
 * a scissor mode", D84; vault 10-projects/turok/findings/
 * 2d-rects-take-the-full-target-not-the-camera-viewport.md):
 *   (a) a SCREEN-SPACE draw (TGFX_PRIM_QUADS_NDC: HUD blocks, text, box fills, tint, band clear)
 *       is built against the WHOLE target and clipped by its scissor ONLY — the effective viewport
 *       is the full target, never the camera sub-rect (squashing a 2-D rect into the camera viewport
 *       is the vault note's Bug 1);
 *   (b) a 3D draw (TRIS/STRIP/QUADS/LINES incl. the automap) stays bounded by its viewport rect —
 *       the effective viewport is the record's own vp (on GL the viewport is part of the clip
 *       volume, so applying it IS the intersection the PD clause asks the backend to guarantee).
 * ZERO-VIEWPORT FALLBACK (vault 30-architecture/patterns/invisible-3d-trap-zero-viewport.md): a
 * 0x0/negative viewport collapses every vertex to zero-area triangles — invisible to content
 * probes — so a chosen viewport with w<=0||h<=0 is replaced by the full target AT THIS COMPUTATION
 * BOUNDARY, before any further adjust, rather than by skipping glViewport (the old
 * gl/07_draw_mesh.inc guard merely skipped it and left the PREVIOUS viewport in place).
 * The record's scissor passes through unchanged; a scissor with w<=0||h<=0 means CLIP-ALL and the
 * EXECUTOR runs that test BEFORE glScissor (a negative extent is UB there). FILE-LOCAL STATIC on
 * purpose: TGfxNativeDraw is an anonymous typedef local to this TU, so the header cannot declare
 * this; the TUROK_SELFTEST=vp self-test lives here and calls it directly. */
static void native_effective_clip(const TGfxNativeDraw *rd, int target_w, int target_h,
                                  int out_vp[4], int out_sc[4])
{
    out_sc[0] = rd->sc[0]; out_sc[1] = rd->sc[1]; out_sc[2] = rd->sc[2]; out_sc[3] = rd->sc[3];
    if (rd->prim == TGFX_PRIM_QUADS_NDC) {     /* screen-space: full target, scissor-only (a) */
        out_vp[0] = 0; out_vp[1] = 0; out_vp[2] = target_w; out_vp[3] = target_h;
    } else {                                   /* 3D: the record's own viewport (b) */
        out_vp[0] = rd->vp[0]; out_vp[1] = rd->vp[1]; out_vp[2] = rd->vp[2]; out_vp[3] = rd->vp[3];
    }
    if (out_vp[2] <= 0 || out_vp[3] <= 0) {    /* zero/negative viewport -> full-target fallback */
        out_vp[0] = 0; out_vp[1] = 0; out_vp[2] = target_w; out_vp[3] = target_h;
        return;
    }
}

/* Todo 16 control arm (TUROK_NATIVE_VPSCGLOBAL=1, docs/migration-switches.md): replay passes the
 * FINAL build-time globals as the effective rect for EVERY draw, reproducing the pre-fix behaviour
 * byte-for-byte. The snapshot is taken on the FIRST replay of a frame (after the whole frame was
 * staged, so the globals hold the last build-time setter's rect — in the game loop the main
 * camera's full-target rect, CCamera.c:1849-1850) and re-armed every frame by tgfx_native_end_frame.
 * Deterministic and independent of executor leakage, so control frames are byte-identical. */
static int s_vpscg = -1;             /* parse-once, like the other toggles: -1 UNPARSED, else 0/1 */
static int s_vpscg_snap[8];          /* [0..3] viewport, [4..7] scissor */
static int s_vpscg_have;
/* Set by tgfx_native_replay for the duration of a control-arm draw: the executors reproduce the
 * PRE-FIX degenerate-global handling (viewport w/h<=0 -> skip glViewport; scissor w/h<=0 -> DISABLE
 * the scissor test) instead of the fixed arm's clip-all, so the control arm byte-reproduces the old
 * replay even when the final globals are degenerate. The FIXED arm never leaves a degenerate evp
 * (native_effective_clip falls back to the full target) and always sets this to 0. */
int tgfx_native_vpscg_control = 0;
/* The control arm is active ONLY when the env parsed to 1 AND this frame's snapshot exists. The -1
 * sentinel (env not parsed yet — a direct tgfx_native_replay before the first replay_all — or
 * PLATFORM_3DS, where the parse/snapshot block is compiled out) must NEVER take the snapshot
 * branch: s_vpscg_snap is zeroed then, and a zero snapshot would clip everything. Gating on >0
 * (not truthiness) is what keeps that path on native_effective_clip. */
static int vpscg_control_active(void) { return s_vpscg > 0 && s_vpscg_have; }

/* The light block a staged draw is drawn with, kept OUT of the record (perf item 2B). Consecutive
 * records repeat it almost always (light colours identical in ~100% of consecutive pairs, light +
 * lookat coefficients in 29-54%), so the record carries an index and the pool keeps one entry per
 * CHANGE. Entry 0 is the all-zero set: a zero-initialised record (the S4 depth-clear op) names it,
 * so that op replays `set_lights(0)`/`set_lookat(0)` exactly as when the block was inline. The pool
 * is frame-scoped like the staging list and rewinds with it (PD failure-catalogue #7, the same rule
 * as s_dynpool).
 * ★ THE INVARIANT: an entry a live record names is never rewritten. Interning only ever APPENDS at
 * `s_lightn` (a match reuses the last entry, it does not overwrite it), and the rewind never truncates
 * below the highest index a kept record names — so a read through a record yields the same bytes for
 * the whole frame, which is what makes the STAGEHASH oracle read by value the way the old embedded
 * block did. A record's index is NOT monotonic along the list: the S4 depth-clear op is a zeroed
 * record and names entry 0 in the middle of a run of high indices, and after a mid-frame rewind the
 * next intern appends where the truncation left the pool, so a later record can name a LOWER entry
 * than an earlier one. The rewind therefore scans every kept record, not just the last. */
typedef struct {
    int      lit_n, la_en;
    float    lit_coeff[TUROK_NATIVE_MAX_LIGHTS][3];
    uint8_t  lit_col[TUROK_NATIVE_MAX_LIGHTS][3];
    float    la_coeff[2][3];
} TGfxLightSet;
#define TGFX_LIGHT_NONE     0xFFFFFFFFu  /* a culled record carries no lights: replay never reads it */
#define TGFX_LIGHT_POOL_MAX 65535        /* one entry per staged draw (TGFX_NATIVE_MAX_DRAWS) + entry 0 */

static TGfxLightSet *s_lightpool;
static int           s_lightn, s_lightcap;
static const TGfxLightSet s_light_zero;   /* all-zero set: the DEFINED read for a record naming no live entry */

/* Every read of a record's light block goes through here, so a record that names a truncated or
 * absent entry reads zeros instead of whatever the realloc'd pool happens to hold there. With the
 * rewind's high-water rule it cannot happen; it stays total so that it never can. */
static const TGfxLightSet *turok_native_record_lights(const TGfxNativeDraw *d)
{
    return (d->lit_i < (uint32_t) s_lightn) ? &s_lightpool[d->lit_i] : &s_light_zero;
}

/* Room for one more entry, and entry 0 in place before any record can name it. Every staging entry
 * point calls this next to native_draws_ensure, so a stage either gets both or fails both. */
static int turok_native_light_room(void)
{
    int nc;
    TGfxLightSet *np;
    if (!s_lightpool) {
        np = (TGfxLightSet *) malloc(2 * sizeof *np);
        if (!np) return 0;
        memset(np, 0, 2 * sizeof *np);
        s_lightpool = np; s_lightcap = 2; s_lightn = 1;
        return 1;
    }
    if (s_lightn + 1 <= s_lightcap) return 1;
    if (s_lightcap >= TGFX_LIGHT_POOL_MAX) return 0;
    nc = s_lightcap * 2;
    if (nc < s_lightn + 1) nc = s_lightn + 1;
    if (nc > TGFX_LIGHT_POOL_MAX) nc = TGFX_LIGHT_POOL_MAX;
    np = (TGfxLightSet *) realloc(s_lightpool, (size_t) nc * sizeof *np);
    if (!np) return 0;
    s_lightpool = np; s_lightcap = nc;
    return 1;
}

/* Intern the published light set: reuse the last entry when nothing changed (the common case),
 * otherwise append. Requires turok_native_light_room() to have succeeded for this record. */
static void turok_native_light_intern(TGfxNativeDraw *d)
{
    TGfxLightSet *e = &s_lightpool[s_lightn - 1];
    if (e->lit_n != s_nat_pub_n || e->la_en != s_nat_pub_lookat_enabled ||
        memcmp(e->lit_coeff, s_nat_pub_coeff, sizeof e->lit_coeff) ||
        memcmp(e->lit_col,   s_nat_pub_col,   sizeof e->lit_col) ||
        memcmp(e->la_coeff,  s_nat_pub_lookat, sizeof e->la_coeff)) {
        e = &s_lightpool[s_lightn++];
        e->lit_n = s_nat_pub_n;
        e->la_en = s_nat_pub_lookat_enabled;
        memcpy(e->lit_coeff, s_nat_pub_coeff, sizeof e->lit_coeff);
        memcpy(e->lit_col,   s_nat_pub_col,   sizeof e->lit_col);
        memcpy(e->la_coeff,  s_nat_pub_lookat, sizeof e->la_coeff);
    }
    d->lit_i = (uint32_t) (s_lightn - 1);
}

/* Publish (advancing the coefficient cache exactly as the marker would) and intern what was
 * published, so replay draws with THIS draw's lights. Skipping it would drift the cache timing. */
static void turok_native_capture_lights(TGfxNativeDraw *d)
{
    turok_native_publish_lights();
    turok_native_light_intern(d);
}

static void turok_native_capture_state(TGfxNativeDraw *d, const TGfxDrawState *st)
{
    turok_native_fill_state(d, st);
    turok_native_capture_lights(d);
}

/* The staging list is not only draws: the mid-frame depth reset (`CEngineApp__ClearZBuffer`) has
 * to happen at its own position in the stream, so it rides the same marker/replay transport as
 * one more staged OP rather than a second mechanism (vault
 * 30-architecture/patterns/the-command-stream-is-the-ordering-authority.md — the DL position IS the
 * ordering, so anything that must happen "between the world and the weapon" must be a stream
 * entry, not a call from the build phase). */
#define TGFX_STAGE_DRAW        0
#define TGFX_STAGE_DEPTH_CLEAR 1
#define TGFX_STAGE_CULLED      2   /* a mesh draw outside the view volume (stage_impl): never drawn */

#define TGFX_NATIVE_MAX_DRAWS 65534   /* index+1 must fit the 16-bit tag payload (hard sanity ceiling) */
/* The staging table grows geometrically from 512 records instead of reserving the
 * ceiling statically: 65534 x 312B was 19.50 MiB of BSS reserved before the heap
 * split, on every boot, for a high-water real frames never approach (temple
 * cinematic ~600 draws). Records are addressed by index everywhere (staging,
 * replay watermark, replay), never by held pointer across a stage call, so a
 * realloc move is safe: growth copies the records and every later access
 * re-indexes. Forsaken applied the same worst-case-static-storage removal to
 * its per-level texture groups/model headers. */
static TGfxNativeDraw *s_native_draws;
static int             s_native_cap;
static uint32_t        s_native_count;
/* A frame that will not be presented has no use for its draws, and nothing rewinds them: a run that
 * skipped to a late frame filled the list to its ceiling and then replayed all of it. The frame loop
 * switches staging off for such frames (T2_DRAW_FROM on the PC, capture_only on the 3DS). */
static int s_stage_off;
void tgfx_native_stage_enable(int on) { s_stage_off = !on; }

static int native_draws_ensure(int need) {
    int nc;
    TGfxNativeDraw *nd;
    if (s_stage_off) return 0;
    if (need <= s_native_cap) return 1;
    if (need > TGFX_NATIVE_MAX_DRAWS) return 0;
    nc = s_native_cap ? s_native_cap : 512;
    while (nc < need) nc *= 2;
    if (nc > TGFX_NATIVE_MAX_DRAWS) nc = TGFX_NATIVE_MAX_DRAWS;
    nd = (TGfxNativeDraw *) realloc(s_native_draws, (size_t) nc * sizeof(TGfxNativeDraw));
    if (!nd) return 0;
    s_native_draws = nd; s_native_cap = nc;
    return 1;
}
static uint32_t       s_replay_watermark;   /* DL=0 finale: draws already replayed this frame */

/* Vertex pool for the dynamic staged draws. Owned by the staging list, so it rewinds with it
 * (end-of-frame, after both stereo eyes replay — the same PD failure-catalogue #7 rule). */
static TGfxVtxDyn   *s_dynpool; static int s_dynn, s_dyncap;

/* Rewind the staging list AFTER the frame has been submitted/replayed — NOT at start-of-frame.
 * PD failure-catalogue #7 / pdgfx.h:630-638: the game stages the list BEFORE the interpreter
 * runs, and on the C3D stereo path the interpreter replays every staged draw once per eye
 * inside end_frame. Rewinding at start-of-frame would drop slots the second eye (or the GPU
 * work behind a SYNCDRAW fence) still references. Callers invoke this from turokGfxEndFrame
 * immediately after gfx_end_frame(). */
/* ================= S4: frame clear intent + executor contract =================
 * Storage + policy only; the GPU half is per-backend (`tgfx_frame_clear_apply`). Everything is
 * inert while `tgfx_frame_owned()` is 0, i.e. while Fast3D still executes the clear fill rects. */
/* TUROK_GBI_DL is pinned 0 by every build (tools/build_port.sh, Makefile.3ds);
 * this TU takes no force-include, so it relies on the explicit define. There is
 * no fallback: the =1 interpreter the old default protected no longer exists. */

static TGfxFrameClear s_fc;
static int            s_fc_valid = 0;

/* The native path owns the frame clear exactly when the build compiled the interpreter's fill rects
 * out (TUROK_GBI_DL=0), so ownership and the emit are one fact. */
int tgfx_frame_owned(void)
{
    return TUROK_GBI_DL ? 0 : 1;
}

void tgfx_set_frame_clear(const TGfxFrameClear *c)
{
    if (!c) { s_fc_valid = 0; return; }
    s_fc = *c;
    s_fc_valid = 1;
}

int tgfx_frame_clear_read(TGfxFrameClear *out)
{
    if (!s_fc_valid) return 0;
    if (out) *out = s_fc;
    return 1;
}

/* The band decomposition (ONE implementation shared by both backends).
 *  in:  fog band [lb_top, lb_bottom) in 320x240 display space, fill5551 = the fog colour.
 *  out: 0 bands when the band is empty (nothing visible to fill — the caller must still clear
 *       depth), 1 band = fog everywhere, 3 bands = black above, fog inside, black below.
 * Bands are non-overlapping and gap-free by construction; the self-test proves it. */
int tgfx_frame_clear_bands(const TGfxFrameClear *c, TGfxClearBand *out, int max)
{
    int n = 0, top, bot;
    if (!c || max < 1) return 0;
    top = c->lb_top;
    bot = c->lb_bottom;
    if (top < 0) top = 0;
    if (bot > TGFX_SCREEN_HT) bot = TGFX_SCREEN_HT;
    if (bot <= top) return 0;
    if (top == 0 && bot == TGFX_SCREEN_HT) {
        out[n].x0 = 0; out[n].y0 = 0; out[n].x1 = TGFX_SCREEN_WD; out[n].y1 = TGFX_SCREEN_HT;
        out[n].fill5551 = c->fill5551; n++;
        return n;
    }
    if (top > 0) {           /* the game fills the letterbox with opaque black (GPACK_RGBA5551(0,0,0,0)) */
        if (n >= max) return n;
        out[n].x0 = 0; out[n].y0 = 0; out[n].x1 = TGFX_SCREEN_WD; out[n].y1 = top;
        out[n].fill5551 = 0x00000000u; n++;
    }
    if (n >= max) return n;
    out[n].x0 = 0; out[n].y0 = top; out[n].x1 = TGFX_SCREEN_WD; out[n].y1 = bot;
    out[n].fill5551 = c->fill5551; n++;
    if (bot < TGFX_SCREEN_HT) {
        if (n >= max) return n;
        out[n].x0 = 0; out[n].y0 = bot; out[n].x1 = TGFX_SCREEN_WD; out[n].y1 = TGFX_SCREEN_HT;
        out[n].fill5551 = 0x00000000u; n++;
    }
    return n;
}

/* Falsifiable without a GPU, a capture or a device ("a probe that cannot fail is not evidence",
 * 30-architecture/patterns/a-probe-that-cannot-fail-is-not-evidence.md): the band list must
 * cover every row exactly once, in top-to-bottom order, with the fog colour on the visible band.
 * TUROK_SELFTEST=frame */
int tgfx_frameclear_selftest(void)
{
    static const struct { int top, bot, depth; int want_n; } cases[] = {
        {    0, 240, 1, 1 },   /* plain full screen                        */
        {   48, 192, 0, 3 },   /* cinematic letterbox (camera.c band)      */
        {    0, 192, 1, 2 },   /* partial (only the bottom bar): fog + black */
        {    0,   0, 1, 0 },   /* degenerate band -> nothing to fill       */
        {  240, 240, 1, 0 },   /* inverted/degenerate                      */
    };
    int fails = 0, i;
    const uint32_t fog = 0x6b9f0501u;   /* arbitrary non-zero, non-black fog colour */
    for (i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        TGfxFrameClear c; TGfxClearBand b[4]; int n, j, row = 0;
        c.fill5551 = fog; c.depth = cases[i].depth;
        c.lb_top = cases[i].top; c.lb_bottom = cases[i].bot;
        n = tgfx_frame_clear_bands(&c, b, 4);
        if (n != cases[i].want_n) {
            fprintf(stderr, "[frametest] case %d: %d bands, want %d\n", i, n, cases[i].want_n);
            fails++; continue;
        }
        /* coverage: contiguous, ordered, in screen space, fog colour where visible */
        for (j = 0; j < n; j++) {
            if (b[j].y0 != row) { fprintf(stderr, "[frametest] case %d band %d: gap at row %d (y0=%d)\n", i, j, row, b[j].y0); fails++; }
            if (b[j].y1 <= b[j].y0) { fprintf(stderr, "[frametest] case %d band %d: empty\n", i, j); fails++; }
            if (b[j].x0 != 0 || b[j].x1 != TGFX_SCREEN_WD) { fprintf(stderr, "[frametest] case %d band %d: not full width\n", i, j); fails++; }
            if (b[j].y1 > TGFX_SCREEN_HT) { fprintf(stderr, "[frametest] case %d band %d: past the screen\n", i, j); fails++; }
            row = b[j].y1;
        }
        /* total coverage must reach the bottom of the screen (the letterbox is black, not a gap) */
        if (n && row != TGFX_SCREEN_HT) {
            fprintf(stderr, "[frametest] case %d: covers to %d, want %d\n", i, row, TGFX_SCREEN_HT);
            fails++;
        }
        /* the fog band (the widest one) must carry the fog colour; the rest black */
        for (j = 0; j < n; j++) {
            int is_fog = (b[j].y0 == c.lb_top && b[j].y1 == c.lb_bottom);
            uint32_t want = is_fog ? fog : 0u;
            if (b[j].fill5551 != want) {
                fprintf(stderr, "[frametest] case %d band %d: fill %08x want %08x\n", i, j,
                        (unsigned)b[j].fill5551, (unsigned)want);
                fails++;
            }
        }
    }
    fprintf(stderr, "[frametest] %d cases, %d failures: %s\n", (int)(sizeof cases / sizeof cases[0]),
            fails, fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}

#if !defined(PLATFORM_3DS)
/* ---- Todo 12 self-test (TUROK_SELFTEST=dcr): the depth-clear rect mapping ----
 * Falsifiable without a GPU, a capture or a device. The executor maps its record rect through the
 * SAME oracle-matched helper the scissor and the viewport use (`turok_gfx_scissor_rect`,
 * tgfx_frame.c — measured against the libultraship AdjustVIewportOrScissor: trunc toward zero,
 * not ceil) with the G_CYC_FILL +1 px lr expansion (c6ecfdb4 interpreter.cpp:2901-2931:
 * expanded_lrx/lry = lrx/lry + 4 U10.2 = +1 px). Expected boxes are hand-computed at game space
 * 480x360 (the runtime resolution, gResolution=1) -> target 640x480 (rx = ry = 4/3):
 * y_gl = trunc((360 - (y1+1)) * 4/3) is NEGATIVE for a rect that touches the bottom edge — the
 * baseline clamps nothing and the GL scissor clips itself, so the test asserts the negative value,
 * not a clamped one. The full-target predicate is the executor's own
 * (tgfx_depth_clear_full_target), so the test cannot drift from the code it tests. The last block
 * is the Defect-0 regression: two clears staged with different rects must each carry THEIR OWN
 * rect in the record (a single live slot would give both the second rect). */
extern void turok_gfx_scissor_rect(int ulx, int uly, int lrx, int lry, int out[4]); /* tgfx_frame.c:146 */
int tgfx_depthclear_selftest(void)
{
    static const struct { int x0, y0, x1, y1; int box[4]; } box_cases[] = {
        /* game rect (x0,y0,x1,y1) -> turok_gfx_scissor_rect(x0,y0,x1+1,y1+1) at 480x360->640x480 */
        {   0,   0, 240, 360, {   0,  -1, 321, 481 } },  /* 2P left half                       */
        { 240,   0, 480, 360, { 320,  -1, 321, 481 } },  /* 2P right half                      */
        {   0, 180, 480, 360, {   0,  -1, 641, 241 } },  /* bottom half; y_gl=-1, NOT clamped  */
        { 120,  90, 360, 360, { 160,  -1, 321, 361 } },  /* weapon-style box; trunc rule       */
        {   0,   0, 479, 358, {   0,   1, 640, 478 } },  /* bounds: one row short of full      */
        {  10,  10,  10,  10, {  13, 465,   1,   1 } },  /* zero area: +1 expansion -> 1 px;
                                                            the game's x1>x0 guard never stages it */
        {  10,  10,   9,   9, {  13, 466,   0,   0 } },  /* inverted: w/h <= 0 -> executor
                                                            early return (exact C3 reject)     */
    };
    static const struct { int x0, y0, x1, y1; int want; } full_cases[] = {
        {   0,   0, 480, 360, 1 },  /* main camera / mode screens / weapon (all 35 scope boxes
                                       are (0,0,1,1) -> full viewport in single-player)        */
        {   0,   0, 479, 359, 1 },  /* >= sw-1 && >= sh-1 (the U10.2 test in px)              */
        {  -5,  -5, 485, 365, 1 },  /* overspill still covers the target                      */
        {   0,   0,   0,   0, 1 },  /* the zero default record means the whole target         */
        {   0,   0, 480, 358, 0 },  /* one row short of full-target                           */
        { 240,   0, 480, 360, 0 },  /* split-screen right half: x0 > 0                        */
        {   0,   0, 240, 360, 0 },  /* split-screen left half                                 */
    };
    struct GfxDimensions saved_dims;
    int32_t saved_w, saved_h;
    uint32_t staged_before = s_native_count;
    int fails = 0, i, j;

    /* Drive the mapping at a known geometry: game space 480x360 -> target 640x480. The self-test
     * runs before gfx_init (t2native_app.c), so everything it pins is restored on the way out. */
    saved_dims = gfx_current_dimensions; saved_w = gScreenWidth; saved_h = gScreenHeight;
    gfx_current_dimensions.width = 640; gfx_current_dimensions.height = 480;
    gScreenWidth = 480; gScreenHeight = 360;

    for (i = 0; i < (int)(sizeof box_cases / sizeof box_cases[0]); i++) {
        int box[4];
        turok_gfx_scissor_rect(box_cases[i].x0, box_cases[i].y0,
                               box_cases[i].x1 + 1, box_cases[i].y1 + 1, box);
        for (j = 0; j < 4; j++) {
            if (box[j] != box_cases[i].box[j]) {
                fprintf(stderr, "[drctest] case %d box[%d] = %d, want %d (rect %d,%d,%d,%d)\n",
                        i, j, box[j], box_cases[i].box[j], box_cases[i].x0, box_cases[i].y0,
                        box_cases[i].x1, box_cases[i].y1);
                fails++;
            }
        }
    }
    for (i = 0; i < (int)(sizeof full_cases / sizeof full_cases[0]); i++) {
        int got = tgfx_depth_clear_full_target(full_cases[i].x0, full_cases[i].y0,
                                               full_cases[i].x1, full_cases[i].y1);
        if (got != full_cases[i].want) {
            fprintf(stderr, "[drctest] full-target(%d,%d,%d,%d) = %d, want %d\n",
                    full_cases[i].x0, full_cases[i].y0, full_cases[i].x1, full_cases[i].y1,
                    got, full_cases[i].want);
            fails++;
        }
    }
    {
        /* The Defect-0 regression (no GPU): stage two clears with DIFFERENT rects in one frame and
         * read the records back — each must carry its own rect. Rewound afterwards: the self-test
         * leaves the staging list exactly as it found it. */
        uint32_t a, b;
        tgfx_clear_depth_rect(0, 0, 0, 0);
        a = tgfx_native_stage_depth_clear();
        tgfx_clear_depth_rect(0, 0, 480, 360);
        b = tgfx_native_stage_depth_clear();
        if (a == 0 || b == 0) { fprintf(stderr, "[drctest] staging failed\n"); fails++; }
        else {
            static const int want_a[4] = { 0, 0, 0, 0 };
            static const int want_b[4] = { 0, 0, 480, 360 };
            for (j = 0; j < 4; j++) {
                if (s_native_draws[a - 1].dcr[j] != want_a[j] ||
                    s_native_draws[b - 1].dcr[j] != want_b[j]) {
                    fprintf(stderr, "[drctest] record rects {%d,%d,%d,%d}/{%d,%d,%d,%d} at %d, "
                                    "want {0,0,0,0}/{0,0,480,360}\n",
                            s_native_draws[a-1].dcr[0], s_native_draws[a-1].dcr[1],
                            s_native_draws[a-1].dcr[2], s_native_draws[a-1].dcr[3],
                            s_native_draws[b-1].dcr[0], s_native_draws[b-1].dcr[1],
                            s_native_draws[b-1].dcr[2], s_native_draws[b-1].dcr[3], j);
                    fails++; break;
                }
            }
        }
        s_native_count = staged_before;
    }

    gfx_current_dimensions = saved_dims; gScreenWidth = saved_w; gScreenHeight = saved_h;
    fprintf(stderr, "[drctest] %d cases, %d failures: %s\n",
            (int)(sizeof box_cases / sizeof box_cases[0]) +
            (int)(sizeof full_cases / sizeof full_cases[0]) + 1,
            fails, fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}

/* Todo 16 self-test (TUROK_SELFTEST=vp): the per-record viewport/scissor capture and the
 * effective-clip classification, PURE (no GL) exactly like the dcr block — stack TGfxNativeDraw
 * values call the file-local native_effective_clip directly, plus a record round-trip through the
 * staging API. Pinned geometry: game 480x360 -> target 640x480 (same pin as the dcr self-test).
 * RESTORE POLICY (R3-D3/R4-D2): the pure cases touch no pool. The staging cases PRE-RESERVE the
 * staging table and both pools so no realloc fires during the test, then restore the LOGICAL
 * counts and leave the pool pointers at their (still-valid, possibly grown) post-test values —
 * never a stale pointer. LIGHT-POOL INVARIANT: a non-NULL pool MUST have s_lightn >= 1
 * (turok_native_light_room reserves entry 0 and sets s_lightn=1; turok_native_light_intern
 * indexes s_lightpool[s_lightn-1]), so a pool the test created over a NULL saved pool is freed
 * and NULL/0/0 restored; a pre-existing pool keeps its saved count (>=1). s_dynn and
 * s_native_count have no min-1 invariant and restore directly. s_vp/s_sc are saved via the
 * getters and restored via the setters (BOTH full arrays, not merely zeroed), as are
 * gfx_current_dimensions and gScreenWidth/gScreenHeight. */
int tgfx_vp_selftest(void)
{
    struct GfxDimensions saved_dims;
    int32_t saved_w, saved_h;
    int saved_vp[4], saved_sc[4];
    uint32_t staged_before = s_native_count;
    int dynn_before = s_dynn;
    int lightn_before = s_lightn;
    int lightpool_was_null = (s_lightpool == NULL);
    const int TW = 640, TH = 480;
    int fails = 0, cases = 0, i, j;

    saved_dims = gfx_current_dimensions; saved_w = gScreenWidth; saved_h = gScreenHeight;
    gfx_current_dimensions.width = (uint32_t) TW; gfx_current_dimensions.height = (uint32_t) TH;
    gScreenWidth = 480; gScreenHeight = 360;
    tgfx_get_viewport(saved_vp);
    tgfx_get_scissor(saved_sc);

    /* ---- staging round-trip cases: pre-reserve so no realloc fires during the test ---- */
    native_draws_ensure((int) s_native_count + 8);
    if (!s_lightpool) turok_native_light_room();          /* creates the pool with entry 0 */
    if (s_lightpool && s_lightn + 8 > s_lightcap) {
        TGfxLightSet *np = (TGfxLightSet *) realloc(s_lightpool, (size_t)(s_lightn + 8) * sizeof *np);
        if (np) {
            memset(&np[s_lightcap], 0, (size_t)(s_lightn + 8 - s_lightcap) * sizeof *np);
            s_lightpool = np; s_lightcap = s_lightn + 8;
        }
    }
    if (s_dynn + 8 * 3 > s_dyncap) {
        const int need = s_dynn + 8 * 3;
        TGfxVtxDyn *nd = (TGfxVtxDyn *) realloc(s_dynpool, (size_t) need * sizeof *nd);
        if (nd) { s_dynpool = nd; s_dyncap = need; }
    }

    {
        /* Case 1 (the dcr "Defect-0" template): stage two 3D draws with DIFFERENT
         * tgfx_set_viewport/scissor between them and read the records back — each must carry its
         * OWN rect, not the last rect of the frame. */
        TGfxVtxDyn v[3];
        TGfxMaterial mat;
        TGfxDrawState st;
        static const int want_a[4] = {   0, 240, 640, 240 };
        static const int want_b[4] = {   0,   0, 640, 240 };
        uint32_t a, b;
        for (i = 0; i < 3; i++) {
            v[i].x = (float) i; v[i].y = 1.0f; v[i].z = 0.0f;
            v[i].u = 0.0f; v[i].v = 0.0f;
            v[i].rgba[0] = 255; v[i].rgba[1] = 0; v[i].rgba[2] = 0; v[i].rgba[3] = 255;
        }
        memset(&mat, 0, sizeof mat);
        mat.key.combine = (uint16_t) TGFX_CC_PRIMITIVE;
        mat.key.render  = (uint16_t) TGFX_RM_FOG_SHADE_A_OPA_SURF_AA;
        mat.prim[3] = 255;
        memset(&st, 0, sizeof st);
        st.fog[3] = 255; st.asc = 1.0f; st.arat = 1.0f;
        tgfx_set_viewport(want_a[0], want_a[1], want_a[2], want_a[3]);
        tgfx_set_scissor (want_a[0], want_a[1], want_a[2], want_a[3]);
        a = tgfx_native_stage_dyn_state(v, 3, &mat, TGFX_PRIM_TRIS, &st);
        tgfx_set_viewport(want_b[0], want_b[1], want_b[2], want_b[3]);
        tgfx_set_scissor (want_b[0], want_b[1], want_b[2], want_b[3]);
        b = tgfx_native_stage_dyn_state(v, 3, &mat, TGFX_PRIM_TRIS, &st);
        cases++;
        if (a == 0 || b == 0) { fprintf(stderr, "[vptest] case1 staging failed\n"); fails++; }
        else {
            for (j = 0; j < 4; j++) {
                if (s_native_draws[a - 1].vp[j] != want_a[j] || s_native_draws[a - 1].sc[j] != want_a[j] ||
                    s_native_draws[b - 1].vp[j] != want_b[j] || s_native_draws[b - 1].sc[j] != want_b[j]) {
                    fprintf(stderr, "[vptest] case1 records vp={%d,%d,%d,%d}/{%d,%d,%d,%d} at %d, "
                                    "want {0,240,640,240}/{0,0,640,240}\n",
                            s_native_draws[a-1].vp[0], s_native_draws[a-1].vp[1],
                            s_native_draws[a-1].vp[2], s_native_draws[a-1].vp[3],
                            s_native_draws[b-1].vp[0], s_native_draws[b-1].vp[1],
                            s_native_draws[b-1].vp[2], s_native_draws[b-1].vp[3], j);
                    fails++; break;
                }
            }
        }

        /* Case 2: both 2P layouts (Settings.unk1B 0 = horizontal top/bottom, 1 = vertical
         * left/right) round-trip through stage -> record. */
        {
            static const int layouts[2][2][4] = {
                { {   0, 240, 640, 240 }, {   0,   0, 640, 240 } },   /* horizontal split */
                { {   0,   0, 320, 480 }, { 320,   0, 320, 480 } }    /* vertical split   */
            };
            int lay;
            for (lay = 0; lay < 2; lay++) {
                uint32_t r1, r2;
                const int *ra = layouts[lay][0], *rb = layouts[lay][1];
                tgfx_set_viewport(ra[0], ra[1], ra[2], ra[3]);
                tgfx_set_scissor (ra[0], ra[1], ra[2], ra[3]);
                r1 = tgfx_native_stage_dyn_state(v, 3, &mat, TGFX_PRIM_TRIS, &st);
                tgfx_set_viewport(rb[0], rb[1], rb[2], rb[3]);
                tgfx_set_scissor (rb[0], rb[1], rb[2], rb[3]);
                r2 = tgfx_native_stage_dyn_state(v, 3, &mat, TGFX_PRIM_TRIS, &st);
                cases++;
                if (r1 == 0 || r2 == 0) { fprintf(stderr, "[vptest] case2 staging failed (layout %d)\n", lay); fails++; continue; }
                for (j = 0; j < 4; j++) {
                    if (s_native_draws[r1-1].vp[j] != ra[j] || s_native_draws[r1-1].sc[j] != ra[j] ||
                        s_native_draws[r2-1].vp[j] != rb[j] || s_native_draws[r2-1].sc[j] != rb[j]) {
                        fprintf(stderr, "[vptest] case2 layout %d rect mismatch at %d: rec1 vp={%d,%d,%d,%d} "
                                        "rec2 vp={%d,%d,%d,%d}\n", lay, j,
                                s_native_draws[r1-1].vp[0], s_native_draws[r1-1].vp[1],
                                s_native_draws[r1-1].vp[2], s_native_draws[r1-1].vp[3],
                                s_native_draws[r2-1].vp[0], s_native_draws[r2-1].vp[1],
                                s_native_draws[r2-1].vp[2], s_native_draws[r2-1].vp[3]);
                        fails++; break;
                    }
                }
            }
        }
    }

    {
        /* Cases 3-5: the pure classification through native_effective_clip (stack records, no pool). */
        TGfxNativeDraw rd;
        int vp[4], sc[4];

        /* Case 3: a QUADS_NDC (screen-space) record under a SUB-RECT camera viewport ->
         * effective vp == FULL TARGET and effective sc == the record scissor (scissor-only,
         * render-api.md §5.2 (a)); a TRIS (and LINES, the automap) record -> effective vp ==
         * the record vp (§5.2 (b)). */
        memset(&rd, 0, sizeof rd);
        rd.prim = TGFX_PRIM_QUADS_NDC;
        rd.vp[0] = 320; rd.vp[1] = 0; rd.vp[2] = 320; rd.vp[3] = 480;   /* a view's sub-rect */
        rd.sc[0] =   0; rd.sc[1] = 240; rd.sc[2] = 640; rd.sc[3] = 240; /* view A's scissor  */
        native_effective_clip(&rd, TW, TH, vp, sc);
        cases++;
        if (vp[0] != 0 || vp[1] != 0 || vp[2] != TW || vp[3] != TH ||
            sc[0] != rd.sc[0] || sc[1] != rd.sc[1] || sc[2] != rd.sc[2] || sc[3] != rd.sc[3]) {
            fprintf(stderr, "[vptest] case3 NDC effective vp={%d,%d,%d,%d} sc={%d,%d,%d,%d}, "
                            "want {0,0,%d,%d}/{0,240,640,240}\n",
                    vp[0], vp[1], vp[2], vp[3], sc[0], sc[1], sc[2], sc[3], TW, TH);
            fails++;
        }
        {
            static const int prims3d[3] = { TGFX_PRIM_TRIS, TGFX_PRIM_STRIP, TGFX_PRIM_LINES };
            int k;
            for (k = 0; k < 3; k++) {
                rd.prim = prims3d[k];
                native_effective_clip(&rd, TW, TH, vp, sc);
                cases++;
                if (vp[0] != rd.vp[0] || vp[1] != rd.vp[1] || vp[2] != rd.vp[2] || vp[3] != rd.vp[3] ||
                    sc[2] != rd.sc[2]) {
                    fprintf(stderr, "[vptest] case3 prim %d effective vp={%d,%d,%d,%d}, want the record "
                                    "vp {320,0,320,480}\n", prims3d[k], vp[0], vp[1], vp[2], vp[3]);
                    fails++;
                }
            }
        }

        /* Case 4: zero/degenerate viewport (R3-D4) -> full-target fallback, NOT a skipped
         * viewport (vault invisible-3d-trap-zero-viewport). */
        {
            static const int bad[2][4] = { { 100, 50, 0, 0 }, { 100, 50, -320, -240 } };
            int k;
            for (k = 0; k < 2; k++) {
                rd.prim = TGFX_PRIM_TRIS;
                rd.vp[0] = bad[k][0]; rd.vp[1] = bad[k][1]; rd.vp[2] = bad[k][2]; rd.vp[3] = bad[k][3];
                native_effective_clip(&rd, TW, TH, vp, sc);
                cases++;
                if (vp[0] != 0 || vp[1] != 0 || vp[2] != TW || vp[3] != TH) {
                    fprintf(stderr, "[vptest] case4 zero-vp fallback {%d,%d,%d,%d} -> vp={%d,%d,%d,%d}, "
                                    "want {0,0,%d,%d}\n", bad[k][0], bad[k][1], bad[k][2], bad[k][3],
                            vp[0], vp[1], vp[2], vp[3], TW, TH);
                    fails++;
                }
            }
        }

        /* Case 5: transition zero-rect — a degenerate/inverted scissor (w<=0||h<=0) passes
         * through as-is, so the executor's clip-all test fires (NOT a stale carryover). No
         * screen-space exemption: a degenerate scissor clips a QUADS_NDC record too (§4.2). */
        {
            static const int bad[2][4] = { { 13, 466, 0, 0 }, { 10, 10, -5, -5 } };
            int k;
            for (k = 0; k < 2; k++) {
                int pr;
                for (pr = 0; pr < 2; pr++) {   /* 3D and screen-space both clip-all on a dead scissor */
                    rd.prim = pr ? TGFX_PRIM_QUADS_NDC : TGFX_PRIM_TRIS;
                    rd.vp[0] = 0; rd.vp[1] = 0; rd.vp[2] = TW; rd.vp[3] = TH;
                    rd.sc[0] = bad[k][0]; rd.sc[1] = bad[k][1]; rd.sc[2] = bad[k][2]; rd.sc[3] = bad[k][3];
                    native_effective_clip(&rd, TW, TH, vp, sc);
                    cases++;
                    if (sc[0] != bad[k][0] || sc[1] != bad[k][1] || sc[2] != bad[k][2] || sc[3] != bad[k][3] ||
                        (sc[2] > 0 && sc[3] > 0)) {
                        fprintf(stderr, "[vptest] case5 prim=%d scissor {%d,%d,%d,%d} -> {%d,%d,%d,%d}, "
                                        "want the record rect with a clip-all extent\n",
                                rd.prim, bad[k][0], bad[k][1], bad[k][2], bad[k][3],
                                sc[0], sc[1], sc[2], sc[3]);
                        fails++;
                    }
                }
            }
        }
    }

    /* ---- case 6 (deepseek cond. 1): the control-arm gate. The -1 sentinel (env unparsed: a
     * direct tgfx_native_replay before the first replay_all, or PLATFORM_3DS where the parse
     * block is compiled out) and a parsed 0 must NEVER take the snapshot branch — s_vpscg_snap
     * is zeroed then and a zero snapshot would clip every draw. Only parsed-1 WITH a snapshot. ---- */
    {
        const int sv = s_vpscg, sh = s_vpscg_have;
        const int gate[4][3] = { {-1, 0, 0}, {0, 1, 0}, {1, 0, 0}, {1, 1, 1} };
        for (i = 0; i < 4; i++) {
            s_vpscg = gate[i][0]; s_vpscg_have = gate[i][1];
            cases++;
            if (vpscg_control_active() != gate[i][2]) {
                fprintf(stderr, "[vptest] case6 gate(s_vpscg=%d,have=%d)=%d, want %d — zero-snapshot "
                                "path must be unreachable without a parsed-1 + snapshot\n",
                        gate[i][0], gate[i][1], vpscg_control_active(), gate[i][2]);
                fails++;
            }
        }
        s_vpscg = sv; s_vpscg_have = sh;
    }

    /* ---- restore: logical counts + pool pointers stay post-test (never a stale pointer) ---- */
    s_native_count = staged_before;
    s_dynn = dynn_before;
    if (lightpool_was_null) {
        /* The test created the pool over a NULL saved pool: free it and restore NULL/0/0. */
        free(s_lightpool);
        s_lightpool = NULL; s_lightcap = 0; s_lightn = 0;
    } else {
        /* A pre-existing pool keeps its saved count (>= 1 by the invariant). */
        s_lightn = lightn_before > 0 ? lightn_before : 1;
    }
    {
        const int inv = ((s_lightpool == NULL) == (s_lightn == 0)) &&
                        (s_lightn >= 1 || s_lightpool == NULL);
        fprintf(stderr, "[vptest] restore-invariant %s\n", inv ? "PASS" : "FAIL");
        if (!inv) fails++;
    }
    tgfx_set_viewport(saved_vp[0], saved_vp[1], saved_vp[2], saved_vp[3]);
    tgfx_set_scissor (saved_sc[0], saved_sc[1], saved_sc[2], saved_sc[3]);
    gfx_current_dimensions = saved_dims; gScreenWidth = saved_w; gScreenHeight = saved_h;
    fprintf(stderr, "[vptest] %d cases, %d failures: %s\n", cases, fails, fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
#endif /* !PLATFORM_3DS */


static unsigned s_frame_no;
#if !defined(PLATFORM_3DS)
/* TUROK_MEMW=N: every N frames, the residency totals, the owner ledger and the malloc heap. */
static void resid_memw_host(void)
{
    static int every = -1;
    TGfxResStats rs;
    if (every < 0) { const char *e = turokEnv(TENV_MEMW); every = e ? atoi(e) : 0; }
    if (every <= 0 || (s_frame_no % (unsigned) every) != 0) return;
    tgfx_resid_stats(&rs);
    fprintf(stderr, "[memw] f=%u lvl=%u liveTex=%d texKB=%u texEvKB=%u liveMesh=%d meshKB=%u meshMainKB=%u "
            "ledger=%d/%d residKB=%u mallocKB=%u\n",
            s_frame_no, rs.levels, rs.live[TGFX_RK_TEX], (unsigned) (tgfx_resid_total(TGFX_RK_TEX, TGFX_HEAP_GPU) >> 10),
            (unsigned) (rs.bytes[TGFX_RK_TEX][TGFX_RC_EVICTABLE][TGFX_HEAP_GPU] >> 10),
            rs.live[TGFX_RK_MESH], (unsigned) (tgfx_resid_total(TGFX_RK_MESH, TGFX_HEAP_GPU) >> 10),
            (unsigned) (tgfx_resid_total(TGFX_RK_MESH, TGFX_HEAP_MAIN) >> 10),
            s_nown - s_ndead, s_capown, (unsigned) (rs.table_bytes >> 10), (unsigned) (mallinfo2().uordblks >> 10));
}
#endif

/* ★ Frame ordinal for the PIXEL-WATCH probe (port/src/tgfx_gl.c pixwatch_draw). This is the
 * only place in the HAL that is guaranteed to run exactly once per replayed frame, so it is
 * where the frame number comes from: s_frame_no counts replays-completed frames and
 * is monotonic from 0. A probe that wants "the draw that painted pixel p of frame N" has to be
 * able to name the frame; without it every readback in the run would have to be logged. */
unsigned tgfx_native_frame_no(void) { return s_frame_no; }

/* Residency class request for the next tgfx_tex_create (turok_gfx.h). */
int g_tgfx_tex_evictable;

#if !defined(PLATFORM_3DS)
/* TUROK_STAGEHASH: 64-bit FNV-1a over everything the backends consume from the game for one frame.
 * Fields are hashed one by one, never as struct bytes (producers leave padding and an unused tex1).
 * ★ vp[4]/sc[4] (todo 16) are deliberately NOT hashed, fieldwise, like dcr[4] (todo 12) and
 * st_rid/st_oml (todo 11), so the single-player goldens hold. CAVEAT: because they are excluded,
 * stagehash ALONE cannot detect a vp/sc regression — a wrong per-view rect yields an identical
 * stagehash. The TUROK_SELFTEST=vp self-test and the split-screen capture A/B are the only
 * detectors of todo-16; stagehash guards everything ELSE, not todo 16. */
static uint64_t sh_u(uint64_t h, uint64_t v, int nbytes)
{
    while (nbytes-- > 0) { h ^= (uint8_t) v; h *= 1099511628211ull; v >>= 8; }
    return h;
}
static uint64_t sh_f(uint64_t h, float f)
{
    uint32_t u; memcpy(&u, &f, sizeof u);
    return sh_u(h, u, 4);
}
static int s_sh_canon = -1;   /* TUROK_STAGEHASH=canon: hash texture CONTENT, not the handle */
static uint64_t stagehash_range(uint32_t from)
{
    uint64_t h = 14695981039346656037ull;
    uint32_t i; int j, k;
    if (s_sh_canon < 0) { const char *v = turokEnv(TENV_STAGEHASH); s_sh_canon = (v && v[0] == 'c') ? 1 : 0; }
    for (i = from; i < s_native_count; i++) {
        const TGfxNativeDraw *d = &s_native_draws[i];
        const TGfxLightSet *L;
        h = sh_u(h, d->mesh, 4);
        /* A CULLED record carries neither lights nor material: it is never drawn, and the only two
         * readers of a staged material (turokRetainSect, turokSectNote) are excluded from the deferred
         * path, so a section culled by the hoisted test (item 1) legitimately stores a zeroed material
         * where a section culled by the in-stage test still carries the one its caller built. The
         * material is therefore not part of what a culled record promises; the lights already were not. */
        if (d->kind != TGFX_STAGE_CULLED) {
            h = sh_u(h, d->mat.key.combine, 2); h = sh_u(h, d->mat.key.render, 2);
            h = sh_u(h, d->mat.key.flags, 4);
            /* TUROK_STAGEHASH=canon hashes the texture's CONTENT instead of its handle. A handle is an
             * allocation position, so it moves whenever the set of decoded textures changes — which is
             * exactly what a change that decodes less (item 1) does. Canonicalised, the hash compares what
             * a draw samples, not where the registry happened to put it. */
            if (s_sh_canon) {
            h = sh_u(h, (uint32_t) (tgfx_tex_hash(d->mat.tex) >> 32), 4);
            h = sh_u(h, (uint32_t) tgfx_tex_hash(d->mat.tex), 4);
            } else h = sh_u(h, d->mat.tex, 4);
            if (d->mat.key.flags & TGFX_MF_TEX1) {
            if (s_sh_canon) {
                h = sh_u(h, (uint32_t) (tgfx_tex_hash(d->mat.tex1) >> 32), 4);
                h = sh_u(h, (uint32_t) tgfx_tex_hash(d->mat.tex1), 4);
            } else h = sh_u(h, d->mat.tex1, 4);
        }
        for (j = 0; j < 4; j++) h = sh_u(h, d->mat.prim[j], 1);
        for (j = 0; j < 4; j++) h = sh_u(h, d->mat.env[j], 1);
        h = sh_u(h, d->mat.prim_lod, 1);
        h = sh_f(h, d->mat.tex_scale_s); h = sh_f(h, d->mat.tex_scale_t);
        h = sh_f(h, d->mat.tex_q_s);     h = sh_f(h, d->mat.tex_q_t);
        }
        h = sh_u(h, (uint32_t) d->dyn_off, 4); h = sh_u(h, (uint32_t) d->ndyn, 4);
        h = sh_u(h, (uint32_t) d->prim, 4);    h = sh_u(h, d->kind, 1);
        for (j = 0; j < 16; j++) h = sh_f(h, d->mp[j]);
        for (j = 0; j < 4; j++) h = sh_u(h, d->st_fog[j], 1);
        h = sh_u(h, (uint16_t) d->st_fmul, 2); h = sh_u(h, (uint16_t) d->st_foff, 2);
        h = sh_u(h, d->st_gf, 1); h = sh_u(h, d->st_df, 1); h = sh_u(h, d->st_cy2, 1);
        h = sh_u(h, d->st_dt, 1); h = sh_u(h, d->st_du, 1); h = sh_u(h, d->st_dc, 1);
        h = sh_u(h, d->st_dsp, 1); h = sh_u(h, d->st_zm, 1);
        h = sh_f(h, d->st_ao); h = sh_f(h, d->st_asc); h = sh_f(h, d->st_arat);
        h = sh_u(h, (uint32_t) d->st_afb, 4);
        if (d->kind == TGFX_STAGE_CULLED) continue;   /* a culled record carries no lights */
        L = turok_native_record_lights(d);
        h = sh_u(h, (uint32_t) L->lit_n, 4); h = sh_u(h, (uint32_t) L->la_en, 4);
        for (j = 0; j < TUROK_NATIVE_MAX_LIGHTS; j++)
            for (k = 0; k < 3; k++) h = sh_f(h, L->lit_coeff[j][k]);
        for (j = 0; j < TUROK_NATIVE_MAX_LIGHTS; j++)
            for (k = 0; k < 3; k++) h = sh_u(h, L->lit_col[j][k], 1);
        for (j = 0; j < 2; j++)
            for (k = 0; k < 3; k++) h = sh_f(h, L->la_coeff[j][k]);
    }
    for (j = (from ? s_dynn : 0); j < s_dynn; j++) {
        const TGfxVtxDyn *v = &s_dynpool[j];
        h = sh_f(h, v->x); h = sh_f(h, v->y); h = sh_f(h, v->z);
        h = sh_f(h, v->u); h = sh_f(h, v->v);
        for (k = 0; k < 4; k++) h = sh_u(h, v->rgba[k], 1);
    }
    return h;
}
static uint64_t stagehash_frame(void) { return stagehash_range(0); }
/* WORLD-RETAIN check mode: hash of the records staged since `from`; rewind drops them again. */
uint64_t tgfx_native_stagehash_since(uint32_t from) { return stagehash_range(from); }
static unsigned s_light_trips;            /* tripwire reports printed, capped like the other check instruments */
void tgfx_native_staged_rewind(uint32_t n)
{
    uint32_t k, hi = 0;
    int found = 0;
    if (n >= s_native_count) return;
    s_native_count = n;
    /* The pool rewinds with the list, down to one past the HIGHEST index any kept record names.
     * There is no shortcut (see the invariant above): a depth-clear record names entry 0 between
     * high indices, and after a rewind the next intern appends where the truncation left the pool,
     * so the newest record is not the highest one. Truncating below a live index lets the next
     * intern overwrite an entry an earlier kept draw still names, and that draw then replays with
     * another draw's lights. Rewind only runs in the host replay-vs-slow-path check modes, so the
     * full scan costs nothing where it runs. */
    for (k = 0; k < n; k++)
        if (s_native_draws[k].lit_i != TGFX_LIGHT_NONE &&
            (!found || s_native_draws[k].lit_i > hi)) { hi = s_native_draws[k].lit_i; found = 1; }
    s_lightn = found ? (int) hi + 1 : 1;
    /* Tripwire, not a second opinion on `hi`: if this reconstruction is ever broken again the check
     * modes print their MISMATCH token instead of quietly rendering a frame with wrong lights. */
    for (k = 0; k < n; k++) {
        uint32_t i = s_native_draws[k].lit_i;
        if (i == TGFX_LIGHT_NONE || i < (uint32_t) s_lightn) continue;
        if (s_light_trips++ < 8)
            fprintf(stderr, "[lightpool] MISMATCH kept record %u names entry %u, pool holds %d\n",
                    k, i, s_lightn);
        if ((int) i < s_lightcap) s_lightn = (int) i + 1;   /* keep the kept records' reads in bounds */
    }
}
#endif

/* WORLD-RETAIN: read back a staged mesh draw (its mesh and material are all a replay needs). */
uint32_t tgfx_native_staged_count(void) { return s_native_count; }
uint32_t tgfx_native_geom_mode(void) { return s_nat_geom_mode; }
int tgfx_native_staged_get(uint32_t idx1, TGfxMesh *m, TGfxMaterial *mat)
{
    const TGfxNativeDraw *d;
    if (idx1 == 0 || idx1 > s_native_count) return 0;
    d = &s_native_draws[idx1 - 1];
    if (d->mesh == TGFX_NULL || (d->kind != TGFX_STAGE_DRAW && d->kind != TGFX_STAGE_CULLED)) return 0;
    *m = d->mesh; *mat = d->mat;
    return 1;
}

void tgfx_native_end_frame(void)
{
    s_nat_pub_valid = 0;   /* the replay overwrote the backend's published lights */
#if !defined(PLATFORM_3DS)
    {   /* TUROK_STAGEHASH: one line per replayed frame (docs/PERF_O3DS_60FPS_PLAN.md item 36). */
        static int s_sh = -1;
        if (s_sh < 0) s_sh = turokEnv(TENV_STAGEHASH) ? 1 : 0;
        if (s_sh)
            fprintf(stderr, "[stagehash] f=%u n=%u h=%016llx\n", s_frame_no, s_native_count,
                    (unsigned long long) stagehash_frame());
    }
    {   /* TUROK_DRAWSTATS: the load of the frame just replayed: staged draws, dynamic draws and their
         * vertices (the world meshes' own vertex counts are not tracked here). */
        static int s_ds = -1;
        if (s_ds < 0) s_ds = turokEnv(TENV_DRAWSTATS) ? 1 : 0;
        if (s_ds && s_native_count) {
            uint32_t i, ndyn = 0, nculled = 0;
            for (i = 0; i < s_native_count; i++) {
                if (s_native_draws[i].kind == TGFX_STAGE_DRAW && s_native_draws[i].ndyn > 0) ndyn++;
                if (s_native_draws[i].kind == TGFX_STAGE_CULLED) nculled++;
            }
            fprintf(stderr, "[drawstats] f=%u draws=%u dyn=%u dynverts=%d culled=%u\n",
                    s_frame_no, s_native_count - nculled, ndyn, s_dynn, nculled);
        }
    }
    tgfx_clipcensus_report(s_frame_no, s_native_count);  /* TUROK_CLIPCENSUS: inert unless the env word is set */
#endif
    s_frame_no++;
    s_native_count = 0;
    s_vpscg_have = 0;           /* todo 16 control arm: the next frame re-snapshots its own globals */
    tgfx_native_vpscg_control = 0;   /* never leaks a control-arm draw state across a frame */
    s_replay_watermark = 0;     /* DL=0 finale: the next frame's tasks replay from draw 1 */
    s_dynn = 0;                 /* the dynamic vertex pool rewinds with the staging list */
    s_lightn = 1;               /* so does the light pool, down to entry 0 (the zero set it starts with) */
    /* S4: the recorded frame-clear intent covers exactly the frame just replayed (both eyes on
     * 3DS). Dropping it here — not at start-of-frame — is the same rule as the staging rewind
     * (PD failure-catalogue #7): the build of the NEXT frame happens before its present. */
    s_fc_valid = 0;
    /* PD-revision 4: the staged draws are gone, so handles whose owning cart block was evicted
     * during this frame's build phase can now be destroyed for real. */
    tgfx_owner_flush();
#if !defined(PLATFORM_3DS)
    resid_memw_host();
#endif
}

/* Per-draw parity isolation (TUROK_NATIVE_ONLYMESH="185,195"): stage native draws ONLY for the
 * listed mesh handles and let every other section fall through to its `gSPDisplayList`, so the
 * interpreter renders the whole frame except the probed meshes. Diffing that frame against the
 * pure-interpreter frame isolates ONE mesh's native-vs-GBI rendering with everything else held
 * identical (PD `44_kill_the_gbi_log.md` per-subject instrumenting; gdx-3ds `gdx3ds_verify.h`).
 * Empty/unset = every section is native-capable (the normal S2 behaviour). */
int tgfx_native_mesh_selected(TGfxMesh m)
{
    static char s_list[1024]; static int s_on = -1;
    char buf[1024], *p;
    if (s_on < 0) {
        const char *v = turokEnv(TENV_NATIVE_ONLYMESH);
        s_on = 0;
        if (v && *v) { snprintf(s_list, sizeof s_list, "%s", v); s_on = 1; }
    }
    if (!s_on) return 1;
    snprintf(buf, sizeof buf, "%s", s_list);
    for (p = strtok(buf, ","); p; p = strtok(NULL, ","))
        if (atoi(p) == (int) m) return 1;
    return 0;
}

/* ============================ section frustum cull ============================
 * The N64 culled sections on the RSP: geometry.c loaded a section's 8 bounding-box vertices and issued
 * gSPCullDisplayList, which skips the section's display list when all 8 are outside the same clip plane
 * (BOUNDS_CHECK_THRESHOLD: sections of more than 24 vertices). The native path staged every section and
 * the backends drew them: 12-106 draws a frame at the benchmark warps lie wholly outside the view.
 *
 * A mesh draw is tested here, at stage time: the mesh's object-space AABB
 * (tgfx_mesh_bounds) goes through the draw's own MP, and the draw is dropped only when all 8 corners are
 * outside the same plane that the backend itself clips or drops on. A half-space is convex, so the whole
 * box, and every triangle in it, is outside, and the image does not change. The planes:
 *   x, y   -w <= x, y <= w: GL and PICA both clip to them. The test keeps a margin of 2^-13 of the
 *          terms' magnitude (|x*mp[0]| + ... + |mp[12]| plus the same for w, bounded once per draw from
 *          the box's largest coordinates): PICA evaluates the MP in f24 with truncated uniforms, so a
 *          box float32 puts barely outside could still reach an edge pixel there. A margin only culls
 *          less, so both backends use it. x is left out when something moves x after the MP: the X
 *          aspect adjustment (identity in play) and, on the 3DS, the stereo shear, whose x planes
 *          turok_native_stereo_x_culled tests per eye at replay; a 3DS warp zoom below 1 widens x and y.
 *   near   the backends' own BEHIND drop (tgfx_mesh_near_state, z + w*(1+GB) < 0). A box that is only
 *          behind the near plane is confirmed with that same function, so the decision is theirs.
 * There is no far plane: the PC GL context runs with GL_DEPTH_CLAMP (gfx_opengl.cpp), so a mesh beyond
 * it is still drawn there, at the clamped depth and fully fogged. (PICA does clip it, but at the
 * benchmark warps a far test with a margin for the shader's f24 rounding culled nothing more.)
 *
 * Render-only: the game side (instance visibility, AI) is untouched. The record is still written, as
 * TGFX_STAGE_CULLED with its mesh, material, MP and fog/depth/aspect state: the retain/section caches
 * that read a staged draw back (tgfx_native_staged_get) capture a culled section like a drawn one and
 * their replays re-test it, and the light publish still runs (it advances the coefficient cache). The
 * lights are not snapshotted and the replay skips the record, so its setters do not run either: every
 * drawn record applies its own complete state before it draws, so a skipped record's setters are
 * overwritten unread. The one exception is the last record of a replay batch, whose state outlives the
 * batch (tgfx_hud_ndc reads the aspect at stage time, the 3DS letterbox bands read the depth state at
 * frame open): a culled last record applies its captured state (see tgfx_native_replay). Nothing outside
 * a draw reads the backend's lights.
 * turok.dev.cfg `sectcull`: 0 = off, 1 = every mesh (default), 2 = meshes of more than 24 vertices only
 * (the N64's set). */
#define SCULL_XN 0x01u
#define SCULL_XP 0x02u
#define SCULL_YN 0x04u
#define SCULL_YP 0x08u
#define SCULL_NEAR 0x10u
#define SCULL_ABS(v) __builtin_fabsf(v)   /* vabs.f32; no compare */
#define SCULL_ABSMAX(a, b) (SCULL_ABS(a) > SCULL_ABS(b) ? SCULL_ABS(a) : SCULL_ABS(b))
static int turok_native_mesh_culled(TGfxMesh m, const float *mp, const TGfxDrawState *st)
{
    extern int g_cfg_sectcull;
    const float *mn, *mx;
    float ex, ey;
    unsigned planes = SCULL_XN | SCULL_XP | SCULL_YN | SCULL_YP | SCULL_NEAR;
    int c, nv;

    if (!g_cfg_sectcull) return 0;
    nv = tgfx_mesh_bounds(m, &mn, &mx);
    if (nv <= 0 || (g_cfg_sectcull == 2 && nv <= 24)) return 0;
    {   /* the backends read arat == 0 as 1 (gl/03_frame_state.inc, tgfx_c3d.c); so does the identity test */
        const float rat = (st->arat != 0.0f) ? st->arat : 1.0f;
        if (!st->afb && (st->ao != 0.0f || st->asc != rat)) planes &= ~(SCULL_XN | SCULL_XP);
    }
#if defined(PLATFORM_3DS)
    {
        extern int gfx3dsStereoActive(void);
        extern float g_turok_warp_zoom;
        if (gfx3dsStereoActive()) planes &= ~(SCULL_XN | SCULL_XP);
        if (g_turok_warp_zoom < 1.0f) planes &= ~(SCULL_XN | SCULL_XP | SCULL_YN | SCULL_YP);
    }
#endif
    {   /* per-draw bound of the terms' magnitude: |x|max*|mp[0]| + |y|max*|mp[4]| + |z|max*|mp[8]| + |mp[12]| */
        const float ax = SCULL_ABSMAX(mn[0], mx[0]), ay = SCULL_ABSMAX(mn[1], mx[1]), az = SCULL_ABSMAX(mn[2], mx[2]);
        const float bw = ax * SCULL_ABS(mp[3]) + ay * SCULL_ABS(mp[7]) + az * SCULL_ABS(mp[11]) + SCULL_ABS(mp[15]);
        ex = (ax * SCULL_ABS(mp[0]) + ay * SCULL_ABS(mp[4]) + az * SCULL_ABS(mp[8]) + SCULL_ABS(mp[12]) + bw)
             * (1.0f / 8192.0f);
        ey = (ax * SCULL_ABS(mp[1]) + ay * SCULL_ABS(mp[5]) + az * SCULL_ABS(mp[9]) + SCULL_ABS(mp[13]) + bw)
             * (1.0f / 8192.0f);
    }
    /* @vfp-exempt R3 — clip-space plane tests are float compares by nature; <= 8 corners x 5 per staged
     * mesh draw, early exit once no plane is left. measured cpu -0.12..-2.43 ms/frame net (Old 3DS
     * timedemo A/B, docs/merge-evidence/p3-sectioncull.md). Verified 2026-12-09. */
    for (c = 0; c < 8; c++) {
        const float x = (c & 1) ? mx[0] : mn[0], y = (c & 2) ? mx[1] : mn[1], z = (c & 4) ? mx[2] : mn[2];
        const float cx = x * mp[0] + y * mp[4] + z * mp[8]  + mp[12];
        const float cy = x * mp[1] + y * mp[5] + z * mp[9]  + mp[13];
        const float cz = x * mp[2] + y * mp[6] + z * mp[10] + mp[14];
        const float cw = x * mp[3] + y * mp[7] + z * mp[11] + mp[15];
        unsigned out = 0;
        if (cx + cw < -ex) out |= SCULL_XN;
        if (cx - cw >  ex) out |= SCULL_XP;
        if (cy + cw < -ey) out |= SCULL_YN;
        if (cy - cw >  ey) out |= SCULL_YP;
        if (!(cz + cw * (1.0f + TGFX_NEAR_GB) >= 0.0f)) out |= SCULL_NEAR;
        planes &= out;
        if (!planes) return 0;  /* no plane has every corner so far outside it */
    }
    if (planes == SCULL_NEAR) {
        /* Only the near plane left every corner out: the backends' own BEHIND drop confirms it.
         * TUROK_CLIPCENSUS counts the confirmed culls (and splits shell from behind); inert off. */
        const int behind = tgfx_mesh_near_state(m, mp) == TGFX_NEAR_BEHIND;
        if (behind) tgfx_clipcensus_meshdrop(1, m, mp);
        return behind;
    }
    return 1;
}

#if defined(PLATFORM_3DS)
/* The x planes under the stereo shear, for a mesh record the stage-time test kept. Each eye's panel x
 * is out.y = -x + s*(A*z' + B*w) (buildTransform row 1, s = -1 left / +1 right, z' = (z - w)/2 the
 * PICA depth remap c3d_native_mvp folds in), so eye s sees the box only if u = x - s*(A*z' + B*w)
 * stays within -w..w. The record is culled when every corner is outside one x plane for the left eye
 * and outside one x plane for the right eye. A, B come from gfx_citro3d_eye_shear at replay: the
 * options menu can change the shear after the world is staged (UpdatePause runs late in the build),
 * and no game code runs between the replay and gfx_citro3d_end_frame. A warp zoom of 1 or more only
 * scales x, so the test holds for it. The margin bounds PICA's f24 MVP and the right eye's added
 * delta (2*A*z' + 2*B*w) as the stage-time test does. */
static int turok_native_stereo_x_culled(const TGfxNativeDraw *d)
{
    extern int g_cfg_sectcull;
    extern float g_turok_warp_zoom;
    extern int gfx_citro3d_eye_shear(float *a, float *b);
    const float *mp = d->mp;
    const float *mn, *mx;
    float sa, sb, ex;
    unsigned pl = SCULL_XN | SCULL_XP, pr = SCULL_XN | SCULL_XP;
    int c, nv;

    if (!g_cfg_sectcull || !gfx_citro3d_eye_shear(&sa, &sb) || g_turok_warp_zoom < 1.0f) return 0;
    {
        const float rat = (d->st_arat != 0.0f) ? d->st_arat : 1.0f;
        if (!d->st_afb && (d->st_ao != 0.0f || d->st_asc != rat)) return 0;
    }
    nv = tgfx_mesh_bounds(d->mesh, &mn, &mx);
    if (nv <= 0 || (g_cfg_sectcull == 2 && nv <= 24)) return 0;
    {
        const float ax = SCULL_ABSMAX(mn[0], mx[0]), ay = SCULL_ABSMAX(mn[1], mx[1]);
        const float az = SCULL_ABSMAX(mn[2], mx[2]);
        const float bx = ax * SCULL_ABS(mp[0]) + ay * SCULL_ABS(mp[4]) + az * SCULL_ABS(mp[8])
                       + SCULL_ABS(mp[12]);
        const float bz = ax * SCULL_ABS(mp[2]) + ay * SCULL_ABS(mp[6]) + az * SCULL_ABS(mp[10])
                       + SCULL_ABS(mp[14]);
        const float bw = ax * SCULL_ABS(mp[3]) + ay * SCULL_ABS(mp[7]) + az * SCULL_ABS(mp[11])
                       + SCULL_ABS(mp[15]);
        ex = (bx + bw + SCULL_ABS(sa) * (bz + bw) + 2.0f * SCULL_ABS(sb) * bw) * (1.0f / 8192.0f);
    }
    /* @vfp-exempt R3 — clip-space plane tests are float compares by nature; <= 8 corners x 4 per drawn
     * mesh record while stereo is on, early exit once an eye has no plane left. measured n/a (the Old
     * 3DS A/B is listed in docs/merge-evidence/p3-cull2.md). Verified 2026-12-10. */
    for (c = 0; c < 8; c++) {
        const float x = (c & 1) ? mx[0] : mn[0], y = (c & 2) ? mx[1] : mn[1], z = (c & 4) ? mx[2] : mn[2];
        const float cx = x * mp[0] + y * mp[4] + z * mp[8]  + mp[12];
        const float cz = x * mp[2] + y * mp[6] + z * mp[10] + mp[14];
        const float cw = x * mp[3] + y * mp[7] + z * mp[11] + mp[15];
        const float sh = sa * (0.5f * (cz - cw)) + sb * cw;
        const float ul = cx + sh, ur = cx - sh;
        unsigned ol = 0, orr = 0;
        if (ul + cw < -ex) ol |= SCULL_XN;
        if (ul - cw >  ex) ol |= SCULL_XP;
        if (ur + cw < -ex) orr |= SCULL_XN;
        if (ur - cw >  ex) orr |= SCULL_XP;
        pl &= ol; pr &= orr;
        if (!pl || !pr) return 0;
    }
    return 1;
}
#endif

/* ============================ the hoisted section cull (item 1) ============================
 * The slow path (src/PR/tengine/geometry.c CGeometry__DrawSectionSlow) asks this BEFORE it decodes
 * the section's texture or builds its material, so a section outside the view pays for neither.
 *
 * ★ WHY THIS IS THE SAME DECISION, NOT A SECOND ONE. It calls turok_native_mesh_culled with the same
 * MP (turok_native_mtx_get_mp caches it, so the stage call's fetch is a memcpy) and with the frame's
 * own draw state. The test reads exactly four fields of the draw state — arat, afb, ao, asc — and
 * tgfx_drawstate_apply_rendermode, which the stage call applies to its copy, writes only df, du, dc
 * and zm. So the frame state and the staged state agree on every field the test reads, and the two
 * verdicts cannot differ. TUROK_P1VERIFY (below) runs both and reports any frame where they do.
 * Returns 0 when the mesh would not be staged at all (not selected, no bounds, sectcull off), which
 * leaves those sections on the normal path exactly as they are today. */
static int s_p1_verify = -1;
static int s_p1_diverge;

#if !defined(PLATFORM_3DS)
static void turok_native_p1_report(void)
{   /* An absent line is not a zero: print the count even when it is 0. */
    fprintf(stderr, "[p1pretest] hoisted-vs-in-stage cull divergences: %d\n", s_p1_diverge);
}
#endif

int tgfx_native_pretest_culled(TGfxMesh m)
{
    float mp[16];
    const TGfxDrawState *st;

    if (m == TGFX_NULL) return 0;
    if (!tgfx_native_mesh_selected(m)) return 0;
    if (s_p1_verify < 0) {
        s_p1_verify = turokEnv(TENV_P1VERIFY) ? 1 : 0;
#if !defined(PLATFORM_3DS)
        if (s_p1_verify) atexit(turok_native_p1_report);
#endif
    }
    st = tgfx_drawstate_get_frame();
    turok_native_mtx_get_mp(mp);
    return turok_native_mesh_culled(m, mp, st) ? 1 : 0;
}

/* item 1 (docs/merge-evidence/p1-hoisted-cull.md): the cull test hoisted ABOVE the section's texture
 * decode and material build, so a section that is outside the view never pays for either. `pretest`
 * is that hoisted verdict: 0/1 = the caller already tested with tgfx_native_pretest_culled() and the
 * record's kind follows it; -1 = test here, which is what every other caller does.
 *
 * ★ ONE TEST, ONE PLACE. tgfx_native_pretest_culled runs THIS function on the same MP (the
 * turok_native_mtx_get_mp cache makes the second fetch a memcpy) and the same draw state, so hoisting
 * cannot fork the verdict — there is no second cull implementation to drift. The two calls agree by
 * construction because nothing between the pretest site and the stage site writes the matrix stack or
 * the frame draw state (see the proof at the call site, src/PR/tengine/geometry.c, and the runtime
 * falsification below). */
static uint32_t turok_native_stage_impl(TGfxMesh m, const TGfxMaterial *mat, const TGfxDrawState *st,
                                        int pretest)
{
    TGfxNativeDraw *d;
    if (m == TGFX_NULL || mat == NULL || st == NULL) return 0;
    if (!tgfx_native_mesh_selected(m)) return 0;
    if (!native_draws_ensure((int) s_native_count + 1)) return 0;
    if (!turok_native_light_room()) return 0;
    d = &s_native_draws[s_native_count];
    d->mesh = m;
    d->mat  = *mat;
    d->dyn_off = -1;
    d->ndyn = 0;
    d->prim = TGFX_PRIM_TRIS;
    d->kind = TGFX_STAGE_DRAW;
    HWI_ZONE_BEGIN(capture);
    turok_native_mtx_get_mp(d->mp);
#if !defined(PLATFORM_3DS)
    /* TUROK_P1VERIFY: run the in-stage test anyway and report any disagreement with the hoisted one.
     * turok_native_mesh_culled is pure, so this is a free oracle for the identity claim. */
    if (pretest >= 0 && s_p1_verify == 1) {
        int here = turok_native_mesh_culled(m, d->mp, st);
        if (here != pretest && s_p1_diverge++ < 8)
            fprintf(stderr, "[p1pretest] DIVERGE f=%u m=%u hoisted=%d instage=%d\n",
                    s_frame_no, (unsigned) m, pretest, here);
    }
#endif
    if (pretest >= 0 ? pretest : turok_native_mesh_culled(m, d->mp, st)) {
        d->kind = TGFX_STAGE_CULLED;
        d->lit_i = TGFX_LIGHT_NONE;
        turok_native_fill_state(d, st);
        turok_native_publish_lights();
    } else {
        turok_native_capture_state(d, st);
    }
    HWI_ZONE_END(capture);
    /* ★ THE TRANSFORM AND THE LIGHT STATE ARE CAPTURED AT STAGE (DL-BUILD) TIME, NOT AT REPLAY
     * TIME: the native modelview stack's top is this draw's modelview while the draw is being
     * staged, and replay only restores the captured values in stream order. */
    return ++s_native_count;   /* 1-based so 0 can mean "no draw" */
}

uint32_t tgfx_native_stage_state(TGfxMesh m, const TGfxMaterial *mat, const TGfxDrawState *st)
{
    return turok_native_stage_impl(m, mat, st, -1);
}

/* The staged-record entry for a caller that already ran tgfx_native_pretest_culled() and passes its
 * verdict (`pretest` 0/1). The record's kind follows that verdict; the test is not run again. */
uint32_t tgfx_native_stage_state_pre(TGfxMesh m, const TGfxMaterial *mat, const TGfxDrawState *st,
                                     int pretest)
{
    return turok_native_stage_impl(m, mat, st, pretest ? 1 : 0);
}

/* S6/S8: stage a per-frame dynamic draw (sky fan today, particles/fx later). The vertices are
 * COPIED into the frame pool, so a caller may keep reusing its own scratch buffer while the
 * rest of the display list is built. Returns idx+1 like the other stage entry points (0 = failed). */
static uint32_t turok_native_stage_dyn_impl(const TGfxVtxDyn *v, int nv, const TGfxMaterial *mat,
                                            int prim, const TGfxDrawState *st)
{
    uint32_t idx;
    if (v == NULL || mat == NULL || st == NULL) return 0;
    if (prim == TGFX_PRIM_LINES) { if (nv < 2) return 0; }
    else if (nv < 3) return 0;
    if (!native_draws_ensure((int) s_native_count + 1)) return 0;
    if (!turok_native_light_room()) return 0;
    if (s_dynn + nv > s_dyncap) {
        int nc = (s_dynn + nv) * 2;
        TGfxVtxDyn *nd = (TGfxVtxDyn *) realloc(s_dynpool, (size_t) nc * sizeof(*nd));
        if (nd == NULL) return 0;
        s_dynpool = nd; s_dyncap = nc;
    }
    memcpy(&s_dynpool[s_dynn], v, (size_t) nv * sizeof(TGfxVtxDyn));
    s_native_draws[s_native_count].mesh = TGFX_NULL;
    s_native_draws[s_native_count].mat  = *mat;
    s_native_draws[s_native_count].dyn_off = s_dynn;
    s_native_draws[s_native_count].ndyn = nv;
    s_native_draws[s_native_count].prim = prim;
    s_native_draws[s_native_count].kind = TGFX_STAGE_DRAW;
    HWI_ZONE_BEGIN(capture);
    turok_native_capture_state(&s_native_draws[s_native_count], st);
    turok_native_mtx_get_mp(s_native_draws[s_native_count].mp);
    HWI_ZONE_END(capture);
    s_dynn += nv;
    idx = ++s_native_count;     /* 1-based so 0 can mean "no draw" */
    return idx;
}

uint32_t tgfx_native_stage_dyn_state(const TGfxVtxDyn *v, int nv, const TGfxMaterial *mat,
                                     int prim, const TGfxDrawState *st)
{
    return turok_native_stage_dyn_impl(v, nv, mat, prim, st);
}

/* Todo 12: the pending depth-clear rect. `tgfx_clear_depth_rect` STORES at DL-build time (the
 * storage moved here from the GL slice, next to the staging list it feeds) and the staging call
 * below SNAPSHOTS it into the record, so each staged clear replays with its own rect. The
 * frame-build seed (t2native_render.c T2R_FrameBuildBegin: tgfx_clear_depth_rect(0,0,
 * gScreenWidth,gScreenHeight)) means a stage with no explicit rect means "whole game screen".
 * T2R_FillRectRaw's FILL-cycle branch stores without staging: inert today (no live caller stages
 * without a store — T2R_StageDepthClear has none), and a later stage-without-store would snapshot
 * that rect instead of the stale seed — strictly closer to the game's request than the old
 * write-only slot ever was. */
static int s_dcr_pending[4] = { 0, 0, 0, 0 };
void tgfx_clear_depth_rect(int x0, int y0, int x1, int y1)
{
    s_dcr_pending[0] = x0; s_dcr_pending[1] = y0; s_dcr_pending[2] = x1; s_dcr_pending[3] = y1;
}

/* The executor's full-target predicate (shared with the TUROK_SELFTEST=dcr self-test so the test
 * cannot drift from the code it tests). Mirrors the interpreter's full-screen test — libultraship
 * c6ecfdb4 interpreter.cpp:2901-2931 tests lrx >= (nativeW-1)*4 in U10.2, i.e. x1 >=
 * gScreenWidth-1 in px, with mNativeDimensions == (gScreenWidth, gScreenHeight) set by
 * port/app/game.cpp:1095. The 320/240 fallback matches tgfx_adjust_rect's (tgfx_frame.c) for the
 * window before the video mode has published. The zero record {0,0,0,0} counts as full-target:
 * that is the seed's meaning ("whole game screen") and what the pre-change executor did with it. */
int tgfx_depth_clear_full_target(int x0, int y0, int x1, int y1)
{
    int sw, sh;
    if (x0 == 0 && y0 == 0 && x1 == 0 && y1 == 0) return 1;   /* zero default record: whole target */
    sw = gScreenWidth  > 0 ? gScreenWidth  - 1 : 319;
    sh = gScreenHeight > 0 ? gScreenHeight - 1 : 239;
    return (x0 <= 0 && y0 <= 0 && x1 >= sw && y1 >= sh) ? 1 : 0;
}

/* S4 — the mid-frame depth reset, as a staged OP. `CEngineApp__ClearZBuffer` records the rect
 * (`tgfx_clear_depth_rect`) and calls this at the point in the DL where the fill rect used to be;
 * the replay at that marker runs `tgfx_clear_depth_apply(dcr...)` with the rect SNAPSHOT HERE,
 * i.e. AFTER the world's native draws (already submitted) and BEFORE the weapon's (staged after
 * this index) — exactly the position the interpreter gives the fill. Returns idx+1 for the
 * caller's TGFX_NATIVE_TAG, 0 on failure. */
uint32_t tgfx_native_stage_depth_clear(void)
{
    TGfxNativeDraw *d;
    if (!native_draws_ensure((int) s_native_count + 1)) return 0;
    if (!turok_native_light_room()) return 0;   /* the zeroed record names pool entry 0 */
    d = &s_native_draws[s_native_count];
    memset(d, 0, sizeof *d);
    d->st_rid = 0xFF;                   /* no render id of its own (statetrace rid=255) */
    d->mesh = TGFX_NULL;
    d->dyn_off = -1;
    d->kind = TGFX_STAGE_DEPTH_CLEAR;
    d->dcr[0] = s_dcr_pending[0];       /* todo 12: the record carries its OWN rect (Defect 0) */
    d->dcr[1] = s_dcr_pending[1];
    d->dcr[2] = s_dcr_pending[2];
    d->dcr[3] = s_dcr_pending[3];
    return ++s_native_count;   /* 1-based, same contract as the draw entry points */
}

/* ★★ S13 — the fullscreen tint. `CEngineApp__RenderTint` emits
 * `gDPScisFillRectangle(0,0,SCREEN_WD,SCREEN_HT)` under G_CC_PRIMITIVE + G_RM_CLD_SURF
 * (tengine.c:2007): one whole-viewport fill of the PRIM colour, SRC_ALPHA/1-SRC_ALPHA, depth off.
 * The native equivalent is a single NDC quad spanning the WHOLE viewport — deliberately NOT the
 * 4:3 pillarbox that `tgfx_hud_ndc` would give a 2-D draw, because the interpreter BROADENS a
 * full-screen fill to the whole widescreen output (gfx_pc.cpp gfx_dp_fill_rectangle), so the
 * reference tint covers the letterbox/pillarbox area too and the two arms must agree there.
 * STAGED, not immediate: the tint is emitted from the DL BUILD phase, mid-frame, so it must replay
 * at its marker — calling a draw now would paint it under the world it is supposed to fade. */
uint32_t tgfx_native_stage_tint_state(const uint8_t rgba[4], const TGfxDrawState *st)
{
    TGfxVtxDyn   v[4];
    TGfxMaterial mat;
    int          i;
    if (rgba == NULL) return 0;
    /* ul, ll, ur, lr — the TRIANGLE_STRIP order tgfx_draw_dyn_mvp's QUADS_NDC branch expects. */
    for (i = 0; i < 4; i++) {
        v[i].x = (i == 0 || i == 1) ? -1.0f : 1.0f;
        v[i].y = (i == 0 || i == 2) ? -1.0f : 1.0f;
        v[i].z = 0.0f;
        v[i].u = 0.0f; v[i].v = 0.0f;
        v[i].rgba[0] = v[i].rgba[1] = v[i].rgba[2] = v[i].rgba[3] = 255;
    }
    memset(&mat, 0, sizeof mat);
    mat.key.combine = (uint16_t) TGFX_CC_PRIMITIVE;    /* G_CC_PRIMITIVE: rgb AND alpha = PRIM   */
    mat.key.render  = (uint16_t) TGFX_RM_PASS_CLD_SURF_2D;  /* blend on, depth off (the 2-D pair) */
    mat.key.flags   = 0u;                              /* no texture, no clamp, no texgen       */
    mat.tex         = TGFX_NULL;
    mat.tex1        = TGFX_NULL;
    memcpy(mat.prim, rgba, 4);
    mat.env[0] = mat.env[1] = mat.env[2] = mat.env[3] = 255;
    mat.prim_lod    = 0;
    mat.tex_scale_s = 1.0f; mat.tex_scale_t = 1.0f;
    /* MUST be initialised even though QUADS_NDC never quantises: upload_uv_uniforms() reads
     * tex_q_* unconditionally for the bound material (see the same note in on16_stage_uv). */
    mat.tex_q_s     = 0.0f; mat.tex_q_t     = 0.0f;
    return tgfx_native_stage_dyn_state(v, 4, &mat, TGFX_PRIM_QUADS_NDC, st);
}

/* Diagnostic: TUROK_NATIVE_RANGE=a,b draws ONLY staged records [a,b) so a bad draw can be
 * bisected out of a frame with plain captures (no rebuild per probe). */
static int s_rng0 = -1, s_rng1 = 1 << 30;
static void rng_parse(void)
{
    static int done = 0;
    const char *v;
    if (done) return; done = 1;
    v = turokEnv(TENV_NATIVE_RANGE);
    if (v && *v) { int a = 0, b = 0; if (sscanf(v, "%d,%d", &a, &b) == 2) { s_rng0 = a; s_rng1 = b; } }
}

/* Finale (DL=0): replay every staged draw in stage order — the staged list IS the
 * native ordered command stream, so no display list and no marker walk are needed.
 * Each record carries the lights captured at its own stage time.
 * The game submits several gfx tasks per frame, so replay only the draws staged
 * since the last task (a watermark), exactly as markers replayed once each. */
void tgfx_native_replay_all(void)
{
    uint32_t i, n = s_native_count;
#if !defined(PLATFORM_3DS)
    if (s_vpscg < 0) s_vpscg = turokEnvHasWord(TENV_NATIVE_VPSCGLOBAL, "1") ? 1 : 0;
    if (s_vpscg > 0 && !s_vpscg_have) {
        /* The whole frame has been staged by now, so the build-time globals hold the LAST rect the
         * game set — in the game loop the main camera's full-target rect (CCamera.c:1849-1850).
         * That is exactly what the pre-fix replay read, so the control arm reproduces it. */
        tgfx_get_viewport(&s_vpscg_snap[0]);
        tgfx_get_scissor(&s_vpscg_snap[4]);
        s_vpscg_have = 1;
    }
#endif
    for (i = s_replay_watermark + 1; i <= n; i++) {
        /* No publish_lights() here: each record carries the lights published at
         * its own stage time, and replay applies them (see the DL=0 block in
         * tgfx_native_replay). Publishing here would recompute coefficients
         * from the final modelview stack for every draw. */
        tgfx_native_replay(i, NULL);
    }
    s_replay_watermark = n;
}

void tgfx_native_replay(uint32_t idx, const float *mp_unused)
{
    /* ★ THE STATE THIS DRAW IS DRAWN WITH IS THE ONE CAPTURED AT STAGE TIME (the record's note),
     * not the interpreter's live values: the native modelview stack is a BUILD-time structure and
     * by replay time its top is not this draw's modelview. The `mp` argument is kept only so the
     * call site (and the =1 reference arm) is unchanged. */
    const float *mp = mp_unused;
    if (idx >= 1 && idx <= s_native_count) {
        /* DL=0: the record's mp was captured at STAGE time from the build-fed stack. */
        mp = s_native_draws[idx - 1].mp;
    }
    if (idx == 0 || idx > s_native_count) return;
#if defined(PLATFORM_3DS)
    if (s_native_draws[idx - 1].kind == TGFX_STAGE_DRAW && s_native_draws[idx - 1].mesh != TGFX_NULL
        && turok_native_stereo_x_culled(&s_native_draws[idx - 1]))
        s_native_draws[idx - 1].kind = TGFX_STAGE_CULLED;
#endif
    /* A culled record is skipped unless it ends the batch (see the section cull's note). */
    if (s_native_draws[idx - 1].kind == TGFX_STAGE_CULLED && idx != s_native_count) return;
    rng_parse();
    if ((int)(idx - 1) < s_rng0 || (int)(idx - 1) >= s_rng1) return;
    /* ★ P0.2 RENDER STUB, NATIVE PATH. The three Fast3D-backend stub sites do not
     * cover this path (cycle F: stub on/off gave identical gfx — a null experiment).
     * Suppress ALL GPU-side work here — state apply, texture bind/upload, VBO fill,
     * C3D draws — while staging, state records and the game sim keep running. */
    { extern int g_cfg_renderstub; if (g_cfg_renderstub) return; }
    /* ★ THE LIGHT STATE COMES FROM THE RECORD, and the record's copy was published at STAGE time by
     * `turok_native_publish_lights()` — the RSP's timing, and the only timing that agrees with the
     * interpreter (the coefficients are a CACHE, keyed to the modelview at the last invalidation, so
     * a per-draw recomputation here would NOT agree with it). The publish no longer writes the
     * backend itself (perf item 2A): this is the ONE place a staged draw's lights reach the backend,
     * and the culled record that ends a batch deliberately sends none. */
    /* DL=0: no walk publishes at the marker, so the draw is drawn with the state captured
     * into its record at stage time (game sites fed the native copies in stream order). */
    if (idx >= 1 && idx <= s_native_count) {
        const TGfxNativeDraw *rd = &s_native_draws[idx - 1];
        tgfx_set_fog(rd->st_fog, rd->st_fmul, rd->st_foff);
        tgfx_set_geom_fog(rd->st_gf);
        tgfx_set_draw_fog(rd->st_df);
        tgfx_set_cycle_2cyc(rd->st_cy2);
        tgfx_set_depth_state(rd->st_dt, rd->st_du, rd->st_dc, rd->st_dsp, (TGfxZMode)rd->st_zm);
        tgfx_native_set_aspect(rd->st_ao, rd->st_asc, rd->st_arat, rd->st_afb);
        /* The last record of a batch, culled: its state outlives the batch; it has no lights. */
        if (rd->kind == TGFX_STAGE_CULLED) return;
        {   /* the light block lives in the side pool, named by the record (perf item 2B) */
            const TGfxLightSet *L = turok_native_record_lights(rd);
            tgfx_native_set_lights(L->lit_n, &L->lit_coeff[0][0], &L->lit_col[0][0]);
            tgfx_native_set_lookat(L->la_en, L->la_en ? L->la_coeff : NULL);
        }
    }
    /* ★ THE NATIVE SIDE OF THE STATE ORACLE: what the native draw is drawn WITH. The
     * reference arm (interpreter at the marker + tools/state_trace_diff.py) was retired
     * with the GBI removal; the emitter stays as a per-draw trace instrument. */
    if (tgfx_statetrace_enabled()) {
        TGfxStateSnapshot snap;
        memset(&snap, 0, sizeof snap);
        memcpy(snap.mp,  mp, sizeof snap.mp);
        memcpy(snap.mv,  s_nmtx_stack[s_nmtx_depth], sizeof snap.mv);
        memcpy(snap.proj, s_nmtx_proj, sizeof snap.proj);
        /* ★ WHAT THE DRAW IS ACTUALLY DRAWN WITH: the BACKEND's own state — the lights it holds,
         * the fog, the combiner facts, the depth state, the aspect triple. Reporting the native
         * path's local arrays instead would compare the SOURCE with itself and prove nothing. */
        tgfx_get_published_state(&snap);
        snap.mv_depth = turok_native_mtx_depth();
        /* Todo 11: the stage-time render-mode identity from the record (not a live mirror read —
         * replay runs after the whole frame was staged). */
        if (idx >= 1 && idx <= s_native_count) {
            snap.rid = (int) s_native_draws[idx - 1].st_rid;
            snap.oml = s_native_draws[idx - 1].st_oml;
        }
        tgfx_statetrace_emit("nat", idx, &snap);
    }
    if (s_native_draws[idx - 1].kind == TGFX_STAGE_DEPTH_CLEAR) {
        /* The interpreter already `gfx_flush()`ed the queued Fast3D triangles before calling us,
         * and every earlier staged native draw has been submitted to the GPU, so the depth reset
         * lands exactly where the display list put it. The rect comes from the RECORD (todo 12),
         * snapshotted at stage time — a live slot would give every clear of the frame the last
         * rect, because the whole frame is staged before any of it replays. */
        const int *dcr = s_native_draws[idx - 1].dcr;
        tgfx_clear_depth_apply(dcr[0], dcr[1], dcr[2], dcr[3]);
        return;
    }
    /* Todo 16: the EFFECTIVE clip for this draw, computed only for records that actually draw —
     * after the two culled returns and the depth-clear return above, so a depth-clear record's
     * zeroed vp/sc are never applied (the clear uses dcr only) and a culled record applies state
     * but no clip change. The control arm (TUROK_NATIVE_VPSCGLOBAL=1) overrides the classification
     * with the frame's final build-time globals, byte-reproducing the pre-fix replay. The
     * executors OWN the GL viewport/scissor save/restore; replay never writes s_vp/s_sc. */
    int evp[4], esc[4];
    const TGfxNativeDraw *rd = &s_native_draws[idx - 1];
    if (vpscg_control_active()) {
        evp[0] = s_vpscg_snap[0]; evp[1] = s_vpscg_snap[1];
        evp[2] = s_vpscg_snap[2]; evp[3] = s_vpscg_snap[3];
        esc[0] = s_vpscg_snap[4]; esc[1] = s_vpscg_snap[5];
        esc[2] = s_vpscg_snap[6]; esc[3] = s_vpscg_snap[7];
        tgfx_native_vpscg_control = 1;   /* degenerate globals take the PRE-FIX executor handling */
    } else {
        native_effective_clip(rd, (int) gfx_current_dimensions.width,
                              (int) gfx_current_dimensions.height, evp, esc);
        tgfx_native_vpscg_control = 0;
    }
    if (rd->dyn_off >= 0) {
        /* Resolve the pool address HERE, at consumption: the pool may have been
         * reallocated any number of times since this record was staged. */
        const TGfxVtxDyn *dv = &s_dynpool[rd->dyn_off];
        HWI_ZONE_BEGIN(stage);
        tgfx_draw_dyn_mvp(dv, rd->ndyn, &rd->mat, mp, rd->prim, evp, esc);
        HWI_ZONE_END(stage);
        tgfx_native_vpscg_control = 0;   /* the flag means "during THIS draw" — drop it right after */
        return;
    }
    HWI_ZONE_BEGIN(stage);
    tgfx_draw_mesh_mvp(rd->mesh, &rd->mat, mp, evp, esc);
    HWI_ZONE_END(stage);
    tgfx_native_vpscg_control = 0;
}
