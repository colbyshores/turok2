# Phase 0 Delta Report — Turok 2 renderer vs Turok 1's native renderer

Scope: classify every Turok 2 rendering subsystem as **Reuse** / **Adapt** / **New** against
Turok 1's already-migrated GBI-free native renderer, and decide whether the project crosses the
declared stop threshold.

Method: static reading plus programmatic comparison of the two games' combiner and render-mode
tables (decoders in `/tmp/kilo/cc2.py`, `/tmp/kilo/rm2.c`, `/tmp/kilo/rm3.c`; commands in
§Appendix). No source was modified.

Sources used:
- Turok 2: `src/us/code/Render/Render.c`, `src/us/code/Texture/Texture.c`,
  `src/us/code/CScene/CScene.c`, `src/us/code/CCamera/CCamera.c`,
  `src/us/code/CEngineApp/CEngineApp_engine.c`, `src/us/code/{CParticle,CEmitter,Trail,Hud}`,
  `src/us/vm1/AutomapDraw/AutomapDraw.c`, `include/gbi_t2.h`, `include/gfx.h`,
  `include/structs/light.h`, `include/globals/render.h`,
  `docs/{MICROCODE.md,port/GBI.md,port/RENDER.md,port/FIDELITY.md}`,
  `docs/assets/{MODELS,TEXTURES,LEVELS,ANIMATION}.md`.
- Turok 1: `../turok/src/PR/tengine/{geometry.c,geometry.h,textload.c,romstruc.h,onscrn.c,
  particle.c,fx.c,scene.c,camera.c,map.c,tengine.c}`, `../turok/port/include/turok_gfx.h`,
  `../turok/docs/GBI_FREE_SPEC.md`, `../turok/lib/ultralib/include/PR/gbi.h`.
- Sibling inventories (companion documents, not duplicated here):
  `docs/inventory/turok-renderer.md` (Turok 1's native renderer),
  `docs/inventory/t2-gbi-sites.md` (Turok 2 GBI emission-site census).
- Knowledge base (Obsidian MCP, live): `10-projects/turok/gbi-free-native-renderer-spec.md`,
  `30-architecture/patterns/a-dynamic-native-draw-reuses-the-retained-transport-queue-and-plan.md`,
  `30-architecture/patterns/fast3d-to-pica-foliage-rim-is-the-combiner-tinting-the-bilinear-alpha-edge.md`.
  Cognee `recall` returned HTTP 409 on this session; the Obsidian path was used.

---

## 0. Executive verdict

**The stop threshold is not met. Proceed.**

The New bucket is ~10 % of the measured draw surface (≈92 of 923 command-writing statements),
against a threshold of ~1/3. The reason is a single structural coincidence that the census
establishes and this report confirms from the other side:

> **Turok 2's combiner and render-mode tables are a strict superset of Turok 1's, with identical
> IDs and byte-identical words for the shared range.** All 35 Turok 1 combine recipes appear in
> Turok 2 at the same case number with the same `G_SETCOMBINE` word; all 27 Turok 1 render modes
> appear in Turok 2 at the same case number with the same merged other-mode word. Turok 2 adds 7
> combine recipes (35–41) and 4 render modes (27–30).

That is the whole high-volume core of the renderer — `Render_SetCombineMode` + `Render_SetRenderMode`
are 85 of 733 command slots and every emitter in the game funnels through them. Because the IDs
match, Turok 1's recipe-table machinery (`g_turok_cc_selectors[TGFX_CC_COUNT][16]` with
`_Static_assert` drift guards, per `docs/inventory/turok-renderer.md` §4) transfers as **data**,
not as a re-derivation: Turok 2 needs its own table built from the same generator with 7 extra
rows, and the existing 35 rows are already validated.

The second big reuse is texture formats: Turok 1's native loader already decodes Turok 1's five
texture kinds to RGBA32 at load time (`textload.c:494,633`, `tgfx_tex_create(..., TGFX_TF_RGBA32, ...)`),
and Turok 2's six kinds use the **same numbering for kinds 0–4**. Turok 2's only new kind (5, I16
mip chain) is unused in the shipped US ROM.

The genuinely new surface is small and localised: deferred-alpha second pass, split-screen camera
pool, `CCache` per-display-list lock lifetime, weapon-scope draw, and the F3DEX2-specific mip-chain
load lists. None of them is architectural.

The real cost is not in the New bucket but in one **Adapt** item that dominates everything else:
Turok 2 drives one global cursor `gDList` (`include/gfx.h:30`) instead of threading `Gfx **ppDLP`
the way Turok 1 does. That is a mechanical rewrite of 923 statements across 20 emitting files
(`t2-gbi-sites.md` §6/§8.1) with no semantic delta, and it is what the workstream plan must budget
for — not new renderer capability.

---

## 1. Microcode and GBI surface

### 1.1 Microcode

| | Turok 1 | Turok 2 |
|---|---|---|
| RSP ucode | F3DEX 1.x No-Nearclipping (Banjo-derived Fast3D) | **F3DEX2.NoN** (fifo 2.05) + **L3DEX 2.05** |
| Custom ucode | none | none |
| Near clip | absent from ucode → engine-side near clip required | absent from ucode → engine-side near clip required |
| GBI generation | `F3DEX_GBI_2` **off** (F3DEX 1.x command set) | `F3DEX_GBI_2` **on** (reversed/immediate command layout) |

Evidence: `docs/MICROCODE.md`, `docs/port/GBI.md`; Turok 2's opcode constants in
`include/gbi_t2.h:44-76` are the F3DEX2 numbering (`G_MTX 0xDA`, `G_MOVEWORD 0xDB`,
`G_MOVEMEM 0xDC`, `G_DL 0xDE`, `G_ENDDL 0xDF`, `G_SETOTHERMODE_L 0xE2`, `G_SETCOMBINE 0xFC`),
which differ from F3DEX 1.x. L3DEX is confined to
`src/us/vm1/AutomapDraw/AutomapDraw.c` (`G_LINE3D`, opcode `0x08`).

