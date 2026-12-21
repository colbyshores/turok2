/* === 07_draw_mesh.inc -- part of tgfx_gl.c (SINGLE TRANSLATION UNIT). ===
 * The CPU near clip, pre-projection and tgfx_draw_mesh_mvp.
 * Not a header; the include order in the host file is load-bearing. */
/* ============================ CPU near clip ============================
 * A world section whose vertices cross the eye plane (w <= 0) cannot be submitted to GL or PICA
 * as an indexed triangle list: a behind-the-eye vertex projects to a point at infinity and the
 * two front vertices plus it rasterise as a wedge across the whole screen (mesh handle 8 at
 * warp 0, wmin = -153.8, changed 108,481 px of a 640x480 frame). On STRADDLE the triangles are
 * cut on the plane tgfx_clip_near_tri uses (TGFX_NEAR_GB) and the cut vertices carry
 * interpolated uv and colour; on BEHIND the draw is dropped.
 * The clipped vertices go out as clip-space positions with the real w under an identity MVP, so
 * the vertex stage does the perspective divide and the fog factor on the same z/w. That is why
 * a_pos is a vec4 and why u_texScale is forced to 1 on this path (the uv is pre-multiplied).
 * (vault: turok/findings/pd-revision-3-native-near-clip) */

static void attribs_clip(void) {
    glEnableVertexAttribArray(0); glEnableVertexAttribArray(1); glEnableVertexAttribArray(2);
    glVertexAttribPointer(0, 4, GL_FLOAT,         GL_FALSE, sizeof(ClipVtx), (void*)0);
    glVertexAttribPointer(1, 2, GL_FLOAT,         GL_FALSE, sizeof(ClipVtx), (void*)16);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE,  sizeof(ClipVtx), (void*)24);
}

static void clipv_lerp(ClipVtx *o, const ClipVtx *a, const ClipVtx *b, float t)
{
    o->x = a->x + t * (b->x - a->x);
    o->y = a->y + t * (b->y - a->y);
    o->z = a->z + t * (b->z - a->z);
    o->w = a->w + t * (b->w - a->w);
    o->u = a->u + t * (b->u - a->u);
    o->v = a->v + t * (b->v - a->v);
    for (int k = 0; k < 4; k++)
        o->c[k] = (unsigned char)((float) a->c[k] + t * ((float) b->c[k] - (float) a->c[k]) + 0.5f);
}

/* Sutherland-Hodgman on one triangle against `d = z + w*(1+GB) >= 0`. Returns 0 (all behind) or 3/4.
 * Deliberately the same predicate AND the same edge walk as tgfx_clip_near_tri (port/src/tgfx_common.c),
 * which the self-test proves; this copy only adds the attribute interpolation that function leaves to
 * the caller. */
static int clipv_tri(const ClipVtx in[3], ClipVtx out[4])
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
            const float t = d[e] / (d[e] - d[e2]);
            clipv_lerp(&out[np], &in[e], &in[e2], t);
            np++;
        }
    }
    return (np >= 3) ? np : 0;
}

/* CPU-side uv for one vertex: the vertex shader's three branches, in C. The near-clip and
 * pre-projection paths both submit pre-scaled uv under u_texScale = 1, so both must also clear
 * u_texgen for the draw; otherwise the shader's TEXGEN branch (which ignores the attribute)
 * recomputes uv from the live look-at axes with the wrong scale. */
