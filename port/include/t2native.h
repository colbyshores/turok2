#ifndef T2NATIVE_H
#define T2NATIVE_H
/* Turok 2 host-side bridge to the Turok 1 state-driven renderer (tgfx_*). */

/* parse-once renderer debug env, read by the GL material-bind path (gl/05_material.inc) */
int t2_native_env_f3pt(void);
int t2_native_env_point(void);
/* todo-20 HAL Phase 4 A/B arms, same parse-once pattern and the same readers (gl/05_material.inc,
 * plus t2_native_env_texgentrunc in the CPU-baked clipv_uv of gl/07_draw_mesh.inc). All are
 * VALUE-parsed (strtol) and default 0 = OFF. Every one of them must be stubbed in
 * port/tests/t2_vp_harness.c, which links t2_native WITHOUT this TU. */
int t2_native_env_qlit(void);          /* T2_QLIT: shade byte quantisation (u_qlit) */
int t2_native_env_qfog(void);          /* T2_QFOG: fog byte quantisation (u_qfog) */
int t2_native_env_texgentrunc(void);   /* T2_TEXGENTRUNC: texgen uv trunc on the S10.5 grid */

/* frame/state */
void T2R_FrameBegin(void);
void T2R_FrameBuildEnd(void);
void T2R_SetRenderModeCase(int id, unsigned int word);
void T2R_SetRenderModeWord(unsigned int word, int render_id);
void T2R_SetCombineModeId(int id);
void T2R_SetPrimColor(int m, int r, int g, int b, int a);
void T2R_SetEnvColor(int r, int g, int b, int a);
void T2R_SetFogColor(int r, int g, int b, int a);
void T2R_SetFogPosition(int min, int max);
void T2R_SetGeometryMode(unsigned int clear_bits, unsigned int set_bits);
void T2R_SetCycleType(int cyc_word);
void T2R_SetTextureFilter(unsigned int filter);
void T2R_SetTextureLOD(unsigned int lod);
void T2R_SetTextureLUT(unsigned int lut);
void T2R_SetAlphaCompare(unsigned int ac);
void T2R_SetBlendColor(int r, int g, int b, int a);
void T2R_SetDepthSource(int prim);
void T2R_SetTextureScale(int scaleS, int scaleT, int level, int tile, int on);
void T2R_LoadMatrix(const void *mtx);
void T2R_LoadProjection(const void *mtx);
void T2R_SetViewport(int x, int y, int w, int h);
void T2R_SetViewportN64(const short vscale[4], const short vtrans[4]);
void T2R_SetScissor(int x0, int y0, int x1, int y1);
void T2R_SetLookAt(const void *lookat);
void T2R_Lights1(const void *lights1);
void T2R_NumLights(int n);
void T2R_Light(int index, const void *light);
void T2R_SetFillColor(unsigned int packed5551);
void T2R_FillRectRaw(unsigned int w0, unsigned int w1);
void T2R_DepthClearRectRaw(unsigned int w0, unsigned int w1);
void T2R_StageDepthClear(void);
void T2R_ClearDepthRectPixels(int x0, int x1, int y0, int y1);
void T2R_ClearFrame(int depth, unsigned int color5551);
void T2R_SetFrameClear(unsigned int fill5551, int depth);
void T2R_DrawTint(unsigned int rgba_bytes);
void T2R_InvalidateModeCache(void);
void T2R_CacheBlockFreed(const void *data, int size);   /* CCache frees data[size]: drop what was decoded from it */

/* material / textures / models */
int  T2R_SetupMaterial(void *material, int pass);
void T2R_TextureLoadResource(void *node, int frame, int palette, int scaleS, int scaleT, int wrapS, int wrapT, int mode);
void T2R_TextureOff(void);
void T2R_StagePart(void *part_desc, const void *matrix, int segment, const void *lights, const void *textures, int scaleS, int scaleT, int pass);
void T2R_DrawModel(void **resource, void *matrix, int segment, void *lights, void *textures, int lod, int pass);
void T2R_DrawModelFlat(int alpha, void **resource, void *matrix, int segment, void *lights, void *textures, int lod);
void T2R_DrawModelShared(void **resource, void *matrix, int segment, void *lights, void *textures, int lod, int pass);
void T2R_DrawShadowQuad(void *matrix, int pass, int alpha);
void T2R_DecalBegin(void);
void T2R_DrawDecalQuad(void);
void T2R_BeginDeferredAlpha(void);
void T2R_EndDeferredAlpha(void);

/* model stream helpers (used by Model_Decompress / ModelSweep) */
unsigned int T2Model_PackedLength(const unsigned char *packed);
unsigned int T2Model_PackedVertexCount(const unsigned char *packed);