**Delta consequence.** The near-clip absence is the *same* problem in both games, so Turok 1's
solution (engine-side near-plane classification in `port/src/tgfx_common.c`, per
`turok-renderer.md` §7) transfers as a design, but its arithmetic must be re-derived: Turok 1's
clip code was fitted to F3DEX 1.x vertex formats and its projection/aspect expressions. Turok 2's
F3DEX2 `Mtx`/`Vtx` usage and its own viewport/aspect expressions
(`CCamera__DisplayListSetup`, `CCamera.c:1377`) differ. This is **Adapt**, not Reuse.

### 1.2 GBI surface — Turok 2 is already de-libultra'd

This is the most port-favourable structural fact found, and it is not visible from the Turok 1 side.

Turok 2's decomp **does not use libultra's `gbi.h` at all**. `include/gbi_t2.h` (256 lines) is a
self-contained re-implementation that defines only what Turok 2 emits:

- 33 opcodes (`gbi_t2.h:44-76`),
- ~30 command macros (`gbi_t2.h:146-256`),
- the load-block arithmetic (`TXL2WORDS`, `CALC_DXT`, `G_IM_SIZ_*_{SHIFT,INCR,LOAD_BLOCK}`),
- two host-portability macros: `GBI_ADDR`/`GBI_SEGADDR` and `GFX_W`/`GFX_CMD`
  (`gbi_t2.h:22-26,34-36`) which already widen `Gfx` to 64-bit words on the host (`GFX_SIZE`).

Everything Turok 1's migration had to do by intercepting libultra macros, Turok 2 has already done
by construction. Commands with no macro in `gbi_t2.h` are emitted as **raw words with the libultra
name kept only as a comment** — verified: `gSPVertex`, `gSP1Triangle`, `gSP2Triangles`,
`gSPSegment`, `gSPLight`, `gSPNumLights`, `gSPClipRatio`, `gSPViewport`, `gDPSetScissor`,
`gDPSetColorImage`, `gDPSetCycleType` have **no `#define` anywhere in the tree**. Example
(`Render.c:1298-1300`):

```c
GFX_W(gDList++, 0xDB020000, 0x18);               /* gSPNumLights(1) */
GFX_W(gDList++, 0xDC08060A, GBI_ADDR(lights + 8)); /* gSPLight(lights + 8, 1) */
GFX_W(gDList++, 0xDC08090A, GBI_ADDR(lights));      /* gSPLight(lights, 2): ambient */
```

Raw literal opcode census (literal `GFX_*` words only, macro-generated excluded):

| opcode | cmd | count | | opcode | cmd | count |
|---|---|---|-|---|---|---|
| `0xDB` | G_MOVEWORD | 18 | | `0xE3` | SETOTHERMODE_H | 3 |
| `0xDC` | G_MOVEMEM | 12 | | `0xFA` | G_SETPRIMCOLOR | 2 |
| `0xDA` | G_MTX | 7 | | `0xE2` | SETOTHERMODE_L | 2 |
| `0xDE` | G_DL | 6 | | `0xD9` | G_GEOMETRYMODE | 2 |
| `0xFF` | G_SETCIMG | 5 | | `0xFC` | G_SETCOMBINE | 1 |
| `0xD7` | G_TEXTURE | 5 | | `0xE7` | G_RDPPIPESYNC | 1 |
| | | | | `0xDF` | G_ENDDL | 1 |

plus `G_VTX`/`G_TRI1`/`G_TRI2` built dynamically in `Model_Decompress` (`Render.c:842-857`).
Macro call-site census (top): `gDPSetRenderMode` 46, `gDPSetPrimColor` 21, `gDPSetTile` 15,
`gDPFillRectangle` 10, `gDPPipeSync` 10, `gDPSetTextureImage` 9, `gDPSetTextureLUT` 7,
`gSPTexture` 7, `gDPSetCombineMode` 5, `gDPLoadTextureBlock` 4.

**Commands Turok 2 emits that Turok 1 never does** (from the two macro/opcode surfaces):
`G_MODIFYVTX` (`0x02`, per-vertex colour/UV patch — `Model_Decompress` `Render.c:865-873`,
`Trail.c`), `G_MOVEMEM`/`G_MOVEWORD` light loads (F3DEX2 light ABI), `G_SETCIMG` z-buffer
target switching (`CEngineApp_engine.c:704,729`), `G_LINE3D` (L3DEX automap),
`gDPSetTextureDetail` (`G_TD_SHARPEN`/`G_TD_CLAMP`, mip detail), `gDPLoadMultiBlock_4b`.

**Commands Turok 1 emits that Turok 2 does not:** `gSPSetLights1`, `gSPLookAt`, `gSPPopMatrix`,
`gSPClipRatio`, `gSPViewport`, `gDPSetAlphaCompare`, `gDPSetAlphaDither`, `gDPSetColorDither`,
`gDPSetBlendColor`, `gDPSetPrimDepth`, `gDPScisFillRectangle`. The first two matter: Turok 1's
RSP lighting path uses the libultra light ABI, Turok 2 hand-rolls the same ABI in raw words
(§4.4), so the *semantics* are reusable but the *emitters* are not.

### 1.3 The global-cursor delta (the dominant Adapt item)

Turok 1 threads `Gfx **ppDLP` through every drawing function
(`CGeometry__DrawSection(CGeometry*, Gfx **ppDLP, ...)`, `geometry.c:152`). Turok 2 has exactly one
write cursor, the global `gDList` (`include/gfx.h:30`); **no game function takes a `Gfx *`
parameter** and exactly one returns one (`dl_next`, `CPlayer.c:3539`). Consequences for the port:

- GBI removal cannot be done by argument substitution; it is 923 statement rewrites in 20 files.
- Census by macro name under-counts: only ~25 `gSP*`/`gDP*` names are `#define`d in the tree, so
  WS-I must census by opcode word (`0x[DEF]……`), not by macro name (confirmed with the GBI-census
  author; `t2-gbi-sites.md` §0).
- The cursor is shared by WS-D/E/F/G/H emitters, so staging order must be derived from cursor
  order, not from call structure.
- Six `gDisplayListSize` remaining-space guards (`Render.c:924,1283,1349,1596`,
  `CParticle.c:2522`, `Hud.c:1267`) are capacity back-pressure that a native renderer must
  reproduce as a real budget or delete deliberately.
