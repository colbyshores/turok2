/* tgfx_mesh_f_3ds.c — the retained FLOAT mesh entry points on the 3DS: not implemented.
 *
 * tgfx_mesh_create_f / tgfx_mesh_update_verts_f exist in the GL backend only (gl/04_resources.inc); the
 * C3D backend builds format 0 meshes (TGfxVtxN64). The game does not call them (skinned parts are staged
 * as dynamic triangles, docs/decisions.md D-31-3), but T2R_SkinMeshSelftest in the shared game-side file
 * does, so the names must resolve. create_f returns TGFX_NULL, and update_verts_f does nothing. */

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
