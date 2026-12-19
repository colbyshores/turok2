# Turok 2 — GBI Emission Site Inventory

Branch: `native-renderer` (== `main` baseline). Read-only survey; no source modified.
Date: 2026-12-15.

Scope: every site in the Turok 2 game source that writes a Display-F / RSP display-list
command (F3DEX2, `gspF3DEX_NoN_fifo`), plus the static display lists in generated data,
plus the runtime code that *reads* display lists. Each site is bucketed into the
workstreams declared in `docs/STATUS.md:9-17` (WS-D..WS-H, plus WS-A/frame setup) and
matched to a Turok 1 counterpart under `/mnt/nas/Development/turok/src/PR/tengine`.

---

## 0. How Turok 2 emits GBI (the layer everything else sits on)

| File | Lines | Role |
|---|---|---|
| `include/gfx.h` | 1-32 | `Gfx` = two `GfxWord`s (`u32` on N64, `uintptr_t` under `TARGET_PORT`); `GFX_SIZE`; **`extern Gfx *gDList`** — the single global write cursor (Turok 3's `gDisplayList`). |
| `include/gbi_t2.h` | 1-256 | The whole GBI surface Turok 2 writes: opcodes (`G_VTX`..`G_SETCIMG`, lines 44-76), `GBI_ADDR`/`GBI_SEGADDR` (21-27), and the command macros. |

Macro vocabulary (all in `include/gbi_t2.h`):

| Macro | Line | Notes |
|---|---|---|
| `GFX_W(pkt,a,b)` | 34 | one raw command into an explicit packet — the engine's own idiom |
| `GFX_CMD(a,b)` | 36 | `GFX_W(gDList++, a, b)` — append at the global cursor |
| `_GBI_CMD(pkt,a,b)` | 37 | alias of `GFX_W` (declared, **unused** in game source) |
| `gDPNoParam` / `gDPPipeSync` / `gDPLoadSync` / `gDPTileSync` / `gDPFullSync` | 147-151 | |
| `gImmp1` | 153 | used only by the two texture-rectangle macros |
| `gSPSetOtherMode` + `gDPSetTextureLOD/Detail/LUT` + `gDPSetCycleType1Cycle` + `gDPSetRenderMode` | 155-163 | |
| `gDPSetColor` / `gDPSetPrimColor` / `gDPSetEnvColor` | 165-170 | |
| `gDPFillRectangle` | 172 | |
| `gDPSetTextureImage` / `gDPSetTile` / `gDPLoadBlockN` / `gDPLoadBlock` / `gDPSetTileSize` / `gDPLoadTLUTCmd` | 176-195 | |
| `gDPLoadTextureBlock` / `gDPLoadMultiBlock_4b` | 197-220 | composite loaders |
| `gSPTexture` / `gSPGeometryMode` / `gSPDisplayList` / `gSPMatrixLoad` | 222-229 | |
| `gSPTextureRectangle` / `gSPScisTextureRectangle` | 231-254 | |

**Important: most `gSP*` names in this document are comments, not macros.** Only the names in
the table above are `#define`d anywhere in the tree. Verified absent (no `#define` in any
`.h`/`.c`): `gSPVertex`, `gSP1Triangle`, `gSP2Triangles`, `gSPSegment`, `gSPMatrix`,
`gSPLight`, `gSPNumLights`, `gDPSetScissor`, `gDPSetColorImage`, `gDPSetCycleType`. Those
commands are written as raw `GFX_W`/`->w0 = 0xD…` words with the libultra name kept only as a
trailing comment (e.g. `Render.c:1298-1300` raw `G_MOVEMEM`/`G_MOVEWORD` for
`gSPNumLights`/`gSPLight`; `Hud.c:1242` raw `0xDE000000 /* gSPDisplayList */`).
Consequence for WS-I: a macro-name grep under-counts the emission sites — the opcode words
(`0x[DEF]…`) are the ground truth.

Local aliases (per-file, not in the header):

* `src/us/code/CCamera/CCamera.c:1358` — `#define GFX(dl,a,b) GFX_W((dl)++, a, b)`
* `src/us/code/Trail/Trail.c` — inline `{ Gfx *_g = gDList++; _g->w0=…; _g->w1=…; }` blocks
* `src/us/code/Render/Render.c` — `TRI_WORD` for the packed triangle words (used at 842-844)
* `include/rw/junk_types.h:193-200` — `DlCmd`, a *second* two-word display-command struct
  (host-sized under `TARGET_PORT`), used only by `CEngineApp__BeginDisplayList`.

### Architectural difference from Turok 1 (drives the whole port)

Turok 1 threads the cursor by pointer: **every** drawing function takes `Gfx **ppDLP`
(`CGeometry__DrawSection(CGeometry*, Gfx **ppDLP, …)`, `CCamera__DisplayListSetup(CCamera*, Gfx **ppDLP)`,
`COnScreen__Draw(COnScreen*, Gfx **ppDLP)`, …). Turok 2 has **no such parameter anywhere**:
the entire engine writes through the one global `gDList`, and functions take/return `Gfx *`
only as locals (see §5). Consequence for WS-I: the emission sites are not separable by
argument, so removal must be per-call-site, and the frame cursor is a single global
(`gDList = gEngineApp_m_pCurrentFrameData->m_pDisplayList`, `CEngineApp_engine.c:462`).

### Frame buffers and the size guard

* Two display lists per frame: `gDisplayList0` / `gDisplayList1` and `gLineList0` / `gLineList1`
  (`port/gen/data_bss.c:1650-1662`; allocated by `MissionMenu.c:363-369` as
  `(gDisplayListSize + gLineListSize) * 2 * GFX_SIZE`).
* `gDisplayListSize` = `0x53E8` commands (`port/gen/data_rodata.c:9650`).
* The recurring overflow guard, 5 copies:
  `gDisplayListSize - ((uptr)gDList - (uptr)…m_pDisplayList)/sizeof(Gfx) < 3000`
  → `Render.c:924`, `Render.c:1283`, `Render.c:1349`, `Render.c:1596`, `CParticle.c:2522`,
  plus a `< 0x3E8` variant at `Hud.c:1267`.
* The line list (second display list, **L3DEX** ucode, not F3DEX) is used only for the automap:
  `CEngineApp_engine.c:927` (`gDList = …m_pLineList`) and `CEngineApp__SubmitGfxTask`
  (`CEngineApp_engine.c:524-546`, `gspL3DEX_fifoTextStart`).

---

## 1. Bucket definitions used here

| Bucket | Meaning |
|---|---|
| **WS-A** | frame/engine setup: display-list open/close, init DLs, ucode task submission, clears, fades, mode screens |
| **WS-D** | world: static level geometry, sectors, grid, scene-level state |
| **WS-E** | models and characters: model decompression/expansion, model draw, batching/sorting, instances, players, weapons |
| **WS-F** | lighting and effects: dynamic lights, fog, particles, emitters, swoosh/trails, shadows, glares, deferred-alpha |
| **WS-G** | 2D: HUD, fonts, menus, automap, cinema letterbox/fade, debug overlay |
| **WS-H** | multiplayer and views: per-camera view setup, split-screen viewport/scissor, per-view light load, scope/weapon overlays per view |

---

## 2. Per-file inventory

Counts: **slots** = display-list command slots consumed by the file's source text
(`gDList++` / `gfx++` / `(*pp)++` / `gSceneGeometryDL++` occurrences + one per `GFX_CMD`);
**stmts** = distinct command-writing statements (raw `->w0 =` writes + `GFX_W`/`GFX(`/`GFX_CMD`
+ `gSP*`/`gDP*` macro calls). A macro call usually *also* consumes a slot, so `stmts ≥ slots`.

### 2.1 `src/us/code/Render/Render.c` — 1802 lines — **WS-A / WS-E / WS-F** (the largest emitter)

slots 196 · stmts 229 · raw `->w0` 52 · macro calls 106 · `GFX_CMD` 7

| Function | Lines | Purpose | GBI emitted (approx. sites) | Bucket | Turok 1 counterpart |
|---|---|---|---|---|---|
| `Render_SetCombineMode` | 8-78 | cached combiner switch, 42-way `switch` | 42 × `gDPSetCombineMode` (0xFC), one per case (lines 12-53) | WS-A (shared state) | **direct**: `CGeometry__SetCombineMode` `geometry.c:294` |
| `Render_SetRenderMode` | 79-232 | cached RDP render mode, ~43 cases | 43 × `gDPSetOtherMode_L/H` (0xE2/0xE3) | WS-A | **direct**: `CGeometry__SetRenderMode` `geometry.c:503` |
| `Render_DrawShadowQuad` | 233-249 | blob-shadow / decal quad | 12: `gDPSetTextureImage`, `gDPSetTile`×2, `gDPLoadSync`, `gDPLoadBlockN`, `gDPPipeSync`, `gDPSetTileSize`, `gDPSetPrimColor`, `gSPMatrixLoad`, 2× `gSPDisplayList` (`sShadowQuadDL`/`sShadowQuadDL2`) | WS-F | **direct**: `CGeometry__DrawShadow` `geometry.c:2687` |
| `Render_SetupMaterial` | 264-529 | per-material RDP setup: texture load, colours, combiner, render+geometry mode | 20 explicit (`gDPSetTextureLOD` 315, `gDPSetPrimColor` 317, `gDPSetEnvColor` 319/340/350/…, plus `Render_SetCombineMode`/`SetRenderMode` delegation) | WS-E | **partial**: T1 folds this into `CGeometry__DrawSection` `geometry.c:1757/2387` + `turokMaterialFromSection` `geometry.c:869`; no standalone function |
| `Render_BeginDeferredAlpha` | 530-641 | second-pass translucent alpha: loads `sDeferredAlphaTexture`, sets fog geometry mode | 21 raw writes (531-552): `gDPSetTextureImage`, `gDPSetTile`, `gDPLoadSync`, `gDPLoadBlock`, `gDPPipeSync`, `gDPSetTile`, `gDPSetTileSize`, `gSPTexture`, `gDPSetTextureLUT`, `gSPSetGeometryMode` | WS-F | **no counterpart** (T1 has no deferred-alpha pass; nearest is `CGeometry__SetRenderMode` translucent modes) |
| `TableSet` / `TableAppend` | 642-660 | CISet table bookkeeping (no GBI) | 0 | WS-E | n/a |
| `Model_Decompress` | 661-914 | **display-list reader + writer**: expands a packed model part stream into real `Gfx` | 9 `GFX_W` (842-881): `gSP2Triangles`, `gSP1Triangle`, `gSPVertex` (segment-2 relative), `gSPMatrix` (segment-1), `gSPMoveWord`, `gSPEndDisplayList` | WS-E | **direct**: `CGeometry__Decompress` `geometry.c:2902` |
| `Render_DrawModel` | 915-967 | draw one LOD of a model resource | 7 `GFX_W` (934-955): `gSPSegment(1,m)`, `gSPMatrix`, `gSPSegment(2,tex)`, `gSPNumLights`, 2× `gSPLight`, `gSPDisplayList` per part | WS-E | **direct**: `CGeometry__DrawPart` `geometry.c:1657` / `CGeometry__DrawSection` `geometry.c:1757` |
| `find_node` | 968-987 | sort-tree lookup (no GBI) | 0 | WS-E | n/a |
| `Render_FlushModelBatch` | 988-1139 | files model parts into opaque/translucent sort trees (no GBI — queues only) | 0 | WS-E | **partial**: `CScene__TryAddTransparentInstance` `scene.c:108` |
| `Render_DrawBatches` | 1140-1270 | walks the sort trees and emits the frame's model draws (opaque → deferred → translucent) | 28 `GFX_W` (1158-1258): 3× light block, `gSPSegment`×2, `gSPMatrix`, `gSPTexture`, `gSPDisplayList`, `gDPSetTextureLOD`, `gDPSetPrimColor` | WS-E (+ deferred pass WS-F) | **direct**: `CScene__DrawInstances` `scene.c:3431` + `CScene__DrawTransparentInstances` `scene.c:5107` |
| `Render_DrawModelFlat` | 1271-1339 | flat-shaded (shadow) model draw | 17 (1281-1327): segment/matrix/lights + `gDPPipeSync`, `gDPSetTextureLUT`, `gSPTexture`, `gDPSetPrimColor`, `gDPSetCombineMode`, `gDPSetRenderMode`, `gSPClearGeometryMode`, `gSPSetGeometryMode`, `gSPDisplayList`×n | WS-F | **direct**: `CGeometry__DrawShadow` `geometry.c:2687` |
| `Render_DrawModelShared` | 1340-1382 | model draw with the shared `gScene_m_Geom` material | 8 (1355-1380) | WS-E | **partial**: `CGeometry__DrawSection` |
| `Model_DecompressCallback{,Terminated,Extra}` | 1386-1417 | CCache trampolines into `Model_Decompress` | 0 | WS-E | **direct**: `CGeometry__Decompress` callbacks |
| `Render_SetupFog` | 1418-1430 | derives `gFogGeometryMode` / render-mode fog bits (no GBI) | 0 | WS-F | **direct**: `CEngineApp__GetFogColor` `tengine.c:930` + camera fog emits |
| `Render_InvalidateModeCache` | 1431-1435 | clears `gCurrentCombineMode`/`gCurrentRenderMode` | 0 | WS-A | **direct**: `CGeometry__ResetDrawModes` `geometry.c:161` |
| `Render_ResetBatches` / `Render_FlushBatches` | 1436-1467 | batch queue reset/flush | 0 | WS-E | n/a |
| `Render_QueueModelInstance` / `ByKey` / `ByResource` | 1468-1633 | queue a model instance for batching; `ByResource` (1543-1633) has 7 raw writes at 1603-1628 (texture/segment setup) | 7 | WS-E | **partial**: `CGeometry__RequestBlock` `geometry.c:2739` |
| `Model_RequestTextures` / `Model_TouchTextures` | 1634-1713 | texture cache touch (no GBI) | 0 | WS-E | `CTextureLoader__RequestTextureSet` `textload.c:69` |
| `Render_ClearSortTrees` / `SortTreeFind` / `SortTreeInsert` | 1719-1803 | sort-tree management | 0 | WS-E | n/a |

### 2.2 `src/us/code/Hud/Hud.c` — 1476 lines — **WS-G**

slots 144 · stmts 167 · raw `->w0` 116 · macro calls 44 · `GFX_CMD` 7

| Function | Lines | Purpose | GBI (sites) | Turok 1 counterpart |
|---|---|---|---|---|
| `COnScreen__DrawBossBar` | 21-91 | boss health bar | 0 (delegates) | `COnScreen__DrawBarGraphic` `onscrn.c:2510` |
| `COverlay__Update` | 92-194 | overlay script machine | 0 | `COverlay__Update` `onscrn.c:1941` |
| `Hud_DrawBoxOutline` / `rectangle` / `Hud_DrawBevelBox` | 195-232 | HUD frames | 6 + 3 (`gDPSetPrimColor`/`gDPFillRectangle`) | `COnScreen__InitBoxDraw` `onscrn.c:2217` |
| `Hud_DrawNumber` | 233-320 | digit string | 0 (glyph loop) | `COnScreen__WriteText` `onscrn.c:2835` |
| **`COnScreen__BeginText`** | 321-405 | **the big one**: loads the 4-bit font atlas into TMEM and sets the two-cycle text combiner | **50** (327-393): `gDPPipeSync`, `gDPSetCycleType`, `Render_SetCombineMode(0x1A)`, port-only `gDPSetCombineMode` (line ~345), `Render_SetRenderMode(0x15)`, `gSPTexture`, `gDPSetTextureLUT`, `gDPSetTexturePersp`, `gDPSetTextureFilter`, `gDPSetTextureImage`, `gDPSetTile`×3, `gDPLoadSync`, `gDPLoadBlock`, `gDPSetTileSize`×2 | **direct**: `COnScreen__InitFontDraw` `onscrn.c:2668` (+ `PrepareLargeFont` 2722 / `PrepareSmallFont` 2735) |
| `COnScreen__SelectNormalFont` / `SelectFont3` / `SelectSmallFont` / `SelectTinyFont` / `SelectFont2` | 406-496, 1215-1219 | swap font tile setup | 22 + 7 + 15 + 7 (`gDPSetTile`/`gDPSetTileSize`/`gDPSetTextureImage`) | `COnScreen__PrepareLargeFont`/`PrepareKanjiFont`/`PrepareSmallFont`/`PrepareNintendoFont` `onscrn.c:2722-2741` |
| `Hud_DrawGlyph16x8` | 497-544 | one 16×8 glyph as a texture rectangle | 31 (498-544): `gSPScisTextureRectangle`/`gSPTextureRectangle` + `gDPSetPrimColor`/`gDPSetEnvColor` | `COnScreen__WriteText` `onscrn.c:2835` |
| `fontGlyphWidth` | 550-575 | metrics | 0 | `COnScreen__SetFontScale` `onscrn.c:2713` |
| `COnScreen__DrawText` / `DrawString` | 576-766 | text runs | 18 + 10 (per-glyph colour/alpha) | `COnScreen__WriteText` / `WriteSmallText` `onscrn.c:2835/2915` |
| `Hud_SetupTextureMode` | 767-781 | HUD texture mode for sprite draws | 8 | `COnScreen__InitTextureDraw` `onscrn.c:2080` |
| `Hud_DrawMaskedBlock{,Scaled,At,Sized}` | 782-829 | masked 16-bit block | 5 each (16 total) | `COnScreen__DrawGridGraphic` / `DrawScaledGridGraphic` `onscrn.c:2316/2345` |
| `Hud_DrawI4Block{,Scaled}` | 830-903 | I4 block | 2 + 2 | `COnScreen__Draw16BitGraphic` `onscrn.c:3975` |
| `DrawScaled` / `drawTileBlock` / `DrawScaledMasked` / `DrawMasked` | 881-979 | shared rectangle helpers | 0 (inline helpers) | `on16_stage*` `onscrn.c:3533-3762` |
| `Hud_DrawImageFrame` | 980-1010 | framed image | 3 | `COnScreen__DrawCompassGraphic` `onscrn.c:2391` |
| `COverlay__*`, `COnScreen__SetBoss*` | 1011-1107 | overlay state | 0 | `onscrn.c:1919-1825` |
| `Hud_LoadGraphicSet` / `GetImageFrame` / `GetSpriteSize` | 1108-1162 | asset lookup, no GBI | 0 | `CTextureLoader__*` `textload.c` |
| `Hud_SetupFillMode` | 1163-1175 | fill mode prologue | 7 (`gDPSetCycleType(FILL)`, `gDPSetCombineMode`, `gDPSetRenderMode`, `gDPSetFillColor`) | `CEngineApp__ClearBuffers` `tengine.c:996` |
| `Hud_FillRect` | 1176-1193 | one fill rectangle | 3 | `CEngineApp__ClearFrameBuffer` `tengine.c:3210` |
| `COnScreen__SetFontColor` / `SetFontScale` | 1194-1214 | text colour/scale | 0 | `onscrn.c:2703/2713` |
| `Hud_DrawGlyph16x16` | 1220-1254 | 16×16 glyph | 16 | `COnScreen__WriteText` |
| `COnScreen__DrawTextShadowed` | 1255-1263 | shadowed text | 0 | n/a |
| `Hud_DrawSprite` | 1264-1293 | HUD sprite (guarded by the `0x3E8` size check at 1267) | 0 (delegates) | `COnScreen__DrawGridGraphic` |
| `COnScreen__LoadFontTexture` / `GetFontTexture` | 1294-1325 | font atlas handle | 0 | `onscrn.c` font tables |
| `Hud_DrawMaskedImage{,Scaled}` / `Hud_DrawI4Image{,Scaled}` | 1326-1406 | masked/I4 images | 0 (helpers) | `onscrn.c:3975/4028` |
| `COnScreen__BuildCharacterLookUp` / `GetFontAdvance` | 1435-1473 | glyph metrics | 0 | n/a |

### 2.3 `src/us/code/CEngineApp/CEngineApp_engine.c` — 2080 lines — **WS-A**

slots 53 · stmts 80 · raw `->w0` 53 · macro calls 27

| Function | Lines | Purpose | GBI (sites) | Turok 1 counterpart |
|---|---|---|---|---|
| `EngineMode07_Title_Draw` | 117-170 | title screen: draws the title quad | 28 (121-154) texture + rectangle emits | `CEngineApp__DrawTITLE` `tengine.c:1700` |
| `Credits_Draw` | 171-266 | credits scroller | 0 (text helpers) | `CEngineApp__DrawCREDITS` `tengine.c:2026` |
| `CEngineApp__Construct` | 267-339 | sets `gDList = NULL` (278) | 0 | `CEngineApp__Construct` `tengine.c:593` |
| `CEngineApp__Main` | 340-449 | frame loop driver | 0 | `CEngineApp__Idle`/`mainproc` `tengine.c:434/582` |
| **`CEngineApp__BeginDisplayList`** | 450-500 | **opens the frame's list**: `gDList = …m_pDisplayList` (462), then `gSPSegment(0,0)`, `gSPDisplayList(gRspInitDL)`, `gSPDisplayList(gRdpInitDL)`, `gSPSetZImage(gDepthBuffer)`, `gSPViewport`, `gDPSetScissor` | 18 (463-491) via `DlCmd *d1..d6` | **direct**: `CEngineApp__InitDisplayLists` `tengine.c:3277` (+ `CEngineApp__SetupSegments` 925) |
| `fillTask` | 501-523 | fills an `OSScTask` with the F3DEX2/L3DEX ucode | 0 | `CEngineApp__CreateGraphicsTask` `tengine.c:3513` |
| `CEngineApp__SubmitGfxTask` | 524-607 (port) / 608-691 (N64) | submits the frame task, advances the framebuffer ring | 0 | **direct**: `CEngineApp__SendGraphicsTask` `tengine.c:3598` |
| `clearDepth` | 692-744 | depth-buffer clear rectangle | 27 (696-740): `gDPSetColorImage(z)`, `gDPSetCycleType(FILL)`, `gDPSetFillColor`, `gDPFillRectangle` | **direct**: `CEngineApp__ClearZBuffer` `tengine.c:1111` |
| `Render_DrawTextLines` | 745-821 | engine-level text lines (mode screens) | 21 (754-786) | `COnScreen__WriteText` `onscrn.c:2835` |
| `drawFade` | 822-847 | fade overlay | 0 (delegates) | `CEngineApp__DrawFade` `tengine.c:2231` |
| **`CEngineApp__Draw`** | 848-1005 | **the frame**: `CCache__BeginDisplayList`, `Texture_InvalidateCache`, `Render_SetupFog`, `BeginDisplayList`, mode draw, `drawFade`, resolution-clear block, `gDPFullSync`, `gSPEndDisplayList`, size bookkeeping, line-list branch (`gDList = …m_pLineList` at 927 + `Automap_Draw`) | 33 (874-938) | **direct**: `CEngineApp__BuildDispList` `tengine.c:1168` (+ `SetupDraw` 1494, `AdvanceFrameData` 3252) |
| `CEngineApp__AdvanceFrameData` | 1114-1124 | swaps `m_pDisplayList` between `gDisplayList0/1` | 0 | `CEngineApp__AdvanceFrameData` `tengine.c:3252` |
| `CEngineApp__DrawFilledRect` | 1125-1153 | generic filled rect | 6 | `CEngineApp__ClearFrameBuffer` `tengine.c:3210` |
| `CEngineApp__ClearDepthRect` | 1154-1208 | scissored depth clear (used by scope/weapon overlay) | 27 (1158-1202) | `CEngineApp__ClearZBuffer` `tengine.c:1111` |
| `CEngineApp__DrawFade` / `UpdateFade` / `SetupFadeTo` | 1313-1425 | fade state + overlay | 0 (delegates) | `tengine.c:2231/2294/2307` |
| `EngineModeNN_*_Draw` (Legal/PakCheck/DemoWarning/Gallery/Cinema/MainMenu/Ending/Switch) | 1531-2048 | mode screens | 0-2 each (mostly text helpers) | `CEngineApp__DrawLEGALSCREEN`/`DrawGAMEPAK`/`DrawGALLERY`/`DrawGAME` `tengine.c:1568-1767` |
| `EngineMode13_Game_Draw` | 1531-1543 | in-game draw entry → `CCameraPool__Draw` | 0 | `CEngineApp__DrawGAME` `tengine.c:1767` |

### 2.4 `src/us/code/CScene/CScene.c` — 6684 lines — **WS-D**

slots 32 · stmts 33 · raw `->w0` 32 · macro calls 1

| Function | Lines | Purpose | GBI (sites) | Turok 1 counterpart |
|---|---|---|---|---|
| **`CScene__BuildGeometryDisplayList`** | 2607-2807 | **builds `gSceneGeometryDL` once per frame**: opens with `gSPDisplayList(0)` placeholder, `gDPPipeSync`, `gDPSetCycleType`, 4× `gSPMoveWord` (clip ratio), walks sectors/regions with frustum tests calling `CStaticObject__Draw` / `CLevelActor__Draw`, closes with `gSPEndDisplayList`, then back-patches the placeholder's `w1 = GBI_ADDR(gDList)` (2797-2800) and appends `gSPDisplayList(gSceneGeometryDL)` | 30 (2645-2805) | **direct**: `CScene__DrawEnvironment` `scene.c:4665` (T1 emits inline per frame; T2 caches the sub-list) |
| `CScene__DrawGeometry` | 2812-3011 | per-camera geometry pass (register `$18` pinned) | 30 (2868-2919) | `CScene__DrawEnvironment` `scene.c:4665` |
| `CScene__DrawSortedList` | 756-839 | depth-sorted draw list | 12 (769-786): 4× `gSPMoveWord` clip ratio | `CScene__DrawInstances` `scene.c:3431` |
| `CScene__DrawRegisteredInstances` | 3736-3777 | registered instance pass | 13 (3737-3755): 4× clip ratio | `CScene__DrawSelf` `scene.c:3579` |
| `CScene__DrawParticles` | 3778-3802 | particle pass entry, sets clip ratio | 14 (3779-3793) | **direct**: `CScene__DrawParticles` `scene.c:3360` |
| `CScene__ComputeLights` / `FindLightsAt` / `SetupLighting` / `LoadLightSettings` | 840-898, 3012-3077, 5716-5736 | light selection (no GBI; feeds `gSceneLights`) | 0 | `CScene__SetupRealTimeLight` `scene.c:1272` |
| `CScene__DrawWarpFade` | 5621-5644 | warp fade overlay | 0 (delegates) | `CEngineApp__DrawWarp` `tengine.c:2791` |
| `CScene__DrawParticles`/`drawActor` | 6130-6142 | actor draw helper | 0 | `CScene__DrawInstances` |

All other `CScene__*` functions (load/decompress/save) emit nothing.

### 2.5 `src/us/code/CCamera/CCamera.c` — 3456 lines — **WS-H** (per-view) + WS-F

slots 51 · stmts 69 · raw `->w0` 9 · macro calls 11 · `GFX_CMD` 21 · local macro `GFX` at 1358

| Function | Lines | Purpose | GBI (sites) | Turok 1 counterpart |
|---|---|---|---|---|
| **`CCamera__DisplayListSetup`** | 1377-1497 | **per-view setup**: `gDPPipeSync`, `gSPDisplayList(gRspInitDL/gRdpInitDL)`, `gSPMatrix(projection)`, `gSPPerspNormalize`, `gSPViewport`, `gDPSetScissor`, `gSPLookAtX/Y`, `gDPSetTextureFilter`; then for non-main cameras a depth clear (`gDPSetColorImage(z)`, `gDPSetCycleType(FILL)`, `gDPSetFillColor`, `gDPFillRectangle`), fog (`gSPSetGeometryMode(G_FOG)`, `gSPFogPosition`, `gDPSetFogColor`), colour-image fill; ends with alpha-dither/cycle-type words and `DLights_Load(cam)` | 14 (1391-1492) via `GFX(*setup,…)` + `GFX(gDList,…)` | **direct**: `CCamera__DisplayListSetup` `camera.c:1127` |
| `ResetPixelScale` / `SetPixelScale` | 1360-1376 | viewport pixel scale | 0 | `camera.c:1127` (inline) |
| `CCamera__DrawScene` | 1517-1569 | **layered per-camera draw** (geometry → characters → instances → sky → emitters → trails → glares → weapon overlays) | 8 (1544-1555) viewport clear | **direct**: `CScene__Draw` `scene.c:2973` |
| `CCameraPool__Draw` | 1864-1942 | split-screen: iterates active cameras, re-inits RSP/RDP per view | 14 (1888-1938): `gDPPipeSync`, `gSPDisplayList(gRspInitDL/gRdpInitDL)`, `gSPViewport`, `gDPSetScissor`, `gDPSetColorImage`, `gDPSetCycleType` | **no counterpart**: T1 is single-camera; nearest `CEngineApp__SetupDraw` `tengine.c:1494` |
| `CCamera__DrawBorder` | 1943-1968 | viewport border fill | 5 `GFX_CMD` (1951-1955) + `FILL_RECT` | **no counterpart** (split-screen only) |
| `CCamera__DrawTints` | 652-741 | water/hurt/flash screen tints | 0 (delegates to `CEngineApp__DrawTint`) | `CEngineApp__DrawTint`/`DrawFlash` `tengine.c:2186/2196` |
| `CCamera__DrawGlare` / `DrawGlares` | 2222-2337 / 2349-2393 | sun lens flare sprites | 10 + 3 (2230-2321, 2362-2364) | `COnScreen__DrawLensFlare` `onscrn.c:1455`, `CEngineApp__DrawSunGlare` `tengine.c:2762`, `sun.c` |
| `CCamera__DrawHitFlash` / `DrawFlash` / `StartFlash` | 2568-2623 | hit/flash overlays | 0 (delegates) | `CEngineApp__DoColorFlash` `tengine.c:2120` |
| `CCamera__LoadOnScreenProjection` | 2715-2724 | swaps in the on-screen (menu) projection | 3 (2716-2719) `gSPMatrix` | **no counterpart** |
| `CCamera__StartWarp2` | 2708-2714 | warp effect | 1 (2714) | `CEngineApp__DrawWarp` `tengine.c:2791` |
| `CCamera__Advance` | 1026-1359 | camera update; line 1358 defines the `GFX` macro | 0 | `CCamera__Update` `camera.c:691` |

### 2.6 `src/us/code/Texture/Texture.c` — 350 lines — **WS-E** (texture build/load)

slots 35 · stmts 35 · macro calls 35

| Function | Lines | Purpose | GBI (sites) | Turok 1 counterpart |
|---|---|---|---|---|
| `Texture_DecompressCallback` | 30-117 | **builds textures**: RNC/ProPack decompress, CI/IA/RGBA pixel re-packing into the host-decodable form (see the `TARGET_PORT` branches at 100-116) | 0 (pure data) | **direct**: `CTextureLoader__Decompress` `textload.c:86` (+ `turokNativeDecodeTexture` `textload.c:425`) |
| `func_00207908` | 305-308 | stub | 0 | n/a |
| `Material_GetTextureSet` | 315-317 | stub | 0 | n/a |
| `Texture_RequestSync` / `Texture_Request` | 323-332 | CCache request for a texture set | 0 | `CTextureLoader__RequestTextureSet` `textload.c:69` |
| `Texture_GetInfo` | 333-346 | width/height/frames/palettes | 0 | `CTextureLoader__GetTextureInfo` `textload.c:153` |
| `Texture_InvalidateCache` | 348-351 | clears `sLoadedTexture` | 0 | `CTextureLoader__InvalidateTextureCache` `textload.c:33` |
| **`Texture_Load`** | 156-301 | **the texture loader**: `LOAD_TEXTURE_BLOCK` (131-140) and `LOAD_TLUT` (141-149) macros emit `gDPSetTextureImage`, `gDPSetTile`, `gDPLoadSync`, `gDPLoadBlockN`, `gDPPipeSync`, `gDPSetTile`, `gDPSetTileSize` (7 slots each) and `gDPSetTextureImage`/`gDPTileSync`/`gDPSetTile`/`gDPLoadSync`/`gDPLoadTLUTCmd`/`gDPPipeSync` (6 slots); one per format case (CI8, CI4, CI4+IA16 via `T2Port_TextureCI4IA16`, IA…). **Cases 4 (RGBA16) and 5 (I16) do not build the load inline** — they select a static list into a local `list` (`sTextureLoadDL_Mode2` 265 / `_Mode3` 268 / `_Detail` + `_DetailMirror` 272-273, 277-278 / `_I16` 288) and jump into it with `gSPDisplayList(gDList++, list)` at 280/288, then set hardware LOD via `gSPTexture(…, level = 5 or 6, …)` at 295-300 — the only mip/LOD path in the game | 35 macro calls / 35 slots | **direct**: `CTextureLoader__LoadTexture` (called from `CGeometry__DrawSection` `geometry.c:1757`, `scene.c`, `onscrn.c`, `particle.c`) |

### 2.7 `src/us/code/CCache/CCache.c` — 2224 lines — **WS-A** (display-list lifetime)

slots 16 · stmts 14 · macro calls 12

| Function | Lines | Purpose | GBI | Turok 1 counterpart |
|---|---|---|---|---|
| `CCache__BeginDisplayList` | 1372-1397 | marks the frame's display-list lock set active (`gCache.currentDlist = idx`) | 0 | **no counterpart** (T1 `CCartCache` has no per-list lock) |
| `CCache__EndDisplayList` | 1398-1425 | returns whether the list is still valid | 0 | n/a |
| `CCache__LockForDisplayList` | 1426-1458 | pins a resource until its list has run (bits `0x200`/`0x400`) | 0 | n/a |
| `CCache__PostDisplayListDone` | 1459-1462 | posts the list-done message (called from `t2sched.c:295`, `__scHandleRSP.c:199`) | 0 | n/a |
| `CCache__WaitForDisplayLists` | 160-214 | blocks until a list retires | 0 | n/a |
| `CCache__ClearCurrentDisplayList` / `ClearDisplayListLocks` / `ReleaseDisplayList` | 2082-2108 / 2204-2225 | lock bookkeeping | 0 | n/a |
| **`CCache__DrawDebug`** | 961-1062 | heap debug overlay | **16** (978-1047): `gDPPipeSync`, `gDPSetCycleType1Cycle`, `Render_SetCombineMode(0x19)`, `Render_SetRenderMode(0x15/0x1B)`, `gDPSetPrimColor`×2, `gDPFillRectangle`×2, then per-span fills | **no counterpart** (T1 has no cache debug overlay) |

### 2.8 `src/us/code/CParticle/CParticle.c` — 5094 lines — **WS-F**

slots 25 · stmts 25 · `GFX_CMD` 21 · raw `->w0` 4

| Function | Lines | Purpose | GBI (sites) | Turok 1 counterpart |
|---|---|---|---|---|
| `CParticle__BuildMatrix` | 1964-2456 | billboard/camera-aligned matrix; 4 raw writes at 2294-2298 | 4 | `CParticle__GetAlignmentRotation` `particle.c:667` |
| **`CParticle__DrawSprite`** | 2497-2735 | **the particle sprite**: size guard (2522), `Texture_Request`/`Texture_Load`, then raw `GFX_CMD`s — `gSPMatrix` (2630, 2638), `gSPTexture` scale (2656, 2715), `gDPSetEnvColor` (2702/2705/2708), `gSPVertex(gParticleSpriteVtx)` (2713), `gDPSetPrimColor` (2721/2724/2727), `gSP2Triangles` (2730) | 12 | **direct**: `CParticle__Draw` `particle.c:2657` |
| **`CParticleSystem__Draw`** | 3887-3995 | system-level prologue/epilogue around the draw walk | 9 (3900-3992): `gDPPipeSync`, `gDPSetOtherMode_H`×3, `gSPGeometryMode` | **direct**: `CParticleSystem__Draw` `particle.c:1952` |
| `CParticle__AddDrawModeBits` / `GetDrawMode` | 3996-4050 | draw-mode flags | 0 | `CParticle__Draw` (inline) |
| `CParticle__DrawModel` | 4549-4554 | particle-as-model draw | 0 (delegates to `Render_DrawModel`) | `CParticle__Draw` |
| `CParticleSystem__InsertDrawSorted` | 4759-4776 | draw ordering | 0 | `CParticleSystem__AddParticleToDrawList` `particle.c:1030` |

### 2.9 `src/us/code/CEmitter/CEmitter.c` — 599 lines — **WS-F**

slots 16 · stmts 17 · `GFX_CMD` 12 · macro calls 1

| Function | Lines | Purpose | GBI (sites) | Turok 1 counterpart |
|---|---|---|---|---|
| `CEmitter__Draw` | 21-252 | one sky/environment emitter billboard: `gDPPipeSync` (53), `Texture_Load`, per-face `gSPVertex` (225) + `gSP1Triangle` (229) | 12 | **partial**: `CSpecialFx__SetDrawFxVars` `fx.c:2153` / `CFxSystem__Draw` `fx.c:1466` |
| `CEmitterPool__Draw` | 408-506 | emitter pool prologue: `gDPPipeSync`, `gSPMatrix(gIdentityMtx)`, 4× `gSPMoveWord` clip ratio, `gSPGeometryMode`, `gDPSetCycleType`, `Render_SetRenderMode(0xD)`, `gDPSetTexturePersp`, `gDPSetTextureFilter` | 12 (419-431) | **direct**: `CFxSystem__Draw` `fx.c:1466` |

### 2.10 `src/us/code/Trail/Trail.c` — 1816 lines — **WS-F** (swoosh / ribbons / decals)

slots 35 · stmts 35 · `GFX_CMD` 15 · raw `->w0` 20

| Function | Lines | Purpose | GBI (sites) | Turok 1 counterpart |
|---|---|---|---|---|
| `Trail_DrawTextured` | 423-512 | textured ribbon: `gSPMatrix` (530, 536), `gSPVertex` (535, 540), 2× raw `cmd` writes (543, 550) for triangles, `Texture_Load` (484) | 12 | **direct**: `CFxSystem__DrawSwoosh` `fx.c:1064` (+ `FxSwooshFlush` `fx.c:853`) |
| `Trail_DrawUntextured` | 513-563 | flat ribbon | 10 (530-552) | `CFxSystem__DrawSwoosh` `fx.c:1064` |
| `Trail_DrawAll` | 852-906 | per-camera swoosh walk | 6 (855-863) | **direct**: `CFxSystem__DrawSwooshes` `fx.c:1437` |
| **`SwooshSystem_DrawDecals`** | 1117-1170 | blood/impact decals: full `gDPLoadTextureBlock`-equivalent for `gShadowTexture` (1126-1135), `gSPDisplayList(sDecalSetupDList)` (1136), then per decal `gSPMatrix` (1156), `gSPVertex(gUnitQuadVtx)` (1157), `gSP2Triangles` (1158) | 14 | **partial**: `CGeometry__DrawShadow(…, Decal=TRUE)` `geometry.c:2687` |
| `Morph_BlendVertices{,Tex}` | 79-170 | vertex morph (no GBI) | 0 | `CFxSystem__DrawSwoosh` (inline morph) |
| `RibbonVtxPool_Alloc` / `Reset` | 1180-1204 | vertex pool | 0 | `CFxSystem__AllocateVertexList` `fx.c:1199` |
| `Trail_Draw` | 1731-1747 | entry | 0 | `CFxSystem__DrawSwooshes` |

### 2.11 `src/us/code/CPlayer/CPlayer.c` — 10294 lines — **WS-H** / WS-E

slots 21 · stmts 23 · `GFX_CMD` 7 · raw `->w0` 14

| Function | Lines | Purpose | GBI (sites) | Turok 1 counterpart |
|---|---|---|---|---|
| `CPlayer__DrawScope` | 542-600 | sniper-scope model raised to the view: `gDPSetAlphaDither`/`gDPSetTexturePersp`/`gDPSetTextureFilter` (554-566), `CEngineApp__ClearDepthRect`, `Render_QueueModelByKey`, restore (587) | 12 | **no counterpart** (T1 has no zoom scope) |
| `CPlayer__DrawCharacter` | 2099-2131 | per-player character draw prologue: `gDPPipeSync`, `gDPSetCycleType`, `gSPSetGeometryMode`, 4× `gSPMoveWord` clip ratio | 22 (2101-2131) | `CScene__DrawSelf` `scene.c:3579` (T1 draws the player as an instance) |
| `CPlayer__DrawWeaponOverlay` | 2138-2162 | weapon HUD overlay, scissored: `GFX_CMD` ×7 (2146-2162) | 7 | **partial**: `COnScreen__DrawWeaponSelection` `onscrn.c:1637` |
| `CBarrel__DrawIcons` | 2857-2930 | ammo pip icons | 3 (2921-2923) | `COnScreen__DrawGridGraphic` `onscrn.c:2316` |
| `dl_next` | 3539-3545 | `static __inline__ Gfx *dl_next(void)` — the only function in the tree returning `Gfx *` | 2 | n/a |
| `CPlayer__DrawHud` | 3546-3600 | player HUD | 4 (3576-3580) | `COnScreen__Draw` `onscrn.c:866` |
| `CBarrel__Draw` | 8241-8250 | weapon model draw | 4 (8242-8247) | `CGameObjectInstance__Draw` (T1 `scene.c`) |

### 2.12 `src/us/code/CGameObjectInstance/CGameObjectInstance.c` — 3794 lines — **WS-E / WS-F**

slots 2 · stmts 2

| Function | Lines | Purpose | GBI | Turok 1 counterpart |
|---|---|---|---|---|
| `CGameObjectInstance__SubmitShadowModel` | 3116-3141 | projected shadow: `gSPMatrix(m)` (3129), `Render_DrawModelFlat`, `gSPMatrix(projection)` restore (3138) | 2 | **direct**: `CGeometry__DrawShadow` `geometry.c:2687` (+ `CEngineApp__SetupShadowVtxs` `tengine.c:759`) |

### 2.13 `src/us/code/DLightsLoad/DLightsLoad.c` — 102 lines — **WS-F**

slots 3 · stmts 3

| Function | Lines | Purpose | GBI | Turok 1 counterpart |
|---|---|---|---|---|
| `DLights_Load` | 45-94 | per-view dynamic light block: `gSPClearGeometryMode(G_LIGHTING)` when no lights (54) else `gSPSetGeometryMode(G_LIGHTING)` (59), then 8× `gSPLight(&gDLightBuffer[i])` (87) | 3 (5 raw writes) | **partial**: `CScene__SetupRealTimeLight` `scene.c:1272` |
| `DLights_SwapBuffers` | 95-103 | double-buffers `gDLightBuffer` | 0 | n/a |

### 2.14 `src/us/vm1/AutomapDraw/AutomapDraw.c` — 958 lines — **WS-G** (line list, L3DEX)

slots 34 · stmts 45 · `GFX_CMD` 34 · macro calls 11

| Function | Lines | Purpose | GBI (sites) | Turok 1 counterpart |
|---|---|---|---|---|
| `Automap_Update` | 65-191 | reveal/visibility bookkeeping | 1 (158) | `Automap_Update` analogue: `DoRevealMap` `map.c:98` |
| `T2Automap_Flush` | 228-244 | batches queued quads: `gSPVertex` (`VTX_W0`) + `gSP2Triangles` per quad (235-238) | 2 | **partial**: `MapNativeFlush` `map.c:476` |
| `T2Automap_Line` | 245-278 | thickens a line into a quad (no GBI) | 0 | `ClipLine2D` `map.c:332` |
| **`Automap_Draw`** | 279-779 | **the automap list** (runs on the *line* list, L3DEX): `gSPSegment(0,0)`, `gSPDisplayList(gRspInitDL/gRdpInitDL)`, `gDPSetScissor`, `gDPSetColorImage`, `gSPViewport`, `gDPPipeSync`, `gDPSetCycleType(1CYCLE)`, `gDPSetRenderMode`, `gDPSetCombineMode(G_CC_SHADE)`, `gSPClearGeometryMode`, `gSPSetGeometryMode`, `gSPTexture(off)`, 3× `gSPMoveWord` clip ratio (344-360); then per map edge `gSPVertex` + 6× `gSPLine3D` (`LINE_W0`) (735-759) | 32 | **direct**: `CEngineApp__DrawMap` `map.c:303` + `DoDrawMap` `map.c:543` + `SetupMapVertices` `map.c:233` |
| `Automap_RevealRegion` / `Open` / `Close` / `Reset` / `IsShown` / `EdgeVisible` | 21-64, 838-959 | state | 0 | `map.c:98-218` |

`src/us/vm2/AutomapDraw` has no separate copy (vm2 shares vm1's automap).

### 2.15 `src/us/vm1/Cinema/func_0040F240.c` — 1376 lines — **WS-G** (cinema)

slots 23 · stmts 23 · raw `->w0` 23

| Function | Lines | Purpose | GBI (sites) | Turok 1 counterpart |
|---|---|---|---|---|
| `Cinema_DrawFrameEdges` | 806-838 | letterbox frame border: `gDPPipeSync`, `gDPSetOtherMode_H`, `gDPSetCombineMode`, `gDPSetOtherMode_L`, `gDPSetPrimColor`, 4× `gDPFillRectangle`, `gDPPipeSync`, `gDPSetOtherMode_H`, `gDPSetCombineMode`, `gDPSetOtherMode_L`, `gDPSetOtherMode(0xF7)`, 4× `gDPFillRectangle` | 18 (814-833) | **partial**: `CCamera__InLetterBoxMode` `camera.c:1920` (T1 letterboxes by viewport scale, not by fill) |
| `Cinema_DrawLetterbox` | 839-880 | top/bottom letterbox bars | 5 (864-870) | `camera.c:1920` |
| `Cinema_DrawFade` | 881-952 | cinema fade overlay | 0 (delegates to `CEngineApp__DrawFade`) | `CEngineApp__DrawFade` `tengine.c:2231` |
| `Cinema_Load`/`UpdateCamera`/`GetFadeColor`/… | 44-1377 | spline/cue machinery | 0 | `cinecam.c` |

### 2.16 `src/us/vm1/MenuItem/func_00413230.c` — 1989 lines — **WS-G** (menus)

slots 7 · stmts 7 · raw `->w0` 7

| Function | Lines | Purpose | GBI (sites) | Turok 1 counterpart |
|---|---|---|---|---|
| `MenuItem_DrawModel` | 590-731 | 3D model inside a menu (options/pause): 4 blocks of `Gfx **pp = &gDList; Gfx *q = (*pp)++;` writing `gDPPipeSync`, `gDPSetCycleType`, `gDPSetTexturePersp`, `gDPSetTextureFilter` (603-697) | 7 | **partial**: `InitWeaponSelectDraw` `onscrn.c:1596` / `frontend.c` |
| `Menu_DrawFlash` | 1771-1795 | menu selection flash | 5 (1774-1785) | `CEngineApp__DoFlash` `tengine.c:2071` |
| `Menu_Draw` / `Menu_DrawBar` / `MenuItem_DrawString` / `DrawImage` / `DrawSlider` | 1079-1238, 387-589 | menu chrome (delegates to `Hud_*`) | 0 | `onscrn.c:2080-2510`, `options.c`, `frontend.c` |

### 2.17 `src/us/vm1/Video/Video.c` — 380 lines — **WS-G** (inventory screen)

slots 4 · stmts 4 · raw `->w0` 4

| Function | Lines | Purpose | GBI | Turok 1 counterpart |
|---|---|---|---|---|
| `InventoryMenu_DrawItem` | 281-336 | one inventory cell: `gDPPipeSync`, `gDPSetCycleType`, `gDPSetEnvColor` (owned/greyed) then `Hud_DrawSprite` | 4 (316-332) | **partial**: `COnScreen__DrawGridGraphic` `onscrn.c:2316` |
| `Video_ApplyResolution` / `SetMode` / `ResizeViMode` / `NextResolution` | 33-280 | VI mode + framebuffer sizing (`gDisplayListSize` consumers) | 0 | `cart.c` / `cfb.c` |

### 2.18 vm2 mirrors

`src/us/vm2/Cinema/func_00448240.c`, `src/us/vm2/MenuItem/func_0044C230.c`,
`src/us/vm2/Video/Video_2.c` are byte-for-byte equivalents of their vm1 twins with a
different load address; each has the same site counts (23 / 7 / 4) at offsets +6 lines
(Cinema), −65 (MenuItem), −47 (Video). `src/us/vm2/MissionMenu/MissionMenu_2.c:355-361`
allocates the display/line lists exactly as `src/us/vm1/MissionMenu/MissionMenu.c:363-369`.

### 2.19 Port-side (not game emitters, but display-list consumers)

| File | Lines | Role |
|---|---|---|
| `port/app/game.cpp` | 87-165 `DumpVtxMtx`/`DumpDL`, 171-225 `CheckDL`/`AddrOk`, 1041-1045 `sJoinDL` | **display-list readers** (diagnostics only): walk `G_DL`, decode `G_VTX`/`G_MTX`/`G_MOVEMEM`/`G_SETTIMG`, resolve `G_MW_SEGMENT`, flag truncated pointers |
| `port/game/t2sched.c` | 230-295, 495-554, 554+ | scheduler: takes the gfx task, posts `CCache__PostDisplayListDone(0, frame->m_pDisplayList == gDisplayList0)` at 295 |
| `port/runtime/t2ultra.c` | 388-460 | `osSpTaskLoadGo` shim: stashes the SP task (`sGfxTask`), `T2Port_TakeGfxTask` hands the list to the host renderer |
| `port/game/t2tex.c` | 41+ `T2Port_TextureCI4IA16` | **texture builder**: expands CI4+IA16 → IA16 so Fast3D can decode it (called from `Texture.c:226`) |
| `port/src/tgfx_*.c`, `port/src/gl/*.inc`, `port/fast3d/*` | — | native renderer / GL+PICA back ends; **no `Gfx` walker** (marker/record protocol, see `docs/port/GBI.md`) |
| `port/tests/gbi/{game_side.c,lus_side.c,gbi_test.c}` | — | GBI equivalence harness: `game_side.c` 3 `GFX_CMD`, `lus_side.c` 3 `GFX_CMD` + 10 `gDP*` |

---

## 3. Static display lists (generated data)

Declared in `include/globals/render.h:41-55, 96-98` and `include/globals/hud.h:14`;
defined in `port/gen/data_rodata.c` (host layout: 16 bytes per command).

| Symbol | Declared | Defined | Contents (decoded) | Emitted by |
|---|---|---|---|---|
| `gRspInitDL` | `render.h:41` (`Gfx[6]`) | `data_rodata.c:2335-2343` | 6 cmds: `gSPClearGeometryMode(-1)`, `gSPSetGeometryMode(G_ZBUFFER)`, `gSPNumLights`, `gSPLight(&gSceneLights+8,1)`, `gSPLight(&gSceneLights,2)`, `gSPEndDisplayList` | `CEngineApp__BeginDisplayList:468`, `CCamera__DisplayListSetup:1394`, `CCameraPool__Draw:1890`, `Automap_Draw:346` |
| `gRdpInitDL` | `render.h:42` (`Gfx[12]`) | `data_rodata.c:2345-2352` | 12 cmds: 9 × `gDPSetOtherMode_H` (0xE3: cycle type, texture LOD/detail/LUT/convert/persp/filter, alpha compare), 1 × `gDPSetOtherMode_L` (0xE2), `gDPPipeSync`, `gSPEndDisplayList` | same four call sites (`:471`, `:1395`, `:1891`, `:347`) |
| `sTextureLoadDL_Detail` | `render.h:45` (`Gfx[16]`) | `data_rodata.c:2354-2364` | `gDPSetTile`(load tile 7) + `gDPLoadBlock` + 7 × (`gDPSetTile`+`gDPSetTileSize`) for render tiles 0-6 + `gDPSetTextureLUT(G_TT_NONE)` + `gSPEndDisplayList` | **live**: `Texture_Load` case 4, `Texture.c:272/277` → `gSPDisplayList` at `:280` (RGBA16 mip chain, `info[5]` 0/1) |
| `sTextureLoadDL_DetailMirror` | `render.h:46` (`Gfx[16]`) | `data_rodata.c:2366-2376` | same, with `G_TX_MIRROR` wrap bits set in the tile words | **live**: `Texture.c:273/278` when `wrapS & 1` |
| `sTextureLoadDL_Mode2` | `render.h:47` (`Gfx[19]`) | `data_rodata.c:2378-2390` | as Detail + an extra render-tile pair and `gDPSetOtherMode_H` detail word | **live**: `Texture.c:265` (case 4 default / `info[5] == 2`) |
| `sTextureLoadDL_Mode3` | `render.h:48` (`Gfx[19]`) | `data_rodata.c:2392-2404` | as Mode2 with a different detail/mixer word | **live**: `Texture.c:268` (`info[5] == 3`) |
| `sTextureLoadDL_I16` | `render.h:49` (`Gfx[19]`) | `data_rodata.c:2406-2418` | same shape, `G_IM_FMT_I`/`G_IM_SIZ_16b` tile encodings | **live**: `Texture.c:288` (case 5, I16 mip chain) |
| `sShadowQuadDL` | `render.h:53` (`Gfx[17]`) | `data_rodata.c:2420-2433` | `gDPSetTextureLUT`, `gSPTexture(off)`, 2 × `gSPGeometryMode`, `gDPSetCombineMode`, `gDPSetRenderMode`, 4 × `gSPMoveWord`(clip ratio), `gSPVertex(&gUnitQuadVtx,4,0)`, 2 × `gSP2Triangles`, 4 × `gSPMoveWord`, `gSPEndDisplayList` | `Render_DrawShadowQuad:248` |
| `sShadowQuadDL2` | `render.h:54` (`Gfx[18]`) | `data_rodata.c:2435-2449` | as `sShadowQuadDL` with a different render-mode word and a trailing `gDPLoadSync` | `Render_DrawShadowQuad:249` |
| `sDecalSetupDList` | `render.h:96` | `data_rodata.c:2829-2845+` | two concatenated mode blocks (render mode + combiner + clip ratio + `gSPVertex(&gUnitQuadVtx)`) separated by `gSPEndDisplayList` | `SwooshSystem_DrawDecals:1136` |
| `sHudGlyph16x16LoadDL` | `hud.h:14` (`Gfx[8]`) | `data_rodata.c:6281-6286` | 7 cmds: `gDPSetTile`(load), `gDPLoadSync`, `gDPLoadBlock(tile 7, lrs 0x3F8, dxt 7)`, `gDPipeSync`, `gDPSetTile`(render tile 0), `gDPSetTileSize`, `gSPEndDisplayList` — a static `gDPLoadTextureBlock` for the 16×16 glyph atlas | **live**: `Hud_DrawGlyph16x16`, `Hud.c:1243` — reached with a **raw** `G_DL` word (`g->w0 = 0xDE000000; g->w1 = GBI_ADDR(sHudGlyph16x16LoadDL)`), so a `gSPDisplayList(` grep misses it |
| `gShadowTexture` | `render.h:55` (`u8[256]`) | `data_rodata.c:2453-2464` | 16×16 I8 radial blob (not a display list) | `Render_DrawShadowQuad:237`, `SwooshSystem_DrawDecals:1128` |
| `sDeferredAlphaTexture` | `render.h:97` | `data_rodata.c:2465+` | 0x200-byte alpha source (not a display list) | `Render_BeginDeferredAlpha:534` |
| `gUnitQuadVtx` | `render.h:98` (`Vtx_t[4]`) | `data_bss.c:1122` / `data_rodata.c:2428,2443,2837` | XZ unit quad, white, 32×32 texels | `sShadowQuadDL*`, `sDecalSetupDList`, `SwooshSystem_DrawDecals:1157` |
| `gParticleSpriteVtx` | — | `port/gen/data_libultra.c:2099` | 4-vertex sprite quad | `CParticle__DrawSprite:2713` |

**Anomaly worth flagging (port data-generation artifact, not a game bug):** the declared
lengths of `sHudGlyph16x16LoadDL` (`[8]`, but only 7 real commands) and `sShadowQuadDL2`
(`[18]`) overshoot the actual command run, so the final initialiser row holds *adjacent
rodata*, not commands — `0xACC00004 / 0xAC0000A2` (two N64 pointers) in
`sHudGlyph16x16LoadDL`, and `w1 = 0x96440000` (not a valid F3DEX2 opcode) trailing
`sShadowQuadDL2`. The reloc table sizes them at the N64 stride (`port/gen/relocs.c:2375`
`{0x800B2C90, 0x40, …}` = 8 × 8 bytes), which is correct on N64 but under-sizes the
host-stride array, so the generator spilled the next row in. **Do not treat those trailing
words as GBI when walking the arrays.**

---

## 4. Display-list traversal / readers in runtime and game code

| Site | What it reads |
|---|---|
| `Render.c:661-914` `Model_Decompress` | **the main reader**: walks a packed model-part byte stream and *materialises* `Gfx` (triangle / vertex / matrix / moveword opcodes), sizing with `GFX_SIZE` (754, 763, 767, 773, 879) |
| `ModelSweep/ModelSweep.c:265-269` `typedef Gfx DLCmd`, `283-…` `ModelSweep_TestGroup`, called at `:421` | reads a model part's **decompressed display list** for collision: `DLCMD_SEGOFF(cmd) + GBI_ADDR(ms->meshes)` at `:342`, decoding `G_VTX`/`G_TRI1`/`G_TRI2` |
| `Render.c:924, 1283, 1349, 1596`; `CParticle.c:2522`; `Hud.c:1267` | `gDisplayListSize` remaining-command guards (read the cursor, not the list) |
| `CScene.c:2643, 2797-2805` | writes then **back-patches** `gSceneGeometryDL`'s leading `gSPDisplayList` word with the final `gDList` |
| `CCache.c:160-214, 1372-1462, 2082-2108, 2204-2225` | display-list lock lifetime (`dlistValid`, `dlistCount`, bits `0x200`/`0x400`) |
| `__scHandleRSP/__scHandleRSP.c:199`, `port/game/t2sched.c:295` | list-retired message (`m_pDisplayList == gDisplayList0`) |
| `CEngineApp_engine.c:920, 936` | `m_DisplayListSize` / `m_LineListSize` = byte span of the cursor |
| `port/app/game.cpp:87-225` | `DumpDL` / `CheckDL` — full recursive walkers (`T2_DLDUMP`, `T2_DLCHECK`) |
| `port/runtime/t2ultra.c:388-460`, `port/game/t2sched.c:230-295` | hand the list to the host renderer / scheduler |

**Where textures are built:** `Texture.c:30-117` `Texture_DecompressCallback` (decompress +
pixel re-pack), `Texture.c:156-301` `Texture_Load` (TMEM load commands),
`port/game/t2tex.c:41+` `T2Port_TextureCI4IA16` (CI4+IA16 → IA16 expansion),
`Render.c:530-641` `Render_BeginDeferredAlpha` (deferred alpha texture),
`Hud.c:1294-1325` `COnScreen__LoadFontTexture` (font atlas into `sOnScreenFontTextureBuffer`).

---

## 5. Functions taking or returning `Gfx *` across the tree

**Result: the game source has essentially none.** Turok 2's engine never threads a display-list
pointer; every emitter writes the global `gDList`.

Complete list of `Gfx *`-typed entities:

| Name | File:line | Kind |
|---|---|---|
| `gDList` | `include/gfx.h:30` (defn `port/tests/gbi/game_side.c:7`; assigned `CEngineApp_engine.c:278, 462, 927`) | global cursor |
| `gSceneGeometryDL` | `include/globals/scene.h:77` (used `CScene.c:2643, 2797, 2805`) | cached sub-list head |
| `dl_next` | `src/us/code/CPlayer/CPlayer.c:3539` | `static __inline__ Gfx *(void)` — **the only function returning `Gfx *`** |
| `Render_SetupMaterial` local `Gfx *cmd` | `Render.c:531` | local |
| `Render_DrawModelFlat` local `Gfx *sync` | `Render.c:1281` | local (back-patched `gDPPipeSync`) |
| `Model_Decompress` locals `Gfx *start, *gfx` | `Render.c:702-703` | locals (output write cursor) |
| `Render_DrawShadowQuad` local `Gfx *list` | `Render.c:234` | local |
| `Texture_Load` local `Gfx *list` | `Texture.c:169` | local (unused) |
| `Trail_DrawTextured` local `Gfx *vertices` | `Trail.c:430` (cast at 488, 493) | local |
| `CCamera__DisplayListSetup` locals `Gfx **setup`, `Gfx **clearDl` | `CCamera.c:1391, 1433` | `&gDList` aliases |
| `MenuItem_DrawModel` local `Gfx *d`, `Gfx **pp`, `Gfx *q` | `func_00413230.c:603, 616, 676-695` | `&gDList` aliases |
| `CPlayer__DrawCharacter` / `CScene__Draw*` / `Video` / `Cinema` locals `Gfx *g` | `CPlayer.c:2101`, `CScene.c:2645…`, `Video.c:316…` | locals |
| `DlCmd *d1..d6` | `CEngineApp_engine.c:455-460` (type `include/rw/junk_types.h:193`) | parallel two-word command struct |
| `typedef Gfx DLCmd` | `ModelSweep.c:269` | reader alias |

Contrast with Turok 1, where `Gfx **ppDLP` is a parameter of `CGeometry__DrawSection`,
`CGeometry__DrawPart`, `CGeometry__DrawShadow`, `CGeometry__Decompress`,
`CCamera__DisplayListSetup`, `CScene__Draw*`, `CParticleSystem__Draw`, `CParticle__Draw`,
`CFxSystem__Draw{,Swoosh,Swooshes}`, `COnScreen__Draw*`, `DoDrawMap`, `CEngineApp__BuildDispList`, etc.

---

## 6. Grep commands and counts

Commands (run from the repo root, branch `native-renderer`):

```bash
# 1. which files touch the GBI layer at all
grep -rlE "gDList|Gfx|gSP[A-Z]|gDP[A-Z]|GFX_CMD|GFX_W|_GBI_CMD|GBI_ADDR" \
     --include=*.c --include=*.h --include=*.cpp src include port | sort

# 2. per-file command-slot and statement counts (the table below)
grep -c "gDList++" FILE ; grep -c "GFX_CMD(" FILE ; grep -c "GFX_W(" FILE ;
grep -cE "\bg(SP|DP)[A-Z][A-Za-z0-9_]*\(" FILE ; grep -cE "\->w0 *=" FILE

# 3. raw opcode writes (0xD*/0xE*/0xF*)
grep -rnE "0x[DEF][0-9A-F]{7}" --include=*.c src | wc -l

# 4. the engine's own append idiom
grep -rn "GFX_CMD\|GFX_W\|_GBI_CMD\|GBI_ADDR\|GBI_SEGADDR" --include=*.c --include=*.h src include | wc -l

# 5. static display lists
grep -rn "gRspInitDL\|gRdpInitDL\|sShadowQuadDL\|sTextureLoadDL\|sHudGlyph\|sDecalSetupDList" \
     --include=*.c --include=*.h src include port | sort

# 6. size guards / frame list plumbing
grep -rn "gDisplayListSize\|m_pDisplayList\|m_pLineList" --include=*.c --include=*.h src include port
```

Counts (verified):

| Metric | Count | Scope |
|---|---|---|
| Files containing any GBI token | 76 | `src` + `include` + `port` (`.c/.h/.cpp`) |
| Files that actually **emit** commands | 20 (+ `include/gbi_t2.h`, macro bodies only) | 13 in `src/us/code`, 7 in `src/us/vm1`/`vm2` |
| `GFX_CMD(` call sites | 125 | `src` + `include` |
| `GFX_W(` call sites | 91 (incl. 2 in the `gbi_t2.h` macro bodies) | `src` + `include` |
| `GFX(` (CCamera local macro) call sites | 27 | `CCamera.c` |
| `gSP*`/`gDP*` command-name call sites | 250 | `src` |
| raw `->w0 =` writes | 378 | `src` |
| `gDList++` cursor increments | 569 | `src` + `include` |
| **Total command slots consumed by source text** | **733** | the 20 emitter files |
| **Total command-writing statements** | **923** | the 20 emitter files |
| `GBI_ADDR` / `GBI_SEGADDR` uses | 109 | `src` + `include` |
| `gDisplayListSize` remaining-space guards | 6 | `src` |

(The slot/statement totals are computed over the emitter files only, so they are lower than
a naive whole-tree grep; the per-file table below sums exactly to 733 / 923.)

Per-file (slots / statements):

| File | slots | stmts | bucket |
|---|---|---|---|
| `src/us/code/Render/Render.c` | 196 | 229 | WS-A/E/F |
| `src/us/code/Hud/Hud.c` | 144 | 167 | WS-G |
| `src/us/code/CEngineApp/CEngineApp_engine.c` | 53 | 80 | WS-A |
| `src/us/code/Texture/Texture.c` | 35 | 35 | WS-E |
| `src/us/code/Trail/Trail.c` | 35 | 35 | WS-F |
| `src/us/code/CScene/CScene.c` | 32 | 33 | WS-D |
| `src/us/code/CCamera/CCamera.c` | 51 | 69 | WS-H |
| `src/us/code/CParticle/CParticle.c` | 25 | 25 | WS-F |
| `src/us/vm1/Cinema/func_0040F240.c` | 23 | 23 | WS-G |
| `src/us/vm2/Cinema/func_00448240.c` | 23 | 23 | WS-G |
| `src/us/vm1/AutomapDraw/AutomapDraw.c` | 34 | 45 | WS-G |
| `src/us/code/CCache/CCache.c` | 16 | 14 | WS-A |
| `src/us/code/CEmitter/CEmitter.c` | 16 | 17 | WS-F |
| `src/us/code/CPlayer/CPlayer.c` | 21 | 23 | WS-H |
| `src/us/code/DLightsLoad/DLightsLoad.c` | 3 | 3 | WS-F |
| `src/us/code/CGameObjectInstance/CGameObjectInstance.c` | 2 | 2 | WS-E/F |
| `src/us/vm1/MenuItem/func_00413230.c` | 7 | 7 | WS-G |
| `src/us/vm2/MenuItem/func_0044C230.c` (vm2 twin) | 7 | 7 | WS-G |
| `src/us/vm1/Video/Video.c` | 4 | 4 | WS-G |
| `src/us/vm2/Video/Video_2.c` (vm2 twin) | 4 | 4 | WS-G |
| `include/gbi_t2.h` (macro bodies, not sites) | 2 | 78 | — |
| **TOTAL** | **733** | **923** | |

---

## 7. Counterpart map (summary)

| Turok 2 | Turok 1 (`src/PR/tengine`) | Relation |
|---|---|---|
| `Render_SetCombineMode` | `geometry.c:294 CGeometry__SetCombineMode` | direct |
| `Render_SetRenderMode` | `geometry.c:503 CGeometry__SetRenderMode` | direct |
| `Render_InvalidateModeCache` | `geometry.c:161 CGeometry__ResetDrawModes` | direct |
| `Render_DrawShadowQuad` / `Render_DrawModelFlat` / `CGameObjectInstance__SubmitShadowModel` | `geometry.c:2687 CGeometry__DrawShadow`, `tengine.c:759 SetupShadowVtxs` | direct |
| `Model_Decompress` (+3 callbacks) | `geometry.c:2902 CGeometry__Decompress` | direct |
| `Render_DrawModel` / `Render_DrawBatches` | `geometry.c:1657 DrawPart`, `1757/2387 DrawSection`, `scene.c:3431 DrawInstances`, `5107 DrawTransparentInstances` | direct |
| `Render_SetupMaterial` | folded into `geometry.c:1757 DrawSection` + `869 turokMaterialFromSection` | partial (no standalone T1 fn) |
| `Render_BeginDeferredAlpha` | — | **none** |
| `CScene__BuildGeometryDisplayList` / `DrawGeometry` | `scene.c:4665 CScene__DrawEnvironment` | direct (T2 caches a sub-list) |
| `CScene__DrawSortedList` / `DrawRegisteredInstances` | `scene.c:3431/3579` | direct |
| `CScene__DrawParticles` | `scene.c:3360 CScene__DrawParticles` | direct |
| `CCamera__DisplayListSetup` | `camera.c:1127 CCamera__DisplayListSetup` | direct |
| `CCamera__DrawScene` | `scene.c:2973 CScene__Draw` | direct |
| `CCameraPool__Draw` / `DrawBorder` / `LoadOnScreenProjection` | — | **none** (split-screen is T2-only) |
| `CCamera__DrawGlare{,s}` / `DrawTints` | `onscrn.c:1455 DrawLensFlare`, `tengine.c:2762 DrawSunGlare`, `2186 DrawTint`, `sun.c` | direct |
| `Texture_Load` / `Texture_DecompressCallback` / `Texture_GetInfo` / `Texture_InvalidateCache` | `textload.c:86 Decompress`, `153 GetTextureInfo`, `33 InvalidateTextureCache`, `69 RequestTextureSet` | direct |
| `CParticle__DrawSprite` / `CParticleSystem__Draw` | `particle.c:2657 CParticle__Draw`, `1952 CParticleSystem__Draw` | direct |
| `CEmitter__Draw` / `CEmitterPool__Draw` | `fx.c:1466 CFxSystem__Draw`, `2153 CSpecialFx__SetDrawFxVars` | partial |
| `Trail_DrawTextured` / `Untextured` / `Trail_DrawAll` | `fx.c:1064 DrawSwoosh`, `1437 DrawSwooshes`, `853 FxSwooshFlush` | direct |
| `SwooshSystem_DrawDecals` | `geometry.c:2687 CGeometry__DrawShadow(Decal)` | partial |
| `DLights_Load` | `scene.c:1272 CScene__SetupRealTimeLight` | partial |
| `COnScreen__BeginText` / `Select*Font` / `Hud_DrawGlyph*` / `COnScreen__DrawText` | `onscrn.c:2668 InitFontDraw`, `2722-2741 Prepare*Font`, `2703 SetFontColor`, `2835/2915 WriteText` | direct |
| `Hud_SetupTextureMode` / `Hud_DrawMaskedBlock*` / `Hud_DrawI4*` / `Hud_DrawSprite` | `onscrn.c:2080 InitTextureDraw`, `2316/2345 DrawGridGraphic`, `3975/4028 Draw16BitGraphic` | direct |
| `Hud_SetupFillMode` / `Hud_FillRect` | `tengine.c:996 ClearBuffers`, `3210 ClearFrameBuffer` | direct |
| `COnScreen__DrawBossBar` | `onscrn.c:2510 DrawBarGraphic` | direct |
| `Automap_Draw` / `T2Automap_Flush` | `map.c:303 CEngineApp__DrawMap`, `543 DoDrawMap`, `233 SetupMapVertices`, `476 MapNativeFlush` | direct |
| `Cinema_DrawFrameEdges` / `DrawLetterbox` | `camera.c:1920 CCamera__InLetterBoxMode` (viewport scale, not fills) | partial |
| `MenuItem_DrawModel` / `Menu_DrawFlash` | `onscrn.c:1596 InitWeaponSelectDraw`, `tengine.c:2071 DoFlash`, `frontend.c`, `options.c` | partial |
| `InventoryMenu_DrawItem` | `onscrn.c:2316 DrawGridGraphic` | partial |
| `CEngineApp__BeginDisplayList` | `tengine.c:3277 InitDisplayLists` + `925 SetupSegments` | direct |
| `CEngineApp__Draw` | `tengine.c:1168 BuildDispList` + `1494 SetupDraw` | direct |
| `CEngineApp__SubmitGfxTask` / `fillTask` | `tengine.c:3513 CreateGraphicsTask`, `3598 SendGraphicsTask` | direct |
| `clearDepth` / `CEngineApp__ClearDepthRect` | `tengine.c:1111 ClearZBuffer` | direct |
| `EngineMode07_Title_Draw` / `Credits_Draw` / `EngineModeNN_*` | `tengine.c:1700 DrawTITLE`, `2026 DrawCREDITS`, `1568/1603/1636/1767` | direct |
| `CCache__BeginDisplayList` / `EndDisplayList` / `LockForDisplayList` / `PostDisplayListDone` / `WaitForDisplayLists` | — | **none** (T1 `CCartCache` has no per-list lock) |
| `CCache__DrawDebug` | — | **none** |
| `CPlayer__DrawScope` | — | **none** (no scope in T1) |
| `CPlayer__DrawCharacter` | `scene.c:3579 CScene__DrawSelf` | partial |
| `CPlayer__DrawWeaponOverlay` | `onscrn.c:1637 DrawWeaponSelection` | partial |

---

## 8. Top findings

1. **The engine is one global cursor, not a threaded `Gfx **`.** `gDList` (`include/gfx.h:30`)
   is the only write cursor; **no game function takes a `Gfx *` parameter** and exactly one
   returns one (`dl_next`, `CPlayer.c:3539`). Turok 1 threads `Gfx **ppDLP` through every
   drawing function. WS-I (GBI removal) therefore cannot work by argument substitution —
   it must replace 923 statements at 21 files, and the frame cursor is a single mutable
   global shared by WS-D/E/F/G/H emitters.

2. **Two files hold ~40 % of all emission sites.** `Render.c` (196 slots / 229 statements)
   and `Hud.c` (144 / 167) dominate; `Render_SetCombineMode` (42 sites) and
   `Render_SetRenderMode` (43 sites) alone are 85 sites — a single cached-mode switch each,
   with direct Turok 1 counterparts (`geometry.c:294/503`). Those two tables are the
   highest-leverage WS-A target: replacing them retires the mode-cache invalidation
   (`gCurrentCombineMode`/`gCurrentRenderMode` set to `-1` at 10 places) that every other
   emitter depends on.

3. **Turok 2 caches a whole level's geometry into a reusable sub-list.**
   `CScene__BuildGeometryDisplayList` (`CScene.c:2607-2807`) emits `gSceneGeometryDL` once
   per frame, **back-patches** its leading `gSPDisplayList` word with the final cursor
   (`CScene.c:2797-2800`), and then only appends one `gSPDisplayList` per frame. Turok 1's
   `CScene__DrawEnvironment` (`scene.c:4665`) re-emits every frame. Any native renderer
   must model this self-referential patch or the level draws empty.

4. **Six static display lists are live but invisible to a symbol grep — and they carry the
   only hardware mip/LOD path.** `sTextureLoadDL_Detail{,Mirror}`, `_Mode2`, `_Mode3`, `_I16`
   (`render.h:45-49`, `data_rodata.c:2354-2418`) are reached through a local `list` variable
   in `Texture_Load` case 4/5 (`Texture.c:265-278`, dispatched by `gSPDisplayList(gDList++, list)`
   at `:280`; `_I16` directly at `:288`), immediately followed by
   `gSPTexture(…, level = 5 or 6, …)` at `:295-300` — the game's only RDP texture-LOD path,
   for RGBA16 and I16 mip chains. `sHudGlyph16x16LoadDL` (`hud.h:14`, `data_rodata.c:6281`)
   is reached from `Hud_DrawGlyph16x16` with a **raw** `G_DL` word
   (`Hud.c:1242-1243`: `g->w0 = 0xDE000000; g->w1 = GBI_ADDR(sHudGlyph16x16LoadDL)`).
   A `grep "sTextureLoadDL"` or `grep "gSPDisplayList("` therefore reports them as dead; they
   are not. Related hazard: only ~25 `gSP*`/`gDP*` names are actually `#define`d in the tree —
   `gSPVertex`, `gSPMatrix`, `gSPLight`, `gSPNumLights`, `gSPSegment`, `gDPSetScissor`,
   `gDPSetColorImage`, `gDPSetCycleType`, `gSP1Triangle`, `gSP2Triangles` have **no macro
   anywhere** and exist only as trailing comments on raw `0xD…`/`0xE…` words. **WS-I must
   census by opcode word, not by macro name.**

5. **Display lists are read in exactly two game places, and the port has no walker.**
   `Model_Decompress` (`Render.c:661-914`) materialises packed model streams into `Gfx`
   (sizing with `GFX_SIZE`, not `8`), and `ModelSweep_TestGroup` (`ModelSweep.c:283`, via
   `typedef Gfx DLCmd` at `:269`) reads those decompressed lists back for collision
   (`DLCMD_SEGOFF(cmd) + GBI_ADDR(ms->meshes)`, `:342`). Everything else only reads the
   *cursor* (`gDisplayListSize` guards at `Render.c:924/1283/1349/1596`, `CParticle.c:2522`,
   `Hud.c:1267`) or the list's byte span (`CEngineApp_engine.c:920,936`). The only full
   recursive walkers are diagnostics (`port/app/game.cpp:146-225` `DumpDL`/`CheckDL`), so
   WS-I's blast radius in game logic is `Model_Decompress` + `ModelSweep_TestGroup` + the
   six size guards + the `CCache` display-list lock plumbing.