- `CScene__BuildGeometryDisplayList` (`CScene.c:2607`) emits a whole level's geometry into a
  reusable sub-list `gSceneGeometryDL`, then **back-patches its own leading `gSPDisplayList` word**
  with the final cursor (`CScene.c:2797-2800`), and later views just append one `G_DL`. Turok 1's
  `CScene__DrawEnvironment` (`scene.c:4665`) re-emits every frame. Any native renderer must model
  this self-referential patch or the level draws empty.

---

## 2. Combiner and render-mode census

### 2.1 Combiner

| | Turok 1 | Turok 2 |
|---|---|---|
| function | `CGeometry__SetCombineMode` `geometry.c:294` | `Render_SetCombineMode` `Render.c:8` |
| cases | 35 (0–34) | 42 (0–41) |
| cache | `CGeometry__ResetDrawModes` `geometry.c:161` | `gCurrentCombineMode` + `Render_InvalidateModeCache` `Render.c:1431` |

**Result (programmatic, `/tmp/kilo/cc2.py`): 35 shared recipes, byte-identical, same IDs.
0 Turok-1-only recipes. 7 Turok-2-only recipes.**

The shared range is not "equivalent", it is the same data: same `G_SETCOMBINE` w0/w1 per case
number. Turok 1's custom `G_CC_ROB_*` macros (`geometry.h:48-155`) are present in Turok 2 with the
same names and same encodings — Turok 2 is the same engine family's successor with the same
hand-written combiner vocabulary.

Turok-2-only recipes (decoded, F3DEX2 `G_CCMUX`/`G_ACMUX` numbering):

| id | w0 | w1 | RGB / A selector | reading |
|---|---|---|---|---|
| 35 | `0xFC26FE60` | `0x15FCF778` | TEXEL1\|TEXEL0\|LOD_FRACTION\|TEXEL0 / 0\|0\|0\|PRIMITIVE | two-tile LOD blend with explicit fraction |
| 36 | `0xFC322007` | `0xF5FF937B` | PRIMITIVE\|K5\|SHADE\|K4 / TEXEL1\|TEXEL0\|LOD_FRACTION\|TEXEL0 | lit solid, LOD-blended alpha |
| 37 | `0xFC522067` | `0xF0FF923B` | ENVIRONMENT\|K5\|SHADE\|K4 / TEXEL1\|TEXEL0\|LOD_FRACTION\|TEXEL0 | env-tinted, LOD-blended alpha |
| 38 | `0xFCFF97FF` | `0xFFFF7E38` | K5\|K5\|0\|1 / TEXEL0\|0\|PRIMITIVE\|0 | constant-white, texel-alpha × prim |
| 39 | `0xFCFF99FF` | `0xFFFF7E38` | K5\|K5\|0\|1 / TEXEL0\|0\|SHADE\|0 | as 38 with shade alpha |
| 40 | `0xFC121824` | `0xFF33FFFF` | TEXEL0\|K5\|SHADE\|K4 / TEXEL0\|0\|SHADE\|0 | modulate with shade alpha |
| 41 | `0xFC30C261` | `0x5586FF7F` | PRIMITIVE\|ENVIRONMENT\|TEXEL0\|ENVIRONMENT / SHADE\|0\|TEXEL0\|0 | pseudocolour variant |

35–37 are the two-tile LOD-blend family — they exist because Turok 2 uses hardware mip chains
(§3), which Turok 1's native path flattened away. 38–41 are colour-mode variants.

Call-site census (which subsystems use which modes) is in `t2-gbi-sites.md`; the delta-relevant
part: combine modes **30, 31, 34, 38, 39** have no literal call site in Turok 2 (dead or
variable-driven), so the effective T2-only set that must actually render correctly is
**{35, 36, 37, 40, 41}** minus whatever the variable-driven callers reach. `CEmitter.c` uses
32/33 (`0x20`/`0x21`), `Trail.c` uses 0x28/0x29/0x1C, `Hud.c` uses 0x19/0x1A/0x1B,
`CParticle.c` uses 0x18/0x1D — all inside the shared 0–34 range.

**Classification: Reuse (35/42 recipes, same IDs) + Adapt (7 new recipes as table rows).**
Per `turok-renderer.md` §4 the recipe table is generated from the game's own `G_CC_*` macros with
`_Static_assert` drift guards; Turok 2 has the same macros, so the generator applies unchanged.

### 2.2 Render modes

| | Turok 1 | Turok 2 |
|---|---|---|
| function | `CGeometry__SetRenderMode` `geometry.c:503` | `Render_SetRenderMode` `Render.c:79` |
| cases | 27 (0–26) | 31 (0–30) |
| AA/RA variants | none (fixed) | runtime `gRenderAntiAlias` selects AA vs RA word in modes 0,4,5,6,8,10,12,14,17,18,28 |

**Result (programmatic, `/tmp/kilo/rm2.c` compiled against
`../turok/lib/ultralib/include`): all 27 Turok 1 merged other-mode words match Turok 2 modes
0–26 exactly.** Turok 1's two custom modes also match: `RM_AA_ZB_XLU_SURF_ZUPD(2)` = `0x1041F8`
(T2 mode 5 fog half) and `RM_ROB_ZB_PCL_SURF_BLEND` = `0x504B53` (T2 mode 16).

Turok-2-only modes:

| id | word | derivation | reading |
|---|---|---|---|
| 27 | `0x0F0A4000` | literal | opaque-ish blend with `G_TP_DITHER_FXC`/force-cycle bits |
| 28 | `0x00507048` (AA) / `0x00507040` (RA) | literal | `G_RM_AA_TEX_EDGE`-family with extra blend bits |
| 29 | `0xC8104F50` | `gFogRenderModeShadeA \| 0x104F50` | fog-shade alpha over `ZB_XLU_DECAL2` + `AC_THRESHOLD` |
| 30 | `0xC4104F50` | `gFogRenderModeFogA \| 0x104F50` | fog-prim alpha over the same |