static void clipv_uv(ClipVtx *o, const TGfxVtxN64 *v, const TGfxMaterial *mat,
                     float ts, float tt, float qs, float qt, float steps, float stept,
                     float biasS, float biasT)
{
    if (mat && (mat->key.flags & TGFX_MF_TEXGEN) && s_tg_valid) {
        /* Mirrors the shader: dot(raw int8 normal, look-at axis) / 127, clamp, (d+1)/4 * tex_scale.
         * `* 65536` for the same reason as in the shader: the texgen path has no `>>16`, so the /65536
         * baked into tex_scale is undone here. */
        const float n0 = (float) v->cn.nrm[0], n1 = (float) v->cn.nrm[1], n2 = (float) v->cn.nrm[2];
        float d0 = (n0 * s_lookat[0][0] + n1 * s_lookat[0][1] + n2 * s_lookat[0][2]) / 127.0f;
        float d1 = (n0 * s_lookat[1][0] + n1 * s_lookat[1][1] + n2 * s_lookat[1][2]) / 127.0f;
        if (d0 < -1.0f) d0 = -1.0f; else if (d0 > 1.0f) d0 = 1.0f;
        if (d1 < -1.0f) d1 = -1.0f; else if (d1 > 1.0f) d1 = 1.0f;
        /* The half-texel offset also applies to the generated uv: 0.5 in U units before the /width
         * normalisation, i.e. a 0.5/texW bias on the normalised coordinate (biasS/biasT). */
        if (t2_native_env_texgentrunc()) {
            /* todo-20 S3: the CPU twin of the shader's u_qtexgen branch. This path feeds the
             * near-clip-straddle and pre-projection fans, which clear u_texgen for the draw, so the
             * value baked HERE is what lands -- fixing only the shader would leave clipped
             * reflect-map draws un-truncated. `steps`/`stept` are 1/(32*texW) (the same value the
             * shader gets as u_uvStep) and qs/qt are tex_q = multU/65536. */
            o->u = turok_uv_cpu_texgen((d0 + 1.0f) * 0.25f, qs * 65536.0f, steps, biasS);
            o->v = turok_uv_cpu_texgen((d1 + 1.0f) * 0.25f, qt * 65536.0f, stept, biasT);
        } else {
            o->u = (d0 + 1.0f) * 0.25f * ts * 65536.0f + biasS;
            o->v = (d1 + 1.0f) * 0.25f * tt * 65536.0f + biasT;
        }
        return;
    }
    o->u = turok_uv_cpu((float) v->s, qs, ts, steps, biasS);
    o->v = turok_uv_cpu((float) v->t, qt, tt, stept, biasT);
}

/* Float (fmt 1) counterpart (todo-19 D-P3-5): the SAME per-axis expression via turok_uv_cpu,
 * reading the mesh's own UNQUANTISED float uv. No TEXGEN branch: the float format carries no
 * normal, and the skinned path keeps TEXGEN parts on the dyn path (t2native_render.c carve-out),
 * so a TEXGEN material never reaches a fmt-1 mesh; if one ever did the mesh's own uv is used —
 * a documented behavior delta, not a silent reinterpretation. */
static void clipv_uv_f(ClipVtx *o, const TGfxVtxDyn *v, const TGfxMaterial *mat,
                       float ts, float tt, float qs, float qt, float steps, float stept,
                       float biasS, float biasT)
{
    (void)mat;
    o->u = turok_uv_cpu(v->u, qs, ts, steps, biasS);
    o->v = turok_uv_cpu(v->v, qt, tt, stept, biasT);
}