/* dynamic / 2D */
typedef struct T2RVtx { float x, y, z, u, v; unsigned char rgba[4]; } T2RVtx;
void T2R_DrawTris(const T2RVtx *v, int nv, int prim);
void T2R_DrawLine3D(const T2RVtx *a, const T2RVtx *b, unsigned int rgba);
void T2R_DrawFillPixels(int x0, int y0, int x1, int y1, unsigned int rgba);
void T2R_DrawTexRectPixels(int x0, int y0, int x1, int y1, float s0, float t0, float dsdx, float dtdy,
                           unsigned int rgba, int mirror_s, int mirror_t, int clamp_s, int clamp_t, int point_sample);

/* raw command helpers used while converting the remaining emitters */
void T2R_RawPrimColor(unsigned int w1);
void T2R_RawEnvColor(unsigned int w1);
void T2R_RawFogColor(unsigned int w1);
void T2R_RawFillColor(unsigned int w0, unsigned int w1);
void T2R_RawTexRect(unsigned int w0, unsigned int w1, unsigned int w2, unsigned int w3);
void T2R_RawGeometryMode(unsigned int w0, unsigned int w1);
void T2R_RawTextureScale(unsigned int w0, unsigned int w1);

/* render-mode selftest (TUROK_SELFTEST=rendermodes): 31 ids x AA/RA x fog on/off word golden,
 * tail-selector matrix, pinned id-28 word, id-31 rejection. Returns the failure count. */
int T2R_RenderModesSelftest(void);
/* texture selftest (TUROK_SELFTEST=tex, todo-13): CI4+IA16 baseline LoadBlock clamp dims
 * (64x64->32, 128x32->16, 32x128->64, unchanged shapes, >4096 no-clamp rule), the env decision
 * table (default ON, T2_BASELINE_IA16=0 / T2_FULL_IA16=1 opt out), and the HUD kind-1 mask
 * contract (NULL mask fails the decode). Pure; returns the failure count. */
int T2R_TextureSelftest(void);
/* decoder selftest (TUROK_SELFTEST=decoder, todo-18): unified packed-stream decode core --
 * scanner semantics (terminator-inclusive length, cnt==0->32), core invariants (ni==3*ntri),
 * tri-pair lookahead, invalid-slot skip, unknown-opcode skip, bone latch at load, MODIFYVTX
 * copy-on-write + load-source lineage (shade count = loads), int64 UV width boundary, the static
 * int16 clamp map (separate case), and the flag==0 pad contract. Pure (no GL); returns failures. */
int T2R_DecoderSelftest(void);
/* skinmesh selftest (TUROK_SELFTEST=skinmesh, todo-19): retained FLOAT skinned mesh path --
 * create_f atomic falsifiers, fmt-tagged dedup + planted cross-format collision, wrong-format
 * update no-ops, AABB refresh + two-instance isolation, shared UV expression, claim table,
 * ctx-hash rules, T2_SKIN_MESH parse, and retained-upd vs dyn-expansion bit identity (modes
 * 0/1/2). Needs the GL backend live; stages nothing. */
int T2R_SkinMeshSelftest(void);
/* CPU-lighting / TEXGEN selftest (TUROK_SELFTEST=lit, todo-20): the shared T2_* value-parse contract
 * (unset/0/garbage = OFF), the mode-0 shade rounding vectors (baseline per-light TRUNCATION vs the
 * port's single round-half-up, incl. the falsifier that the two never differ by more than 1) and the
 * texgen S10.5 trunc grid (trunc BEFORE /32 and the tile-width divide, toward zero, mult==0, the
 * half-texel bias). Pure (no GL, no capture, no environment); returns the failure count. The
 * TUROK_NATIVE_LITZERO half of the same word is tgfx_lightzero_selftest() in tgfx_common.c. */
int T2R_LightSelftest(void);
/* combine-selector selftest (TUROK_SELFTEST=recipes, todo-21 HAL Phase 5): re-decodes the 42 pinned
 * raw G_SETCOMBINE words with an independent C implementation and compares against the GENERATED
 * table port/src/t2_cc_selectors.c, then pins the facts the migration depends on — case 30's
 * fall-through stores case 31's word, the 18 rows whose raw d slot is 7 normalize to G_CCMUX_0 (31)
 * not COMBINED_ALPHA, id 35 is the kind-4/5 two-tile LOD blend (alpha = prim.a), the TEXEL1 /
 * LOD_FRACTION row sets, and the setter round-trip. Pure (no GL, no capture); returns failures. */
int T2R_CcSelectorsSelftest(void);
/* pure material-tail render-mode selector (decision tree extracted from T2R_SetupMaterial) */
int t2_pick_tail_enum(int mat_flags, int gBlendState, int gRenderZModeInter, int gRenderImageRead);

void T2R_HudFillRect(int x0, int y0, int x1, int y1, int r, int g, int b, int a);
void T2R_HudDrawTile(int kind, const void *img, const void *mask, int tw, int th,
                     float x, float y, float dw, float dh, float u0, float v0, float u1, float v1);

#endif