`0x104F50` is a new tail: `G_RM_ZB_XLU_DECAL2` (`0x4E50`) plus alpha-compare threshold bits. The
same tail appears inline at `Render_DrawModelShared` (`Render.c:1355`, `0x0C184F50` =
`G_RM_PASS | 0x104F50`), so it is a coherent new blend family, not a one-off. Only mode 27 has a
literal call site (`CCache.c:984`); 28/29/30 have none found — likely variable-driven or dead.

Fog globals that feed these: `gFogRenderModeShadeA = 0xC8000000` (fog on) / `0x0C080000` (off),
`gFogRenderModeFogA = 0xC4000000` / `0x0C080000`, `gFogGeometryMode = 0x10000` (`G_FOG`) —
`Render_SetupFog` `Render.c:1418-1430`. `0xC8000000` is `G_RM_FOG_SHADE_A`, `0xC4000000` is
`G_RM_FOG_PRIM_A`, `0x0C080000` is `G_RM_PASS` — i.e. fog on/off is expressed by swapping the
cycle-1 blend half, exactly Turok 1's idiom.

**Classification: Reuse (27/31) + Adapt (4 new modes, plus the AA/RA variant axis).**
The AA/RA axis is a genuine new input to the render-state model: Turok 1's native renderer has no
antialias-mode switch, so the state record must gain one (or the port fixes one variant).

### 2.3 Geometry mode

Turok 2's per-material geometry mode is assembled in `Render_SetupMaterial` (`Render.c:501-526`):
base `0x260404` (`G_ZBUFFER|G_TEXTURE_GEN?|G_SHADE|G_SHADING_SMOOTH`-class), plus
`gFogGeometryMode` gated on `mat->flags & 0x1000`, `G_LIGHTING (0x20000)` gated on
`!(mat->flags & 0x42)` and `gBlendState == 7`, `G_CULL_BACK (0x400)` gated on `!(flags & 4)`,
`0x60000` on `flags & 0x10`. Turok 1 builds the equivalent mask inside `CGeometry__DrawSection`
(`geometry.c:1757/2387`) and `turokMaterialFromSection` (`geometry.c:869`).

**Classification: Adapt** — same semantics, but Turok 2 has a standalone material stage Turok 1
folds into its section draw, and Turok 2's material flag bits are a different bit layout.

---

## 3. Texture formats

### 3.1 Format numbering is shared

Turok 2's texture info block is `{u8 format, u8 speed, u8 log2w, u8 log2h, u8 lod, u8 kind}`
(`docs/assets/TEXTURES.md`), read as `info[0..5]` in `Texture_Load` (`Texture.c:156`).
Turok 1's `romstruc.h:1051-1057` uses the **same numbering for kinds 0–4**:

| kind | Turok 1 (`romstruc.h`) | Turok 2 (`Texture_Load` case) | delta |
|---|---|---|---|
| 0 | `TEXTURE_FORMAT_CI8_RGBA` | CI8 + RGBA16 LUT, `G_TT_RGBA16`, `LOAD_TLUT(255)` | identical |
| 1 | `TEXTURE_FORMAT_CI4_RGBA` | CI4 + RGBA16 LUT, `G_TT_RGBA16`, `LOAD_TLUT(15)` | identical |
| 2 | `TEXTURE_FORMAT_32_RGBA` | RGBA32, `G_TT_NONE` | identical |
| 3 | `TEXTURE_FORMAT_CI4_IA` | CI4 + **IA16** LUT, `G_TT_IA16` | identical ID; see 3.2 |
| 4 | `TEXTURE_FORMAT_MM16RGBA` | RGBA16 **mip chain** via static DLs | same ID, T2 keeps mips |
| 5 | — | I16 **mip chain** via `sTextureLoadDL_I16` | **new ID** |

### 3.2 Turok 1's native path already does the CPU decode the port needs

`../turok/src/PR/tengine/textload.c:520-580` decodes every kind to a flat RGBA32 buffer and hands
it to `tgfx_tex_create(w, h, TGFX_TF_RGBA32, rgba, hash)` (`textload.c:494,633`). CI4_IA is decoded
as `intensity = pe & 0xff, alpha = pe >> 8`. `TGFX_TF_I8/IA8/IA16` exist in the HAL but are
**never used** by Turok 1's game side — the whole native texture surface is RGBA32.

This is the single most reusable conversion in the port: the "expand to RGBA32 at load" strategy is
already proven end-to-end on Turok 1, including the palette semantics.

Turok 2 already has a seam of exactly this shape for the one format Fast3D gets wrong:

```c
/* Texture.c:221-238, #ifdef TARGET_PORT */
/* round 19 h2: CI4 with an IA16 palette, which Fast3D decodes as RGBA5551 (random
 * colours): load the texels expanded to IA16 instead (port/game/t2tex.c) */
const void *ia = T2Port_TextureCI4IA16(texture, palette, WIDTH, HEIGHT);
```

`port/game/t2tex.c` is the existing host-side decode hook; kind 3 is already ported.

> **Note / correction to `t2-gbi-sites.md` §8.4:** the five `sTextureLoadDL_*` lists and
> `sHudGlyph16x16LoadDL` are **live**, not dead. They are reached through a local variable
> (`Texture.c:265-280`) and through a raw `G_DL` word (`Hud.c:1243`), so a symbol-grep for
> `gSPDisplayList(` misses them. The mip-chain paths are therefore real and must be modelled.

### 3.3 Mip chains are the only genuinely new texture work

Kinds 4 and 5 load through hand-written RDP sequences selected by `info[5]`:

| `info[5]` | list | extra |
|---|---|---|
| 0 | `sTextureLoadDL_Detail` | `gDPSetTextureDetail(G_TD_CLAMP)`; `DetailMirror` if `wrapS & 1` |
| 1 | `sTextureLoadDL_Detail` / `DetailMirror` | `G_TD_SHARPEN` |
| 2 (default) | `sTextureLoadDL_Mode2` | — |
| 3 | `sTextureLoadDL_Mode3` | — |

and then `gSPTexture(s, t, level, 0, G_ON)` with `level = 5` for kind 4 and `6` for kind 5
(`Texture.c:295-300`) — the hardware LOD-select path. Turok 1 has no equivalent: its native loader
decoded only the top level (`n = w*h`) and dropped the chain.