/* Transform every vertex once, clip triangle by triangle, fan the results. Returns vertex count. */
static int build_clipped(int i, const TGfxMaterial *mat, const float *mp, ClipVtx **out)
{
    static ClipVtx *s_tv, *s_out;
    static int s_tvcap, s_outcap;
    GlMesh *gm = &s_meshes[i];
    int nv = gm->nverts, ni = gm->nindices, t, nout = 0;
    const float ts = mat ? mat->tex_scale_s : 0.0f, tt = mat ? mat->tex_scale_t : 0.0f;
    /* The per-vertex UV truncation must also hold on the clipped path, which computes uv on the CPU:
     * u = floor(s*q)/(32*width) instead of s*tex_scale. */
    const float qs = mat ? mat->tex_q_s : 0.0f, qt = mat ? mat->tex_q_t : 0.0f;
    const float steps = (qs != 0.0f) ? ts / qs : ts, stept = (qt != 0.0f) ? tt / qt : tt;
    float biasS, biasT;

    uv_bias_for(mat, &biasS, &biasT);

    if (nv <= 0 || ni < 3 || !gm->verts || !gm->indices || !mp) return 0;
    if (nv > s_tvcap) {
        ClipVtx *p = (ClipVtx *) realloc(s_tv, (size_t) nv * sizeof(ClipVtx));
        if (!p) return 0;
        s_tv = p; s_tvcap = nv;
    }
    /* fmt-aware readback (todo-19): fmt 0 = TGfxVtxN64, fmt 1 = float (TGfxVtxDyn). Same
     * transform, same uv expression (turok_uv_cpu), same rgba — only the storage differs. */
    const int fmt = gm->fmt;
    const TGfxVtxN64 *sv = (const TGfxVtxN64 *)gm->verts;
    const TGfxVtxDyn  *fv = (const TGfxVtxDyn *)gm->verts;
    for (int k = 0; k < nv; k++) {
        const float px = (fmt == 1) ? fv[k].x : (float) sv[k].x;
        const float py = (fmt == 1) ? fv[k].y : (float) sv[k].y;
        const float pz = (fmt == 1) ? fv[k].z : (float) sv[k].z;
        ClipVtx *o = &s_tv[k];
        /* Apply the X aspect adjustment before clipping, so clip and depth are computed on the same x
         * the transform stores. */
        o->x = px * mp[0] + py * mp[4] + pz * mp[8]  + mp[12];
        o->y = px * mp[1] + py * mp[5] + pz * mp[9]  + mp[13];
        o->z = px * mp[2] + py * mp[6] + pz * mp[10] + mp[14];
        o->w = px * mp[3] + py * mp[7] + pz * mp[11] + mp[15];
        o->x = aspect_adjust_x(o->x, o->w);
        if (fmt == 1) clipv_uv_f(o, &fv[k], mat, ts, tt, qs, qt, steps, stept, biasS, biasT);
        else          clipv_uv (o, &sv[k], mat, ts, tt, qs, qt, steps, stept, biasS, biasT);
        memcpy(o->c, (fmt == 1) ? (const void *)fv[k].rgba : (const void *)sv[k].cn.rgba, 4);
    }
    {   /* worst case: every triangle fans to two, i.e. 6 output vertices per input triangle */
        const int need = (ni / 3) * 6 + 6;
        if (need > s_outcap) {
            ClipVtx *p = (ClipVtx *) realloc(s_out, (size_t) need * sizeof(ClipVtx));
            if (!p) return 0;
            s_out = p; s_outcap = need;
        }
    }
    for (t = 0; t + 2 < ni; t += 3) {
        ClipVtx in[3], cl[4];
        int np, idx[6], nf;
        for (int k = 0; k < 3; k++) {
            const int vi = gm->indices[t + k];
            if (vi < 0 || vi >= nv) { np = 0; break; }
            in[k] = s_tv[vi];
            np = 1;
        }
        if (np != 1) continue;
        if (tgfx_clipcensus_on()) {
            /* Classify the SOURCE triangle with the clipper's own predicate before the clip touches
             * it: straddle (cut here), shell (all out, all w>0 - what the baselines would have drawn
             * at near depth) or behind (all out, some w<=0 - the interpreter rejects these too). */
            float cd[3], cw[3];
            for (int k = 0; k < 3; k++) {
                cd[k] = in[k].z + in[k].w * (1.0f + TGFX_NEAR_GB);
                cw[k] = in[k].w;
            }
            /* mesh= is the 1-based TGfxMesh handle, the same number tgfx_clipcensus_meshdrop reports.
             * `i` here is the 0-based s_meshes[] index (i = (int)m - 1), and it is also what [mesh]
             * rows from TUROK_NATIVE_MESHLOG print, so a census mesh=N line matches meshlog mesh=N-1. */
            tgfx_clipcensus_tri(cd, cw, mp, i + 1, t / 3, gm->fmt);
        }
        np = clipv_tri(in, cl);
        /* Fan, do not append the polygon: a 4-vertex (quad) clip result must become two triangles.
         * Appending 4 vertices to a GL_TRIANGLES list drops half the quad and shifts every following
         * triangle's vertex alignment by one (tgfx_clip_fan_indices, turok_gfx.h).
         * (vault: turok/findings/near-clip-quad-fan-triangle-list-alignment) */
        nf = tgfx_clip_fan_indices(np, idx);
        for (int k = 0; k < nf; k++) s_out[nout++] = cl[idx[k]];
    }
    *out = s_out;
    return nout;
}

