/* tgfx_mesh_f_3ds.c — C3D definitions for the retained FLOAT mesh entry points.
 *
 * WHY THIS FILE EXISTS.  `tgfx_mesh_create_f` / `tgfx_mesh_update_verts_f` are declared in
 * port/include/turok_gfx.h:556/562 and DEFINED only in the GL backend
 * (port/src/gl/04_resources.inc:242/365, included only by port/src/tgfx_gl.c:30). The C3D backend
 * builds fmt 0 (TGfxVtxN64) only — see tgfx_c3d.c:82 and the documented refusal at
 * tgfx_c3d.c:4440-4460 — so on the 3DS image both names are undefined at link. They cannot be
 * collected by --gc-sections either: `t2_stage_skinned_part_mesh` (t2native_render.c:2187) is
 * statically reachable from the exported `T2R_StagePart` (:2432), and `T2_SKIN_MESH` is a RUNTIME
 * env gate (:367 parse, :2466 test), so it does not remove the reference. That is 15 call sites:
 * 3 staging (:2316 create_f, :2336 and :2341 update_verts_f) + 12 in T2R_SkinMeshSelftest
 * (:3922/3924/3926/3928/3930/3956/3960/3986/3987 create_f, :3978/3982/3989 update_verts_f).
 *
 * BEHAVIOUR, STATED PLAINLY.  `tgfx_mesh_create_f` returns TGFX_NULL. The staging caller REJECTS
 * that (t2native_render.c:2322 releases the slot and stages nothing), so with this provider
 * `T2_SKIN_MESH=1` on 3DS silently DROPS the skinned part — it is NOT a fallback to the s16 path.
 * The runtime gate therefore stays OFF on 3DS, and there is NO fmt-1 rendering claim anywhere.
 * `tgfx_mesh_update_verts_f` is a no-op for the same reason: there is no float mesh to update.
 *
 * The alternative closure of this gap was to #if-guard all 15 sites in t2native_render.c; the stub
 * keeps the shared game-side TU identical between host and 3DS builds, which is the cheaper parity
 * risk. Recorded as a decision in docs/decisions.md (todo-25).
 *
 * STATUS: compile-and-link provider. NOT_TESTED on device (todo-25b/c own boot and capture).
 */

#include "turok_gfx.h"

TGfxMesh tgfx_mesh_create_f(const TGfxVtxDyn *v, int nv, const uint16_t *idx, int ni,
                            uint64_t content_hash) {
    (void) v;
    (void) nv;
    (void) idx;
    (void) ni;
    (void) content_hash;
    return TGFX_NULL;
}

void tgfx_mesh_update_verts_f(TGfxMesh m, const TGfxVtxDyn *v, int nv) {
    (void) m;
    (void) v;
    (void) nv;
}