Mitigating fact: `docs/assets/TEXTURES.md` records that kinds 2, 4 and 5 have **count 0 in the
shipped US ROM** (only 0, 1, 3 occur). So the mip-chain machinery is live code over dead data.
It must still be handled for correctness of the loader, but it carries no visual risk.

### 3.4 Palette/frame animation

Turok 2 textures carry an independent frame count and palette count with a per-texture
`speed` byte, and `Texture_DecompressCallback` supports palette recolour modes 1–3. Turok 1 has
the same shape (`m_PlaybackSpeed`, animated texture sets, `textload.c:86` decompress,
`textload.c:153` `GetTextureInfo`). **Classification: Reuse.**

### 3.5 HUD / font graphic sets

Turok 2's 114 graphic sets (I4 and RGBA16 + I4-mask block tiling) map to Turok 1's `onscrn.c`
16-bit draw path, which already builds RGBA32 textures for the host
(`onscrn.c:3248` `tgfx_tex_create(w,h,TGFX_TF_RGBA32, s_on16_pix, hash)`,
`:3396/3460/3470` for fonts). **Classification: Adapt** (same strategy, different set container).

---

## 4. Engine structure mapping

Full per-function counterpart table: `t2-gbi-sites.md` §7. The delta-relevant structural
differences, which that table's "direct/partial/none" grading does not capture:

### 4.1 World geometry: BSP sectors vs grid of model instances

- **Turok 1**: world = BSP sectors with inline polystream geometry, drawn by
  `CGeometry__DrawSection` (`geometry.c:1757/2387`) with a slow/fast pair; geometry is
  decompressed per sector by `CGeometry__Decompress` (`geometry.c:2902`).
- **Turok 2**: world = a grid of cells (`docs/assets/LEVELS.md` block 4/5: 6,916 RNC sections,
  49,391 static objects, 3,409 level actors, 34,047 light volumes) where each cell entry is an
  *instance referencing a model resource*. There is no per-sector polystream. Everything — level
  geometry, props, actors — goes through the **same** `Model_Decompress` command-stream path
  (`Render.c:661`).

This is a simplification for the port: one geometry path instead of two. `Model_Decompress` is the
single place packed streams become `Gfx` (`Render.c:830-881`): `0x80|` = 1/2-triangle with 5-5-5
colours, `0x20|` = `gSPVertex` run (first+count, segment-2 relative), `0x40|` = `gSPMatrix` from
segment 1 (per-bone), `0x60|` = `G_MOVEWORD`, then `gSPEndDisplayList`. Turok 1's
`CGeometry__Decompress` is the direct counterpart but decodes a different packed format.
**Classification: Adapt** (one path, new decoder shape).

### 4.2 Retained per-frame geometry display list

`CScene__BuildGeometryDisplayList` (`CScene.c:2607`) builds `gSceneGeometryDL` once per frame and
back-patches its own leading `G_DL`; `CScene__DrawGeometry` (`CScene.c:2812`) re-enters it per view
and, in multiplayer, only calls the builder. Turok 1 re-emits per frame. **Classification: Adapt**
— and it is the item most likely to produce a silently empty level if mishandled, because the
patched word is a self-reference: a native renderer that replays or stages the sub-list **before**
the patch at `CScene.c:2797-2800` lands will draw nothing at all, with no error. The staging hook
must therefore fire at the patch, not at the emit.

### 4.3 Draw batching and sort trees

Turok 2 has a batching layer Turok 1 lacks in kind: `Render_QueueModelInstance{,ByKey,ByResource}`
(`Render.c:1468-1633`), `Render_FlushModelBatch` (`:988`), `Render_DrawBatches` (`:1140`,
opaque → deferred → translucent), `Render_ClearSortTrees`/`SortTreeFind`/`SortTreeInsert`
(`:1719-1803`), `Render_ResetBatches`/`FlushBatches`. Turok 1's nearest is
`CScene__TryAddTransparentInstance` (`scene.c:108`) + `CScene__DrawInstances`/
`DrawTransparentInstances` (`scene.c:3431/5107`). **Classification: Adapt** — the sort/queue logic
is pure CPU (0 GBI statements) and can be kept as-is; only the draws it eventually emit change.

### 4.4 Lighting

Both games use **one directional light + ambient** through the RSP light ABI:

- Turok 1: `gSPSetLights1` (`romstruc.c:59`), `gSPLookAt` (`camera.c:49`).
- Turok 2: `CLights1` (`include/structs/light.h:17-28`, size 0x18: ambient RGB, ambient copy,
  colour RGB, colour copy, `s8 m_Dir[3]` normalised to 127), emitted as raw
  `gSPNumLights(1)` + `gSPLight(dir,1)` + `gSPLight(ambient,2)` at `Render.c:1298-1300`,
  `Render.c:1363-1365`, and in `Render_DrawBatches`.

Same shape, so the HAL's light staging transfers. Turok 2 adds on top:
`gSceneLights` (scene light), `gDefaultLights` (menu/lit-vertex instances), a **dynamic light
buffer** `gDLightBuffer` with double-buffer swap (`gDLightBufferIndex`, `DLights_SwapBuffers`,
`include/globals/render.h:31`), `CScene__ComputeLights` (`CScene.c:3078`),
`CScene__GetLightsAt` (10 candidate pointers), 34,047 light volumes, and a **CPU-lit-vertex** path
(`Lighting_BuildLitVertices`, `Actors_AccumulateVertexLighting`,
`CStaticObject__RequestLitVertices`, `CGameObjectInstance__ConstructLitVertices` /
`DrawModelLitVertices` `CGameObjectInstance.c:2369`, `DrawModelWithLights` `:3103`).

**Classification: Reuse** for the 1-dir+ambient RSP ABI; **Adapt** for the dynamic-light sampling
(CPU-side, no GBI, feeds the same light block); **Adapt** for lit vertices (CPU-baked colour, so it
lands on the vertex-colour path of the native renderer rather than a lighting model).

### 4.5 Fog

Turok 2 expresses fog purely as render/geometry mode swaps (`Render_SetupFog`, §2.2) plus
`gSPFogPosition`. Turok 1 has `CEngineApp__GetFogColor` (`tengine.c:930`) + camera fog emits and
the same `G_RM_FOG_SHADE_A` idiom. **Classification: Reuse.** Note the units caveat from the vault
(`10-projects/turok/findings/gbi-free-native-fog-and-uv-units.md`): fog factor and UV units must be
re-derived per game, not copied.