/* ============================ Pre-projection ============================
 * Two draws can land at the same depth (the world's second pass and a dynamic draw, both z/w =
 * 0.995425 to six digits) and the tie is decided by ULPs. The engine projects on the CPU with a
 * fixed `ob . MP[:,c]` float expression; letting GL evaluate the MVP product rounds
 * differently, so the same content resolves differently. Computing the position here with the
 * engine's expression and handing GL a pre-projected clip-space vec4 under an identity MVP
 * makes `u_mvp * a_pos` the identity, so gl_Position, the perspective divide, the fog factor
 * and the written depth are bit-identical to the CPU values. A non-tie pixel cannot change.
 * This is also the shape the PICA backend needs and what the CPU near clipper consumes.
 * (vault: turok/findings/p1-depth-parity-preprojection) */

/* Transform + expand a mesh to a pre-projected vertex list (index order preserved, NO clipping).
 * The transform and the uv maths are the same expressions build_clipped uses above. */
static int build_projected(int i, const TGfxMaterial *mat, const float *mp, ClipVtx **out)
{
    static ClipVtx *s_tv, *s_out;
    static int s_tvcap, s_outcap;
    GlMesh *gm = &s_meshes[i];
    const int nv = gm->nverts, ni = gm->nindices;
    const float ts = mat ? mat->tex_scale_s : 0.0f, tt = mat ? mat->tex_scale_t : 0.0f;
    const float qs = mat ? mat->tex_q_s : 0.0f, qt = mat ? mat->tex_q_t : 0.0f;
    const float steps = (qs != 0.0f) ? ts / qs : ts, stept = (qt != 0.0f) ? tt / qt : tt;
    float biasS, biasT;

    if (nv <= 0 || ni < 3 || !gm->verts || !gm->indices || !mp) return 0;
    uv_bias_for(mat, &biasS, &biasT);
    if (nv > s_tvcap) {
        ClipVtx *p = (ClipVtx *) realloc(s_tv, (size_t) nv * sizeof(ClipVtx));
        if (!p) return 0;
        s_tv = p; s_tvcap = nv;
    }
    if (ni > s_outcap) {
        ClipVtx *p = (ClipVtx *) realloc(s_out, (size_t) ni * sizeof(ClipVtx));
        if (!p) return 0;
        s_out = p; s_outcap = ni;
    }
    /* fmt-aware readback (todo-19), same rule as build_clipped. */
    const int fmt = gm->fmt;
    const TGfxVtxN64 *sv = (const TGfxVtxN64 *)gm->verts;
    const TGfxVtxDyn  *fv = (const TGfxVtxDyn *)gm->verts;
    for (int k = 0; k < nv; k++) {
        const float px = (fmt == 1) ? fv[k].x : (float) sv[k].x;
        const float py = (fmt == 1) ? fv[k].y : (float) sv[k].y;
        const float pz = (fmt == 1) ? fv[k].z : (float) sv[k].z;
        ClipVtx *o = &s_tv[k];
        /* The association of the sum matters: `ob . MP[:,c]` as written, then the X aspect adjustment
         * x = (ofs*w + x) * scale / ratio. */
        o->x = px * mp[0] + py * mp[4] + pz * mp[8]  + mp[12];
        o->y = px * mp[1] + py * mp[5] + pz * mp[9]  + mp[13];
        o->z = px * mp[2] + py * mp[6] + pz * mp[10] + mp[14];
        o->w = px * mp[3] + py * mp[7] + pz * mp[11] + mp[15];
        o->x = aspect_adjust_x(o->x, o->w);
        if (fmt == 1) clipv_uv_f(o, &fv[k], mat, ts, tt, qs, qt, steps, stept, biasS, biasT);
        else          clipv_uv (o, &sv[k], mat, ts, tt, qs, qt, steps, stept, biasS, biasT);
        memcpy(o->c, (fmt == 1) ? (const void *)fv[k].rgba : (const void *)sv[k].cn.rgba, 4);
    }
    for (int t = 0; t < ni; t++) {
        const int vi = gm->indices[t];
        if (vi < 0 || vi >= nv) return 0;      /* malformed index list: caller falls back */
        s_out[t] = s_tv[vi];
    }
    *out = s_out;
    return ni;
}

/* Near-plane handling in tgfx_draw_mesh_mvp: a mesh entirely behind the eye is dropped and a
 * straddling one is cut on the plane by the CPU (build_clipped), as the PICA backend must. */

/* mp is a row-major float[4][4] flattened (mp[c*4+r] == MP[c][r]), uploaded with GL_FALSE
 * (column-major) so GLSL sees M[c][r] == MP[c][r] and out[r] = sum_c MP[c][r]*v[c], the same
 * clip-space vertex the RSP computes. (vault: turok/findings/game-fed-transform-seam) */
void tgfx_draw_mesh_mvp(TGfxMesh m, const TGfxMaterial *mat, const float *mp,
                        const int evp[4], const int esc[4]) {
    int i = (int)m - 1;
    if (!s_inited) tgfx_init();
    if (!s_prog) return;
    if (mesh_skipped(i)) return;
    watch_proj = 0;
    if (mat) tgfx_bind_material(mat);   /* render state + texture + prim/env (dedups on key) */
    /* The per-draw depth decision is applied per draw, not per bind (see tgfx_set_depth_state in
     * turok_gfx.h); it overrides the bind path's depth guess from the render-mode id, since
     * ZMODE and Z_BUFFER are not expressible there. */
    apply_depth_state();
    meshlog_draw(i, mat, mp);           /* filtered per-mesh/per-draw trace, with the depth state */
    /* Bind the program if nothing has yet; bind_material already bound it via set_frame_uniforms
     * unless it de-duped. */
    if (!s_native_prog_bound) { glUseProgram(s_prog); s_native_prog_bound = 1; }
    if (idbuf_on()) {
        /* the ID pass must be a painter's algorithm: no blending (it would mix the codes) and
         * depth WRITES on, so the frontmost surface is what the capture reads. */
        glDisable(GL_BLEND);
        glEnable(GL_DEPTH_TEST);
        glDepthMask(GL_TRUE);
        if (s_u_idc >= 0)
            glUniform4f(s_u_idc, (float)(i & 0xff) / 255.0f, (float)((i >> 8) & 0xff) / 255.0f,
                        160.0f / 255.0f, 1.0f);
    } else if (s_u_idc >= 0) {
        glUniform4f(s_u_idc, 0.0f, 0.0f, 0.0f, 0.0f);
    }
    if (s_u_mvp >= 0 && mp) glUniformMatrix4fv(s_u_mvp, 1, GL_FALSE, mp);
    /* Re-upload even when bind() de-duped: the light/fog state is per FRAME, not per key. */
    upload_material_uniforms(mat);
    if (i < 0 || i >= s_nmesh || !s_meshes[i].used) return;
    /* Classify against the eye plane before touching the GPU. BEHIND is invisible and dropped (35
     * of 126 draws at warp 6000); STRADDLE must be clipped. */
    {
        const int near_state = tgfx_mesh_near_state(m, mp);
        ClipVtx *clipv = NULL;
        int nclip = 0;
        if (near_state == TGFX_NEAR_BEHIND) {
            tgfx_clipcensus_meshdrop(0, m, mp);   /* inert unless TUROK_CLIPCENSUS is set */
            return;
        }
        if (near_state == TGFX_NEAR_STRADDLE) {
            nclip = build_clipped(i, mat, mp, &clipv);
            if (nclip < 3) return;                 /* nothing survived the clip */
            if (s_u_mvp >= 0) {                    /* clip-space positions -> identity MVP */
                float id[16]; mat_identity(id);
                glUniformMatrix4fv(s_u_mvp, 1, GL_FALSE, id);
            }
            if (s_u_texScale >= 0) glUniform2f(s_u_texScale, 1.0f, 1.0f);
            upload_uv_uniforms(NULL, 1.0f, 1.0f);   /* CPU-computed uv */
            if (s_u_uvBias >= 0) glUniform2f(s_u_uvBias, 0.0f, 0.0f);   /* baked into ClipVtx uv */
            if (s_u_texgen >= 0) glUniform1i(s_u_texgen, 0);            /* uv baked above (clipv_uv) */
        }
        s_clipv = clipv; s_nclip = nclip;
    }
    if (s_nclip < 3 && mp && s_meshes[i].ibo) {
        /* Pre-projection (build_projected): project on the CPU and submit clip space under an identity
         * MVP, so a depth tie against another draw resolves by the same numbers. */
        ClipVtx *clipv = NULL;
        const int np = build_projected(i, mat, mp, &clipv);
        if (np >= 3) {
            s_clipv = clipv; s_nclip = np; watch_proj = 1;
            if (s_u_mvp >= 0) { float id[16]; mat_identity(id); glUniformMatrix4fv(s_u_mvp, 1, GL_FALSE, id); }
            if (s_u_texScale >= 0) glUniform2f(s_u_texScale, 1.0f, 1.0f);
            upload_uv_uniforms(NULL, 1.0f, 1.0f);
            if (s_u_uvBias >= 0) glUniform2f(s_u_uvBias, 0.0f, 0.0f);   /* baked into ClipVtx uv */
            if (s_u_texgen >= 0) glUniform1i(s_u_texgen, 0);            /* uv baked by clipv_uv */
        }
    }
    if (s_nclip < 3) {
        /* Per-DRAW UV uniforms for the unclipped path: a de-duped bind may have skipped
         * set_frame_uniforms, so the previous draw's quantizer/scale/textgen could still be
         * bound (a clip/project draw above clears u_texgen for the whole draw). */
        float ts = mat ? mat->tex_scale_s : 0.0f, tt = mat ? mat->tex_scale_t : 0.0f;
        if (s_u_texScale >= 0) glUniform2f(s_u_texScale, ts, tt);
        upload_uv_uniforms(mat, ts, tt);
        upload_uv_bias(mat);
        if (s_u_texgen >= 0)
            glUniform1i(s_u_texgen, ((mat && (mat->key.flags & TGFX_MF_TEXGEN) && s_tg_valid) ? 1 : 0));
    }
    /* The native draw gives the context back as it found it: it saves and restores the VAO,
     * array-buffer binding, scissor and cull state. Another renderer's VAO binding persists across
     * its draws, so leaving ours bound would leave its later draws without attribute state and
     * they would emit nothing (a fully black world).
     * (vault: turok/findings/native-gl-state-ownership-and-per-mesh-ab) */
    {
        GLint prev_vao = 0, prev_abuf = 0, box[4], prev_vp[4];
        GLboolean prev_sc, prev_cull;
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_abuf);
        glGetIntegerv(GL_SCISSOR_BOX, box);
        glGetIntegerv(GL_VIEWPORT, prev_vp);
        prev_sc = glIsEnabled(GL_SCISSOR_TEST);
        /* Own the clip rect: apply this draw's EFFECTIVE viewport and scissor (todo 16 — the
         * record's own rects classified by the replay, not the build-time globals, which the
         * game loop leaves at the main camera's full-target rect). The zero-viewport fallback
         * already ran in the replay helper, so evp always has a positive extent in the FIXED arm;
         * the control arm (tgfx_native_vpscg_control) reproduces the PRE-FIX executor instead: a
         * degenerate global SKIPPED glViewport and a degenerate scissor DISABLED the scissor test. */
        if (evp[2] > 0 && evp[3] > 0) glViewport(evp[0], evp[1], evp[2], evp[3]);
        /* A w<=0||h<=0 scissor means CLIP-ALL (todo 16 §4.2: N64 truth — a squeezed-out scissor
         * draws nothing, for 3D AND screen-space records alike). The test runs BEFORE glScissor:
         * a negative extent is UB there. GL clips a box that overflows the target on its own,
         * so origins/extents need no extra clamp (the baseline clamps nothing). */
        if (esc[2] <= 0 || esc[3] <= 0) {
            if (tgfx_native_vpscg_control) glDisable(GL_SCISSOR_TEST);
            else { glEnable(GL_SCISSOR_TEST); glScissor(0, 0, 0, 0); }
        } else {
            glEnable(GL_SCISSOR_TEST);
            glScissor(esc[0], esc[1], esc[2], esc[3]);
        }
        /* Back-face culling: the mesh builder publishes TGFX_MF_CULL_BACK from the section's
         * MATERIAL_TWO_SIDED bit. The RDP culls per `geometry_mode & G_CULL_BOTH`, testing in NDC
         * `cross = (v1-v2)x(v3-v2)` on the /w coordinates and dropping `cross >= 0` for G_CULL_BACK.
         * The clip-to-window transform flips y, which negates that cross, so the faces kept are
         * CCW-positive in window space, which is GL's default front face. ENABLE + GL_BACK + GL_CCW
         * reproduces the test without touching the vertex order; GL_CW and GL_FRONT were A/B'd and
         * rejected.
         * (vault: turok/findings/p1-cull-back-is-published-and-never-consumed) */
        prev_cull = glIsEnabled(GL_CULL_FACE);
        if (mat && (mat->key.flags & TGFX_MF_CULL_BACK)) {
            glEnable(GL_CULL_FACE);
            glCullFace(GL_BACK);
            glFrontFace(GL_CCW);
        } else {
            glDisable(GL_CULL_FACE);
        }
        glBindVertexArray(s_vao);
        if (s_nclip >= 3) {
            /* the CPU-clipped fan, straight from the dynamic VBO */
            glBindBuffer(GL_ARRAY_BUFFER, s_dyn_vbo);
            glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)((size_t) s_nclip * sizeof(ClipVtx)), s_clipv, GL_STREAM_DRAW);
            attribs_clip();
            glDrawArrays(GL_TRIANGLES, 0, s_nclip);
        } else {
            glBindBuffer(GL_ARRAY_BUFFER, s_meshes[i].vbo);
            /* fmt-aware attribs (todo-19): the float mesh VBO carries the TGfxVtxDyn 24-B layout,
             * which is exactly what attribs_dyn describes. */
            if (s_meshes[i].fmt == 1) attribs_dyn(); else attribs_static();
            if (s_meshes[i].ibo) {
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, s_meshes[i].ibo);
                glDrawElements(GL_TRIANGLES, s_meshes[i].index_count, GL_UNSIGNED_SHORT, (void*)0);
            }
        }
        s_wclipv = s_clipv; s_wnclip = s_nclip;   /* pixwatch_cover reads what was submitted */
        s_clipv = NULL; s_nclip = 0;
        /* List the covering triangles of every mesh drawn on the watch frame (see pixwatch_covall). The
         * union over the frame is the candidate set the pixel's depth stack is built from, in draw
         * order. fl/amask/edge are printed too: a mesh whose covering fragment leaves no trace (no
         * colour, no depth) was discarded, and the only discard rules are the alpha threshold and the
         * edge rule. */
        if (pixwatch_covall()) {
            fprintf(stderr, "[coverall] M%d cc=%u rm=%u fl=%08x amask=%d edge=%d ref=%.3f dst=%d,%d,%d,%d,%d\n",
                    i + 1, mat ? mat->key.combine : 0u, mat ? mat->key.render : 0u,
                    mat ? mat->key.flags : 0u,
                    (mat && (mat->key.flags & TGFX_MF_ALPHA_MASK)) ? 1 : 0, s_tex_edge, s_alphaRef,
                    s_depth_test, s_depth_update, s_depth_compare, s_depth_src_prim, (int) s_zmode);
            pixwatch_cover(&s_meshes[i], i, mat, mp, evp);
        }
        /* hand the context back (VAO restore also restores the element-buffer binding). The
         * viewport is restored too (todo 16): the context is shared with other renderers, and
         * the old code leaked a per-draw viewport into their later draws. */
        glScissor(box[0], box[1], box[2], box[3]);
        if (prev_sc) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
        glViewport(prev_vp[0], prev_vp[1], prev_vp[2], prev_vp[3]);
        /* hand the cull state back too: other renderers cull by not submitting, so leaving
         * GL_CULL_FACE on would drop their back faces */
        if (prev_cull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
        glBindVertexArray((GLuint) prev_vao);
        glBindBuffer(GL_ARRAY_BUFFER, (GLuint) prev_abuf);
    }
    pixwatch_draw('M', i, mat, mp, evp);
}