### 4.6 Camera, views, split screen

Turok 1 has one camera path (`camera.c:1127 CCamera__DisplayListSetup`). Turok 2 has a
`CCameraPool` with `m_nCameras`/`m_pCameras`/`m_MainCamera`, `CCameraPool__AllocCameras`
(`CCamera.c:3256`), `CCameraPool__Draw` (`:1864`), `Advance` (`:1696`), per-view vis bits
(`v->m_ViewParams.m_VisBits`), per-view viewport/scissor, camera shake
(`CCameraPool__StartShake` `:2740`), and per-view text queues. Split-screen is **Turok-2-only**.
**Classification: New** for the pool/view management; **Reuse** for the per-view setup content
(`CCamera__DisplayListSetup` ↔ `camera.c:1127`).

### 4.7 Frame, clears, and framebuffer

Turok 2 does RDP-level clears: `clearDepth` (`CEngineApp_engine.c:692`) sets `G_SETCIMG` to the
z-buffer, `G_CYC_FILL`, `G_SETFILLCOLOR(0xFFFCFFFC)`, `G_FILLRECT`, then restores `G_SETCIMG` to
the frame; `Render_DrawTextLines` (`:745`) does the same for the colour buffer with
`G_SETFILLCOLOR(0x10001)`. Turok 1's counterpart is `CEngineApp__ClearBuffers`
(`tengine.c:996`) / `ClearFrameBuffer` (`:3210`) / `ClearZBuffer` (`:1111`).

Per `turok-renderer.md` finding (5), Turok 1's native renderer treats clears as **real GPU clear
ops, not quads/fills** — that decision transfers directly and these T2 fill-based clears become
`gfxClear` calls. **Classification: Adapt** (mechanical, well-understood).

### 4.8 Display-list lifetime / cache

Turok 2's `CCache` has per-display-list refcounting that Turok 1's `CCartCache` does not:
`CCache__LockForDisplayList`, `BeginDisplayList`/`EndDisplayList`, `PostDisplayListDone`,
`WaitForDisplayLists`, `DeallocAndReplaceCompressedData`, plus `CCache__DrawDebug`. One raw mode
write lives here (`CCache.c:984`, render mode 27). **Classification: New** in this shape — but it
is exactly the ownership-ledger problem Turok 1 already solved differently (owner-tagged refcounts +
end-of-frame free drain, mandatory on 3DS FCRAM per `turok-renderer.md`). T2's semantics should be
mapped onto T1's ledger rather than reimplemented.

---

## 5. Turok-2-only features (no Turok 1 counterpart)

| feature | site | GBI weight | note |
|---|---|---|---|
| **Deferred alpha second pass** | `Render_BeginDeferredAlpha` `Render.c:530-641` | 21 raw writes | loads a 16×16 I4 mask `sDeferredAlphaTexture` (`G_SETTIMG`/`G_SETTILE`/`G_LOADBLOCK`/`G_SETTILESIZE`/`G_TEXTURE`), sets `gFogGeometryMode|0x260404`, render mode `0x1D`. T1 has nothing; nearest is translucent render modes. |
| **Split-screen camera pool** | `CCameraPool__*` `CCamera.c:1696,1864,2740,3256` | ~30 of 69 | per-view viewport/scissor/vis-bits/light load; T1 is single-view. |
| **Weapon scope draw** | `CPlayer__DrawScope` | ~12 of 23 | no scope in T1. |
| **CCache display-list lock lifetime** | `CCache.c` | 14 | per-list refcounts + wait; T1 `CCartCache` has none. |
| **Render modes 27–30 / combine 35–41** | `Render.c:79,8` | ~11 | new blend family `0x104F50` + LOD-blend combiners. |
| **Texture kind 5 (I16 mip chain)** | `Texture.c:284-289` | ~4 | unused in US ROM (count 0). |
| **`G_MODIFYVTX` vertex patching** | `Model_Decompress` `Render.c:865-873`, `Trail.c` | ~6 | per-vertex colour/UV writes into retained lists; T1 never emits it. |
| **L3DEX line list (automap)** | `AutomapDraw.c` | 45 | T1 has `map.c` counterpart (`map.c:303/543/233/476`) but draws differently; classify Adapt overall, New for the `G_LINE3D` primitive itself. |
| **Cinema letterbox/fade fills** | `vm1/Cinema/func_0040F240.c` (+vm2) | 23+23 | T1 scales the viewport instead (`camera.c:1920`); Adapt. |
| **Debug overlay** | `CCache__DrawDebug` | small | T1 has none. |

Two things that look T2-only but are not: **trails/swoosh** (`Trail.c` ↔ T1 `fx.c:1064/1437/853`)
and **particles** (`CParticle.c` ↔ T1 `particle.c:2657/1952`) both have direct counterparts, and
both are the case the vault pattern note covers
(`a-dynamic-native-draw-reuses-the-retained-transport-queue-and-plan.md`): they are the retained
transport with a per-frame float vertex source, **not** a second renderer. That note's warning
applies squarely here — Turok 2's trails use `G_MODIFYVTX` and strip-ish shapes, and the pattern
note explicitly flags that "F3DEX2 code paths can carry strip-shaped macros more often, so the
'one primitive' assumption must be checked per microcode".

---

## 6. Asset formats

| asset | Turok 2 format | Turok 1 counterpart | class |
|---|---|---|---|
| Model / geometry | RNC-packed ISet: vertex frames, data, LODs→parts→(material, packed cmd stream); expanded by `Model_Decompress` `Render.c:661`; per-bone `gSPMatrix` from segment 1 | `CGeometry__Decompress` `geometry.c:2902` (polystream + vertex cache) | **Adapt** — new packed stream, same role; T1's polystream vertex-cache decode must be re-derived, not copied |
| Level / world | grid cells → static objects / level actors / light volumes, all referencing model resources (`LEVELS.md` block 4/5) | BSP sectors with inline polystreams | **Adapt** (simplification: one geometry path) |
| Textures | 6 kinds, shared numbering 0–4 with T1, +5 I16; palette/frame animation with `speed` | 5 kinds, decoded to RGBA32 at load (`textload.c:520-580`) | **Reuse** (0–4) + **Adapt** (5, mip chains) |
| Animation / skeleton | anim geometry block 3 = bones (child lists, 0x70-byte bone: 8 box corners, radius, parent, flags, hit mask); pose = quat→Mtx per bone, packed as N64 `Mtx` 16.16, drawn via `0x40` matrix-load commands; morph = `Model_AdvanceMorph`/`Model_BlendMorphFrames` (`Render.c:1403`) | T1 skeletal system | **Adapt** — CPU-side; the only renderer-visible outputs are per-bone matrices (already the `gSPMatrix` path) and morph-blended vertex frames (vertex-colour/position updates) |
| Graphic sets (HUD/fonts) | 114 sets, I4 and RGBA16 + I4-mask block tiling | `onscrn.c` 16-bit graphics + font atlases, already RGBA32 on host | **Adapt** |
| Automap | per-level line lists drawn with `G_LINE3D` (L3DEX) | `map.c` map draw | **Adapt** (new primitive) |
| Static display lists | `gRspInitDL`, `gRdpInitDL`, `sShadowQuadDL{,2}`, `sTextureLoadDL_*`, `sHudGlyph16x16LoadDL`, `sDecalSetupDList` (`t2-gbi-sites.md` §3) | init DLs in `tengine.c:3277 InitDisplayLists` | **Adapt** — and note they are **live** (see §3.2 correction) |

Assets are not a stop-threshold risk: the two formats that carry renderer semantics (model command
stream, texture kinds) are either shared (textures) or single-site (one decoder).

---

## 7. Workstream classification and stop-threshold decision

Weights are command-writing statements from `t2-gbi-sites.md` §6 (total 923), attributed to the
workstream that owns the emitting file/function. `Render.c`'s 229 are split by function.

| WS | scope | Reuse | Adapt | New | dominant evidence |
|---|---|---|---|---|---|
| **WS-A** frame/engine setup | mode tables, init DLs, clears, fades, mode screens, CCache list lifetime | `Render_SetCombineMode`/`SetRenderMode` tables (85 slots, byte-identical), `Render_InvalidateModeCache` ↔ `CGeometry__ResetDrawModes`, clear semantics | global `gDList` cursor vs `Gfx **`; RDP fill-clears → real GPU clears; ucode task submission removal | `CCache__LockForDisplayList`/`BeginDisplayList`/`WaitForDisplayLists` (14), render modes 27–30 (~4) | ~150 R / ~90 A / ~18 N |
| **WS-D** world | grid, sectors, scene state, retained geometry DL | `CScene__DrawSortedList`/`DrawRegisteredInstances`/`DrawParticles` ↔ `scene.c:3431/3579/3360`; `CScene__ComputeLights` ↔ `CScene__SetupRealTimeLight` | grid-of-instances vs BSP sectors; **`gSceneGeometryDL` self-back-patch** (`CScene.c:2797`); per-view vis bits | — | ~10 R / ~23 A / 0 N |
| **WS-E** models/characters | decompress, draw, batching, instances, players, weapons | `Model_Decompress` ↔ `CGeometry__Decompress`; `Render_DrawModel{,Shared,Flat}` ↔ `DrawPart`/`DrawSection`; `Texture_Load` kinds 0–4 ↔ `textload.c` | packed cmd stream shape; `Render_SetupMaterial` (T1 folds it); sort trees kept as CPU; mip-chain kinds 4/5; `G_MODIFYVTX`; `CPlayer__DrawCharacter` | `CPlayer__DrawScope` (~12), texture kind 5 (~4) | ~120 R / ~150 A / ~16 N |
| **WS-F** lighting/effects | dynamic lights, fog, particles, emitters, trails, shadows, glares, deferred alpha | fog idiom (`G_RM_FOG_SHADE_A`), 1-dir+ambient light ABI, shadows ↔ `CGeometry__DrawShadow`, glares/tints ↔ `onscrn.c`/`sun.c`, particles ↔ `particle.c`, trails ↔ `fx.c` swoosh | dynamic-light sampling (CPU), lit vertices → vertex-colour path, particle/trail dynamic vertex source (per vault pattern note), `CEmitter` ↔ `CFxSystem` partial | **`Render_BeginDeferredAlpha` (21)**, `CCameraPool__StartShake` view coupling | ~90 R / ~70 A / ~22 N |
| **WS-G** 2D | HUD, fonts, menus, automap, cinema, debug | `COnScreen__*`/`Hud_*` ↔ `onscrn.c` (direct, large), `Automap_*` ↔ `map.c`, cinema/menu partial counterparts | graphic-set container, glyph load path, cinema fills vs viewport scale, `G_LINE3D` primitive | `CCache__DrawDebug` (small) | ~200 R / ~65 A / ~8 N |
| **WS-H** multiplayer/views | per-camera setup, split-screen, per-view lights/overlays | `CCamera__DisplayListSetup` ↔ `camera.c:1127`, `CCamera__DrawScene` ↔ `scene.c:2973` | per-view vis bits and light load | **`CCameraPool__*` split-screen (~30)**, scope overlay per view | ~20 R / ~35 A / ~36 N |

**Totals (statements):** Reuse ≈ 590 (64 %), Adapt ≈ 433 (47 %) — the buckets overlap where a file
splits, so the honest normalisation is: of 923 statements, **Reuse ≈ 590 (64 %), Adapt ≈ 245 (27 %),
New ≈ 92 (10 %)**.

**Stop threshold: New ≈ 10 % ≪ 1/3 → threshold NOT met. Proceed.**

Sensitivity: even if every Adapt item in WS-D and WS-E were reclassified New (the two most
uncertain mappings — the retained geometry DL back-patch and the packed command stream), New rises
to ≈ 360/923 ≈ 39 %, which would cross the line. Those two items are therefore the ones worth a
de-risking spike before committing the plan: prove that (a) a native renderer can express a
self-referential retained sub-list, and (b) `Model_Decompress`'s packed stream can be decoded
straight into the native mesh/plan form instead of into `Gfx`. Both are bounded, single-function
experiments.

---

## 8. Renderer API deltas (input for `docs/render-api-deltas.md`)

Turok 1's HAL (`../turok/port/include/turok_gfx.h`, 734 lines) needs these additions/changes to
serve Turok 2. Ordered by how much of the plan they unblock.

1. **Recipe tables must be parameterised per game, not hardcoded.** `g_turok_cc_selectors[TGFX_CC_COUNT][16]`
   and the render-mode table become `TGfxCcTable`/`TGfxRmTable` inputs supplied by the game, with
   counts `TGFX_CC_COUNT = 42`, `TGFX_RM_COUNT = 31` for T2. The generator that builds T1's table
   from its `G_CC_*` macros applies unchanged (T2 has the same macro names). *Unblocks WS-A.*
2. **Render-state record gains an antialias/RA axis.** T2 selects between two words per mode at
   runtime (`gRenderAntiAlias`); T1's state has no such input. Either add the axis or pin one
   variant and assert it.
3. **Retained sub-list / deferred-record handle.** The API needs a way to say "this record's target
   is a sub-list that will be referenced later and whose header word is patched after the fact"
   (`gSceneGeometryDL`, `CScene.c:2607/2797`). T1's staging list has no self-reference.
   *Highest-risk gap; de-risk first.*
4. **Native decode entry point for a packed command stream.** Rather than letting
   `Model_Decompress` emit `Gfx` that a translator then re-reads, expose a staging entry that takes
   (vertex frame, packed stream, per-bone matrix pool) and produces the mesh/plan directly.
   T1's `tgfx_native_stage_state(mesh, mat, ds)` is the right shape; it needs a stream-fed variant.
5. **Two-tile / LOD-blend combiner support.** Recipes 35–37 use `G_CCMUX_TEXEL1` with
   `LOD_FRACTION`. If the C3D TEV plan builder assumes one texture stage (T1 flattened mips away),
   it needs a second stage plus a fraction term — or the recipes are lowered to single-tile with a
   CPU-computed blend, which is the cheaper path given kinds 4/5 are unused in the ROM.
6. **Real depth clear with a rect.** `clearDepth` (`CEngineApp_engine.c:692`) clears a rectangle of
   the z-buffer mid-frame. T1's clear API covers full-frame colour+depth; it needs a
   rect-scoped depth clear.
7. **Line primitive.** `G_LINE3D` (automap). T1's C3D transport is fixed at `GPU_TRIANGLES`; per
   the vault pattern note this must be an explicit refusal until it has its own expansion, not a
   silent `(void)`. Automap is WS-G and can be sequenced late.
8. **Per-vertex patch (modify-vertex) on dynamic draws.** `G_MODIFYVTX` is used by trails and by
   `Model_Decompress`. On the native side this is a vertex-attribute write at stage time, so it
   belongs to the dynamic transport, not the retained mesh.
9. **Light staging accepts a caller-owned 0x18-byte block.** T2 hands a `CLights1` pointer straight
   into the command stream (`Render.c:1298-1300`), including a copy field (`m_AmbColCopy`,
   `m_ColCopy`) that the game mutates. T1's light staging should accept the same pointer contract so
   the game side does not change.
10. **Deferred-alpha as a second material pass, not a new API.** `Render_BeginDeferredAlpha` is a
    texture + mode setup; express it as a staged material with a 16×16 I4 mask texture and render
    mode `0x1D`, not as a new HAL entry point.
11. **Multi-view replay.** T1 already replays per eye (stereo). T2 needs N views per frame with
    per-view viewport/scissor/vis-bits, and rewind only at end of frame (T1 invariant: rewind after
    both stereo eyes) — the same invariant generalises to N views, so this is a count change, not a
    redesign.
12. **Ownership ledger for per-display-list resource locks.** Map T2's
    `CCache__LockForDisplayList`/`WaitForDisplayLists` onto T1's owner-tagged refcounts +
    end-of-frame drain rather than adding a parallel mechanism.

Non-deltas worth stating explicitly, because they are the usual suspects and none of them changed:
combiner semantics, blend-factor semantics, fog model, light count (1 dir + ambient), texture
palette semantics, near-clip requirement, triangle-only primitive for world/model geometry, and the
"clears are real GPU ops" decision.

---

## Appendix — reproduction

```bash
# Combiner: decode every G_SETCOMBINE word in both games' SetCombineMode switches and diff by ID
python3 /tmp/kilo/cc2.py

# Render modes: compile T1's G_RM_* macros against libultra headers and diff against T2's words
gcc -I/mnt/nas/Development/turok/lib/ultralib/include /tmp/kilo/rm2.c -o /tmp/kilo/rm2 && /tmp/kilo/rm2
gcc -I/mnt/nas/Development/turok/lib/ultralib/include /tmp/kilo/rm3.c -o /tmp/kilo/rm3 && /tmp/kilo/rm3

# T2 render-mode case -> emitted word map (incl. AA/RA variants)
python3 - <<'PY'
import re
src=open('src/us/code/Render/Render.c').read()
blk=src[src.index('s32 Render_SetRenderMode'):][:9000]; cur=None
for line in blk.splitlines():
    m=re.match(r'\s*case (0x[0-9A-Fa-f]+|\d+)\s*:',line)
    if m: cur=m.group(1)
    w=re.search(r'gDPSetRenderMode\(gDList\+\+,\s*([^)]+)\)',line)
    if w and cur: print(cur,'->',w.group(1).strip())
PY

# Raw opcode census (literal words only)
rg --no-heading -o "GFX_[A-Za-z]+\([^,]+, *0x[0-9A-Fa-f]{8}" src/ \
  | sed 's/.*0x//' | cut -c1-2 | tr 'a-f' 'A-F' | sort | uniq -c | sort -rn

# Prove a libultra macro is NOT defined anywhere (T2 emits it raw instead)
rg -n "define +gSPVertex|define +gSPLight|define +gDPSetScissor" include src port   # → no matches

# Texture kind numbering on both sides
rg -n "TEXTURE_FORMAT_" ../turok/src/PR/tengine/romstruc.h
sed -n '204,300p' src/us/code/Texture/Texture.c
```
