# Decisions

## 2026-12-15: baseline tag and branch
Tag `pre-native-baseline` created on main @ 0e190001. Long-lived branch `native-renderer` created from it.
The Turok 2 port at baseline uses libultraship's Fast3D interpreter with F3DEX2 (`GBI_UCODE=F3DEX_GBI_2`).

## 2026-12-15: local build toolchain on this Linux host
No system clang or LUS dev headers were installed. A local clang 18.1.3 (Ubuntu package extracted under /tmp/t2sys/root), libclang 18.1.1 wheel, and libzip/tinyxml2/glew/spdlog/fmt dev files are used via /tmp/t2sys/bin wrappers. The baseline PC build configures and builds to /tmp/t2build; archive -> /tmp/t2out/turok2.o2r. This is a host workaround only, not part of the repository.

## 2026-12-17: todo-9 — transient skinned-texture use-after-release fixed with a HAL retire list
`T2R_TextureLoadResource` released the previous `R.tex` the moment a same-dimension different-hash
texture loaded, but staged dynamic skinned draws hold that handle WITHOUT a reference and replay at
frame end — the shot-frame weapon parts bound a dead handle and combiner 13 `(TEXEL0-0)*SHADE`
painted shade-only gray (BR MAE 4.478). Fix: new public HAL helper `tgfx_tex_retire(TGfxTex)`
(port/include/turok_gfx.h, port/src/tgfx_common.c) pushes onto the owner ledger's existing pending
queue (`own_push(NULL, t, TGFX_RES_TEX)`), drained by `tgfx_owner_flush()` at
`tgfx_native_end_frame()` AFTER the replay; null/dead handles are skipped (a dead slot can be
reused by a new create before the flush), and a handle already pending is never queued twice
(per-handle dedup bitset keyed by handle id, cleared as the flush drains — O(1), so a double-retire
cannot drive a shared handle's refs below its remaining owners even across a 60k-entry
skipped-frame pending queue); a failed `own_push` (queue realloc OOM) clears the bit again so a
handle is never stranded as pending-with-nothing-pending, and the bitset dedups RETIRE-origin
pushes only — owner-origin releases stay per-owner and are never deduped (an owner-origin drain
may clear a retire bit early inside the atomic flush; safe because the flush cannot be re-entered
and both entries release exactly once — ownertest checks 14–15). EVERY `R.tex` drop routes
through one guard/helper `t2_tex_drop_ref` (replacement at ANY dimensions — the old same-size-only
guard leaked the old handle on a different-size load — with a keep-hash so a same-content dedup
hit is never retired: an unowned dedup create REUSES the existing reference rather than bumping
refs, and the hash folds in w/h so the keep can only match same-dimension same-content —,
`T2R_TextureOff`, the `rgba==NULL` decode-failure branch, `T2R_DrawModelFlat`'s texture clear, the
mask/shadow/decal overwrites in `T2R_BeginDeferredAlpha`/`T2R_DrawShadowQuad`/`T2R_DecalBegin`,
and the final `R.tex` before the `T2R_FrameBegin` memset), guarded by `t2_tex_is_hud_cached`
(slot-owned handles) and `tgfx_tex_alive`. The queue is unbounded (own_push grows) and drains only
at end-of-frame, so `T2_DRAW_FROM` skipped-frame builds accumulate safely. Reference accounting:
material creates run with `s_cur_owner == NULL`, so a material-side content-hash dedup hit does
NOT bump refs (refs stays 1 — the guards, not refcounts, are what keep a HUD-cached co-tenant
alive); HUD-slot owner creates DO bump refs on dedup hits (shared handles keep refs>1). HUD-cache slots (`T2HudTexSlot`) got stable malloc'd owner tokens (same
pattern as the skinned-geometry slots): creates run under `tgfx_owner_begin/end` so content-hash
dedup hits take a real per-slot reference (shared handles keep refs>1 instead of refs==1 with no
owner — the latent UAR that let a co-tenant release free a live HUD/deferred-alpha-mask/shadow
handle mid-frame), and slot replacement uses `tgfx_owner_release` (deferred ledger drop) instead
of immediate `tgfx_tex_release`; token allocation failure fails slot creation outright (no unowned
HUD texture is ever created). `tgfx_owner_selftest` grew from 7 to 15 checks to cover the retire
list (null/dead ignored, double-retire queues exactly one release, retire drops exactly one
reference of a refs>1 handle, and a retire + owner_release collision on one shared handle frees it
exactly once). Deferred-alpha (`T2R_BeginDeferredAlpha`/`T2R_EndDeferredAlpha`)
mask logic unchanged; its HUD-cached mask (hash 0x2eaf125ab052d070) is now provably created once
and never released across the full 13205-frame run. Result: shot-frame BR MAE 4.478 -> 1.831,
overall 1.7484 -> 0.9883 (residual now the cpu_shade lighting subset, RC2).
Sources adopted: `../perfect-dark-native/docs/render-api.md` §5.8 (residency: "freed only after
every frame that referenced them has completed on the GPU (Turok retire list)");
`../perfect-dark-native/docs/lift/turok-hal.md` §4 P6 ("free a texture under the GPU only via the
retire list"); `../perfect-dark-native/docs/recipes.md` §3.3/§3.6 (lighting/texgen key bits,
blend raw-bits — combiner semantics unchanged here); `../perfect-dark-native/docs/decisions.md`
D64–D68 (D67/D68 RDP 9-bit wrap apply to BOTH backends but are irrelevant to the 1-cycle MODULATE
combiner 13 row at issue); `../perfect_dark/docs/3ds_native_gfx_spec.md` §9.2 (reset-after-replay
lifecycle), §9.3 (resolved-state capture), §9.8 (dynamic-attribute mirror). Vault notes
(live Obsidian, names verified): `10-projects/turok/findings/texture-image-gpu-lifetime-frame-hold-is-the-guard`
(the 3DS backend already defers exactly this class via its hold generation + retire drain — the
host GL path now matches the rule), `10-projects/turok/findings/pd-revision-4-resource-ownership`
(per-OWNER refcount rule; "never free between staging and last replay"),
`10-projects/perfect-dark/findings/3ds-gpu-skinning-rigid-bone-palette`,
`10-projects/perfect-dark/findings/m4-native-model-residue-was-mostly-the-oracle` (verify the
oracle before blaming the port — applied: the floor proves cc=13 correct with a live texture).
Context kept: the floor residual (T2_BASELINE_IA16 gDPLoadBlock clamp) and the shadow pass
(no-shadow capture is now pixel-identical to default at frame 13201) are separate, earlier fixes;
the deferred-alpha re-draw inherits the last opaque combiner and relies on the HUD-cache slot
ownership above for its mask lifetime.

## 2026-12-17: todo-10 — F3DEX2 near-clip re-derived for T2, selftest retargeted, drop census instrumented (no behaviour change)
The near-clip plane is **correct as shipped and unchanged**: `D = z + w*(1+TGFX_NEAR_GB) >= 0` with
`TGFX_NEAR_GB = 1e-4f` is T2's own near plane displaced a hair behind it by the w-scaled guard band, and
`TGFX_NEAR_GB` was NOT touched. Re-derived from T2's own projection, not copied: `guPerspectiveF`
(`src/us/code/libultra/gu/perspective/perspective.c:61-79`) sets `m[2][2]=(n+f)/(n-f)`, `m[2][3]=-1`,
`m[3][2]=2nf/(n-f)` and then multiplies EVERY entry by `scale`, so with N64's row-vector convention
`w = -s·z_view`, `z = s·(a·z_view + b)`; the exact residual `q = z + w` vanishes at `z_view = -n` and
`z - w` at `z_view = -f`, i.e. the ordinary `-w ≤ z ≤ w` volume, and the zoom scale multiplies z and w
alike and **cancels** — the plane is independent of n, f and the zoom. Keep `q` and `D` apart: a vertex
exactly on near has `q = 0` but `D = +GB·w` = **+1.6e-3** at T2's near = 16, not 0 (selftest case V2a
measures 1.5983582e-3); `q = -0.5·GB·w` gives `D = +0.5·GB·w` (kept), `D = -0.5·GB·w` is cut. The
selftest's old absolute `1e-3` tolerance was looser than the whole guard band at n=16 and is replaced by
a guard-relative one: the per-vertex checks use `0.05·GB·w` at the vertex itself, and `clip_close` is
**purely relative to |expected| with no floor** — the guard-band probes pass `b = GB·w` (1.6e-3 at
near 16), so `rel = 0.05` means 8e-5, not an absolute 5e-2. An earlier draft floored |b| at 1.0, which
quietly turned that into 0.05 ABSOLUTE, thirty times the band; the floor is gone and the probes still
pass (V2a measures `D = 1.5983582e-3` against `GB·w = 1.6e-3`). T2 camera numbers used by the new arms: near 16
(`CCamera.c:1220`), far 1024 base (`:533`) + `zoomBlend·1024` (`:966`), on-screen projection near 16 /
far **7168** (`:1322`); zoom `scale = 1 - zoomBlend·0.95` with the weapon-zoom targets 0.2 and 0.7
(`CPlayer.c:617,619`, manual scope wheel clamped to [0.2,1.0] at `:628-641`), so the ordinary zoom
scale range is **[0.335, 1]** — the earlier "[0.05, 1]" note assumed `zoomBlend = 1`, which only the
manual wheel reaches. T2's ucode is **F3DEX2**, not Turok 1's F3DEX 1.x: `gspF3DEX_NoN_fifo` =
"F3DEX.NoN fifo 2.05" (`include/gbi_t2.h:4`, `CEngineApp_engine.c:475,572-573`); the stale "F3DEX 1.x"
wording in `port/include/turok_gfx.h` and the stale `lib/ultralib/src/gu/perspective.c` path in
`port/src/tgfx_common.c` (no such file in this tree) are corrected. The desktop baseline mirrors F3DEX2's
no-near-clip: `CLIP_NEAR` is commented out in the LUS interpreter
(`/tmp/t2base_build/_deps/libultraship-src/src/fast/interpreter.cpp:1652`) and its trivial reject ANDs
the per-vertex masks (`:1701` over the masks built at `:1639-1655`), which drops a triangle only when all
three vertices share an outside bit — so an all-behind-eye triangle is NOT guaranteed to die there, and
this baseline does not by itself establish near-drop parity.
★ **PD citation correction (this is the one that inverts a design argument).** PD's shipping defaults are
`PD_DROP_BEHIND_EYE ?= 1` and `PD_NEAR_N64_ALWAYS ?= 1`, both labelled `[SHIPPING]`
(`../perfect_dark/Makefile.3ds:4612,4633`, passed as `-D` at `:5526`), and §44.515
(`../perfect_dark/docs/gbi_removal/44_kill_the_gbi_log.md:28445`) is the entry that corrected the
opposite claim. Under `PD_NEAR_N64_ALWAYS=1` the N64 RSP rule applies everywhere: an all-behind-near
triangle **DROPS** (`../perfect_dark/port/fast3d/gfx_pc.cpp:20457-20464`), which makes the §29
all-behind near-PIN fall-through (`:20420-20425`) **dead in shipping builds**. So PD is NOT a precedent
for near-pinning the eye→near shell; the live §29 shipping behaviour is straddle-only S-H clip plus the
all-behind drop. What still transfers is the method: §44.95 row 7 / §44.96 (never substitute a
`z = max(z,-w)` clamp for a clip — its precondition is a clip that already removed every `w<0` vertex),
§44.97 (a drop counter that cannot separate legitimate culling from pathological loss is not an
instrument), §44.98 (runtime-toggle A/B), and
`../perfect_dark/docs/gbi_removal/SPEC-finish-the-gbi-removal.md:588-604` (a drop-census zero does not
answer the fidelity question). T2-local anchors: `../perfect-dark-native/docs/lift/turok-hal.md` §2 C-06
(:68) and §4 P10 (:113) — NOT "§4 P15", which is the one-shot list resubmit;
`../perfect-dark-native/docs/decisions.md` D16 (:106) and D56 item 1 (:652) are the near-clip decisions
(D64–D68 are TEV/combiner); `../perfect-dark-native/docs/render-api.md` §5.7 (:722-723) for "no depth
clamp on PC"; `../perfect_dark/docs/3ds_native_gfx_spec.md` §6 risk row (:379) for accept-initially;
`../perfect_dark/docs/cleanup/07-dead-ends-and-supersessions.md:24,28` for the reverted vshader clamp /
first SW clip and the rejected near-FLOOR / per-vertex z-clamp / global depth compression.
★ **Vault notes flagged stale, NOT edited (vault is read-only here)**:
`10-projects/turok/findings/pd-revision-3-native-near-clip.md` still has the inverted wording ("At
z_view = -near → z = +w"), cites the non-existent `lib/ultralib/src/gu/perspective.c:25-27`, and names
retired instruments (`TUROK_NATIVE_CLIPTEST`, `TUROK_NATIVE_NEARLOG`);
`30-architecture/patterns/gl-depth-clamp-parity-is-n64-wrong-for-cutscene-cameras.md` documents the
§44.299 cutscene-scoped pin, which the shipping `PD_NEAR_N64_ALWAYS=1` (§44.300) supersedes;
`10-projects/perfect-dark/findings/3ds-outdoor-level-rendering-fog-void-nearclip.md` states PD shipped
the `z ≥ -w` near-pin, which is dead under that default.
★ **Behaviour: none.** The clipper, the fan, the BEHIND drop and `TGFX_NEAR_GB` are untouched; the only
new code is the selftest corpus and an env-gated census (`TUROK_CLIPCENSUS`, `TENV_CLIPCENSUS`), which
counts per-source-triangle `straddle / shell / behind` in `build_clipped`, whole-mesh BEHIND drops at
draw time, and the section cull's near-only cull at stage time, each with MP-echoed sample lines.
Default and `T2_NOSHADOW=1` frame-13201 captures are byte-identical to the `verify_p1g3` goldens, and so
is the capture taken with the census ON. Selftest `TUROK_SELFTEST=clip` grew 6 → 17 cases, 0 failures
(`clip,frame,owner` all PASS). Census (39–49 drawn frames per warp): warp 0 all buckets 0; warp 2000
`tri(straddle=574 shell=22 behind=1422) drawBEHIND(behind=53)`; warp 6000
`tri(straddle=570 shell=4 behind=1354) drawBEHIND(behind=118)`; `stageNEAR` 0 everywhere. The golden
shot window itself is `f=0` all-zero then `f=1..3` each `tri(straddle=102 shell=0 behind=40)`, i.e.
**306/0/120 over the 4 drawn frames**. Census `mesh=` is the 1-based `TGfxMesh` handle (the tri path
converts its 0-based `s_meshes[]` index with +1), so it reads one above the `mesh=` printed by
`TUROK_NATIVE_MESHLOG`, which prints the 0-based index — cross-checked: census 8907/8914 ↔ meshlog
8906/8913. So the eye→near shell IS reachable in real scenes (handle 117 / meshlog 116 at warp 2000,
handle 45 / meshlog 44 at warp 6000, w ≈ 0.03…15)
but is rare, and every whole-mesh BEHIND drop measured is the `behind` class — at least one of the same
8 AABB corners the drop decision already rests on has `w ≤ 0`. **Qualified:** that is the evidence the
drop itself uses, not proof about the interpreter's per-vertex trivial reject
(`interpreter.cpp:1701` ANDs the per-vertex masks built at `:1639-1655`), because an AABB corner is not
a triangle vertex. A mesh with a behind-eye corner can still have every real triangle in front of the
eye, so `behind`
counts here mean "the drop rests on the same corner test". The per-triangle `behind` bucket does use
real vertex `w`, but **its parity safety is not proven either**. The trivial reject
(`interpreter.cpp:1701`) fires only when the AND of the three per-vertex masks is non-zero — all three
vertices must **share** an outside bit. Those masks are per vertex (`:1639-1655`: LEFT/RIGHT/BOTTOM/TOP,
FAR at `:1654`) and `CLIP_NEAR` is commented out at `:1652`, so there is no near bit and `w` alone
decides nothing: an all-`w < 0` triple can carry three different bits (one LEFT, two RIGHT) and the AND
is then zero, so all-`w < 0` does **not** guarantee rejection. The 12 per-triangle `behind` samples
measured all had all three `w < 0`, which is **not proof** — `w` alone is insufficient. Establishing
parity safety for this bucket needs a shared-bit proof or a census extension recording the actual
per-vertex clip bits; bucket counting is deliberately unchanged. **No near-pin was implemented**
— the census is the input to that decision, not a substitute for it, and the S-H duplicate semantics
(`D=[0,0,-1] → np=4` with `out[2]==in[1]`, `out[3]==in[0]`; `D=[0,1,-1] → np=4` with `out[3]==in[0]`)
are pinned as the clipper's ACTUAL behaviour rather than an idealised `np==3`, because baseline parity
does not require changing them.

## 2026-12-17: todo-11 — AA/RA render-mode axis validated across all 31 ids; key collapse KEPT; id-27 preset divergence documented, not changed
★ **Adopted: keep the AA/RA collapse in `t2_map_render_id`/`TGfxMaterialKey` — no AA/RA key bit.**
The 31 canonical render words (`src/us/code/Render/Render.c:41-190`) were re-derived against the
BASELINE, the LUS Fast3D interpreter (`/tmp/t2base_build/_deps/libultraship-src/src/fast/interpreter.cpp`):
the T2 word (`include/gbi_t2.h:163` `GFX_W(pkt,0xE200001C,mode)`) replaces `other_mode_L` bits 3..31
verbatim, bits 0..2 sticky (handler :3795-3801 → `GfxSpSetOtherMode` :2976-2981, unmasked OR), so with
word-only low bits the effective L == word. Across all 31 AA/RA pairs the LUS-visible difference is
**exactly one — id 18 `G_TL_LOD`** (L bit 16; cheat-0x200-only, and the native path ignores `tl_lod`
anyway); every other pair differs only in raw AA_EN/IM_RD/CVG bits (id18 XOR 0x0F5F4040, id28 XOR
0x8) plus, for id12 (XOR 0x00100008), bit 20 — the second-half blender M field (G_BL_CLR_IN→MEM):
id12's LUS-visible fields are still identical because `use_alpha` is TRUE via the first half
(MEM/1MA) in BOTH arms (OR of halves, interpreter.cpp:1781-1784) and the native path consumes no
raw blender M/B bits (blend is the id-keyed preset) — the per-draw df/du/dc/zm decode
(`tgfx_drawstate_apply_rendermode`) already carries what LUS reads, and it is identical per pair.
Empirical confirmation: the forced-AA capture (`TUROK_NATIVE_FORCE_AA=1`) is **byte-identical** to the
default capture at frame 13201, and the render-mode census shows the forced arm emits exactly the AA
column (same per-id counts, aa=1) while the default emits the RA column.
**Implemented** (all inert by default; debug toggles preserved):
`int t2_pick_tail_enum(mat_flags, gBlendState, gRenderZModeInter, gRenderImageRead)` — the material-tail
decision tree extracted verbatim from `T2R_SetupMaterial` (inputs bits 0x80/0x100/0x200/0x1000), now the
single decision point; `TUROK_SELFTEST=rendermodes` (`T2R_RenderModesSelftest`, dispatched from
`t2native_app.c` beside the owner test): **675 checks, 0 failures** (incl. two restore probes: `R.render_id` and the HAL render-id
mirror restored to their exact entry values) — all 31 ids × AA/RA × fog on/off
through the real emit path (`Render_SetRenderModeId` → `Render_SetRenderMode` word composition →
`T2R_SetRenderModeCase` → HAL last-word readback) against the golden from the corrected decoder
`/tmp/t2out/aa_ra/decode_modes.py` (fog-off column produced by driving `Render_SetupFog` itself), the
XOR pins, the pinned id-28 word (`T2R_SetRenderModeWord(0x507048,28)` — the constant at
`AutomapDraw.c:353`/`func_0040F240.c:811`), `Render_SetRenderModeId(31/-1/99)` rejection, the 512-case
tail matrix (output set exactly {1,3,4,5,6,7,8,9,10,11}; host-boot `{0,0,1,0}→9`, word 0xC8112438);
`TUROK_NATIVE_FORCE_AA=1` forced-AA hook re-applied **every frame** in `T2R_FrameBegin` (per-frame is
required: `Video_UpdateResolution` re-applies `gRenderAntiAlias` from `gVideoModeFlags` on the early
retraces, `Video.c:193-196`; census shows aa=1 on every emit including the first frames);
`T2_RMCENSUS=1` census (per (id, word, AA) counts at the two T2R setters, dumped at exit — the
frame-init `turok_native_walk_render_mode(0)` and the `T2R_DrawModelShared` fixed word are not
id-carrying emits and are excluded by construction); and statetrace `rid=`/`oml=` per record captured at
STAGE time (`turok_native_walk_render_id` mirror beside the word mirror, `st_rid`/`st_oml` in
`TGfxNativeDraw` — size assert 164→172, filled in `turok_native_fill_state`, depth-clear records carry
rid=255=none) — **deliberately not hashed by `stagehash_range`** (fields are hashed one-by-one), so the
`[stagehash]` lines are byte-identical pre/post (f=0..3: 38be5314eb70a993 / 6b9f3f6fabb65993 /
6b406533122d7ac0 / a29a184de052bd11).
★ **id-27 preset divergence: real, reachable-in-principle, NOT changed.** Word 0x0F0A4000 has both
blender halves M=G_BL_CLR_IN, B=G_BL_1 and no CVG_X_ALPHA, so LUS `use_alpha`
(interpreter.cpp:1781-1784, OR of BOTH halves) is FALSE, while `TGFX_RM_T2_27`
(`port/src/gl/05_material.inc:79-83`) enables GL_BLEND. The only id-27 caller is `CCache__DrawDebug`
(`CCache.c:980`), which has **no caller anywhere in this tree** (definition + `protos/cache.h:37` only),
and the full-run census shows **zero id-27 emits** in both arms — no pixel/stagehash evidence of the
divergence's visual effect exists, so per the research instruction the preset stays and the LUS reading
is pinned by selftest check (7). If the debug heap view is ever wired up, re-decide with pixels.
Census (default arm, full 13205-frame run): ids {1,6,9,13,14,19,21,23,24,25,26,28,29}, all RA words;
id 9 dominant (78 543 fog-on + 14 455 fog-off emits — the world-material tail); fog-on AND fog-off
prefixes both observed (menu/title frames run fog-off); id 28 shows the pinned AA word 0x507048 in
BOTH arms (call-site constant); id 18/27 absent. Reachable-set note: ids 3/4/5/7/8/10/11/17/21-27
beyond the observed set stay reachable per the research reachability (cheat/flags paths), unexercised
by this capture window.
Validation: build clean (no new warnings; the 3 implicit-decl warnings at `t2native_render.c:1783/2198/2199`
and the `tgfx_common.c` double-promotion set are pre-existing at shifted lines); selftests
`clip` 17 / `frame` 5 / `owner` 15 / `rendermodes` 675 all PASS; default and `T2_NOSHADOW=1` captures
byte-identical to the `verify_p1g3`/`p1h4` goldens (MAE 0.9883, quads [0.990,0.640,0.492,1.831] —
unchanged); forced-AA byte-identical to default; statetrace shot byte-identical.
Sources adopted (design precedent, PD unless noted): `../perfect-dark-native/docs/decisions.md` D64
(:765) / D65 (:777) — recipe rows encode the REFERENCE's behaviour, hardware-truth differences recorded
not acted on (applied: the id-27 native-vs-LUS difference is recorded, pinned, and NOT acted on without
pixel evidence); `recipes.md` §3.6 (:89) blend-from-raw-bits (contrast: PD `gfx_pc.cpp:20926-20935`
reads the SECOND blender half only, the LUS baseline ORs BOTH halves — interpreter.cpp:1781-1784, so
T2's ids 7-11 A_MEM family is opaque in the baseline and the native preset agrees);
`render-api.md` §5.4 (:671, state-key batching), §5.7 (:719, depth/fog), §5.12 (:815, draw-record
inspection — the rid/oml statetrace fields are that inspection surface);
`lift/turok-hal.md` §4 P3 (:99, shadow invalidation — the forced-AA cache invalid follows it), §4 P13
(:118, grade captures with the command list + hashes, applied as the stagehash A/B);
`perfect_dark/docs/3ds_native_gfx_spec.md` §9.1 (NOOP-marker seam) + the correction line 488 ("the
command stream is the ordering authority" — why the census hooks the emit chokepoints, not the replay).
T2 baseline sources: interpreter.cpp :1747-1750/:1758/:1781-1795/:1797-1803/:2113/:2976-2981/:3795-3801,
`include/gbi_t2.h:163`, `Render.c:41-190,762-777`. KB (live Obsidian):
`30-architecture/patterns/rdp-alpha-cvg-sel-without-force-bl-is-opaque-but-fast3d-blends-it` —
NOT applicable to T2 and recorded why: its fix predicate (ALPHA_CVG_SEL ∧ ¬FORCE_BL ∧ ¬TEX_EDGE) fires
on PD's `*_TERR` second-half class; no T2 render word sets ALPHA_CVG_SEL without FORCE_BL (id 27 has
FORCE_BL, acs=0), and the LUS baseline already ORs both halves. Cognee MCP returned 409 (recorded,
not retried). Withdrawn claims stayed withdrawn (no ids 7-11 blend gap, no D65 F4 mapping, no
LUS-invisible fog-off gap, no cycle field in render words). No AA/RA key bit added; no commit.

## 2026-12-17: todo-12 — mid-frame depth clear is rect-scoped (sub-rect = scissored clear); the full-target DROP stays an OPEN owner decision, default keeps the whole-target clear
★ **Adopted: the sub-rect arm follows the T2 baseline; the full-target arm keeps the current whole-target clear.**
The T2 authority is libultraship `c6ecfdb4` `Interpreter::GfxDpFillRectangle`
(`/tmp/t2base_build/_deps/libultraship-src/src/fast/interpreter.cpp:2901-2931`): a z-buffer fill covering
the whole native target (`mNativeDimensions` = `gScreenWidth x gScreenHeight`, `port/app/game.cpp:1095`;
runtime 480x360, `gResolution=1`) is **dropped** ("already done by glClear at frame start"); a strict
sub-rect becomes `Flush()` + `ClearDepthRegion` = a **scissored `glClear(GL_DEPTH_BUFFER_BIT)`** over the
rect with the `G_CYC_FILL` +1 px lr expansion, depth mask + scissor saved/restored
(`src/fast/backends/gfx_opengl.cpp:876-893`). The stale in-code justification (`gfx_pc.cpp
gfx_dp_fill_rectangle` → `clear_framebuffer(false,true)`, "matching the N64 reference") cited the Perfect
Dark / Turok-1 fork (`perfect_dark/port/fast3d/gfx_pc.cpp:23265-23268` drops the fill unconditionally; the
sibling later patched that arm to a full-target clear) — **neither is the T2 LUS baseline**; both citations
are removed from `turok_gfx.h` / `gl/03_frame_state.inc`.
★ **OPEN OWNER DECISION (branch A, D65 policy): the full-target DROP is NOT adopted as the default.**
Measured (verifier): **all 35 `gWeaponInfoTable` scope boxes are `(0,0,1,1)`**, so single-player
`CPlayer__DrawWeaponOverlay` (`CPlayer.c:2118-2122`) / `CPlayer__DrawScope` (`:558`) clear the **whole
camera viewport** — the weapon-on-top reset IS a full-target mid-frame fill, and the LUS drop would
silently remove it (N64 hardware always writes the fill; vault
`30-architecture/patterns/n64-viewmodel-mid-frame-z-clear-is-dropped-by-fast3d-and-only-depth-clamp-hides-it.md`).
Per D65 (`../perfect-dark-native/docs/decisions.md:777-788`: encode the reference; hardware-truth
differences are recorded, not acted on — and which half is hardware truth here is an owner question, not
a blocker) the flip waits for the N64-oracle A/B (`/tmp/t2out/depth_rect/05` §T6), not more reading.
**Default: full-target rect → the pre-change whole-target clear (single-player behaviour unchanged).**
The only live sub-rect case is the split-screen active-camera viewports (`CCamera__DisplayListSetup`
`CCamera.c:1425`, `CCameraPool__Advance` `:1641-1700`). Control arms (registered in
`docs/migration-switches.md`): `TUROK_NATIVE_DCRWHOLE=1` = old whole-target clear for EVERY rect (byte-for-byte
regression arm); `TUROK_NATIVE_NODCLEAR=1` = early return, one suppression log per run (quantifies what a
branch-A flip would cost).
**Implemented**: the rect now rides the staged record (`TGfxNativeDraw.dcr[4]`, size assert 172→188, snapshot
at `tgfx_native_stage_depth_clear`, replay passes the record rect — the old single `s_dcr` slot would have
given every replayed clear the LAST rect of the frame, invisible only because the executor never read it);
`tgfx_clear_depth_apply(x0,y0,x1,y1)` (GL executor): NODCLEAR early return → full-target/DCRWHOLE whole-target
arm → sub-rect `turok_gfx_scissor_rect(x0,y0,x1+1,y1+1)` (the same oracle-matched mapping the scissor and
viewport use, render-api §5.2 "the backend owns the one mapping … applied identically … so 2D and 3D cannot
drift"; trunc, y-flip, **no negative-y clamp** — GL scissor clips itself, the baseline clamps nothing) with
the exact degenerate early return `box[2]<=0 || box[3]<=0`; depth mask + scissor box/enable + clear value
saved/restored; colour/blend/alpha/cull untouched; still a real `glClear`, never a quad (vault
`quad-emulated-clear-inherits-the-raster-pipeline`); still a staged op executed at its marker (PD
`3ds_native_gfx_spec.md` §9.1 / blocker **F6** `:498-499` — `pdgfxDepthClear()` is an empty stub there, so
PD cannot order batches against the clear; T2's staged transport is the solved shape of F6). The full-target
predicate is one shared function (`tgfx_depth_clear_full_target`) used by executor and selftest so they
cannot drift; `TUROK_SELFTEST=dcr` covers the verifier's corrected boxes (480x360→640x480: `(0,0,240,360)`→
`{0,-1,321,481}`, `(240,0,480,360)`→`{320,-1,321,481}`, `(0,180,480,360)`→`{0,-1,641,241}`,
`(120,90,360,360)`→`{160,-1,321,361}`, bounds/zero-area/inverted) plus the record-carrying regression.
Precedent adopted: PD `render-api.md` §5.3 (`rnd_clear_depth` = ordered, rect-scoped, one [0,1] depth space —
semantics adopted; its "otherwise as a quad" fallback is the PICA constraint, NOT GL) and §5.2 (one mapping,
above); `lift/turok-hal.md` §4 **P9** — the staged-op half adopted (already T2's design), the "a band clear
cannot be a scissored clear" half is **PICA-specific** (`C3D_FrameBufClear` is `GX_MemoryFill`, ignores the
scissor — vault `a-real-pica-clear-ignores-the-scissor-so-a-partial-clear-must-be-a-quad`) and must NOT be
copied to GL, where `glScissor`+`glClear` is the baseline's own primitive. Recorded, not acted on: the N64
fills `0xFFFC` (65532/65535) where the baseline clears to 1.0 (LUS never calls `glClearDepth`) — D65:
record, don't act. Future C3D arm: the rect already rides the record; the PICA executor must be a depth-far
quad scissored to the rect + depth-block-only shadow invalidation (`tgfx_mat_invalidate_depth`, lift P3/P15).
No `src/us/**` change; no commit; awaits `t2-verifier`.

## 2026-12-17: todo-13 — CI4+IA16 baseline LoadBlock clamp is DEFAULT-ON and generalized to every fmt-3 bank; HUD kind-1 NULL-mask hole closed; kinds 4/5 mip chains DEFER
**Decision (P1)**: the native renderer reproduces the baseline's CI4+IA16 `gDPLoadBlock` line-count truncation by
default, for **every** fmt-3 bank, not only the 64x64 quirk the first pass carried. `T2R_TextureLoadResource` now
computes `h_eff = t2_ia16_clamped_height(w, h)` and uses it for `R.tex_h`, the content hash and the upload, so a
bank that the baseline could only partially load is uploaded with exactly the same visible height.
`T2_FULL_IA16=1` (or `T2_BASELINE_IA16=0`) opts out and uploads the full decoded height. Precedence is exactly
what `t2_ia16_clamp_decide` (`port/game/t2native_render.c:182-187`) tests, in order: **`T2_BASELINE_IA16=0` is
checked first and wins over `T2_FULL_IA16`** — so `T2_BASELINE_IA16=0 T2_FULL_IA16=0` is UNCLAMPED, not clamped —
and otherwise `T2_FULL_IA16` decides (`1`→off, `0`→on, which does override `T2_BASELINE_IA16=1`).
`T2_BASELINE_IA16=1` keeps its old meaning (clamp on). The env-decision table in `T2R_TextureSelftest`
(`port/game/t2native_render.c:2546-2552`) pins these spellings. Precedent: PD
`../perfect-dark-native/docs/decisions.md` **D65** — a recipe row encodes the REFERENCE's behaviour, and a
hardware-truth difference is recorded, not silently acted on; the baseline IS the reference here, so its truncation
is the behaviour to reproduce, and the opt-out is the control arm (`docs/migration-switches.md`).
**Baseline truth (derived, not guessed)**: baseline `Texture.c` case 3 calls `T2Port_TextureCI4IA16`
(`port/game/t2tex.c:41`), which returns NULL when `w*h > 4096` (`:50`) — those banks fall back to the CI4 +
`G_TT_IA16` TLUT path and are **not** truncated at all. For `w*h <= 4096` it issues
`gDPLoadBlock(..., WIDTH*HEIGHT-1, ...)`, whose macro clamps `lrs` to `G_TX_LDBLK_MAX_TXL = 2047`
(`include/gbi_t2.h:103`); the LUS interpreter (`interpreter.cpp:2454` `GfxDpLoadBlock`) therefore loads
`min(w*h, 2048)` texels, and `ImportTextureIA16` (`:767`) derives the texture height as
`size_bytes / line_bytes` with `line_bytes = ((w*2)+7)>>3` words — for every power-of-two width in this ROM that
is `w*2` bytes, so `h_eff = min(h, 2048/w)`. Net rule (unit-pinned by `T2R_TextureSelftest`, `tex`):
`w*h <= 2048` → unchanged; `2048 < w*h <= 4096` → `min(h, 2048/w)` (64x64→32, 128x32→16, 32x128→64);
`w*h > 4096` → unchanged (baseline took the TLUT fallback). The floor texture that motivated the original quirk
keeps its exact hash (`tex=65`, 64x32, `h=432c4705b079dbdf`, watch #14) — the generalization is a superset, not a
re-baseline.
**HUD fix**: `t2_hud_decode` kind 1 (RGBA16 + I4 mask) malloc-ed the mask plane and then filled it only
`if (m != NULL && mask != NULL)` (pre-fix `:2037-2038`), so a **NULL input `mask` with a SUCCESSFUL mask-plane
`malloc`** uploaded `n*4` uninitialized bytes as the mask texture (`:2122-2123` created the texture from `m`
whenever `m != NULL`). A mask-plane `malloc` failure was the milder half: `m` stayed NULL, no mask texture was
created, and the tile simply drew without its mask — no uninitialized upload. Every in-tree caller passes a
computed mask (`Hud.c:567/573/579/585/690/715/1045/1072`), so a NULL input mask is a caller/allocation fault, not
a supported input: the decode now fails the tile (`*out_img = *out_mask = NULL`, hash 0) for a NULL input mask,
and a mask-plane allocation failure also fails the whole decode instead of silently dropping the mask. `docs/STATUS.md` format line corrected accordingly
(`HUD I4/RGBA16+I8 mask` → `…+I4 mask`).
**Kinds 4/5 (mip chains) — DEFER, with evidence**: the US ROM census
(`/tmp/t2out/texture_misc/census/textures.json`, 1839 banks) has format counts `{0: 1241, 1: 434, 3: 164}` and
kind counts `{0: 1831, 1: 3, 2: 1, 3: 4}` — **no fmt-2/4/5 bank and no kind 4/5 exists in this ROM**, and the
runtime census of the golden capture agrees (fmt0 75521 / fmt1 19901 / fmt3 20331 loads, nothing else). The
baseline also forces the base mip for these paths, and the HAL has no mip-level API to express one
(`port/include/turok_gfx.h`), so there is nothing to reproduce and no transport to reproduce it on. Recorded as
deferred rather than implemented speculatively; if a JP/EU asset or a mip-aware HAL lands, this reopens.
**Verification gaps (explicit — do NOT claim pixel-verified parity for these)**:
1. *128x32 / 32x128 fmt-3 banks are unexercised by the capture harness.* The only fmt-3 banks above 2048 texels
   are idx 28 and 1665 (128x32) and idx 1806 (32x128); max fmt-3 area in the ROM is 4096, so no bank exceeds the
   baseline's `w*h > 4096` fallback. The ROM census holds **ten** unique fmt-3 shapes; the dims census of the
   golden capture loads **seven** of them — `{16x16, 16x32, 32x32, 32x64, 64x16, 64x32, 64x64}`
   (`/tmp/phase1k/census_default_dims.log`) — and nothing else. The other three are asset-only, never loaded at
   runtime: 32x16 (idx 1824), 128x32 (idx 28/1665) and 32x128 (idx 1806). 32x16 sits below the 2048-texel
   threshold so no clamp applies to it either way; the other two are exactly the clamped shapes this gap is about.
   Bank 1665 is referenced by model 95
   (type 500, animated) which lives in the LEV4 levels (warps 4000/4002/4004/4100-4132/4656), but none of the
   sampled entry windows (4000, 4002, 4100) drew it — the harness does not move the player. Banks 28 and 1806 are
   referenced by **no** model material `texture` field, no level world-geometry `texture` field and no cinematic;
   they appear to be unreferenced US assets. The clamp shapes are pinned by the unit test only.
2. *The palette-selection path never leaves index 0 in any sampled scene.* `T2R_SetupMaterial` computes
   `b = pass % info.palettes` (`t2native_render.c:880`), and palette-animated banks ARE drawn (default capture:
   idx 406/637/856/897/1715; warp 5002: idx 952/953/954/972/987, incl. 1-frame x 10-palette banks; warp 7100:
   idx 406) — but no load ever carried `palette > 0`. Two censuses back this, and they cover different warps:
   the `pass` census at `T2R_SetupMaterial` (saved for the default capture, warp 5002 and warp 7100 —
   `/tmp/phase1k/texpass_default.log`, `texpass_warp5002.log`, `texpass_warp7100.log`) recorded **pass = 0 for
   every material**, and the load census (saved for warps 4000, 5110 and 6402 —
   `/tmp/phase1k/census_warp4000.log`, `census_warp5110.log`, `census_warp6402.log`) recorded
   **`palette>0 loads=0` for every format** in each of them. The decode-per-palette path is therefore
   pixel-unverified in every scene sampled. Frame animation is exercised (25 distinct fmt-3 frames) because those loads
   come from the explicit-frame callers (`CParticle`/`CEmitter`/`Trail`), which pass palette 0 by construction.
   Closing this needs a scene whose batcher carries a nonzero pass — not a code change.
**Adopted sources**: PD `docs/render-api.md` §5.8 (CI4/CI8 with an IA16 TLUT decodes to IA88, "palette applied at
decode; a palette swap = another texture (content-hashed) selected per draw via `tex_frame`" — T2's
decode-per-(frame,palette) + content-hash design is this rule, so the clamp had to move into the decode/hash, not
into the upload); PD D65 (encode the reference); vault `30-architecture/patterns/` texture-residency notes via
todo-9. Cognee recall was unavailable this session (error/409); Obsidian MCP was used live.
**Verification state**: `ninja -C /tmp/t2build -j8 turok2` clean (only the 3 pre-existing implicit-declaration
warnings, all at untouched call sites: `Render_SetCombineMode` at `t2native_render.c:1835` and `:2267`,
`Render_SetRenderMode` at `:2268`); `TUROK_SELFTEST=clip,frame,owner,rendermodes,dcr,tex`
→ 17/5/15/675/15/**35** all PASS; golden captures byte-identical to `verify_p1j`
(`ee370dfb…e27c`) for no-env, `T2_BASELINE_IA16=1`, and no-shadow, and `T2_FULL_IA16=1` reproduces the old
unclamped render (`3f05f96d…2f4a`). No `src/us/**` change; no commit; awaits `t2-verifier`.

## 2026-12-17: todo-14 — automap two-task native frame blackout fixed by gating the frame lifecycle on the frame-ending task
★ **Adopted: gate the native frame lifecycle on `T2Sched_TaskEndsFrame` (OS_SC_LAST_TASK), mirroring the
interpreter branch; no automap state save/restore.** With the automap open the engine submits two gfx tasks
into one framebuffer per game frame — the world list (flags 3) then the L3DEX line list (flags 0x23 =
OS_SC_LAST_TASK): `CEngineApp__SubmitGfxTask` (`src/us/code/CEngineApp/CEngineApp_engine.c:471-486 sets the
flags, called at :757-758; the `m_bLines` gate that builds the line list is :744-754). The libultra scheduler starts one task per retrace, so the two tasks are taken on
consecutive host frames and only the LAST_TASK task ends and presents the frame. The native branch of
`port/app/game.cpp` ran `T2NativeApp_FrameStart/FrameDraw/FrameEnd` for **every** task (`got || hadTask`),
ignoring the `sHeldDL` / `T2Sched_TaskEndsFrame` join the interpreter branch immediately above already
implements (`game.cpp:1040-1058`): the world task opened the frame, replayed the staged records, and
`tgfx_native_end_frame()` rewound the staging list (`s_native_count=0`); the line task then opened a fresh
cleared frame and replayed an **empty** staging list → black map frame (alternating full/black on the
two-task frames; headless copy-swap hides it on single-task frames). Fix (`game.cpp:1072-1103`):
`const bool endsFrame = !hadTask || T2Sched_TaskEndsFrame(task.task);` and run the lifecycle only when
`drawNow && (got || hadTask) && endsFrame`. The non-ending task's staged records stay in the HAL staging list
(`tgfx_native_end_frame`, which rewinds it, runs only on the ending task), so the ending task's
`tgfx_native_replay_all` draws world + lines as ONE frame. Single-task frames (flags 0x23) are unchanged —
`T2Sched_TaskEndsFrame` is true for them, so the golden path is byte-identical.
★ **The automap's own state is correct — no matrix/projection/viewport/geometry save-restore was added.**
The earlier audit's "automap HAL matrix leak" root cause was wrong; the compass modelview top and the ortho
projection are re-established by the camera path each frame and are not the cause. The trace `mv`/`prj` that
looked like a leaked matrix are replay-time capture artifacts (`tgfx_common.c:2846-2855` reads the live
native slots during replay, so a multi-task frame's trace shows the LAST task's stack tops, not each draw's);
the per-record `mp` is the stage-time captured matrix and is correct.
★ **Sources adopted.** KB (live Obsidian): `30-architecture/patterns/n64-scheduler-present-and-notify-only-on-the-last-task`
— the governing pattern (present/notify only on OS_SC_LAST_TASK; "the seam contract is start_frame, N×run,
end_frame = one present"; the three Turok layers: present-per-task, interpreter self-present, DONE-per-task).
Local docs (already documented this bug): `docs/port/FIDELITY.md:683-687` §13.3 item 3,
`docs/port/RUNTIME.md:326-331` §4 "two-task frame" (docs/STATUS.md does NOT mention this bug — no STATUS
citation). PD: `../perfect-dark-native/docs/render-api.md` §5.12 (draw record stored
by value, "replay never reads live game state" — the reason the world task's staged records survive to the
ending task's replay). **lift/turok-hal.md: none** — P1–P15 do not cover the scheduler present gate (there is
no P16); the authority here is the KB pattern, not a lift P. **Branch A: no** — this is not a D65-style
"encode the reference, record the hardware-truth difference" decision; the per-task present is simply wrong
against the scheduler contract, so it is fixed, not recorded-and-deferred.
★ **Validation.** `ninja -C /tmp/t2build -j8 turok2` clean (only the pre-existing libultraship header
warnings: `Context.h` defaulted-ctor, `lus_gbi.h` GIMMCMD redefine — none from this change). Selftests
`TUROK_SELFTEST=clip,frame,owner,rendermodes,dcr,tex` → 17/5/15/675/15/35 all PASS. Golden gameplay capture
(`T2_BASELINE_IA16=1`, `--input "START@4400 A@4500 A@4700 A@4800" --frames 13205`, shot 13201) is
**byte-identical** to the `verify_p1j`/`p1g3` golden `ee370dfb…e27c` for both default and `T2_NOSHADOW=1`
(MAE 0.9883 vs base_game). Automap run (native 13320 frames, `L@13000..13100 L@13220..13221`,
`T2_SHOT_EVERY=20 T2_SHOT_FROM=12960`, `TUROK_DRAWSTATS=1`, DISPLAY=:601 T2_NO_SWAP=1): map-open frames
13020/13160/13220/13240 go from black (0.0) to 63–64 (baseline 62–64; residual there is the native map lines
the LUS baseline cannot draw — no L3DEX2 handler); 13261 recovers to MAE 0.9649, 13301 to 0.9508; map-closed
frames byte-identical to pre-fix. drawstats (artifacts /tmp/phase1l/buggy_amap.log vs fixed_amap.log): the buggy run was captured with
`T2_DRAW_FROM=12960-13320` (windowed, 297 of 4178 gfx tasks drew); the fixed run had no `T2_DRAW_FROM`
(4061 of 4178 drawn) — the 297-vs-4061 drawn difference is that window, not the fix. Buggy gap histogram
over its 180 printed stats lines: 62x +1 and 117x +2 — one 117-long consecutive +2 run (drawstats lines
24-140, the alternating empty line-task frames) flanked by 23 +1 before and 39 +1 after; max consecutive
+2 run = 117. Fixed: 4026 consecutive +1 increments, 0 `draws=0`, 17 isolated +2 gaps (pre-existing game
frames that stage no draws, not alternating) — stats increment once per frame.
`T2_NODYN=1` now gives a meaningful difference at map-open 13160 (MAE 0.7924, lum 64.02 vs 63.25) where under
the bug both arms were black (vacuous control).
★ **Cinema attribution CLOSED (was GAP3).** Native cinema lags the baseline by exactly one game frame (4 VI):
nat@2497 matches base@2501 at MAE 0.392 vs same-frame 2.452 (cross-compare at 2493/2497/2501). A video-decode
frame-pacing offset, not a rendering seam defect.
★ **OPEN issues for verifier (not attempted — out of scope / not quick).** (1) Title frame 599
(EngineMode01_Legal_Draw, a 2D legal/glyph screen): nat vs base MAE 3.8141 is the 2D legal GLYPH/FONT draw,
NOT a 3D attract world — positive control: `T2_NOHUD=1` native title frame is BLACK (lum 0.0) while baseline
is lum 26.635 (MAE 26.63), so the whole native title frame is 2D HUD/legal glyph content. Turok 2's native
renderer is native-only font (no GBI fallback), so unlike Turok-1
(`10-projects/turok/findings/s10-the-staged-glyph-is-measurably-worse-than-the-gbi-draw`, staged glyph gated
opt-in behind a GBI draw) there is no GBI arm to fall back to — the residual is an open native glyph/font
question, not an opt-in-only claim; no broad font rewrite attempted (no small fix evident). (2) Pause frame
13161 residual (MAE 2.5451): attribution needs a native `T2_NOHUD=1` arm, but the pause-opening input is not
recoverable from the existing captures (run command not recorded, log does not echo `--input`) — kept open.
No `src/us/**` change; no automap save/restore/matrix reset; no commit; awaits `t2-verifier`.

## 2026-12-17: todo-15 — effects/misc coverage: CEmitter depth-test fix + Trail tail matrix; report corrected on deepseek's ten counts
**Scope.** Effects seams (CEmitter, Trail, CParticle, CScene, Hud, Render, CCamera tints, AutomapDraw,
vm1 media). Two source fixes adopted; the rest are report corrections and recorded open issues. No commit;
`.kilo`/AGENTS/PD/vault untouched; debug toggles preserved.

**PD anchors.** `docs/gbi_removal/SPEC-finish-the-gbi-removal.md` §7 WI1 §44.566 **⑥** (material item:
scissor/clip state and cull mode are unscoped by the texgen basis — "a wrong cull or scissor is silent
wrong-pixels with no crash") and **⑫** (emitter needs an explicit all-behind DROP; the interpreter's
near-plane guard band errs toward rendering LESS). `render-api.md` §5.4 (state-key batching), §5.7
(depth/fog), §5.12 (draw record stored by value). `lift/turok-hal.md` §4 P1–P15 (HAL contract). The
leave-behind pattern note `a-native-object-must-leave-the-state-its-display-list-left.md` is cited for the
general principle only; its geometry-mode **CULL** section is a different field and was misapplied in the
first draft (G1's field is G_ZBUFFER).

**Adopted fix G1 — `CEmitter.c:414`.** `T2R_SetGeometryMode(0x00FFFFFFu, 0)` → `T2R_SetGeometryMode(
0x00010000u, 0)`. Baseline raw word `0xD9FEFFFF,0` clears only G_FOG (0x10000); the blanket clear dropped
the inherited G_ZBUFFER, so render mode 0xD (other_mode_L `0x504B50`, Z_CMP=1, Z_UPD=0) drew emitters with
depth test OFF and they showed through near geometry. Clearing only G_FOG keeps G_ZBUFFER inherited → depth
test on, depth write off. Only caller is `CCamera.c:1491` (skySystem). Sibling seams audited and left
unchanged (match baseline): CParticle.c:3905 `0x060400`, Trail.c:883 `0x070480`, AutomapDraw.c:355
`0x00FFFFFF` (baseline `gSPClearGeometryMode(~0)`).

**Adopted fix G3 — `Trail.c:549`/`:582`.** After the strip loop in `Trail_DrawTextured`/`Trail_DrawUntextured`,
`T2R_LoadMatrix(&clock->mtx[gEvenOdd])` restores the baseline tail matrix (baseline loaded `next->mtx` per
band then advanced `clock = next`; the port's `trail_stage_strip` at `:445`/`:470` leaves identity for its
CPU-transformed draw). Impact measured inert for the golden frame (see validation); kept as the faithful
leave-behind. Matrix census shows successor draws self-load their matrix (CParticle.c:2626, Render.c:937,
Trail.c:1170, CEmitter.c:413, AutomapDraw.c:406/711), which is why the restore is inert in practice.

**Report corrections (deepseek G1–G9), full text in `/tmp/t2out/effects_misc/GAP-REPORT-effects-misc.md`:**
- G1: effect is depth occlusion of sky emitters (G_ZBUFFER), not backface culling; cull vault note misapplied.
- G2: **re-opened.** The first draft's "LUS flush-time prim/env collapse" is false for T2 — the T2 LUS
  `interpreter.cpp` `GfxSpTri1` (`:1693`) bakes `prim_color` (`:2089`)/`env_color` (`:2095`) per-tri and
  `Flush()` (`:135-142`) only submits the VBO. The T1 `p3-pflame-…` note is about `gfx_pc.cpp` and does not
  apply. Per-sprite PRIM/ENV residual is a real seam; investigation plan recorded, not dismissed.
- G3: line refs corrected (trail_stage_strip `:445`, identity `:470`); tail restore adopted.
- G4: whole DL-budget guard class recorded (six lost guards: CParticle DrawSprite <3000, Hud <1000,
  Render_DrawModel/Flat/Shared/Immediate <3000; native has zero). Whether baseline fires in dense frames is
  an open measurement (needs a baseline `gDisplayListSize` high-water census), not silently omitted.
- G5: dither fix **dropped** — no native RGB dither and none in LUS (only alpha-compare `G_AC_DITHER`,
  `interpreter.cpp:1789`); coordinate-clamp note kept only as a non-occurring caveat.
- G6: sun claim corrected — `CCamera__DrawGlare` sun branch (`:2186`) is dead (only caller `:2295` passes
  sun=0); CSun stubs empty in baseline too; dead stubs T2R_DrawTint/DrawTexRectPixels/RawTexRect have no
  callers; CScene multiplayer direct traversal UNVERIFIED (split-screen unsupported).
- G7: lines corrected — `tgfx_clip_near_tri` def `tgfx_common.c:83`, selftest call `:43`/def `:258`; the
  clipper is mesh-path only (`07_draw_mesh.inc`); the dyn path (`08_draw_dyn.inc:212-268`) relies on GL clip
  with no all-behind drop → open camera-inside-emitter test.
- G8: capture plan uses real T2 baseline `/tmp/t2base_build` vs native `/tmp/t2build`, T2_SHOT*/T2_WARP_TO/
  T2_NO_SWAP=1, `tools/port/shotcmp.py`; no golden_ab/pflame.
- G9: raw-GBI scope split linked vs unlinked module-2 (`.virtual_1` → `turok2_game_unlinked`); vm1 media
  (Cinema_DrawLetterbox, Menu_DrawFlash, InventoryMenu_DrawItem) converted to native and are linked;
  remaining active raw GBI = AutomapDraw.c line list; CCamera.c:1865 FILL_RECT macro is dead/unused.

★ **Validation.** `ninja -C /tmp/t2build -j8 turok2` clean — the only warnings are pre-existing matched-C
`-Wint-conversion` diagnostics in CEmitter.c and Trail.c (none on the edited lines CEmitter.c:414 /
Trail.c:549/582); these edits add no new warnings. Selftests `TUROK_SELFTEST=clip,frame,
owner,rendermodes,dcr,tex` → **17/5/15/675/15/35 all PASS**. Default and no-shadow gameplay captures
(manifest recipe, frame 13201) are byte-identical to each other (`4525fa3e…`); they differ from the prior
golden `ee370dfb…e27c` by 21532 px (max 86) — the corrected emitter depth occlusion. **MAE vs baseline
`base_game.ppm.13201.ppm` improved 0.9883 → 0.5602** (quads [0.420,0.518,0.492,0.811]); the change is a
fidelity gain, not a regression. **Attribution:** a G1-only build (G3 reverted) captures byte-identical to
G1+G3 (0 px), so the entire gain is G1 and G3 is inert for this frame. **G1 mechanism verified** by a
temporary probe (removed): at an emitter-active frame, geom after the full setup = `0x00200005`,
G_ZBUFFER bit0 = 1 (dt=1); the old blanket clear would leave bit0 = 0 (setup only sets `0x200004`).
**OPEN (recorded, not attempted):** G2 per-sprite PRIM/ENV residual capture/diagnose; G4 baseline guard
high-water measurement; G5 fill pixel diffs; G7 camera-inside-emitter capture; G8 3DS C3D dyn backend
absent. Awaits `t2-verifier` on the exact diff; no self-approval.

## 2026-12-18: todo-16 — split-screen N-view staging/replay: per-record viewport/scissor + the screen-space effective-clip classification
★ **Adopted: every staged draw record carries its OWN viewport/scissor (captured at stage time), and replay clips each draw by the record — not by the frame's final build-time globals.**
No commit; `.kilo`/AGENTS/PD/vault untouched (KB read path: Obsidian MCP live; the two vault notes below
were cited from the approved plan `/tmp/t2out/splitscreen/PLAN.md` rev5, deepseek APPROVED); debug
toggles preserved. Plan: `/tmp/t2out/splitscreen/PLAN.md`; snapshots `/tmp/phase1n/`.

**PD anchors.** `render-api.md` §5.2 (effective clip under scissor mode, D84). Vault
`10-projects/turok/findings/2d-rects-take-the-full-target-not-the-camera-viewport.md` (a 2-D/NDC rect is
clipped by the scissor, NOT by the camera viewport — the interpreter broadens it to the full target) and
`30-architecture/patterns/invisible-3d-trap-zero-viewport.md` (a zero viewport silently hides 3-D draws).
`SPEC-finish-the-gbi-removal.md` §44.566⑥ (scissor/clip state is unscoped by the texgen basis — wrong
scissor is silent wrong-pixels).

**Record.** `TGfxNativeDraw` gains `int vp[4]; int sc[4];` (188 → 220 B, `_Static_assert` updated);
`turok_native_fill_state` is the only writer (stage-time `tgfx_get_viewport`/`tgfx_get_scissor`).
★ todo-22 correction: the 3DS arm zeroes `d->vp`/`d->sc` because the getters did not exist there —
they were GL-only (`gl/03_frame_state.inc:187-188`); the SETTERS always existed on C3D
(`tgfx_c3d.c:699-700`). The getters were added in todo-22 (`tgfx_c3d.c`, reading the same `s_vp`/`s_sc`),
but the 3DS branch STILL ZEROES, so every 3DS record carries `esc = {0,0,0,0}`, which under T2's
contract below is CLIP-ALL, not "no scissor". todo-24 flips it when per-view rects are fed at stage
time; any 3DS pixel work before that flip clips everything away. vp/sc are deliberately NOT hashed by `stagehash` — caveat recorded at
the site: stagehash alone cannot detect a vp/sc regression; the `vp` selftest and harness cover it.

**Classification (`native_effective_clip`, tgfx_common.c).** sc passes through unchanged. A
`TGFX_PRIM_QUADS_NDC` record (screen-space fill: tint/HUD/FillRectRaw) takes the FULL target as its
viewport (PD §5.2/D84 — the interpreter broadens 2-D fills; the camera viewport must not shrink them);
3-D records take their own `vp`. A chosen vp with `w<=0||h<=0` falls back to the full target (the
invisible-3D-trap note: a squeezed viewport must not silently hide a draw). A scissor with `w<=0||h<=0`
is clip-all and is tested in the executors BEFORE `glScissor` (negative GL extents are UB). Replay
applies the effective clip ONLY for records that actually draw — after both culled returns and the
depth-clear return, so a depth-clear record's zeroed vp/sc are never applied and a culled record applies
state but no clip change. The executors own the GL viewport/scissor save-restore; replay never writes
`s_vp`/`s_sc`.

**`T2R_SetScissor` (t2native_render.c).** The `x1<=x0||y1<=y0` early return is REMOVED: it left `s_sc`
STALE during a `CCamera__MoveViewport` collapse (draws staged against the previous, larger scissor). The
mapped rect — including a zero/negative extent — is stored and captured; the executor's clip-all test
draws nothing for it. N64 truth: a squeezed-out scissor clips, it does not carry over.

**Control arm.** `TUROK_NATIVE_VPSCGLOBAL=1` (registered `TENV_NATIVE_VPSCGLOBAL`,
`docs/migration-switches.md`): replay substitutes the frame's FINAL build-time globals for every draw —
byte-reproducing the pre-fix replay (the snapshot is taken on the first `tgfx_native_replay_all` of the
frame, re-armed in `end_frame`). Diagnostics (`pixwatch_cover`/`pixwatch_draw`) consume the effective
viewport, so a probe cannot disagree with what the draw was actually clipped by.

**Scope boundary (plan §7, OPEN).** This is the RENDERER seam only. The game-side follow-ups are NOT
attempted — no game-side 2P correctness is claimed here. **F-1** actor registration frustum-tests only
the FIRST active camera (`CScene__BuildActorLists` CScene.c:2232/2255/2283) — actors visible only to
view 2 may fail registration (s2 stays 0). **F-2** 2P demo/player path reachability (`Demo_Start`
CCamera.c:182, player-slot path CPlayer.c:5971) is not proven reachable via any debug hook or
`--input` schedule. **F-3** vis-bit consumption: `CCameraPool__Advance` writes `gCameraVisBits`
(CCamera.c:1740,1782) for matched-C region culling, but the native staging path uses per-camera
`m_VisBits` — every traversal site that must honour the merged set is unconfirmed. The synthetic harness
(`port/tests/t2_vp_harness.c`, `t2_native`+SDL3+GL only, not `turok2_game`) proves the seam: two staged
views, per-view 3-D draw + NDC fill, pixel assertions in both layouts, plus the control arm reproducing
the pre-fix last-rect bug. Harness deviation from plan §5C (documented in its header): the NDC fill uses
a distinct colour and depth-off state staged BEFORE the 3-D draw — with the plan's same-material staging
the fill would cover the 3-D draw in the same colour and the assertions would be unfalsifiable.

★ **Validation (current facts, deepseek fix rounds included).** `ninja -C /tmp/t2build -j8 turok2
t2_vp_harness` clean — the only warnings are pre-existing (`-Wdouble-promotion` in the clip
selftest/pixwatch, matched-C `-Wint-conversion`, `Render_SetCombineMode` implicit decls); no new
warnings on edited lines. `clang -fsyntax-only -std=c11 -DPLATFORM_3DS -DTUROK_GBI_DL=0
port/src/tgfx_common.c` → rc 0 — ★ todo-22 correction: that command as written here had NO include
paths and FAILS (`turok_gfx.h` file not found). The working form (rc 0, clang 18.1.3) is
`/tmp/t2sys/bin/clang -fsyntax-only -std=c11 -DPLATFORM_PORT=1 -DPLATFORM_3DS=1 -DTUROK_GBI_DL=0 -Iport/include -Iport/src -Iport/fast3d -Iinclude port/src/tgfx_common.c`.
(The PLATFORM_3DS branch, incl. the `vpscg_control_active()` gate, syntax-checks. "the full 3DS build
is out of tree" is superseded by todo-22: it is in tree as `ninja -C /tmp/t2build_3ds t2_native3ds`.) Selftests `TUROK_SELFTEST=vp` → **17 cases +
restore-invariant PASS** (13 classification/round-trip + 4 control-gate cases); full suite
`clip,frame,owner,rendermodes,dcr,tex,vp` → **17/5/15/675/15/35/17 all PASS**. Harness **14 runs, all
PASS**: fixed arm horiz/vert (per-view 3-D in own rect, NDC fills full-target-scissored, zero leaks),
ndc (vp≠sc: red=left half 153600, green=right half 153600), degen (record zero scissor → red=0
clip-all, green=307200), zerovp (zero record vp → 307200 full-target fallback — hardened with an
injected non-full GL viewport at replay time: a temporary probe removing the fallback made it FAIL at
76800, probe reverted), cull (GL_CULL_FACE restored after QUADS_NDC/LINES: cull_after_replay=1);
control arm (`TUROK_NATIVE_VPSCGLOBAL=1`) horiz/vert (view A unpainted — pre-fix last-rect
signature), ndc (both draws clip to the final left-half vp), degen (degenerate global DISABLES the
scissor — pre-fix carry, red=307200), zerovp (degenerate global SKIPS glViewport into the injected
320x240 = 76800 — pre-fix carry), cull (coincides), ctrldegen (all draws at the pre-frame full
target, scissor off); `TUROK_NATIVE_VPSCGLOBAL=0` runs the FIXED expectations (parse matches the
renderer's `turokEnvHasWord(..., "1")`); `ctrldegen` without the env exits rc 2 with a clear message
(no false PASS/FAIL). Default and no-shadow gameplay captures (manifest recipe, frame 13201) are
byte-identical to each other and to the todo-15 golden `4525fa3e…9d3d` (MAE vs baseline 0.5602) —
single-camera play is unchanged, as required (the classification is identity when one camera owns the
frame). A harness rect-typo false FAIL was found and fixed during validation (expected rect, not
renderer). Awaits `t2-verifier` on the exact diff; no self-approval.

## 2026-12-18: todo-17 — retained self-patched scene geometry sub-list: premise SUPERSEDED for single-player, NOT_TESTED for split-screen; no reimplementation
★ **Adopted: item 17's implementation premise is superseded.** The baseline `gSceneGeometryDL` retained self-patched sub-list was a MULTIPLAYER-ONLY per-frame union-cull CPU optimization, and the native per-view direct traversal is the path single-player always took. The retained list is NOT reimplemented (intentionally deferred, no speculative reimplementation); the multiplayer geometry bucket is NOT_TESTED, not zero. Docs-only entry: no `src/**`/`port/**`/config change, no `.kilo`/AGENTS/PD/vault edit, no commit; snapshots `/tmp/phase1o/`. Plan: `/tmp/t2out/scene_geom/PLAN.md` rev4 (rev-3 verifier conditions applied, rev-4 text-only fixes).

**Baseline authority (`git show 0e190001:src/us/code/CScene/CScene.c`).** `CScene__BuildGeometryDisplayList` (baseline :2607-2806) built `gSceneGeometryDL` ONCE PER FRAME: placeholder `G_DL` → 4 clip-ratio MoveWords → a single sector walk with UNION culling over the active view list (merged `gCameraVisBits`, region/object box or `Frustum_TestBox` of ANY view) → translucent (flag 4) → `m_pDeferred` → self-patch of the placeholder slot to skip-to-final-cursor (:2797-2800); each later view appended one `G_DL(gSceneGeometryDL)` and relied on per-view viewport+scissor to clip. Its SOLE caller was the multiplayer branch of `CScene__DrawGeometry` (baseline :2842-2845 `if (gEngineApp_m_Settings.multiplayer != 0) { CScene__BuildGeometryDisplayList(w); return; }`), which the working GBI-removal diff deleted — single-player NEVER built or consumed the sub-list; it always did direct per-camera traversal (per-camera rect + `Frustum_TestBox` + `m_VisBits` culls, listed/deferred bookkeeping, `CStaticObject__Draw`/`CLevelActor__Draw`, `Render_FlushBatches`). `gSceneGeometryDL` was zeroed every frame (current CScene.c:612), so this was an intra-frame shared sub-list, not cross-frame retained geometry.

**Native state (working tree).** The builder is a deliberate no-op stub (CScene.c:2588-2590 `(void) w;`) with no caller left (only the prototype CScene.c:2572 and `include/protos/scene.h:24`); `CScene__DrawGeometry` (CScene.c:2595-2738) is the baseline single-player traversal with GBI words replaced by `T2R_SetCycleType(1)` (:2646). Cross-view bytecode reuse is architecturally inapplicable here: every `TGfxNativeDraw` record snapshots its OWN matrix + `TGfxDrawState` + per-record viewport/scissor at STAGE time (todo-16), `tgfx_native_replay_all()` replays in staging order (port/native/t2native_app.c:70), and `tgfx_native_end_frame()` rewinds AFTER replay (PD §9.2) — a union list would have to be RESTAGED per view, i.e. exactly the per-view traversal that already exists. The static retention that does exist is the per-model-part mesh cache `t2_part_mesh`/`s_geo_slots` (port/game/t2native_render.c:1134, :1196; content-hash key :1214-1230 — the `int cache[64]` at :1208 is a local vertex-remap table for one part's decode, NOT a cross-frame dedup cache): the PD `rnd_mesh_create` analogue (render-api §5.5), not a scene list. The delta-report "stale self-patch draws empty" hazard is moot natively — there is no DL to back-patch.

**Single-player equivalence (verified this session).** Same code path the baseline single-player took; only the emission backend changed. Golden frame 13201 `4525fa3e963356563b864cae71f3ea3547947c5d9fbc529179332932bd2d9d3d` (re-verified: `sha256sum /tmp/t2out/verify_p1m.ppm.13201.ppm`) vs baseline `base_game.ppm.13201.ppm`: **MAE 0.5602, quadrants [0.420, 0.518, 0.492, 0.811]** (docs/decisions.md todo-15 :503-505, todo-16 :588). Residual attribution is todo-15's OPEN list (per-sprite PRIM/ENV, fill pixel diffs, camera-inside-emitter) — none is a scene-geometry traversal residual.

**PD/vault anchors adopted (exact meanings, cherry-picked per plan §1).** `lift/turok-hal.md` §4: **P2** (:98) command-buffer overflow is a silent `svcBreak` panic — a `C3D_Init` buffer-SIZING pitfall, not a fill-rate claim; **P6** (:107) retirement must not fail after publish; **P12** (:116) Old-3DS cost model (L1I/L1D 16 KB, L2 off) — a CPU/code-size cost model, not a measured T2 GPU regression; **P15** (:120) a one-shot list resubmit must drop every native shadow at list start (why record-once/replay-per-view is not free). `render-api.md` §5.12 (draw record stored by value — the staged-record contract T2's HAL implements), §5.5 (retention pays only for STATIC data), §5.4 (per-instance cull is per-DRAW state, D64). `3ds_native_gfx_spec.md` §9.1 (the command stream is the ordering authority — T2 replaced the stream, so staging order = replay order), §9.2 (frame-local record arrays reset AFTER replay), §9.8 (dynamic vertex-attribute mirror — the correct native analogue if retention is ever extended). `SPEC-finish-the-gbi-removal.md` §13 (an unfired class is NOT_TESTED, not zero) and `cleanup/07-dead-ends-and-supersessions.md` (record superseded scope explicitly instead of reimplementing it) are the governing discipline. Vault notes (KB path actually used: Obsidian MCP live; Cognee MCP returned HTTP 409 again, no disk-only fallback used) — `30-architecture/patterns/`: `gbi-interpreter-native-gpu-migration-seams.md`, `citro3d-display-list-stereo-replay-non-fast3d.md` (record-once/replay-per-view + the 2D-after-replay caveat), `load-time-compile-pass-does-not-inherit-render-state.md`, `key-a-retained-model-mesh-by-its-rendered-part-set.md`, `a-native-object-must-leave-the-state-its-display-list-left.md` (principle only — no interpreted successor remains in T2).

**OPEN — split-screen scene-geometry follow-ups (the mode the sub-list served; tracked, not attempted).** **F-1** `CScene__BuildActorLists` frustum-tests only the FIRST active camera (`m_ActiveList.m_pHead`, CScene.c:2232/2255/2283) — geometry/actors visible only to view 2 can fail registration. **F-2** 2P is HARNESS-unreachable, not structurally unreachable: `TitleMenu_Multi` (TitleMenu.c:107-136, gated on `Controller_CountConnected() >= 2`, sets `multiplayer = 1`/`playerCount = 4`, opens `gDeathmatchMenuDesc`) → MpMenu → `CEngineApp__StartGame` activates only the ONE pressing slot; the second player/camera joins via the `CPlayerPool__Update` idle→active START path (CPlayer.c:6136-6151: `buttonsSingle & 0x1000` → `m_bActive = 1` → `CPlayer__NewGame` + `CPlayer__Warp`), so a one-pad harness (port/app/game.cpp:545-549) yields ONE view — a second scripted pad or a forced-both-slots entry is required. **F-3** vis-bit consumption: `gCameraVisBits` is written-only in the native path (CCamera.c:1733/1740/1743) while staging culls on per-camera `m_VisBits` (CScene.c:2624) — every traversal site that must honour the merged set is unconfirmed. **Baseline-vs-current 2P deltas to adjudicate when 2P is reachable (do NOT assume equivalence either way):** the baseline retained path used the merged vis set + union cull + deferred queues and SKIPPED `CPlayer__GetPickupCountLow`, `m_pListed`/`m_nListed` bookkeeping and `CStaticObject__RequestLitVertices`; the current per-view direct traversal INCLUDES all three (CScene.c:2641 / 2684-2687 / 2676).

**OPEN — verification and cleanup.** (1) **Clip-ratio verification.** 40 `G_MW_CLIP` MoveWords were removed by the working diff (raw `0xDB0400xx` words; re-counted with `git diff HEAD -- src/ | grep '^-' | grep -c 0xDB0400` → 40: CScene 24, CPlayer 8, CEmitter 4, AutomapDraw 4). Semantics: signed guard-band scale n places the clip planes at ±n·w — ratio 1 (`1`/`0xFFFF`, scope mode) = EXACT viewport-edge clipping, ratio 2 (`2`/`0xFFFE`, normal path) = a 2× wider guard band (not /65536). The baseline LUS interpreter has NO `G_MW_CLIP` case (`GfxSpMovewordF3dex2` handles only NUMLIGHT/FOG/SEGMENT/SEGMENT_INTERP — `/tmp/t2build/_deps/libultraship-src/src/fast/interpreter.cpp:2282-2302`), so the baseline build ignored these words and a baseline-build A/B is VACUOUS/non-discriminating; the only live question is native GL/PICA clipping vs real N64 RSP guard-band clipping, which needs an N64/emulator oracle diff or a documented GL-vs-RSP clipping equivalence proof before clip-ratio emulation becomes an implementation item. (2) **Dead global.** `gSceneGeometryDL` is still zeroed per frame (CScene.c:612, `include/globals/scene.h:77`) with no consumer — named cleanup item for the GBI-cleanup sweep (docs/STATUS.md "Next actions" 3), together with the now-empty scope-mode branch (CScene.c:2649-2651, inert given (1)). (3) **Cost hypothesis unproven.** "The union-culled retained list costs more PICA clip/vertex-submission/guard-band work than N per-view traversals" remains an EXPECTED-COST HYPOTHESIS — P2/P12 do not decide it; the census (per-frame staged-draw counts, GPU triangles drawn per view, traversal µs for both strategies on target hardware) is OWED and not established here.

★ **Disposition.** Item 17 keeps its number and title and stays OPEN: its implementation premise is recorded SUPERSEDED for single-player (identical traversal, golden above) and NOT_TESTED for split-screen; retained-list reimplementation is INTENTIONALLY DEFERRED — no speculative reimplementation of a bucket the harness cannot reach. Split-screen 2P correctness remains open in F-1/F-2/F-3, and clip-ratio verification remains open. Awaits `t2-verifier` on the exact diff; no self-approval.


## 2026-12-18: todo-18 — HAL Phase 2 decoder unification: two decoders + two scanners folded onto one opcode-step parser and one decode core; `flag` bone overload removed; level-reload flush + bounded LRU; shade count keyed on load-source lineage; goldens byte-identical

★ **Implemented (behaviour-preserving).** The two packed-stream decoders `t2_part_mesh` (static cached MESH) and `t2_stage_skinned_part` (dynamic skinned DYN) and the two scanner copies `T2Model_PackedLength`/`T2Model_PackedVertexCount` now share one non-allocating opcode-step parser `t2_op_step` (`T2Op`/`T2OP_TRI|VLOAD|BONE|MODIFY|UNKNOWN`, port/game/t2native_render.c:1143) and one decode core `t2_packed_decode` (:1493). The scanner signatures/semantics are frozen (called from matched-C Render.c) — they share only the parser and keep the terminator-inclusive length and the `cnt==0 -> 32` rule. No `src/**`/matched-C edit, no `.kilo`/AGENTS/PD/vault edit, no commit; snapshots `/tmp/phase2a/`. Plan `/tmp/t2out/decoder_phase2/PLAN.md` rev3 (verifier rev2 conditions A–H applied). **Rework (deepseek REJECT round):** the decode core now bounds every opcode read against `packed_len` (single length source `t2_op_length`; truncated-opcode + partial-pair pre-checks; `packed_len==0` rejected) — Condition C; the deferred-token-free guarantee and the leak-check numbers are corrected in Condition B and the leak-check paragraph; `T2_DEC_CENSUS`/`T2_GEO_FORCE_RELOAD` registered in `docs/migration-switches.md`. Files touched: `port/game/t2native_render.c`, `port/include/t2native.h`, `port/include/turok_env.h`, `port/native/t2native_app.c`, `docs/decisions.md`, `docs/STATUS.md`, `docs/migration-switches.md`.

**Condition A — level-reload flush, port-only, no matched-C edit.** `s_geo_slots` pinned every mesh it ever made; a level change or same-index reload decompresses parts at new addresses so old slots never match again yet keep their mesh alive through the HAL owner token forever (unbounded growth). Flush runs at `T2R_FrameBegin` when the cached token `(gScene.m_nLevel, gScene.m_pLevelHeader)` changes OR `gFrameCountGameplay` DECREASED (:1338). `m_nLevel` alone misses same-index reloads (`CScene__LoadLevel` assigns it directly, no `-1` between loads — CScene.c:961/:1146; New Game reloads level 0 — CEngineApp_engine.c:1472; `CScene__UpdateWarp` can warp to the same index); the header is re-assigned per load (CScene.c:1022/:1207) but heap reuse makes its ADDRESS non-guaranteed (rev3 cond 3), so the reliable same-index signal is `gFrameCountGameplay`, reset to 0 by every load (CScene.c:944/:1131) and New Game (CEngineApp_engine.c:1559) — a decrease between frame-begins can only be a (re)load. A hard LRU backstop `T2_GEO_SLOT_MAX 8192` (evict least-recently-used, `last_use = gFrameCount`) caps the table absolutely, so a reload path slipping past both detectors is leak-BOUNDED. Initial sentinel `{ m_nLevel=-1, header=NULL, gameplay=0, valid=0 }` — first frame flushes an empty table (harmless).

**Condition B — deferred owner-token free (guarantee corrected in rework).** Released tokens are queued to `s_geo_retire` and freed at the NEXT `T2R_FrameBegin` (`t2_geo_retire_sweep`, :1330). This one-frame defer is best-effort defence-in-depth, NOT a strict drain gate: `T2R_FrameBegin` also runs on `T2_DRAW_FROM` skipped-draw frames and two-task builds that do NOT run `tgfx_native_end_frame`, so a retired token can be freed while its POINTER value still sits in the owner ledger's pending queue. That is harmless because `tgfx_owner_flush` drains by kind+handle and never dereferences the owner pointer (`TGfxOwnerRef` tgfx_common.c:662, pushed by `own_push` :670; flush reads kind/handle only, tgfx_common.c:920-933). The earlier claim that the sweep runs only after the ledger drained was FALSE and is corrected here. The retire-list OOM path frees the token immediately (same kind/handle-only safety). Mesh release uses the deferred `tgfx_owner_release` handle-drop so current-frame staged meshes survive replay.

**Condition C — OOM / decode-failure cleanup + packed-stream bounds (rework hardening).** `t2_packed_decode` (:1493) bounds every opcode read against `packed_len`: `end = packed + packed_len` is always non-NULL (so `packed_len==0` is an immediate overrun -> `-1`, no NULL sentinel that disables bounds); before each `t2_op_step` the loop checks `(end - p) >= t2_op_length(*p)` so a truncated TRI/VLOAD/BONE (needs 2) or MODIFY (needs 5) cannot read past `end`; the triangle-pair lookahead consumes a second TRI only when `p + 2 <= end` (a partial pair falls through to the truncated-opcode check). `t2_op_length` is the single length source shared by `t2_op_step` and the bounds pre-check so they cannot disagree. The matched-C scanners keep their frozen unbounded contract (no length is passed to them). Every `realloc` is checked (idx grow :1528/:1545, v grow :1571/:1600); on any failure both buffers are freed and `-1` returned. `t2_part_mesh` on `-1` returns `TGFX_NULL` and PRESERVES the existing slot (a transient OOM must not drop a live mesh); the skinned path frees its heap `scratch`/`tris` on every failure arm.

**Condition D — owner-ref citation corrected.** The pending-queue owner-pointer claim cites `TGfxOwnerRef` at tgfx_common.c:662 and `own_push` at :670 (not the earlier off-by-one), flush at :920-933.

**Condition E — shade/transform workload keyed on load-source lineage.** The core's copy-on-write makes `nv = loads + mods`, so naive per-output shading would re-shade COW copies. Each decoded vertex carries `src` (a load is its own source, `src == own index`; a modify-copy inherits its source's `src`, :1581/:1597). The skinned path transforms/shades ONLY vertices with `src == i` (load events), then expands by copy so a COW copy reuses its source's transformed position with its own s/t. A stream of 3 valid loads + 2 applied MODIFYVTXs runs exactly 3 transform/shades. Selftest case (3) asserts `loads == 3` and `idx[0] == 4` (the tri references the last-modify output).

**Condition F — fifth walker untouched; scanners share the parser.** matched-C `ModelSweep_TestGroup` (src/us/code/ModelSweep/ModelSweep.c:286-386) is inventoried, NOT edited — its unguarded `verts[32]` and unbounded pair lookahead stay a separate matched-C risk (D-17). The two port scanners now share `t2_op_step` and preserve terminator-inclusive length and `cnt==0 -> 32`. The T2 matrix array is cited from the T2 call sites (`src/us/vm2/Primagen/Primagen_2.c:1732`, `src/us/vm1/BlindOne/BlindOne.c:1273` `m_pmtDrawMtxs`), not from a matched-C definition.

**Condition G — int64 UV width + static clamp map (separate cases).** The de-quantised UV stays `int64_t` in the core (unclamped, :1595); the int16 clamp lives ONLY in the static map `t2_dec_to_n64` (:1481, MESH int16 format cannot represent post-scale `sm > 32767·q` — D-1 stays a documented divergence until the Phase-3 UV representation). Selftest case (4): `q = 0.5/65536` (T2_QSCALE<1 debug) makes `sm=32767` un-quantise to `r ≈ 4.29e9 > INT32_MAX`, asserted to survive unclamped in the core output. Case (5) tests the static int16 clamp map SEPARATELY (over/boundary/+1 arms: 40000→32767, 32767→32767, 32768→32767, -40000→-32768, -32769→-32768).

**Condition H — `flag` bone overload removed; flag-aware equivalence.** `TGfxVtxN64.flag` is now set to 0 unconditionally in `t2_dec_to_n64` (pad only — GL ignores it, port/src/gl/07_draw_mesh.inc:112-120; the C3D de-index overwrites it with w=1, ../turok/port/src/tgfx_c3d.c:208-215; HAL contract turok_gfx.h:597). The dead pose-keyed static-skinned branch (fixed 32×64 `pose_hash` assumption) and the `bone_base` cache-key term are DELETED, not revived (the only caller passed `bone_base=NULL`). Selftest case (5) asserts `new.flag == 0` as a separate check.

**Equivalence gate — deviation from the plan.** The plan proposed a temporary `T2_DEC_EQUIV` dual-path selftest (decode every live part through BOTH old and new paths). Because the old decoders were unified IN PLACE (keeping them for a throwaway selftest would leave dead code in the shipped TU), equivalence is instead proven END-TO-END by the byte-identical golden across all five arms plus a live census: frame 13201 default AND `T2_NOSHADOW` AND `T2_NOMESHCACHE` = `4525fa3e963356563b864cae71f3ea3547947c5d9fbc529179332932bd2d9d3d` (MAE 0.5602 vs `base_game.ppm.13201.ppm`, unchanged from todo-17), `T2_NOSKIN` = `bbce72e6…4845`, `T2_NOLITVERT` = `a93bb585…3d64` — all byte-identical to the pre-change baseline captures (the skinned path rewrite `t2_skin_vertex` is gated by the default capture, census `shade=481`/`maxbone=14`; the static path by NOMESHCACHE). Skin gating holds (NOSKIN ≠ default). Live census over a full gameplay run reports `tri_skip=0 unknown=0` (no malformed/divergent real streams).

**Level-change / same-index-reload leak check (empirical, numbers corrected in rework).** `T2_DEC_CENSUS=1` logs one `[decensus]` line per geometry frame (decode/hit/rebuild/nv/ni/tri_skip/unknown/shade/maxbone/geo_slots/owner_live/flushes) and a `[geocensus] flush ... why=<branch>` line per flush; the `why=` field labels the branch. Over a full run with `T2_GEO_FORCE_RELOAD=1500` there were 15 `[geocensus]` flush lines: 12 `why=level/header`, 1 `why=gameplay-decrease` (frame 3851 — a REAL `gFrameCountGameplay` decrease, so the same-index branch is exercised by a real event, not only the synthetic probe), and 2 `why=force` (frames 1500/3000, the synthetic `T2_GEO_FORCE_RELOAD` flushes that bypass the detector). `owner_live` stayed bounded and returned toward baseline after flushes (peak 1157 at frame 3561, 806 at frame 2656, final 718 at frame 4005) rather than growing per visit — leak-BOUNDED. The 12 level/header flushes fire on `m_pLevelHeader` pointer changes during the run; each is pixel-neutral (content-hash dedup re-decodes identically) but I did not independently confirm each corresponds to a distinct level load vs benign header churn. A golden capture WITH `T2_GEO_FORCE_RELOAD=1500` is byte-identical to the default golden, confirming flush+re-decode is pixel-neutral.

**Selftest.** `TUROK_SELFTEST=decoder` (`T2R_DecoderSelftest`, dispatched in `T2NativeApp_Init` beside rendermodes/tex) — 46 checks, 0 failures: scanner length/vertex-count (incl. `cnt==0->32`, pair lookahead), core invariants (`ni == 3*ntri_emitted`; `nv > ni` legal), tri-pair, invalid-slot skip, unknown-opcode counted skip, bone latch at LOAD (vault §43.15), MODIFYVTX COW + lineage workload, int64 UV width, static clamp map, `flag==0`, a plant-and-fail overrun, and (rework) six truncated-stream bounds cases (VLOAD/BONE/MODIFY/TRI/partial-pair/`packed_len==0`) run from heap buffers sized exactly `len`. Existing selftests (clip/frame/owner/rendermodes/dcr/tex/vp) still pass. ASAN: a `T2_ASAN=ON` build (clang) runs the decoder selftest and a 5200-frame gameplay decode with no AddressSanitizer error (leak detection off — the port intentionally retains allocations).

★ **Disposition.** Item 18 implementation landed and is behaviour-preserving on the measured goldens; D-1 (static int16 UV clamp) stays a documented divergence pending the Phase-3 16-byte bone-byte vertex (render-api §5.5) and shader change. Awaits `t2-verifier` on the exact diff (`git diff` of the four files above); no self-approval, no commit.

## 2026-12-19: todo-19 — HAL Phase 3a: retained FLOAT skinned mesh behind `T2_SKIN_MESH` (default OFF): format-tagged mesh storage, atomic `tgfx_mesh_create_f`, per-frame claim refresh; goldens byte-identical with the arm off; A/B arm differs by exactly 1 px at frame 13201

★ **Implemented behind `T2_SKIN_MESH` (default 0 = today's dyn path, byte-identical goldens). Awaiting independent verification; not committed.**

**HAL: a vertex-format tag on retained meshes.** `GlMesh` gains `int fmt` (0 = `TGfxVtxN64` s16, 1 = float) and its CPU copy becomes `void *verts` so every reader must consult `fmt` (port/src/gl/01_state.inc). The float format is the `TGfxVtxDyn` 24-B layout — an ALIAS, not a new struct (port/include/turok_gfx.h): the dyn path and the retained float mesh carry identical fields, so the two paths' numerics are identical by construction. New API: `tgfx_mesh_create_f` / `tgfx_mesh_update_verts_f` / `tgfx_mesh_format` (0/1/-1-dead); `TGFX3DS_VF_MESHF 3` documents the future C3D contract (query the format at record-build time or propagate the tag — lift C-06; no C3D source exists in this repo). ★ **todo-22 correction:** the last clause is stale — the C3D/PICA backend and `tgfx_mesh_format` now exist in-tree (`port/src/tgfx_c3d.c`, `port/fast3d/gfx_citro3d.cpp`, vendored `lib/citro3d`, compiled by `port/cmake/c3d.cmake` into the `t2_native3ds` archive); what remains unimplemented is the **fmt-1 `TGFX3DS_VF_MESHF` attribute path**, which todo-22 deliberately does not add (see todo-22 "Boundaries handed on"). Dedup is `(content_hash, fmt)` (`mesh_find`): a planted cross-format collision yields two live handles and `tgfx_mesh_lookup` keeps its s16-only contract. `tgfx_mesh_update_verts` (s16) now REFUSES fmt-1 meshes and vice versa (falsifier-tested).

**`tgfx_mesh_create_f` is atomic (D-P3-7).** Invalid args (`v==NULL`, `nv<=0`, `idx==NULL && ni>0`, negative counts) are rejected before anything is allocated; the CPU copies (verts AND indices) are allocated BEFORE the GPU objects, so the only failure left after `glGenBuffers` is one GL cannot report; any failure frees everything and returns `TGFX_NULL` with NO owner-ledger entry (the s16 create's silent `nverts=0` behavior is deliberately NOT copied); `tgfx_owner_adopt` is the LAST step. The game-side caller additionally validates `format==1 && bounds==nv` after create and rolls back through the OWNER LEDGER (`tgfx_owner_release`, deferred) — never a bare `tgfx_mesh_release`, which could free a deduped handle a co-tenant holds or one a staged draw still references.

**Every s16-stride reader is fmt-guarded.** Near clip / pre-projection (`gl/07_draw_mesh.inc`) read the CPU copy fmt-aware (same transform, same uv expression, same rgba — only storage differs) and the unclipped indexed draw picks `attribs_dyn()` (the 24-B float layout) for fmt-1 VBOs. Diagnostics (`gl/06_diag.inc`): the meshlog VBO-readback cross-check, `pixwatch_cover`, the watch UV-span and uvset blocks are fmt-0 only; the `[mesh]` line carries `fmt=%d`. The dyn pre-projection uv body, both clip-path uv bodies and the selftest now share ONE expression `turok_uv_cpu` (turok_gfx.h) — the CPU-baked uv and the shader's `floor(a_uv*u_texQ)*u_uvStep` cannot drift (D-P3-5). The float clip body has NO TEXGEN branch (the format carries no normal; the skinned path keeps TEXGEN parts on dyn — documented behavior delta).

**CLIPCENSUS is per-format (D-P3-9).** `tgfx_clipcensus_tri` takes the mesh's fmt; `tgfx_clipcensus_meshdrop` derives it via `tgfx_mesh_format`; counters split `[fmt][bucket]`, SAMPLE lines carry `fmt=`, and the report prints one line per format — skinned straddles are separable from static ones, not aggregate-only.

**Game bridge: skinned slots with a per-frame claim (D-P3-6).** `T2GeoSlot` gains `kind` (static/skinned — the two scans can never match each other's slots), a persistent key (`bone_base`/`vtx_base`/`part` pointer identity + packed/vtx hashes + `vtx_count` + folded effective q, domain-prefixed `SKIN` FNV so a skinned key can never collide with a static geom_hash), a decoded TEMPLATE (`tv`/`tidx`, adopted from the decode core on slot MISS only), a persistent `upd` buffer, and a claim `{frame, ctx}`. Light bytes are NOT in the persistent key (they change per frame — a light change refreshes the retained buffer in place, it must not churn slots); the claim `ctx` = hash(mode + the 9 light bytes mode 0 reads, guarded on `lights != NULL`). Flow: same frame + same ctx → stage as-is (claim keep); same frame + different ctx → bounded dyn fallback (no mid-frame buffer churn); new frame → rebuild `upd` from the template with THIS ctx's bone/lights via `t2_skin_build_upd` (the dyn path's expansion VERBATIM: `t2_skin_vertex` once per LOAD event, COW copies reuse their source's transform, each output vertex carries its OWN float uv) and `tgfx_mesh_update_verts_f`. After a successful create — INCLUDING a dedup hit inside `create_f`, which returns the EXISTING mesh's bytes: after a flush/reload the released handle can still be alive (the owner-ledger release drains at end-of-frame) and its buffer holds the PREVIOUS frame's pose, which the persistent content_hash deliberately cannot distinguish (light/mode/bone bytes are excluded by design) — the bridge unconditionally uploads the fresh `upd`: a cheap identical re-upload for a true new create, the fix for the dedup-hit stale buffer (rev4 condition 3; falsifier: forced reload landing on the capture frame is pixel-neutral). TEXGEN skinned parts and `ni<=0` streams are carved out BEFORE any slot work (dyn / nothing-staged). `T2_SKIN_MESH` parses via `strtol` (default 0; `"0"`/garbage disable), `T2_NOSKIN` takes precedence. Skinned payloads free with the slot (release/flush/LRU-evict). `T2_NOMESHCACHE` is STATIC-only: it skips the static slot-cache lookup (port/game/t2native_render.c:1718) and never touches the skinned slot store — skinned parts keep their per-frame claim regardless of the switch.

**Evidence (host, Xvfb :601, manifest recipe).** Goldens byte-identical with the arm OFF: default/NOSHADOW/NOMESHCACHE `4525fa3e..9d3d`, NOSKIN `bbce72e6..4845`, NOLITVERT `a93bb585..3d64` (/tmp/phase3a/v_*.ppm.13201.ppm). `TUROK_SELFTEST=skinmesh` 62 checks PASS (atomic falsifiers + ledger untouched + mesh-live baseline via `tgfx_resource_stats` before/after the whole test, planted cross-format collision, wrong-format update no-ops, nv-equality, AABB refresh + two-instance isolation, expanded uv-expression vectors — q=0 on both axes, one-axis q=0 vs quantising axis, `T2_QSCALE>1` large-r exactness, bias on/off, negative-tc floor toward -inf with the GLSL-agreement caveat documented, claim table, ctx-hash rules, env-parse table, retained-upd vs dyn-expansion BIT identity in shade modes 0/1/2 incl. MODIFYVTX lineage); full suite `clip,frame,owner,rendermodes,dcr,tex,vp,decoder,skinmesh` PASS. A/B `T2_SKIN_MESH=1` at frame 13201: **exactly 1 pixel differs** (562,368; per-channel delta ≤4; PSNR 93.15) — a candidate result, root cause NOT isolated (candidate mechanisms: mesh-path whole-mesh near-drop/AABB cull vs the dyn path's per-triangle handling, backface-cull policy, depth-tie ordering between the retained indexed draw and the dyn expanded-triangle draw). Per D-P3-9 the arm STAYS OFF by default and the mesh-vs-dyn near-clip/cull policy is a separate todo. Census (frame 1378, same scene): decode 110→0, shade 4228→3479, `skin(hit=110 rebuild=95 keep=15 ctxconf=0)`, upd 102 KB/frame; benchmark warp `hit=16 rebuild=16 miss=0`. Leak probe (`T2_GEO_FORCE_RELOAD=300`, 13205 frames, 11 forced flushes; 24 `[geocensus]` flush lines total incl. level/header reloads): `owner_live` bounded (first 45, last 747, max 1734 — no monotonic growth). ASAN build: skinmesh selftest + 1500-frame game boot, 0 ASAN errors. Bone histogram (Phase-3b sizing input) added to `[decensus]`: benchmark `le14=1`, load frames `gt60=48`. The `[decensus]` print gate covers EVERY per-frame accumulator (static decode trio + all skin counters), so skin-only frames print too; an all-zero line is never printed, i.e. no counter carryover across frames (0 all-zero lines across the 1400- and 4010-frame census runs). The skin-only case itself is NOT exercised in vivo (the benchmark keeps static decode active every frame) — the gate fix is by construction, not by capture (rev4 condition 2). rev4 re-validation: all five goldens re-captured byte-identical (/tmp/phase3a2/f_*.ppm.13201.ppm, same hashes), A/B unchanged (`708eec033515d3d1`), ASAN rebuilt with the fixes (skinmesh selftest 62 PASS + 1500-frame game, 0 errors). **Flush/reload falsifier (rev4 condition 3):** `T2_SKIN_MESH=1 T2_DEC_CENSUS=1 T2_GEO_FORCE_RELOAD=4003` forces a geometry-cache flush mid-run — `[geocensus] flush frame=4003 why=force slots=244 owner_live=836` (the internal `gFrameCount` lags the capture-frame counter, so this is the run's only forced flush within 13205 capture frames). The slot rebuild after the flush dedups against the mesh whose owner-release is pending until end-of-frame — the stale-buffer case the fresh upload after create fixes — and the frame-13201 capture is byte-identical to the unforced skinmesh shot (`708eec033515d3d1`, shotcmp diff 0).

**Uncalled / untested (documented per policy).** The fmt-1 near-clip STRADDLE path (`build_clipped`/`build_projected` fmt loops, `clipv_uv_f`) is NOT exercised by any benchmark capture (fmt=1 census lines are zero at the warp-0 frames); it is unit-covered only at the uv-expression level. The claim ctx-conflict path shows `ctxconf=0` in vivo — covered only by the selftest decision table. `tgfx_mesh_update_verts` (s16) still has no live caller (morph path not native yet). The C3D backend does not exist in this repo: `TGFX3DS_VF_MESHF`/`tgfx_mesh_format` are a documented contract for it, not tested code. ★ **todo-22 correction:** superseded in part — the C3D backend now DOES exist in this repo (todo-22 imported it and it compiles for ARM as `t2_native3ds`), so `tgfx_mesh_format` is no longer a contract addressed to a missing backend. The claim that survives is narrower and still true: the **fmt-1 `TGFX3DS_VF_MESHF` attribute variant is unimplemented, NOT_TESTED and deferred to todo-23/24/25** — todo-22 is compile-and-archive only, links nothing and renders nothing. **Skinned failure paths stage nothing — no dyn fallback (documented deviation, rev4 condition 5):** decode failure, slot/`upd`/`build_upd` allocation failure, `create_f` returning `TGFX_NULL`, and post-create validation failure all return with nothing staged, exactly matching the dyn path's own decode-failure policy (which also stages nothing on `t2_packed_decode` != 0). A dyn fallback would be redundant for decode failure (same decode would fail again) and untestable for OOM/GL failures (no fault injection exists on the host); wiring a fallback for the create/validation cases alone was judged riskier than documenting the deviation — a partially-staged frame is the failure mode the fallback would paper over, not fix. Phase 3b (GPU bone palette / C3D float format) stays deferred; the bone histogram above is its sizing input.

**Files.** `port/include/turok_gfx.h`, `port/src/gl/01_state.inc`, `04_resources.inc`, `06_diag.inc`, `07_draw_mesh.inc`, `08_draw_dyn.inc`, `port/src/tgfx_common.c`, `port/game/t2native_render.c`, `port/include/t2native.h`, `port/include/turok_env.h`, `port/native/t2native_app.c`, docs. Snapshots + logs: `/tmp/phase3a/` (rev3), `/tmp/phase3a2/` (rev4 condition fixes).

## 2026-12-20: todo-20 — HAL Phase 4 CPU lighting / TEXGEN: mode-0 shade gets an integer-accumulator A/B arm, the two dead shader quantisation selects get armed, texgen gains the S10.5 trunc on BOTH producers, the zero-direction light divergence gets an arm; goldens byte-identical with every arm off; two of the four arms are pixel-inert at the benchmark frame and one IMPROVES parity

★ **Implemented behind `T2_LITTRUNC` / `T2_QLIT` / `T2_QFOG` / `T2_TEXGENTRUNC` / `TUROK_NATIVE_LITZERO`, all default OFF = today's render, byte-identical goldens. Awaiting independent verification; not committed.**

**S1 — mode-0 shade: a pure, testable accumulator with an integer arm.** `t2_skin_shade_mode0(lb, d, trunc, out[3])` is split out of `t2_skin_vertex` so the arithmetic is callable from a selftest without a mesh. Default (`trunc == 0`) is the untouched float path (accumulate `lb[k] + d*lb[8+k]` in float, round once, clamp 0..255) — byte-identical by construction. The arm (`trunc == 1`) approximates the interpreter's accumulator: start from the integer `(int) lb[k]`, add `(int)(d * lb[8+k])` per light, clamp high only (`interpreter.cpp:1538-1597`, with the `/255` upload at `:2155-2157`). ★ It is an APPROXIMATION, not bit-exact: the port truncates the PRODUCT `(int)(d * lb[8+k])` then adds it, whereas the interpreter's `r += intensity * col` truncates the whole FLOAT SUM `(int)(r + d*col)`; the two differ whenever the fractional parts interact, so the arm only approximates the baseline accumulator (and stays default OFF). **Measured, and it is NOT the residual:** `T2_LITTRUNC=1` at frame 13201 changes 2177 of 921 600 channel samples, every one by exactly ±1 (PSNR 74.40), and the frame-MAE against the baseline reference goes 0.5602 → **0.5605**, i.e. marginally WORSE. The ±1 LSB shade class that has been attributed to accumulation order is therefore not explained by truncating the per-light contribution; the arm stays OFF and the residual stays open. Falsifier in the selftest: 12 hand-computed vectors plus a **768-sample** sweep of the dot term (256 terms × 3 channels, `k < 256`) — **384 of the 768** channel samples differ and none by more than 1 unit (max |delta| = 1), so the arm is a genuine ±1-scale question, not a scale error. (rev6 condition 3: the printed `384/768` was earlier misread here as two vector counts, and the loop really did run `k <= 256` = 257×3 = **771** samples while printing /768; it now runs `k < 256`, the shade calls are hoisted out of the channel loop (512 calls instead of 1542), and a `samples == 768` check pins the denominator.)

**S2 — the two dead shader selects are now armed, and one of them was silently wrong to leave dead.** `u_qlit` and `u_qfog` existed in the vertex shader with both branches written but were hardwired to 0 at upload (`gl/05_material.inc`), so the integer arms were unreachable code. They now upload `t2_native_env_qlit()` / `t2_native_env_qfog()`. The GL translation units cannot see the game-side `s_cfg` debug struct (separate TU, no shared header), so the arms reach the GL side through lazily-cached accessors in `t2native_render.c` declared in `t2native.h`; `port/tests/t2_vp_harness.c` gets stubs so it still links. **`T2_QFOG=1` IMPROVES parity and is the one actionable finding here**: frame-13201 MAE 0.5602 → **0.5264**, exactly-equal channel samples 63.506% → **66.855%** (exactly-equal whole pixels 38.295% → 44.857%), 60 019 samples changed, max delta 2, PSNR 59.98. Fog-byte quantisation is therefore a real baseline behaviour the shader was not applying. It is **not adopted in this change** — arming it changes the golden and needs its own A/B decision. **`T2_QLIT=1` is inert AT FRAME 13201 ONLY**, which contradicts the plan's premise that S2 was measurable on *this* golden; the reason is measured, not assumed: a +40 offset placed in BOTH arms of the `u_qlit` select changes zero pixels there, and a probe over the material-bind path counted **0 of 120 000 binds carrying `TGFX_MF_LIGHTING` in the frame-13201 capture** (also 0 with `TGFX_MF_TEXGEN` or `TGFX_MF_FOG`), so the shader's whole lighting block never runs in that frame. Staging-time census disagrees and is the more useful number: over 220 090 skinned part builds, 6488 carry `flags=100f` (FOG|LIGHTING|CULL_BACK|TEXGEN) and 3159 `100e` — mode-1 draws exist, they just own no pixels at 13201. **rev6 correction: they DO own pixels at attract frame 1201.** There `T2_QLIT=1` changes **383 px / 1149 channel samples**, every one by exactly 1, in a compact band (x 213..476, y 193..282), and the frame MAE against the baseline attract reference goes **0.217173 → 0.216825, i.e. BETTER**. So `T2_QLIT` is a second measured candidate (like `T2_QFOG`), not an inert arm; it stays default OFF pending its own A/B decision, exactly as `T2_QFOG` does.

**S3 — texgen S10.5 trunc, on both producers.** The baseline truncates the generated texcoord to the S10.5 integer grid BEFORE the `/32` and the tile-width divide (`U = (int32_t)(dotx * texture_scaling_factor)`, `interpreter.cpp:1626`; `u = U / 32.0`, `:2012`), then the tile shift, then `/texW`. The folded `u_texScale` (`multU/65536/32/texW`) cannot express that grid, so the arm carries the RAW scale as a new `u_texgenMult` (= `tex_q * 65536`, the reflect-map `1<<(6+widthShift)` override included, since that override reaches the material through `T2R_SetTextureScale`) and normalises with `u_uvStep` (= `1/(32*texW)`); `trunc()` matches the `(int32_t)` cast's toward-zero rounding. Tile shift/shiftt and the tile origin stay unmodelled, exactly as in the existing `u_texQ` branch — pre-existing, not introduced here. **Both** producers get it, because texgen uv has two independent producers: the shader branch, and the CPU twin `turok_uv_cpu_texgen` (`turok_gfx.h`) used by `clipv_uv` for the near-clip-straddle and pre-projection fans, which clear `u_texgen` for the draw so the CPU-baked value is what lands — fixing only the shader would leave clipped reflect-map draws un-truncated. `q == 0` needs no special case: the trunc gives 0 and the uv collapses to the half-texel bias, which is what the untruncated path also gives. **Inert at frame 13201 only — and rev6 found the visible scene the plan asked for, and it FAILS the criterion.** At 13201 a +0.25 uv offset placed unconditionally in the shader's texgen branch changes zero pixels, and the same offset in `clipv_uv` also changes zero pixels; a per-frame probe found 17 texgen draws in EVERY drawn native frame 1..198, staged and bound but owning no pixels there. At **attract frame 1201** (engine mode 4 from frame 1080; 9.21 % non-zero bytes) the arm is NOT inert: `T2_TEXGENTRUNC=1` changes **7609 px / 14 965 channel samples** (max delta 3: 7286 px at 1, 316 at 2, 7 at 3) inside a centred **312×109 band (x 214..525, y 177..285)** — 25 % of that frame's 30 025 non-black pixels, i.e. the reflect-map attract element. So PLAN §E4's falsifying scene is reachable inside this benchmark, and its requirement is that the MAE **drop** there. It does not: **0.217173 → 0.217429, marginally WORSE.** **Consequence: S3 is NOT validated, the arm stays OFF, and the trunc model itself is now suspect.** What the vector selftest pins is the arithmetic of the trunc (toward-zero, before the /32, `mult == 0`); what it cannot pin are the scene parameters the arm still does not model — tile `shift`/`shiftt`, the tile origin, and the raw-scale `u_texgenMult` mapping for this element — and those are the open follow-up, now with a scene that can measure them. Attract frames 201 and 601 are byte-identical with the arm on, and are **the same image as each other** (both 25.13 % non-zero bytes), so they carry no independent evidence either way. **Provenance of the earlier “pixel-untested / attract 201/601/1201 identical” claim:** the capture helper `/tmp/phase4_impl/run_early.sh` built its `env` line without forwarding `"$@"`, so every “armed” early capture actually ran at DEFAULT and the A/B compared default with itself; the script now forwards `"$@"` and the numbers above are re-measured (`/tmp/phase4_impl2/{def,txg,qlit}_1201.ppm.1201.ppm`, baseline `/tmp/phase4_impl2/base_1201.ppm.1201.ppm` = `23753a7c46170d99`). The vault finding `10-projects/turok/findings/texgen-reflection-map-seam.md` measured the same inertness at w0/w2000/w6000 and named exactly this falsifying scene (the Acclaim-logo attract stage, `camera.c:983-988`); its instruction has now been executed and the answer is negative for the current formula.

**S5 — mode-1 normal handling: exempted by measurement, with the residual quantified.** The throwaway (non-merged, no switch) mode-1 variant that applies the bone rotation but SKIPS the renormalize-to-127 is **byte-identical at frame 13201** — consistent with S2's finding that the shade output does not reach the frame. That is a frame-specific exemption, not a proof the step is unnecessary: a host program over 288 760 near-unit int8 normals (|n| ∈ [120,130]) rotated by non-trivial rotation matrices shows that dropping the renormalize changes the stored int8 normal in **89.14%** of samples, mean |delta| 2.654, max 7 (the renormalize is what forces the magnitude to exactly 127; without it the magnitude stays |M·n|). The wider-magnitude sweep (|n| ≥ 63) gives 98.59% / mean 18.66 / max 64. So the step is load-bearing for the stored normal and must not be removed on the strength of this frame.

**S6/S7 — one intentional divergence armed, one left alone — and a parity claim that was wrong.** `turok_normalize3` and the baseline `Interpreter::NormalizeVector` (`interpreter.cpp:1368-1373`) are the SAME three divides `v[i] /= s` with **no zero guard**, so a zero-length direction publishes NaN in BOTH: the default arm is not a divergence, and there was never a “port leaves the destination untouched while the baseline keeps the previous value” gap to close. `TUROK_NATIVE_LITZERO=1` writes an exact zero instead — an **intentional divergence** from the baseline, taken for C3D/PICA readiness (a NaN in a fixed-function lighting coefficient is not something to inherit), and it must never be described as agreement with the interpreter. It is pixel-inert at 13201 **and** at attract 1201 (byte-identical in both): the `-nan` lights visible in the state trace belong to draws whose shade output does not reach the frame, and on GL every consumer gates on `d > 0.0`, which is false for NaN and for 0 alike. The dirty-flag story in the code comments was wrong and is corrected against the real interpreter: `POP` DOES dirty the light cache unconditionally (`interpreter.cpp:1466`), `Movemem` does NOT (`:2242-2282`), `NUMLIGHT` dirties (`:2285-2288`). `turok_native_walk_pop` now sets the dirty flag like the baseline (provably inert: it has zero callers), and the look-at recompute divergence is deliberately KEPT and documented rather than silently "fixed", because it cannot be verified on any capturable scene.

**Value-parse rules — two of them, deliberately, and rev6 corrects the claim that they are one.** All four new `T2_*` arms use `t2_env_value_parse` (`strtol`; unset / `0` / garbage = OFF, any other nonzero = ON), the same rule `T2_SKIN_MESH` already used, so `T2_QLIT=0` is a real off. `TUROK_NATIVE_LITZERO` does **not** use that rule, and **there is no `turokEnvValue`** (no such function exists): it is read with `turokEnvHasWord(TENV_NATIVE_LITZERO, "1")`, which splits the value on commas and arms when ANY comma-separated word equals `"1"` — so `"1"` or `"1,2"` arm it, while `0`, `2`, `7`, garbage and unset all leave it OFF (measured: `TUROK_NATIVE_LITZERO=2` makes the `lit` selftest print `TUROK_NATIVE_LITZERO off`). `TENV_NATIVE_LITZERO` was added to the enum AND the `s_names` table in `turok_env.c` — the table row is what makes the env var visible to the host reader.

**Evidence (host, Xvfb :601, `T2_NO_SWAP=1`, manifest recipe, frame 13201).** Goldens byte-identical with every arm OFF: default / NOSHADOW / NOMESHCACHE / NOTEXGEN / SKIN_NOTEXGEN `4525fa3e96335656`, NOSKIN `bbce72e6cab8bfd2`, NOLITVERT `a93bb58560c73b15`, `T2_SKIN_MESH=1` `708eec033515d3d1` — re-confirmed after a mid-session file restore (`/tmp/phase4_impl/final_default`, `recheck_*`). Arms: `T2_LITTRUNC=1` `fa72d6655a5cd99a`, `T2_QFOG=1` `d971f0f2f870ea8a`, `T2_QLIT=1` / `T2_TEXGENTRUNC=1` / `TUROK_NATIVE_LITZERO=1` all `4525fa3e96335656` (inert); value-parse check `T2_LITTRUNC=0` / `T2_TEXGENTRUNC=0` → default hash; combined `T2_LITTRUNC=1 T2_QLIT=1 T2_QFOG=1` `47369afa05596511`. Selftests: `clip,frame,owner,rendermodes(675),dcr,tex(35),vp,decoder(46),skinmesh(62),lit(5+45)` all PASS, `lit` also passing with `TUROK_NATIVE_LITZERO=1` (armed) and `=0`; `t2_vp_harness` all modes (horiz/vert/ndc/degen/zerovp/cull) rc=0. Warning parity, measured by re-running each file's OWN compile command from `compile_commands.json` with
`-fsyntax-only` against the pristine snapshot: `tgfx_common.c` 26 == 26, `t2native_render.c` 3 == 3,
`turok_env.c` 0 == 0 — no new warnings anywhere. Full clean rebuild (`ninja -t clean` then full build of
`turok2` + `t2_vp_harness` in `/tmp/t2build`): 0 errors, 1599 warnings total (all pre-existing hostified-game
noise). Reference `/tmp/t2out/base_game.ppm.13201.ppm` (`b5b8f4f4936da9cc`). Logs, captures, snapshots: `/tmp/phase4_impl/`.

**rev6 re-measurement (after the verifier's APPROVED-WITH-CONDITIONS, same tree, `/tmp/phase4_impl2/`).** Frame 13201 re-captured after the rev6 source edits and byte-identical to the rev4 goldens: default / NOSHADOW / NOMESHCACHE `4525fa3e96335656`, NOSKIN `bbce72e6cab8bfd2`, NOLITVERT `a93bb58560c73b15`, `T2_SKIN_MESH=1` `708eec033515d3d1`; arms `T2_LITTRUNC=1` `fa72d6655a5cd99a`, `T2_QFOG=1` `d971f0f2f870ea8a`, `T2_QLIT=1` / `T2_TEXGENTRUNC=1` / `TUROK_NATIVE_LITZERO=1` = the default hash. MAE vs `base_game`: default 0.5602, QFOG 0.5264, LITTRUNC 0.5605, QLIT / TEXGENTRUNC 0.5602. **Attract frame 1201** (the fixed `run_early.sh`, `T2_DRAW_FROM=1198 T2_SHOT_EVERY=1201 --frames 1205`, baseline from `/tmp/t2base_build/app/turok2` with a window on :601): baseline `23753a7c46170d99`, default `1e6cd146bd3ace83` (MAE 0.217173), `T2_TEXGENTRUNC=1` `3e6f766de6f1f531` (7609 px / 14 965 samples, max delta 3, MAE 0.217429), `T2_QLIT=1` `073992ab0167e524` (383 px / 1149 samples, max delta 1, MAE 0.216825), `T2_QFOG=1` / `T2_LITTRUNC=1` / `TUROK_NATIVE_LITZERO=1` / `T2_TEXGENTRUNC=0` = the default hash. Frames 201 and 601: default = TEXGENTRUNC = QLIT = `66b2bc5e6fbdf9d0`, and frame 201 is pixel-identical to frame 601. Selftests: `clip,frame,owner,rendermodes(675),dcr,tex(35),vp,decoder(46),skinmesh(62),lit(5+45)` PASS, `lit` also PASS armed (`TUROK_NATIVE_LITZERO=1`) and with `=0` and `=2` (the last stays OFF — `turokEnvHasWord` matches a whole comma-separated word, so `=2` leaves it OFF while `=1,2` / `=2,1` arm it because the word `1` matches; tgfx_common.c:1435-1437 / selftest). `t2_vp_harness` all six modes rc=0. Warning parity re-measured with each file's own `compile_commands.json` command + `-fsyntax-only` against the pristine snapshot: `tgfx_common.c` 26 == 26, `t2native_render.c` 3 == 3, `turok_env.c` 0 == 0.

**Uncalled / untested (documented per policy).** S3 texgen trunc now HAS a visible-scene A/B (attract 1201) and the result is NEGATIVE: the MAE rises 0.217173 → 0.217429, so the arm is unvalidated and the unmodelled scene parameters (tile `shift`/`shiftt`, tile origin, the raw-scale mapping for this element) are open — the vector selftest pins the trunc's arithmetic, not its parameters. S2 `u_qlit` is untested at 13201 (no `TGFX_MF_LIGHTING` draw reaches the rasteriser in that frame) but IS live at attract 1201, where it moves 383 px and improves the MAE — corroborated by one small delta, not pinned. The `u_qfog` improvement is measured but NOT adopted, so the golden still carries the unquantised fog. S5(a) is a frame-13201-only negative control; the int8 residual above is a host computation, not an in-game measurement. `turok_native_walk_pop`'s newly-correct dirty flag has zero callers, so it is dead code kept for fidelity. rev6 selftest hygiene: `tgfx_lightzero_selftest` now saves and restores the coefficient caches AND the whole published snapshot (`s_nat_pub_*`) and puts `s_nat_mtx_dirty` back exactly as it was; before rev6 it left `s_nat_pub_*` holding selftest values while restoring `s_nat_pub_valid`, so a caller whose publish was valid at entry would have handed the next draw the selftest's zero/NaN coefficients (harmless in practice — the selftest runs at init, before any publish — but a real contract violation, and `save_dirty` was read by nothing). **NOT_RUN: `make verify` (matched-C ROM SHA1) — this change touches only `port/` native-renderer files and no matched-C source, so the ROM is unaffected; it was not re-linked or re-hashed in this session.** ASAN was not re-run for this change.

**Files.** `port/game/t2native_render.c`, `port/include/t2native.h`, `port/include/turok_env.h`, `port/include/turok_gfx.h`, `port/src/tgfx_common.c`, `port/src/turok_env.c`, `port/src/gl/01_state.inc`, `02_program.inc`, `05_material.inc`, `07_draw_mesh.inc`, `port/native/t2native_app.c`, `port/tests/t2_vp_harness.c`, `docs/migration-switches.md`, `docs/STATUS.md`, `docs/decisions.md`.

## 2026-12-21: todo-21 — HAL Phase 5: the combine selector table is regenerated from the ROM (case-30 fall-through fixed), with a reproducible generator, a runtime drift selftest and a `T2_CCMENSUS` emit census; TEX1/LOD lowering DEFERRED as NOT_TESTED

★ **Implemented; goldens byte-identical; awaiting independent verification; not committed.** No render behaviour
changes: the one table row that was wrong (id 30) is unreachable at runtime, so every capture is bit-identical.

**Why the table needed re-derivation.** `port/src/t2_cc_selectors.c` is the authority every backend lowers a
combine id through, and its header claimed it was "built in geometry.c from the game's own `G_CC_*` macros via the
SAME token-paste `gDPSetCombineMode` uses, so it can never drift". That claim was false on both halves: the rows are
Turok 2 ids 24..41 that `geometry.h` does not define, and one of them (row 30) did not match the ROM. The authority for
these ids is `Render_SetCombineMode` — VMA `0x207A70` = ROM `0x8670`, guard `gCurrentCombineMode` `0x800AB880`,
bound `sltiu $v0,$a0,0x2a` at `0x207A7C` (42 cases), jump table of **42 distinct targets** at VMA `0x800A5210` =
ROM `0xA5E10`, display-list cursor global `0x800D8E24`, common tail `0x207FD0`.

**One shipped-table defect (fixed), one wrong enum name (fixed), and two decoder requirements.** The distinction
matters and is measured: regenerating the table changed **exactly one row** (row 30) out of 42. The delay-slot and
`d == 7` rules are requirements on the **decoder** — a naive re-derivation from the ROM gets them wrong — not values
the shipped table got wrong: the old table already stored 31 in all 18 `d` slots and already had the correct second
words, so a naive decoder would have REGRESSED the table rather than fixed it.

1. **Shipped-table defect — id 30 stored the wrong word.** Case 30 is the function's only fall-through: it stores `FCFFFFFF/FFFDFCFE` at
   `0x207E6C/0x207E70`, has **no `jr $ra`**, and falls into case 31 at `0x207E74`, which appends a SECOND entry
   `FCFFFFFF/FFFEFD7E` through the common tail. A case-30 call therefore writes two consecutive `G_SETCOMBINE`
   commands and the last write wins, so the effective RDP state is case 31's. The table stored the DISCARDED first
   word: `d_rgb0`/`d_rgb1` read PRIMITIVE (3) instead of ENVIRONMENT (5). Row 30 now equals row 31, and the
   discarded word is emitted alongside as `g_turok_cc_discarded30` so the selftest can pin that the surviving word
   is the one stored (they differ in exactly slots 3 and 11). **Runtime impact: none** — the census shows ids 30 and
   31 are never emitted by any code path (`Render_SetCombineMode` is never called with 30 or 31 from `src/` or the
   port), which is exactly why the defect survived: it is unreachable, not unmeasured.
2. **Wrong enum name, right row — `TGFX_CC_MODULATERGBA` (id 35).** Row 35 itself was already correct (it is
   unchanged by the regeneration); what was wrong is the name and the identity it asserted. libultra's two modulate
   pairs are `G_CC_MODULATERGB == G_CC_MODULATEI == TEXEL0,0,SHADE,0, 0,0,0,SHADE` and
   `G_CC_MODULATERGBA == G_CC_MODULATEIA == TEXEL0,0,SHADE,0, TEXEL0,0,SHADE,0`
   (`../turok/lib/ultralib/include/PR/gbi.h:481-485`) — the A-suffixed pair differs from the RGB one only in its
   alpha row. ROM case 35 (`FC26FE60/15FCF778`) is **neither of them**: it decodes to cycle-0 rgb
   `(TEXEL1-TEXEL0)*LOD_FRACTION+TEXEL0` — the F3DEX2 two-tile LOD blend, not a `TEXEL0*SHADE` modulate — with
   cycle-0 alpha `(0-0)*0+PRIMITIVE_ALPHA`, i.e. **A = prim.a, NOT the `TEXEL0.a` that `G_CC_MODULATERGBA` would
   require**, and cycle 1 lerping PRIM over ENV by that result (`(PRIM-ENV)*COMBINED+ENV`). The enum entry's comment
   claimed the opposite (that the alpha row "must be `TEXEL0.a`" for the S10 HUD 16-bit blocks) and named a
   dependency that does not exist: the symbol had **zero references anywhere in the repo**, and id 35 is set in
   exactly one place — `T2R_SetupMaterial` for texture frame kinds 4/5 with `flags & 2 && flags & 0x2000`
   (`port/game/t2native_render.c:1088-1094`, the `T2R_SetCombineModeId(0x23)` at `:1091`). Renamed to the neutral
   `TGFX_CC_T2_35` and the comment rewritten from the decoded row. Any future S10 alpha dependency must be re-derived
   from the row, not from the name.
3. **Decoder requirement — the rgb `d` slot must be normalized, on 18 rows.** NOT a shipped defect: the old table
   already stored 31 in every one of those 18 slots (rows 3, 4, 12, 13, 14, 15, 16, 17, 19, 20, 21, 23, 27, 33, 34,
   36, 37, 40 — the union of `d_rgb0 == 31` and `d_rgb1 == 31` in the pre-change file), so the rule below is what the
   GENERATOR must model to reproduce those rows from the ROM. libultra builds each mux slot with
   `_SHIFTL(value, shift, width)`, which TRUNCATES `G_CCMUX_0` (= 31) into the field: a/b 4-bit `0xF`, c 5-bit
   `0x1F`, d 3-bit `0x7` all mean ZERO. A raw `d` of 7 is `G_CCMUX_0`, **not** `G_CCMUX_COMBINED_ALPHA` (which is
   also 7). Raw `d == 7` occurs in 18 rows — 3, 4, 12, 13, 14, 15, 16, 17, 19, 20, 21, 23, 27, 33, 34, 36, 37, 40 —
   and copying the 7 would turn "add zero" into "add the previous cycle's alpha" on every one of them. The rule is
   DERIVED from the field width (`all_ones == G_CCMUX_0 >> width`), never hardcoded per row; alpha slots are verbatim
   because `G_ACMUX_0` is already 7. Field layout: `gbi.h:3045-3059`; port evaluator numbering:
   `port/src/gl/02_program.inc` `cc_rgb` :174-191, `cc_a` :194-203.

**The generator is the single authority now: `tools/gen_cc_selectors.py`.** Stdlib-only, no capstone dependency.
`--write` regenerates the file, `--check` fails with a unified diff on drift (exit 1), `--dump` prints the decoded
table, and `--rom baserom.us.z64` **re-derives every raw word from the ROM** with a delay-slot-aware mini-emulator
and fails on any drift from the pinned table, so the pinned data stays provably ROM-derived without making the ROM a
build-time input. The emulator had to model three things a naive decoder misses, and each one silently loses data:
`j` is MIPS opcode **0x02** with a 26-bit word index; 16-bit immediates need sign extension; and **every one of the
42 cases puts the second `G_SETCOMBINE` word in a delay slot**, in three different shapes — (a) the `ori` in the
`j 0x207fd0` delay slot, (b) cases 10/16/29/41: the `ori` in the `j 0x207fc0` delay slot at `0x207FCC`, (c) cases
13/19/27/33/34: `w1` from `addiu $v0,$zero,K` stored by `sw $v0,4($a0)` in the `jr $ra` delay slot at `0x207C60`.
Distinguishing the DL store from the cursor update in the tails needs the cursor register to be *tracked* through the
`move` that copies it (`addu`/`or` with `rt == 0`).

**Runtime drift guard: `TUROK_SELFTEST=recipes` → `T2R_CcSelectorsSelftest`.** 990 checks, PASS. It re-decodes all
42 pinned raw words with an **independent C implementation** of the normalization (deliberately a different code
shape from the generator, so a shared typo cannot hide) and compares against the generated table, then pins: the
enum ids, the `0xFC` opcode byte on every row, the 18-row `d == 7` set and its normalization to 31, case 30 == case
31 plus the discarded word's exact 2-slot difference, the fact that the raw words have exactly ONE alias pair
(`{30, 31}` — the jump table itself has no aliasing), the id-35 cycle-0/cycle-1 formulas, the TEXEL1 and
LOD_FRACTION surface, and a setter round-trip over all 42 ids. The TEXEL1 / LOD_FRACTION predicates scan **all 16
selector positions** — rgb a,b,c,d of BOTH cycles (slots 0..3, 8..11) for TEXEL1 and LOD_FRACTION, alpha A,B,C,D of
BOTH cycles (slots 4..7, 12..15) for TEXEL1 — not only the a/c slots the shipped rows happen to read, and they pin
the exact `(row, slot)` occurrences, not just row membership (moving TEXEL1 from `c` to `b`, or to the other cycle,
now fails instead of silently re-labelling the surface todo-23 is written against). `LOD_FRACTION` is scanned in rgb
only, because `G_ACMUX_LOD_FRACTION` is 0 (it aliases COMBINED) and the alpha fields are 3-bit, so 13 cannot be
stored in an alpha slot; the loop asserts the decoded table never contains one. The row sets the wider scan finds are
**unchanged** (rgb 5/12/26/35, alpha 5/12/27/36/37, LOD 5/12/35) — the extension adds coverage without changing the
documented surface; the check count rose 974 → 990 (12 pinned-occurrence checks + an rgb-slot assertion on each LOD
occurrence + the occurrence-count check). `_Static_assert` pins in `turok_gfx.h` cover the
enum numbering at compile time. **The selftest earned its keep immediately:** my first version asserted the LOD blend
in cycle 1 (slots 8..11) and it failed — the blend is cycle 0, cycle 1 is the PRIM/ENV lerp. The generator's
invariant and the header comment were wrong in the same way and are corrected.

**`T2_CCMENSUS` — the emit census.** Counters per id: `set` (writes into `R.combine_id`), `setup` (writes from a
successful `T2R_SetupMaterial`), and an 8-bucket texture-kind histogram at the write (0..5 = `info.frame->kind`,
6 = no texture, 7 = out-of-range). Every write funnels through one helper `t2_cc_set()`, fed by the
`T2R_SetCombineModeId` chokepoint plus the two direct writes that bypass it (`T2R_DrawModelFlat`,
`T2R_DrawModelShared`). `set` counts **writes**, so a repeated write of the SAME id counts again: `T2R_SetupMaterial`
calls `T2R_SetCombineModeId` on every material setup, so an id a material keeps re-selecting is counted once per
setup, not once per state change. The `gCurrentCombineMode` early-out lives in matched-C `Render_SetCombineMode`
(`src/us/code/Render/Render.c:13-18`) and gates ONLY the callers that go through that function (e.g.
`T2R_DrawShadowQuad`, `T2R_DecalBegin`); the port's own `T2R_SetCombineModeId` calls never reach it and are counted
unconditionally. So `set` is neither a count of distinct state changes nor of call sites — it is the number of times
that id landed in `R.combine_id`, and `set - setup` is the emitter-driven part, not wasted work. The
`R.combine_id = -1` invalidations are not id writes and are not counted. The dump prints **all 42 rows including the zero ones**, so "never emitted" is stated rather than
inferred from a missing line. It is **VALUE-parsed** (`t2_env_value_parse`: unset/`0`/garbage = OFF, nonzero = ON),
deliberately unlike the presence-parsed `T2_RMCENSUS` / `T2_DEC_CENSUS`, so a harness can pass it through uniformly
with the todo-20 arms; measured `=0` and `=garbage` → 0 rows, `=1` and `=7` → 42 rows. The census also caught a bug
in its own bucketing: routing the no-texture label through the kind clamp relabelled 6 as 7, so ids 18/19 were
misattributed; fixed with an explicit `t2_cc_notex()`.

**Measured emit census (this build).** Frame 13201: **16 of 42 ids emitted**, 134 621 writes, 0 out-of-range.
Material-driven: 2 (2235), 4 (2031), 6 (3799), 13 (89 573 — kinds 0 and 1 only), 18 (642), 19 (5399). Emitter-driven
(`setup=0`): 24, 25 (10 469), 26, 27, 28, 29, 32, 34 (309), 40, 41. **Never emitted: 0, 1, 3, 5, 7-12, 14-17, 20-23,
30, 31, 33, 35, 36, 37, 38, 39.** At attract frame 1201: 10 of 42 (6, 13, 19, 25, 26, 27, 28, 29, 34, 41), 2434
writes. Two corrections to the research report follow from this: **id 34 IS reachable** — `Render_SetCombineMode(34)`
at `t2native_render.c:2642` (`T2R_DrawShadowQuad`, function at `:2637`) and `:3074` (`T2R_DecalBegin`, function at
`:3069`), 309 writes at 13201 — so the
unreachable set is **30, 31, 38, 39 only**, not "30/31/34/38/39"; and of the 18 `d == 7` rows, 16 are emittable at
this frame, so the normalization is load-bearing, not theoretical.

**TEX1 / LOD_FRACTION lowering: DEFERRED, `NOT_TESTED` (Option B — baseline parity).** Scanned over all 16
selector positions (see the selftest paragraph), four rows read the second tile in rgb (5, 12, 26, 35 — slots
`(5,0) (12,0) (26,2) (35,0)`), five read it in alpha (5, 12, 27, 36, 37 — all slot 4, cycle-0 `A`), three read
`LOD_FRACTION` (5, 12, 35 — all slot 2, cycle-0 `c`). The
GL evaluator already implements all of them, so the PC path is not blocked. What is unresolved is the **level** the
second tile should carry: `src/us/code/Texture/Texture.c:126-146` computes a `level` from `info[0]` and then
`(void) level;` **discards it**, and `Texture_Load` (the UAPI the port calls) ignores level entirely, so the port
has no LOD fraction to feed `LOD_FRACTION` and `TEXEL1` is whatever the second bound tile happens to be. The shipped
US ROM contains **no kind 4/5 texture assets** (kind histogram `{0: 1831, 1: 3, 2: 1, 3: 4}`), and the census
confirms ids 35/36/37 are never emitted, so **no capturable scene exercises this**. Decision: keep baseline parity
(the discard is the baseline's behaviour) and record the lowering as `NOT_TESTED` rather than invent an LOD model
that no scene can falsify. The selftest pins the row sets so the 3DS TEV lowering (todo-23) is written against a
fixed surface; the PD constant-budget constraint that makes it a real design question is cited below.

**Sources consulted (knowledge base first, per policy).** Obsidian MCP `obsidian_search_notes` (the Cognee MCP
`cognee_recall` endpoint returned `409 Conflict` for this session, so the lookup is Obsidian-only — a degraded
lookup, recorded as such): `10-projects/turok/findings/blend-derived-fog-gate-and-trilerp-collapse.md` (a selector
that reads an unbound resource collapses to a flat colour — the same failure class as the `d == 7` misread) and
`30-architecture/patterns/a-selector-mapped-to-an-unbound-resource-is-a-flat-colour.md` (the pattern note — it
lives under `30-architecture/patterns/`, not in the turok findings folder). Perfect Dark reference
(`../perfect-dark-native`, read-only): `docs/recipes.md` rev 0.5 (combine/recipe table conventions; D64/D65 blend
vs D67/D68 `n64_wrap` at :94-105, :136-144, :194-198), `docs/lift/turok-hal.md:94,107-110` (P7: the TEV constant
budget — a two-cycle F3DEX2 combiner row does not lower 1:1 onto C3D stages, which is why the TEX1/LOD rows are a
3DS design question and not a transcription), `tools/recipes/ccref.c` (the mux-symbol reference generator whose
role `tools/gen_cc_selectors.py` now fills for Turok 2). Adopted: the "generate, never hand-edit, and re-prove from
the binary" pattern. Not adopted: PD's own selector numbering, which is PD's game-specific table.

**Evidence (host, Xvfb `:601`, `T2_NO_SWAP=1`, manifest recipe).** Build `ninja -C /tmp/t2build -j8 turok2
t2_vp_harness`: 0 errors, no new warnings. `python3 tools/gen_cc_selectors.py --check` → `CHECK OK ... (42 rows)`;
`--rom baserom.us.z64` → `ROM re-proof OK ... all 42 effective raw pairs and the case-30 double emit match the
pinned table`. Selector table vs the pre-change file: **exactly one row differs** (row 30). Selftests
`TUROK_SELFTEST=recipes` → `[ccselftest] 990 checks, 0 failure(s) -> PASS`. Both drift guards were
negatively tested: moving the generator's pinned `(26, TEXEL1)` slot from `c` to `b` makes `check_invariants()` fail,
injecting `TEXEL1` into row 0's rgb `b` slot (a position the old a/c-only predicate never looked at) is invisible to
the old predicate and caught by the new one, and mutating the C selftest's `kCcTex1RgbSlots` pin the same way gives
`[ccselftest] FAIL: id 26 slot 2 reads TEXEL1 in rgb but is not a pinned occurrence -> 990 checks, 1 failure(s)`
(both mutants reverted; the shipped pins are the ROM-derived ones). Goldens frame 13201, all byte-identical
to the recorded baselines: default / `T2_NOSHADOW` / `T2_NOMESHCACHE` `4525fa3e96335656`, `T2_NOSKIN`
`bbce72e6cab8bfd2`, `T2_NOLITVERT` `a93bb58560c73b15`, `T2_SKIN_MESH=1` `708eec033515d3d1`; attract frame 1201
default `1e6cd146bd3ace83` (unchanged). The census run itself is pixel-neutral: `T2_CCMENSUS=1` at 13201 →
`4525fa3e96335656`, at 1201 → `1e6cd146bd3ace83`. Captures and logs: `/tmp/phase5_impl/`; the
verifier-condition fixes and their re-runs are in `/tmp/phase5_impl2/`.

**rev2 (verifier APPROVED-WITH-CONDITIONS fixes, same day, `/tmp/phase5_impl2/`).** Five corrections, no behaviour
change and no new toggles:

1. **Historical claim corrected.** The shipped table had **one** defect (row 30): diffing
   `git show HEAD:port/src/t2_cc_selectors.c` against the generated file shows exactly one differing row (row 30,
   slots 3 and 11, `3 → 5`). The delay-slot decoding and the `d == 7 → 31` normalization are requirements on the
   **generator/decoder**, not shipped defects — the pre-change table already stored 31 in all 18 `d` slots (the union
   of `d_rgb0 == 31`: 13, 14, 15, 16, 17, 19, 20, 21, 23, 27, 33, 34, 36, 37, 40; and `d_rgb1 == 31`: 3, 4, 12, 33,
   40) and already carried the correct second words, so a delay-slot-blind or truncation-blind decoder would have
   REGRESSED the table. STATUS.md and this section no longer claim three shipped-table defects.
2. **libultra equivalences corrected** (the id-35 comment in `turok_gfx.h` and item 2 above), re-read against
   `../turok/lib/ultralib/include/PR/gbi.h:481-485`: `G_CC_MODULATERGB == G_CC_MODULATEI ==
   TEXEL0,0,SHADE,0, 0,0,0,SHADE` and `G_CC_MODULATERGBA == G_CC_MODULATEIA == TEXEL0,0,SHADE,0, TEXEL0,0,SHADE,0`.
   The earlier text asserted `G_CC_MODULATERGBA == G_CC_MODULATEI`, which is wrong — the A-suffixed pair's alpha row
   is `TEXEL0,0,SHADE,0`. The valid point stands: ROM case 35 is **neither** pair (rgb is the two-tile LOD blend,
   alpha `d` is PRIMITIVE, so A = prim.a).
3. **Census semantics re-worded, counters untouched.** `set` counts every write of an id into `R.combine_id`,
   repeated same-id `T2R_SetupMaterial` writes included; the `gCurrentCombineMode` early-out lives in matched-C
   `Render_SetCombineMode` (`src/us/code/Render/Render.c:13-18`) and gates only the callers that go through it. Fixed
   in the census block comment, the `t2_cc_census_dump` header line, `docs/migration-switches.md` and this section.
   The census numbers are byte-identical before/after (`/tmp/phase5_impl2/census_diff.txt` shows only the header
   sentence; all 42 `id=` lines and the `16/42 ids emitted, 134621 writes total, 0 out-of-range` line diff clean).
4. **TEXEL1 / LOD_FRACTION predicates widened** in both `T2R_CcSelectorsSelftest` and
   `tools/gen_cc_selectors.py`: they scan all 16 selector positions (rgb a,b,c,d of both cycles for TEXEL1 and
   LOD_FRACTION, alpha A,B,C,D of both cycles for TEXEL1) and pin the exact `(row, slot)` occurrences, not just row
   membership. The row sets are unchanged (rgb 5/12/26/35, alpha 5/12/27/36/37, LOD 5/12/35); the recipes count rose
   **974 → 990** and every doc count now reads 990. Negative tests: moving the generator pin `(26,2) → (26,1)` fails
   `check_invariants()`; injecting `TEXEL1` into row 0's rgb `b` slot is invisible to the old a/c-only predicate and
   caught by the new one; mutating the C pin the same way yields `[ccselftest] FAIL: id 26 slot 2 reads TEXEL1 in rgb
   but is not a pinned occurrence` (both mutants reverted; `--check` and the selftest are clean afterwards).
5. **Stale references fixed.** `t2native_render.c:998-1003` → the kind-4/5 switch is at `:1088-1094`
   (`T2R_SetCombineModeId(0x23)` at `:1091`); shadow `:2550` → `:2642` (`T2R_DrawShadowQuad` at `:2637`); decal
   `:2982` → `:3074` (`T2R_DecalBegin` at `:3069`). The +5 shift is this rev's own census-comment block, so the
   numbers were re-measured after the last source edit instead of copied. The vault pattern note is
   `30-architecture/patterns/a-selector-mapped-to-an-unbound-resource-is-a-flat-colour.md` (re-confirmed with
   `obsidian_search_notes`; Cognee `cognee_recall` still answers `409 Conflict` in this session, so the lookup stays
   Obsidian-only).

rev2 re-run: build `ninja -C /tmp/t2build -j8 turok2 t2_vp_harness` 0 errors, warning parity (`t2native_render.c` 3,
`tgfx_common.c` 26); `--check` and `--rom baserom.us.z64` OK; the full selftest word list
`clip,frame,owner,rendermodes,dcr,tex,vp,decoder,skinmesh,lit,recipes` PASSes with `[ccselftest] 990 checks, 0
failure(s)`; `t2_vp_harness` horiz/vert/ndc/degen/zerovp/cull rc=0 and `ctrldegen` rc=0 armed with
`TUROK_NATIVE_VPSCGLOBAL=1` (unarmed it exits rc=2 with its own precondition message — documented, not a regression);
frame 13201 goldens byte-identical: default / `T2_NOSHADOW` / `T2_NOMESHCACHE` `4525fa3e96335656`, `T2_NOSKIN`
`bbce72e6cab8bfd2`, `T2_NOLITVERT` `a93bb58560c73b15`, `T2_SKIN_MESH=1` `708eec033515d3d1`, `T2_CCMENSUS=1` = the
default hash, attract 1201 `1e6cd146bd3ace83`. rev2 touched only `port/include/turok_gfx.h`,
`port/game/t2native_render.c`, `tools/gen_cc_selectors.py`, `docs/decisions.md`, `docs/STATUS.md` and
`docs/migration-switches.md`; `port/src/t2_cc_selectors.c`, `port/include/t2native.h`, `port/include/turok_env.h` and
`port/native/t2native_app.c` are untouched by rev2 and `--check` still passes against the generated file.

**NOT_TESTED / NOT_RUN.** (a) TEX1 / `LOD_FRACTION` second-tile lowering and the LOD level: no ROM asset and no code
path reaches it (census ids 35/36/37 = 0), so it is unexercised by construction — see the deferral above. (b) Ids 30,
31, 38, 39 are unreachable from any current emitter, so their rows are ROM-verified but never runtime-exercised; the
row-30 fix is proven by the ROM re-proof and the selftest, not by a pixel delta. (c) The census `setup` attribution
counts a successful `T2R_SetupMaterial`, so an id written by a material path that later returns 0 is attributed to
`set` only — intended, but it means `set != setup` does not imply a bug. Likewise `set > setup` is normal: `set`
counts repeated writes of the same id, so a material that keeps its combine id re-counts it on every setup. (d) **`make verify` (matched-C ROM SHA1)
NOT_RUN**: this change touches only `port/` native-renderer files plus a new `tools/` script — no matched-C source —
so the ROM is unaffected; it was not re-linked or re-hashed. (e) ASAN not re-run for this change. (f) The census and
selftest are host-side instruments; the C3D backend (todo-22/23) consumes the table but was not built here.

**Temporary toggles left behind:** none. `T2_CCMENSUS` is a permanent registered diagnostic (see
`docs/migration-switches.md`, owner todo-21, removable with the todo-23 C3D combine lowering once its recipe table is
accepted), not a throwaway.

**Files.** `tools/gen_cc_selectors.py` (new), `port/src/t2_cc_selectors.c` (generated),
`port/include/turok_gfx.h`, `port/game/t2native_render.c`, `port/include/t2native.h`,
`port/include/turok_env.h`, `port/native/t2native_app.c`, `docs/migration-switches.md`, `docs/STATUS.md`,
`docs/decisions.md`.

---

## todo-22 — HAL Phase 6: import the C3D/PICA backend and the 3DS shaders into CMake (compile-and-archive only)

**Decision.** Item 22 is a **build/import integration** item and nothing more. It vendors citro3d,
imports the reference C3D/PICA backend, adds a CMake 3DS target, and proves the whole TU set
**compiles** for ARM with devkitARM gcc/g++ 15.2.0. It makes **no parity change**, does not touch the
PC/GL path, and claims **no link, no `.elf`, no `.3dsx`, no boot, no emulator run, no pixel capture**.
The link is todo-25's deliverable (it needs `sys_3ds.c`, the `--wrap` heap-lock triple,
`__system_allocateHeaps`, pthreads and `3dsx.specs`); that is stated as a contract, not a gap.
Baseline authority for parity remains the T2 GBI Fast3D LUS path.

**Imported provenance (exact).** `../turok` HEAD **`2588b7f7bcc8d361414b0a71aa8aee0c1dd35f67`**
(`docs+tools: operate the Old 3DS appliance autonomously…`, 2026-12-17). Vendored
`lib/citro3d` = `devkitPro/citro3d` **v1.7.1 / `9f21cf7`** incl. the gdx-3ds c5submit diet, **zlib**
(fincs 2014-2018), `LICENSE` + `PROVENANCE.md` kept verbatim; devkitPro's packaged `libcitro3d.a` is
deliberately NOT used (the submission diet lives inside the library). `port/fast3d/LICENSE.txt`
= **MIT**, "Copyright (c) 2020 Emill, MaikelChan", kept as a separate notice.
Licence reconciliation: T2 root `LICENSE` is **CC0**, T1 root is **MIT** (same owner), and PD
`docs/lift/turok-hal.md` §0 rules the Turok HAL the owner's own work / MIT — so the tree carries
CC0 (root) + MIT (fast3d backend, T1) + zlib (citro3d) as three distinct notices, none merged.
Two reference commits whose **semantics** are adopted are explicitly **not ancestors** of `2588b7f7`
(verified with `git merge-base --is-ancestor`, both print `NOT ancestor`): `a151accc` (3DS letterbox
band viewport) and `35f5f72a` (2-D rects take the full target). This is a deliberate adoption, not
something the import already carried.

**The two direction decisions T23 must not re-derive.**

1. **CLIP-ALL on the C3D queue is a degenerate rect, never `NULL`.** On this transport
   `sc == NULL` sets `scissorOn = false` (`port/fast3d/gfx_citro3d.cpp:540-542`), which replays as
   `C3D_SetScissor(GPU_SCISSOR_DISABLE, …)` (`:450-451`) — i.e. **nothing is clipped**. T2's contract
   for a `w<=0 || h<=0` scissor is the opposite (`turok_gfx.h:933-937`): CLIP-ALL, realized on the GL
   arm as an **enabled empty box** (`gl/07_draw_mesh.inc:375-381`, `gl/08_draw_dyn.inc:274-280`).
   So `evp`/`esc` are passed to the queue as **rects in every case**, `NULL` is banned, and a
   degenerate `esc` falls out of `applyViewport` as
   `C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 400, 0, 400)` — an empty box, the PICA analogue of
   `glScissor(0,0,0,0)`: geometry is still submitted and graded in the command stream (PD P13),
   nothing rasterizes. `NOT_TESTED`: that PICA treats an empty box as clip-all (no device here);
   the documented fallback is to drop the draw at queue time instead, a one-line change.
2. **Full-target is spelled `{0,0,0,0}` for a VIEWPORT and must NOT be for a SCISSOR.**
   `applyViewport:422-423` turns a zero viewport into `C3D_SetViewport(0,0,240,400)` (size-agnostic,
   `a151accc`'s idiom), but a zero scissor is CLIP-ALL. A full-target scissor is the explicit
   **`{0,0,400,240}`**. The one band pair used everywhere in the backend is therefore
   `evp = {0,0,0,0}` / `esc = {0,0,400,240}`, passed explicitly per draw — the executor must not
   write the build-time `s_vp`/`s_sc` store (`turok_gfx.h:936-937`), which is why the band staging's
   `s_vp = {0,0,TGFX_SCREEN_WD,TGFX_SCREEN_HT}` write is deleted (that 320×240-in-400×240-units write
   is the letterbox bug: vault
   `10-projects/turok/findings/3ds-cinematic-letterbox-band-clear-filled-320-of-400-columns.md`,
   generalized by `2d-rects-take-the-full-target-not-the-camera-viewport.md`).
   `TGFX_SCREEN_WD/HT` is the 2-D **ortho** extent and a band-clamp space, never a clip rect.

**Rect-capable PICA depth clear.** `clear_framebuffer(bool,bool)` is the 7th member of
`struct GfxRenderingAPI` (`gfx_rendering_api.h:19`) and is called **through the pointer** from
`tgfx_frame.c:87`, so its signature is frozen — re-signing it would compile and then be an ABI bug.
The rect therefore arrives through a new sibling `gfx_citro3d_native_depth_clear_rect(int,int,int,int)`,
which **owns** the record body (the `vboReserve` + ±1.5 clip-space quad +
`DrawCmd{clearDepth, vboOffset, vertCount=6}`); the vtable slot keeps only its guard and delegates
with the `{0,0,0,0}` full-target sentinel, and `gfx_citro3d_native_depth_clear(void)` delegates to
the same sibling, so exactly **one** copy of the quad record exists and the Fast3D and HAL arms cannot
drift. `DrawCmd` is `_Static_assert`-pinned at 32 bytes with 2 bytes of tail padding, so the rect
reuses the existing `vpX..scH` fields (documented as exactly this space) and the assert stays.
The raw game rect (game px, **inclusive** corners) converts as
`turok_gfx_scissor_rect(x0, y0, x1+1, y1+1, out)` — the `+1` is mandatory because the helper computes
`w = lrx-ulx` while the record rect is inclusive; the full-target case is decided by the shared
`tgfx_depth_clear_full_target` predicate (the same one `TUROK_SELFTEST=dcr` pins) and emits no
scissor, which reproduces the previous hard-coded `C3D_SetViewport(0,0,TOP_W,TOP_H)` +
`GPU_SCISSOR_DISABLE` byte-for-byte. The replay branch now routes through `applyViewport(cmd)` and
sets `vpCmd = cmd` so the next draw's dedup compares against the clear's real clip rect; the
depth-block-only invalidation trio (`tgfx_mat_invalidate_depth/alpha/cull`, `:636-638`) is kept —
that is the gray-world fix. A scissored `C3D_FrameBufClear` is **not** an option: it is a
`GX_MemoryFill` over the framebuffer backing memory and ignores `C3D_SetScissor` (measured — vault
`10-projects/turok/findings/p5-the-c3d-depth-reset-has-its-executor-and-the-band-clear-cannot-be-a-scissored-clear.md`).
T1's `afterClear` near-band depth remap is imported **verbatim** (shipped behaviour) together with the
contradiction it papers over (`clear_framebuffer`'s "the clear's DepthMap forces window depth = far"
vs `:694-696`'s "this is a workaround for the clear quad's depth not being far"); resolving it is a
todo-25 device measurement.

**Enum-size split, with a measured falsifier.** Game C TUs need `-fno-short-enums` (devkitARM
defaults to packed enums, which breaks the game's `-1` enum sentinels); C++ and citro3d must NOT get
it. Implemented as `$<$<COMPILE_LANGUAGE:C>:-fno-short-enums>` plus a per-source `-fshort-enums`
override on `c3d_ctx_3ds.c` (the one game-side TU that reads citro3d's private context, whose layout
depends on the library's enum size). The falsifier is
`_Static_assert(sizeof(C3D_Context) == 0x2d0)` inside that TU — the `c3d_ctx.h` asserts on
`C3D_Tex`/`C3D_TexEnv` pass under **both** flags and catch nothing (720 vs 736). Measured after this
change: the linker's "uses 32-bit enums" warning appears for exactly the game C objects and **not**
for `gfx_citro3d.cpp.obj` or `c3d_ctx_3ds.c.obj`.

**Shader wiring (a reproduced failure, not an argument).** Both generated `*_shbin.h` are real
`OUTPUT`s of the custom command and both generated `.o` are real `target_sources`; `OBJECT_DEPENDS`
is kept **in addition** but is never the only mechanism — `OBJECT_DEPENDS` states a requirement, not
a producer, so a cold ninja hard-errors on the missing header and, when the file happens to exist,
silently stops rebuilding the consumer when the shader changes. `VERBATIM` on the `sh -c`
picasso|bin2s|gcc pipeline is required (without it CMake/Ninja escape the pipeline so `/bin/sh`
receives it split). Generated headers land in `${CMAKE_BINARY_DIR}/gen/shaders`, which is **first** in
the include order so the generated copy wins over the committed one and nothing is written into the
source tree. `bin2s`'s `end of file in comment; newline inserted` is benign. Every path is absolute
via `T2_PORT_DIR` because the configure is `cmake -S port`, so a relative `port/src/…` would mean
`port/port/src/…` and apply to nothing.
**The clean-build warning census, measured (review condition 4).** Before this item's flag split a
clean cross build of `t2_citro3d` + `t2_c3d_shaders` + `t2_native3ds` emitted **8** warning lines:
**2** benign `bin2s` `{standard input}: Warning: end of file in comment; newline inserted` (one per
shader, from the assembler, exit 0) and **6** `cc1plus: warning: command-line option '-Wno-…' is valid
for C/ObjC but not for C++` — one per C-only option in the reference WARN line, all from the target's
single C++ TU (`gfx_citro3d.cpp.obj`): `-Wno-implicit-int`, `-Wno-implicit-function-declaration`,
`-Wno-int-conversion`, `-Wno-incompatible-pointer-types`, `-Wno-return-mismatch`,
`-Wno-declaration-missing-parameter-type`. `-Wno-builtin-declaration-mismatch` is **not** one of them
(cc1plus accepts it) and `-w` is language-neutral, so those two stay common and the six moved behind
`$<$<COMPILE_LANGUAGE:C>:…>` (`T2_3DS_WARN` / `T2_3DS_WARN_C` in `c3d.cmake`). After the split the same
clean build emits **2** warning lines — the two benign `bin2s` ones — and nothing else; `build.ninja`
confirms the six flags are still on all **12** C TUs and absent from the CXX rule, and the
per-source `-fshort-enums` override on `c3d_ctx_3ds.c` still lands last. **Those two classes are the
whole census** — an earlier note in this item's own reporting claimed a warning class that does not
exist in this build, and it is corrected here rather than left standing: `grep -ci warning` over the
clean build log returns 2, both from `bin2s`.

**Path rule.** `T2_DEVKITPRO` / `T2_LIBCTRU` / `T2_PORTLIBS` / `T2_DEVKITARM_BIN` / `T2_TOOLS_BIN`
have exactly one owner: the committed toolchain file, whose `if(NOT DEFINED ENV{DEVKITPRO})` fallback
is the only permitted devkitPro base-dir default. `c3d.cmake` contains **no** literal `/opt/devkitpro`
(measured 0 hits). A relative `CMAKE_TOOLCHAIN_FILE` resolves against the **binary** dir, so every
documented command uses an absolute path.

**Link ledger.** `port/src/t2_plat3ds_stub.c` (new) holds **31** inert definitions for symbols whose
real owners are the platform runtime: 10 `g_cfg_*`, 9 `g_heap*`, 10 platform symbols
(`plat3dsBootLog`, `plat3dsHeapProbe`, `plat3dsHeapLargestFree`, `g_turok_phase`,
`g_turok_quit_requested`, `input3dsScan`, `g_padbind_capture_action`, `audioClose`,
`audioThreadStop`, `turokGfxRenderFrame`) and `gScreenWidth`/`gScreenHeight`. Two rows are
deliberately **not** zero: `g_padbind_capture_action = -1` (0 is a real button id) and
`gScreenWidth/gScreenHeight = 480/360` — a zero would silently flip
`tgfx_depth_clear_full_target` to its 319/239 test and `tgfx_adjust_rect` to its 320/240 fallback.
`g_cfg_capture_frame`, `g_cfg_gpuprobe` and `g_cfg_linstress` are **not** stubbed: measured absent
from the object set. ★ **Review condition 1 correction:** six of the ten `g_cfg_*` rows happen to match
the reference default and **four do not** — `g_cfg_c3ddiet` (T1 `config.c:101` = **7**, stub 0 = the
stock citro3d draw path), `g_cfg_stereo_z` / `g_cfg_stereo_w` (`:117` and `:119` = **-1.0f**, stub 0) and
`g_cfg_stereo_strength` (`:121` = **3.0f**, stub 0). The stereo sentinel is `>= 0.f`
(`gfx_citro3d.cpp:144-145`), so a zero **passes** it and selects a ZERO shear — it does *not* fall back
to the compiled `STEREO_SHEAR_Z`/`STEREO_SHEAR_W` (0.10f/0.006f, `:128-129`) the way the reference's
-1.0f does — and the strength gate is `> 0.f` (`:146`), so zero applies no scaling at all. These rows
are therefore **inert zero placeholders, not reference defaults**, and they stay zero on purpose: item
22 links nothing and boots nothing, and a placeholder that copied a tuning value would imply the value
was chosen here. The real defaults belong to the **todo-25 config port**, which replaces these
definitions wholesale. Undefined-symbol probe (report-only scratch link, `--warn-unresolved-symbols`,
never a deliverable) went from the plan's measured **44** to **12**: 9 startup symbols supplied by
`-specs=3dsx.specs` and 3 `__real_linear*` supplied by the `--wrap` triple — i.e. all 32 source
obligations (1 item-22 `tgfx_mesh_format` + 31 stubs) are now owned.

**Boundaries handed on.** **todo-23**: TEV lowering of `TGFX_CC_T2_35..41` and `TGFX_RM_T2_27..30`
(all 42×31 plan space compiles and selftests without crash, new ids land in the UNSUP/substituted
counters), line-expansion validation, the PICA near-clip census, the `TGFX3DS_VF_MESHF` attribute
variant, and the `:4145` 2-D-fill combiner question (`TGFX_CC_T2_35` is the slot-preserving choice
T1's `MODULATERGBA` id 35 maps to; `TGFX_CC_MODULATERGB` is arguably semantically closer — neither is
TEV-lowered, so nothing is pixel-visible here). **todo-24**: heap/FCRAM sizing, owner-ledger ↔
`linearAlloc`, split-screen N-view staging, capture, and **flipping the zeroed 3DS clip branch**.
**todo-25**: platform runtime, link, `.3dsx`, Mandarine `BOOT_OK`, the `g_heap*`/config stub owners,
the `--wrap` triple and `3dsx.specs`. **todo-26**: runbook/soak scripts.

**NOT_TESTED (no claims).** No `.3dsx`, no boot, no emulator run, no pixel capture. The selftest
extensions (`subst` + the `[tgfx3ds] tev per-id:` subst/collide rows + the clip-classification
sub-case) never run — `g_cfg_debug`
is a stub and nothing boots. The scissored depth-far quad never rasterizes; the empty-scissor-box =
clip-all assumption is unverified; `TGFX3DS_VF_MESHF`'s attribute layout is unexercised; the
`a151accc`/`35f5f72a` semantics adopted here are themselves still owed Old-3DS hardware confirmation
per their own status lines. The `vp` selftest stays **host-only** (it lives inside
`#if !defined(PLATFORM_3DS)` in `tgfx_common.c`), which is why the C3D classification sub-case exists.

**§3.6 classification assertions — what the sub-case covers and what it still owes (review condition
2).** The sub-case asserts two different things and the distinction is now in the code:
*rules 1-4* check the **constants** the classification is spelled with (clip-all rect, full-target
scissor `{0,0,400,240}`, full-target viewport sentinel `{0,0,0,0}`, the band pair), and *rule 5* checks
the **selection path** — the two new pure helpers `c3d_pick_scissor` / `c3d_pick_viewport` that the
world-mesh (`tgfx_draw_mesh_mvp`), the dynamic submit (`c3d_dyn_submit`) and, through it, the 2-D band
fill (`c3d_2d_quad`) all route their `evp`/`esc` through: NULL scissor → clip-all rect (never NULL),
a degenerate rect forwarded as itself, a real rect forwarded unchanged, a NULL viewport → the zero
sentinel. The helpers are a behaviour-preserving extraction of the two expressions that were inline at
both call sites (`esc ? esc : c3d_clipall`, `evp ? evp[i] : 0`), so no draw path changed what it does.
Measured on the host with the helpers and rule 5 extracted **verbatim** out of `tgfx_c3d.c` into a
scratch harness (`/tmp/phase6_impl4/pick_host_test.c`, not part of the repo): it prints
`clip pick: checks=6 fails=0 PASS`. Three planted mutations were run through the same harness to prove
the assertions are load-bearing — inverting the scissor choice (`esc ? c3d_clipall : esc`) gives
`fails=5 FAIL`, rewriting the viewport instead of forwarding it gives `fails=1 FAIL`, and making
`c3d_pick_scissor` return NULL gives `fails=4 FAIL` with rc=1. **Review condition 1 found the
NULL-guard claim was false as written**: the band-row assertion (`sel[2] == 400 && sel[3] == 240`)
dereferenced the helper's return value unguarded, and the harness built from the pre-fix source with
the NULL-return mutation died with `SIGSEGV` (rc=139) before printing anything — exactly the failure
mode the comment said could not happen. All three `sel` dereferences in rule 5 are now guarded
(`sel != NULL && …`), each paired with an identity check that already counts the NULL as a failure, so
a guard can skip a value test without hiding a defect; the same mutation now prints
`clip pick: checks=6 fails=4 FAIL` and exits 1. Audited alongside it: rules 1-4 dereference
`c3d_clipall` / `c3d_fulltarget_sc` / `c3d_fulltarget_vp`, addresses of file-scope arrays that cannot
be NULL, so their `== NULL` checks are belt-and-braces and need no guard.
**Still OWED, not covered here:** the GPU-side half of §3.2.2/§3.6 — that `applyViewport`
(`port/fast3d/gfx_citro3d.cpp:414-454`, the T2 vendored copy) turns a degenerate rect into an EMPTY
`GPU_SCISSOR_NORMAL` box rather than
`GPU_SCISSOR_DISABLE`, and that PICA treats an empty box as clip-all. That needs a device and is a
**todo-25** deliverable (first boot with `debug 1`), exactly as §3.6's own status line says. The
per-id rows print BOTH events, and **review condition 2 fixed their UNITS**: `p.subst` and
`p.unsupported` are stage counts (`c3d_plan_build` increments them once per stage), so the per-id rows
now ACCUMULATE them (`+=`) instead of incrementing once per cycle type under `_stages` labels, and the
summary line's collide column was switched from a PLAN count (`ncoll++`) to the matching stage total —
printed as `const_collide_stages=` / `subst_stages=` so the two stage totals name their own unit
(`over_budget` and `need_literal` are PLAN counts and deliberately carry **no** `_stages` suffix —
the absence of the suffix is the unit marker, not a missing label). The two lines are therefore
reconcilable, and the identity `sum(subst_id)==subst_stages && sum(collide_id)==const_collide_stages`
is printed as `per_id_sum=ok|MISMATCH` rather than merely claimed. Proven on the host by three arms
over one stubbed `c3d_plan_build`, each arm the sweep extracted **verbatim** from a real source rather
than a hand-written model of it (same stub, so the same plan space):
* shipped code (`/tmp/phase6_impl4/tev_new_harness.c`, extracted from `port/src/tgfx_c3d.c`) prints
  `const_collide_stages=84 need_literal=0 subst_stages=162 per_id_sum=ok`;
* the **verbatim pre-fix** sweep (`/tmp/phase6_impl5/tev_prefix_verbatim_harness.c`, extracted from
  the pre-fix snapshot `/tmp/phase6_impl4/pre/tgfx_c3d.c.before`) prints
  `const_collide=56 need_literal=0 subst=162` and has **no `per_id_sum` column at all** — the
  identity print did not exist before the fix, so the old code could not print either verdict;
* the arm that actually shows the invariant can fail is therefore a **hybrid**
  (`/tmp/phase6_impl4/tev_old_harness.c`; re-labelled copy of the same mutation with an honest header:
  `/tmp/phase6_impl5/tev_hybrid_harness.c`): the NEW print and identity with ONLY the two accumulation
  statements reverted to per-cycle `++`. Through the same stub it prints
  `const_collide_stages=56 need_literal=0 subst_stages=162 per_id_sum=MISMATCH`. That is a mutation
  of the shipped code, not a reconstruction of the old code, and is named as such here; the harness'
  own header comment says "extracted VERBATIM", which is true of the extraction and not of the two
  reverted lines.
The first version counted only substitutions per id while the summary's collide column came from
`p.unsupported`, so a row could name an id that never collided and stay silent about one that did.

**Knowledge base.** Obsidian MCP was **live** and used (`obsidian_search_notes`,
`obsidian_read_note`); the notes relied on are
`10-projects/turok/findings/p5-the-c3d-depth-reset-has-its-executor-and-the-band-clear-cannot-be-a-scissored-clear.md`
(depth-clear mechanism + why a scissored clear cannot be banded),
`10-projects/turok/findings/3ds-cinematic-letterbox-band-clear-filled-320-of-400-columns.md` and
`10-projects/turok/findings/2d-rects-take-the-full-target-not-the-camera-viewport.md` (the clip-space
policy). The selftest-instrument pattern
`30-architecture/patterns/instrument-selftest-a-deployable-adversarial-arm.md` (an instrument must be
shown able to fail, on the real path) is what the mutation arms above follow.
**Line-number provenance (review condition 3, narrowed to what was audited).** The claim this section
first made — that *every* `gfx_citro3d.cpp` line number in it and in `port/src/tgfx_c3d.c` cites the
T2 vendored copy — was **false** and is withdrawn: 22 of the `gfx_citro3d.cpp:N` citations in
`port/src/tgfx_c3d.c` point past line 1424, which is where the vendored file ends, so they cannot be
vendored numbering (measured at item 22; recount command at the end of this paragraph). What is actually true:
* the four line numbers **revised during item 22** cite the vendored copy
  `port/fast3d/gfx_citro3d.cpp` (1424 lines) and were re-measured there with `grep -n`:
  `applyViewport` 414-454, its zero-viewport default 422-423, the `sc == NULL` record 540-542, the
  `GPU_SCISSOR_DISABLE` replay 450-451. The numbers the first version carried for those same four
  sites (404-444, 411-412, 530-532, 440-441) are the `../turok` reference tree's, where the function
  really does run 404-444 with its zero-viewport default at 412-413 — re-measured in both trees, so
  the two numberings can still be told apart on sight;
* every **other** `gfx_citro3d.cpp` line number in `port/src/tgfx_c3d.c` is a legacy T1-derived
  comment that item 22 did **not** audit. They are left untouched (retargeting 22 citations into a
  different file's numbering is a real change, not comment polish) and must be read as unverified
  pointers, not as vendored line numbers; re-auditing them is a separate item.
Recount command: `grep -n "gfx_citro3d\.cpp:[0-9]" port/src/tgfx_c3d.c` against
`wc -l port/fast3d/gfx_citro3d.cpp`. The vault pattern
`30-architecture/patterns/a-refuters-evidence-is-a-claim-too-recount-it-even-when-it-agrees.md`
(re-derive a reviewer's numbers before adopting them) is what prompted the recount.
**Cognee MCP returned HTTP 409** on `recall` in this session, so the graph search is missing
— a degraded lookup, not a clean "vault checked".

**Files.** new `lib/citro3d/` (+ `LICENSE`, `PROVENANCE.md`), `port/fast3d/{LICENSE.txt,gfx_3ds.c,gfx_3ds.h,gfx_citro3d.cpp,gfx_citro3d.h}`,
`port/src/{tgfx_c3d.c,c3d_ctx_3ds.c,linheap_3ds.c,t2_plat3ds_stub.c,tgfx_matreg.h}`,
`port/include/{c3d_ctx.h,tgfx_cc_mux.h}`, `port/cmake/{c3d.cmake,toolchains/devkitarm-3ds.cmake}`,
`tools/pica_cmd_diff.py`; modified `port/CMakeLists.txt`, `docs/STATUS.md`, `docs/decisions.md`.
`port/cmake/native.cmake` is **unchanged**. `AGENTS.md`'s T22 line flips only after independent
verification of this exact diff.
**Untracked runtime artifacts (review condition 5).** `turok2.cfg.json` and `logs/turok2.log` in the
repository root are **host-selftest runtime artefacts**, written by libultraship itself when the host
binary is run from the repo root (the log's own timestamps match the item-22 selftest runs; the cfg is
the CVar dump the engine writes on exit). They are build/test droppings, **never to be staged**, and
neither is in `.gitignore` today (measured: `git check-ignore` returns nothing for them) — adding them
to `.gitignore` is a separate housekeeping call, not an item-22 change, so they are left in place
untouched rather than deleted (deleting files this item did not create is out of scope). The same
applies to the pre-existing `imgui.ini` (mtime 2026-12-17) and `w0` (mtime 2026-12-15), both of which
predate item 22 and are not this item's to remove. Later selftest runs were deliberately driven from a
scratch CWD outside the repository — `hostrun/` under the round's own `/tmp/phase6_impl*/` scratch
directory (this round: `/tmp/phase6_impl5/hostrun`) — so no further repo-root artefacts appear.

## 2026-12-21: todo-23 — C3D T2 selector/render-mode classification, line expansion, F3DEX2 clip: TEV read-slot gating, mix-split PREV exclusion, render ids 27..30 wired, line viewport threaded, CPU near-plane straddle clip; compile-and-archive scope (NOT_TESTED on hardware)

**Scope.** Bounded C3D (`port/src/tgfx_c3d.c`) work per `/tmp/t2out/phase7_c3dclass/PLAN.md` §12.
Source: only `port/src/tgfx_c3d.c` changed; `git diff --numstat` reports **+721/−40** as of this round (it was +715/−38 at the end of round 4, +665/−38 at the end of round 3, and an earlier draft wrongly recorded +455/−28 — the figure moves with every round because the explanatory comments are part of the diff, so read it from the command, not from this sentence; round 5 is comment-only, no behavior change). Plus `docs/STATUS.md` and this file. This is the same
compile-and-archive scope as todo-22: the C3D backend is **3DS-only** and is **not** in the host
`/tmp/t2build` target, so every C3D claim here is proven by cross-compile + host-side Python models,
**not** by pixels. No hardware / Citra capture was available → C3D selftests are `NOT_TESTED`.

**Plan space corrected to 42×32 = 1344 plans (2688 cycle-type), not 42×31/1302.** `TGFX_RM_COUNT == 32`
(`port/include/turok_gfx.h`); game render ids 0..30 map 1:1 to enum 0..26 then 27..30→enum 28..31.
The earlier 31-id figure (todo-11's AA/RA axis count) is the *render-mode axis*, not the plan space.

**F1 — TEV read-slot gating (`c3d_plan_stage`).** A combine stage reads only `nread` operands
(`GPU_REPLACE`→1, `GPU_MODULATE`→2, else 3); the loop now runs `for (i=0;i<nread;i++)` and the unread
slots are filled `GPU_PRIMARY_COLOR` so they are never counted as constants — the same unread-slot
fill the reference PD `buildStage` does (`../perfect_dark/port/fast3d/gfx_citro3d.cpp:1677-1711`,
unread `C3D_TexEnvSrc` slots set to `GPU_PRIMARY_COLOR`). **F1 alone** drops the
C-stage const-collide from 32 to **0** (every one of the 32 was an unread-slot fold) and need_literal
46→10; splits are still 19 at this point. The `const_collide_stages=1` that `plan_sim.py`/`summary.py`
print is the FINAL number after F2 (below), not F1 alone.

**F2 — mix-split excludes the previous buffer (`c3d_plan_build`).** Split guard gained
`&& ccls != C3D_S_PREV`: a stage whose only constant is the previous buffer is not a mix needing a
split. Splits 19→**18**, and the const-collide goes **0→1** (F1 left it at 0; excluding the PREV split
leaves cc=35 cyc1's real INTERPOLATE PRIM/ENV collision un-split, so it counts). Reconciliation in
`plan_sim2.py`: raw read-slot collide 19, cleared by 19 splits pre-F2 (=0) or 18 splits post-F2 (=1).
The deferred 5-stage case is `NOT_TESTED` (no hardware to confirm the PICA accepts it).

**F3 — render ids 27..30 wired (`c3d_mat_apply` render switch).** Previously `default:` (unclassified).
T2_27/T2_29/T2_30 → XLU arm (blend=1, depth_write=0); T2_28 → TEX_EDGE_NODEPTH arm (blend=1, dw=0,
at_en=1), matching GL `port/src/gl/05_material.inc` on the (blend,dw,at_en)=**(1,0,1) tuple only**. The
cutout rule still differs: C3D uses `at_ref=0xC0` with no surviving-alpha force, GL forces alpha>0.19→1
else discards — so T2_28 is a **tuple match, not a pixel-identical cutout**; the delta is device-verify /
`NOT_TESTED`. `rendermode_cmp.py`: **0 divergent of 32** (was 4).
id 27 (`TEX_EDGE_OPAQUE_NODEPTH`) stays the pinned S11 0x30 decision from todo-11
(`docs/decisions.md:204-211`) — **not reopened**.

**F4 — line-expansion viewport (`c3d_expand_lines`).** Now takes `const int evp[4]` and uses
`c3d_pick_viewport(evp, vp4)` (400×240 device fallback) instead of a hardcoded viewport, caller passes
the real `evp`. Divergence: C3D applies aspect+pillarbox (`c3d_aspect_adjust_x` + `c3d_ws_pillarbox`);
GL `port/src/gl/08_draw_dyn.inc:125-126` (`ax /= aw; … bx /= bw;`, nothing before them) divides
immediately and does **not**. (An earlier draft cited
`../perfect-dark-native/port/fast3d/gfx_pc.cpp:1724-1728` for the C3D side; the **RETRACTION STANDS**, but
the correction that retracted it gave a wrong reason and is itself corrected here.
`../perfect-dark-native/port/fast3d/gfx_pc.cpp` does **not** exist — that half holds — but
`../perfect_dark/port/fast3d/gfx_pc.cpp` **does** (1,671,872 B / 26,606 lines), and the review copy at
`../perfect-dark-native/run-data/reviews/p1-b04/gfx_pc.cpp` is **byte-identical** to it (md5
`c6a1baf5a36e671779645bd91e76a8ce`), so "the only local `gfx_pc.cpp` is a review snapshot" was false. The
retraction never depended on the path: in the real PD file `:1724-1728` is texture-upload code (tile
width/height/`line_size_bytes`); the file contains **no** `LINE3D` / `gfx_sp_line3d` line rasteriser at
all (0 matches for `LINE3D`); and its aspect step is `gfx_adjust_x_for_aspect_ratio` at `:19479`, applied
in the vertex transform at `:19919` — not a line-path pillarbox. So the cited lines carry **no**
line/aspect implementation in any local tree. The divergence is recorded from the two arms' own code, not
that citation, and **which arm matches the reference on this axis is NOT claimed**.)
`line_agree.py` was rewritten to be honest about what it can show. It now really mirrors
`c3d_aspect_adjust_x` / `c3d_ws_pillarbox`, but their input is live drawstate and the host has none, so
it runs them at the **identity** drawstate (`st_ao=0, st_asc=1, st_arat=1, st_afb=0`,
`g_cfg_widescreen=0`), under which both helpers are the identity and the C3D x-path collapses to GL's.
Its PASS (gl/c3d 18 verts bit-identical) is therefore a **shared-arithmetic check of the expansion**,
NOT cross-arm parity, and it does **not** measure the 2-D divergence — the script says so on its own
output and guards that its assumed drawstate really is identity. Path is **dead in both arms** today
(no live `G_LINE3D` emitter in this tree — note `G_LINE3D` **is** DEFINED: opcode `0x08` in the
L3DEX/F3DEX2 GBI table and `G_IMMFIRST-10` in the F3DEX table, with `gsSPLine3D` display-list macros
(`libultraship/include/libultraship/libultra/gbi.h:80,107,2036-2059`; `F3DEX2_G_LINE3D` at
`include/fast/f3dex2.h:30`) — it just has **no interpreter handler**, so there is no local rasteriser to
re-derive from: `docs/port/LIBULTRASHIP.md:222`, `docs/port/GBI.md:140`). The line-width formula is
**unverified** (no local rasteriser implementation to diff).

**F5 — CPU near-plane straddle clip (IMPLEMENTED, compile-only).** Per PLAN §8 F5(a), not the census
park. Both native transports now CUT straddling triangles on the shared guard-band plane
`D = z + w*(1+TGFX_NEAR_GB) >= 0` and re-submit the survivors in OBJECT space: `c3d_clip_mesh_object`
(s16 mesh path, `tgfx_draw_mesh_mvp`) and `c3d_clip_dyn_object` (float dyn path, the world TRIS branch).
All-BEHIND triangles drop; a straddle fans to 3 or 4 verts via `tgfx_clip_fan_indices`. The census print
now reads `[tgfx3ds] near: strad=%d behind=%d btri=%d (draws; btri=tris dropped in clipped draws)` —
`strad`/`behind` count **draws** and are **disjoint**, `btri` counts the wholly-behind **triangles** dropped
inside a clipped draw (the clipper already computed that number and the code was throwing it away).
**Counter units, fixed in this round:** the mesh path used to increment `s_near_strad` *before* the cut and
then *also* increment `s_near_skip` when nothing survived (`nc < 3`), so one straddling draw that lost every
triangle was counted in **both** draw columns and `strad + behind` could exceed the number of
near-classified draws. `s_near_strad` is now credited only when `nc >= 3`, matching the dyn transport's
order, and `s_near_btri` is credited *before* the survival test so no dropped triangle is lost by the
reclassification. After the fix a straddling draw is counted in `strad` if its cut survives and in `behind`
if it does not — never both — while `btri` still counts every wholly-behind triangle the cut dropped.
**Guard-band direction, stated exactly (two earlier drafts of the code comment were wrong: one said the cut
landed "strictly inside" the volume, the next called the outside side "behind / farther from the eye"):** on
the cut plane `D = 0`, so `z/w = -(1+GB)` and therefore `z + w = -GB*w < 0` for `w > 0`. `z/w` is *more*
negative than the near boundary's `-1`, and since `w = -z_view` grows with distance from the eye, that is
the side **closer to the eye**: the cut plane is **outside** the hardware near boundary (`z + w = 0`) on the
**camera / near side** of it, displaced off the boundary by `GB*w` of clip `z + w`. Measured on T2's own
projection (near 16, far 1024, `a=(n+f)/(n-f)`, `b=2nf/(n-f)`, `w=-z_view`): `D = 0` solves to an eye
distance of **15.9992132 < 16**, i.e. **0.0007868 in front of** the near plane, not behind it — the
world-unit displacement is `GB*w/(1-a) = 1.6e-3/2.03175`, not `GB*w` itself. `D` evaluated **at** the
hardware near plane is `+1.598e-3 > 0`, so the near plane itself is kept by the predicate (the host
`cliptest` case 8 prints the same `D=0.0015983582`). Host check `/tmp/phase7_impl4/guardband_dist.c`:
12 checks, 0 failures, across three projections. A cut vertex is **not** "strictly inside" the clip volume;
it is outside it, on the eye side, and the PICA clipper removes the guard-band sliver. That is the safe
direction and it is the vault note's rule applied correctly: the cut vertex sits off the boundary on
the side the hardware **decides to drop**, so a downstream reduced-precision rounding flip can only remove
a sliver the CPU already meant to discard, never a triangle the cut meant to keep. **The predicate code
itself (`D = z + w*(1+TGFX_NEAR_GB) >= 0` → `tgfx_clip_near_tri`) is correct and unchanged** — only the
comment's direction wording was wrong. The same ambiguous "BEHIND near" phrasing also survives at
`port/src/tgfx_common.c:85` and `port/include/turok_gfx.h:818-819`, both **outside this item's file set**
and left for a follow-up.
**Why object space, not GL's clip-space submission:** the S-H cut vertex is a convex combination
`lerp(a,b,t)` and the model transform is affine, so `mvp(lerp(objA,objB,t)) == lerp(mvp(objA),mvp(objB),t)`
— lerping the OBJECT endpoints with the same `t` reproduces the clip-space cut vertex exactly **in exact
float arithmetic** (proven by the host model `clip_model.py`, affine + perspective mp). GL's clip-space submission (identity MVP +
CPU uv/colour) needs a float-x4 attribute + a `pre_xform` shader bool (a `TGFX3DS_VF_MESHF`-class
variant) in `gfx_citro3d.cpp` + `tgfx_native.v.pica` + `turok_gfx.h` — **outside this item's file set**
and unnecessary here, so it is deliberately NOT taken (the exact blocker if a future item wants
byte-identical clip-space submission). Vault `30-architecture/patterns/near-plane-clamp-in-object-space-
is-projective-not-positional` confirms the object-space clip-space edit is a projective move; a straddle
cut is the bounded convex-combination case (no renormalisation).

**THE LIMITATION, stated exactly — the s16 mesh cut is an APPROXIMATION, not bit-identical to GL.** The
float identity above is exact, but the s16 transport cannot carry the result: `c3d_cut_lerp_n64`
**requantizes** the cut vertex's `x/y/z/s/t` back to int16 (round half away from zero), so the submitted
position differs from GL's float clip-space cut vertex by up to **0.5 object unit per axis** in x/y/z and
0.5 of a 10.5 unit (= 1/64 texel) in s/t. The error is zero at the edge endpoints (`t<=0`/`t>=1` copy the
source bytes) and, being a convex combination of two in-range int16 values, cannot overflow the slot (the
float→int16 overflow class of vault `30-architecture/patterns/x87-float-to-int16-saturates-where-mips-and-arm-wrap`
does not arise). The **float dyn path has no requantization** and is float-equal to GL's cut vertex. So:
dyn = float-equal, **mesh = int16-quantized approximation**. This is MEASURED, not asserted: both the host
model and the C selftest put the plane off the int16 grid and bound every submitted vertex's plane residual
by `0.5*(|dD/dx|+|dD/dy|+|dD/dz|)`, printing the worst value (`clip_model.py`: mesh −0.369900 vs tol 0.5,
dyn 2.2e-16; the C gate prints the same pair). The **pixel** effect of that residual is `NOT_TESTED`.
**Signed-normal caveat (a known defect, recorded not hidden):** `cn` is a UNION (`uint8_t rgba[4]` OR
`int8_t nrm[3]`, `port/include/turok_gfx.h:40-42`) and `c3d_cut_lerp_n64` lerps it through the **unsigned**
view. For an unlit mesh (cn = colour) that is the intended byte lerp. For a LIT mesh (cn = signed normal)
it walks the biased byte across the sign bit (−64 = 0xC0 lerped toward +64 = 0x40 passes through 0x80 =
−128, not through 0) and interpolates the biased value even within one sign. Bounded to cut vertices of a
straddling LIT mesh; fixing it means lerping `cn.nrm[0..2]` as int8, a device-visible behaviour change
outside this item's preserve-behaviour scope, so it is left and recorded `NOT_TESTED` / open. A LIT mesh
still keeps `cn` as a normal (no GL colour-as-normal reinterpretation).

compile-only / NOT_TESTED: no device, no link; proven by `clip_model.py` (22 checks) and the boot selftest
`c3d_nearclip_object_selftest`, whose arithmetic additionally runs on the host via a generated harness
(`/tmp/phase7_impl3/mk_near_harness.py` extracts the shipped helpers verbatim) — see Evidence.

**F6 — `fmt != 0` refusal guard.** Comment expanded to name the missing APIs (`tgfx_mesh_create_f`,
float update near AABB, `TGFX3DS_VF_MESHF` at `port/include/turok_gfx.h:684`) deferred to **todo-24**.
**Three** selftests added to `c3d_mat_selftest`: `c3d_splitprev_selftest()` (F2),
`c3d_fmtrefusal_selftest()` (F6) and `c3d_nearclip_object_selftest()` (F5) — compile-only in the target.

**item-22 2-D-fill question RESOLVED.** `c3d_2d_quad`'s only caller `tgfx_2d_fill` passes `TGFX_NULL`
unconditionally, so the live 2-D fill is always `TGFX_CC_PRIMITIVE`; the textured `TGFX_CC_T2_35` arm is
**dead**. The gate is self-verifying rather than a line number that rots, and it is stated as what it
actually prints (an earlier draft said the grep returns "one line" — it does not):
`grep -n 'c3d_2d_quad(' port/src/tgfx_c3d.c` matches the static definition, every mention inside the
`c3d_2d_quad` comment block, and exactly **one call site** — the `c3d_2d_quad(TGFX_NULL, x, y, w, h, ...)`
in `tgfx_2d_fill`. The gate is **one call site, not one grep line**; the call is the only match that is
neither a definition nor a `*` comment line, so the robust form is
`grep -n 'c3d_2d_quad(' port/src/tgfx_c3d.c | grep -v '^[0-9]*: *\*' | grep -v 'static void'`, which
leaves exactly 1 line (verified on the tree as committed).
The decision is recorded in the `c3d_2d_quad` comment block (the `todo-23 (item-22 :4145 question
RESOLVED)` note), not at a fixed line.

**Evidence** (round 4, scratch `/tmp/phase7_impl4/`, snapshots of the three files under
`*.baseline`; the authoritative PLAN for this item is `/tmp/phase7_impl4/PLAN.md` —
`/tmp/t2out/phase7_c3dclass/PLAN.md` is the round-1 copy and `/tmp/phase7_impl2/PLAN.md` is a stale
earlier copy marked as such there). Cross configure + build, run from the repo root:
```
DEVKITPRO=/opt/devkitpro DEVKITARM=/opt/devkitpro/devkitARM \
cmake -S port -B /tmp/phase7_impl4/build -G Ninja -DT2_BUILD_3DS=ON \
  -DCMAKE_TOOLCHAIN_FILE=$PWD/port/cmake/toolchains/devkitarm-3ds.cmake
ninja -C /tmp/phase7_impl4/build t2_citro3d t2_c3d_shaders t2_native3ds
```
**The toolchain path must be absolute** (`$PWD/...` from the repo root, i.e.
`/mnt/nas/Development/turok2-3DS/port/cmake/toolchains/devkitarm-3ds.cmake`): CMake resolves a relative
`CMAKE_TOOLCHAIN_FILE` against the **build** directory, not the source directory, so the relative form an
earlier round documented (`-DCMAKE_TOOLCHAIN_FILE=port/cmake/toolchains/devkitarm-3ds.cmake`) **fails** —
reproduced: `CMake Error: CMake was unable to find a build program corresponding to "Ninja"` +
`CMAKE_C_COMPILER not set`, rc=1. Fresh configure rc=0; fresh build rc=0 (68 edges; only the 2
pre-existing benign bin2s "end of file in comment" warnings; archives `t2_citro3d.a` 51 +
`t2_native3ds.a` 15 objects, **no link, no .elf, no .3dsx**); the incremental rebuild after this round's
edits is rc=0 with 2 edges (`tgfx_c3d.c.obj` + `libt2_native3ds.a`) and **0** build warnings.
`-Wall -Wextra` recompile of `tgfx_c3d.c` alone (the target's own flags with its blanket `-w` removed,
`/tmp/phase7_impl4/wallcheck.py`): rc=0 at **`-O0`** with **1 warning, pre-existing** —
`tgfx_c3d.c:2269: any_stage set but not used` in `c3d_mat_apply`, present at HEAD, suppressed by the
target's `-w`, and **still present** after this round (not removed); **0 new warnings**. The same recompile
at `-O2` gives the identical single warning.
Host `ninja -C /tmp/t2build turok2 t2_vp_harness` = *no work to do* (3DS-only change). `t2_vp_harness`
**PASS**: clip 17/0, frame 5/0, dcr 15/0, vp 17/0. Host models `plan_sim.py` / `summary.py` /
`plan_sim2.py` / `plan_sim3.py` / `rendermode_cmp.py` / `line_agree.py` all rc=0 with the numbers above
(`plans=84 maxstages=4 const_collide_stages=1 subst_stages=8 split_stages=18`; render ids divergent 0 of
32). `clip_model.py` now runs **22 checks, 0 failures** (was 7) and covers both transports, the guard-band
direction, the fan seam and the int16 requantization bound
(`requant: tol=0.500000 worst_mesh_D=0.369900 worst_dyn_D=2.220e-16`) — **byte-identical output to round
3**, as are `summary.py` / `plan_sim.py` / `plan_sim2.py` / `plan_sim3.py` / `rendermode_cmp.py` /
`line_agree.py` (all seven `out_*.txt` diff clean). NEW in round 4: `guardband_dist.c` measures the
guard-band **direction** on three projections (12 checks, 0 failures — T2 near 16 → `D=0` at eye distance
15.9992132) and `linefmt.c` measures the near-clip selftest status line (187 chars as shipped, 260 for a
pessimistic case, 1811 theoretical) — both `gcc -Wall -Wextra` clean. `linefmt192.c` is the independent
proof that the old buffer was undersized: GCC's own `-Wformat-truncation` fires on the 192-byte
destination ("output between 261 and 264 bytes into a destination of size 192") and the run shows the tail
silently cut. The cross compiler does **not** emit that warning (`-Wformat-truncation` is optimisation-gated
and newlib's `snprintf` is not fortified), which is why the defect needed measurement rather than a compiler
warning to find. The C near-clip gate's
arithmetic is executed on the host by `/tmp/phase7_impl4/mk_near_harness.py`, which extracts the shipped
helpers + `c3d_nearclip_object_selftest` **verbatim** from `tgfx_c3d.c` into a host TU —
`gcc -Wall -Wextra` clean, harness **PASS**, 24 checks:
`mesh=15/18 dyn=15/18 want=15/18 behind=1/1 minD m=-0.36990 d=-0.0000002 cutD m=-0.36990 d=-0.0000002
tol=0.50000 checks=24 PASS`.

**Round-4 verifier conditions addressed (this round).** Six documentation/code conditions, all in
`port/src/tgfx_c3d.c` + these two docs:
1. **Guard-band direction wording** corrected in the F5 code comment and here: `D = 0` means
   `z/w = -(1+GB)`, i.e. outside the clip volume on the **camera/near** side, **closer** to the eye than
   the hardware near plane (T2 near 16 → eye distance 15.9992132 < 16), not "farther/behind". The
   **predicate code was already correct and is unchanged**.
2. **Diff count** corrected: the stale `+455/−28` is gone; the sentence now quotes the live `git diff --numstat` figure (**+715/−38** after this round; it was +665/−38 at the end of round 3) and says to read it from the command, since it moves with every round.
3. **Cross-configure command** now uses an absolute toolchain path and the requirement is stated (a
   relative `CMAKE_TOOLCHAIN_FILE` resolves against the build dir and fails — reproduced).
4. **`gfx_pc.cpp` claim** corrected: `../perfect_dark/port/fast3d/gfx_pc.cpp` **exists** (1.67 MB) and the
   review copy is byte-identical to it, so the old "does not exist / only a review snapshot" reason was
   false; the retraction of the `:1724-1728` citation **stands** on its own merits (texture-upload code,
   no `LINE3D` rasteriser anywhere in the file, aspect step elsewhere at `:19479`), and the
   `../perfect-dark-native/port/fast3d/gfx_pc.cpp` retraction is kept. `G_LINE3D` is recorded as DEFINED
   in the GBI with no local rasteriser.
5. **`c3d_nearclip_object_selftest` status buffer** `char line[192]` → `char line[320]`, sized from
   measurement (187 chars as shipped, 260 pessimistic); the `-Wall -Wextra` recompile is documented at
   **`-O0`** (rc=0, the single pre-existing `any_stage` warning at `:2269`, 0 new). The `c3d_2d_quad` grep
   gate is reworded to what the grep actually prints: **one call site, not one grep line**.
6. **Telemetry overlap** fixed: `s_near_strad` is credited only when `nc >= 3` (like the dyn transport),
   `s_near_btri` before the survival test, so `strad` and `behind` are disjoint draws and `btri` still
   counts every wholly-behind triangle dropped. The counter arithmetic is mirrored by a host model
   (`/tmp/phase7_impl4/counter_order.c`, `gcc -Wall -Wextra` clean, 7 checks PASS) which shows the old
   order giving `strad=1 skip=1` for one draw that survived nothing and the new order giving
   `strad=0 skip=1`, with `btri=3` in both.

**NOT_TESTED / gaps.** (1) No 3DS hardware or Citra → the C3D selftests dispatched from
`tgfx_c3d_mat_selftest` (the three new ones: `c3d_splitprev_selftest`, `c3d_fmtrefusal_selftest`,
`c3d_nearclip_object_selftest`) are compile-only in the target. `c3d_nearclip_object_selftest`'s
arithmetic is additionally host-executed (Evidence above); the other two are not host-executed and stay
compile-only. Still unproven on F5: real MVPs/assets, the shader's re-derivation of clip z/w, the pixel
effect of the int16 requantization, and the signed-normal byte-lerp defect. (2) host selftests `clip/frame/dcr/vp` run via `t2_vp_harness` (which calls
`tgfx_native_init`, the real dispatch point — the `turok2` binary is the Fast3D test-DL harness and
does NOT call it): **clip 17/0 PASS, frame 5/0 PASS, dcr 15/0 PASS, vp 17/0 PASS**, matching todo-22's
17/5/15/17. All unchanged by this diff (host binary byte-identical). (3) F2's deferred 5-stage case,
F4's line-width formula, F4's aspect/pillarbox cross-arm authority (the citation is retracted and nothing
replaces it), and F5's CPU-straddle clip (geometry correctness on device, the cut-edge **signed-normal**
byte-lerp defect, the int16 requantization's pixel effect, and the T2_28 at_ref=0xC0-vs-GL-0.19 cutout
delta) are all `NOT_TESTED`. (4) `line_agree.py` proves shared expansion arithmetic under an **identity**
C3D aspect/pillarbox drawstate only; it is not cross-arm parity and does not measure the 2-D divergence.
Knowledge base: Obsidian was consulted (the object-space projective-clip pattern note directly informed
F5); Cognee returned a 409 and was unavailable this round; the id-27 preset decision (todo-11) was
reused, not re-derived.

**Files.** modified `port/src/tgfx_c3d.c` (source) + `docs/STATUS.md` + `docs/decisions.md`. `AGENTS.md`'s T23 line flips only after independent
verification of this exact diff.

## 2026-12-22: todo-24 — C3D heap/FCRAM adaptive split, owner-ledger frame-order contract, split-screen clip flip, frame-locked capture (COMPILE-AND-ARCHIVE ONLY)
★ Five workstreams, all compile-and-archive (no link, no `.elf`, no `.3dsx`, no boot, no device). No commit;
`.kilo`/AGENTS/PD/vault untouched (KB read path: Obsidian MCP live). Plan `/tmp/t2out/phase8_c3dint/PLAN.md`;
snapshots `/tmp/phase8_impl/` (round 1) + `/tmp/phase8_impl2/` (rev2). HEAD `b88df81d`. Every runtime number below is NOT_TESTED until todo-25.

**Defect 1 — GPU cache coherency: two missing CPU→linear flushes (the real fix).**
Vault `10-projects/turok/findings/3ds-effect-visibility-hardware-cache-and-uv-clamp.md` §2 + pattern
`30-architecture/patterns/pica200-out-of-range-uv-and-gpu-cache-coherency.md` §3: the ARM11 D-cache is NOT
coherent with PICA DMA, so every CPU write into `linearAlloc` memory that the GPU later reads must be flushed
after all writes and before the GPU reads. Emulators (Mandarine/GL) do not model the ARM caches, so a missing
flush is a **hardware-only** bug whose symptom is "the effect samples as zero/black" (stale/zero cache lines
reaching the sampler) — it is NOT "no corruption" and it is NOT "saved by eviction luck". (The vault finding is
explicit that the grass 0-px symptom was the *out-of-range UV clamp*, a separate hardware-only defect; the
cache flush is required coherency practice in its own right, and the stale overclaim in the T1 gate docstring
was flagged minor.) T2 was missing two flushes; both are now added:
* **Texture upload** — `c3d_tex_upload` (`port/src/tgfx_c3d.c:1065`) tiled RGBA8 into `t->tex.data` (cached
  write-back FCRAM) with no flush. Added `C3D_TexFlush(&t->tex)` immediately after `c3d_tile_rgba8`
  (`port/src/tgfx_c3d.c:1085`). `C3D_TexFlush` flushes `C3D_TexCalcTotalSize(size, maxLevel)`; `c3d_texpool_admit`
  uses single-level `C3D_TexInit` (maxLevel 0), so the range is exactly `pw*ph*4` — no overrun, no non-POT span.
  Uploads are load-time, so the blocking GSP IPC is acceptable.
* **Streaming VBO** — `gfx_citro3d_end_frame` wrote the streaming VBO CPU-side all frame and replayed it with
  no flush. Added a guarded, cache-line-aligned flush at the head of `gfx_citro3d_end_frame`
  (`port/fast3d/gfx_citro3d.cpp:1117-1125`) — after every writer, before the first
  `C3D_RenderTargetClear`/replay/stereo FrameSplit, so one flush covers both eyes and the bottom screen
  (per-frame, not per-draw: the blocking-IPC-coalesce rule). **`GSPGPU_FlushDataCache` rounds NOTHING**:
  disassembling `libctru.a:gspgpu.o` shows the function stores the command id, the raw address and the
  raw size into the GSP shared-memory command block and calls `svcSendSyncRequest` — no masking
  instruction anywhere in it (`svcFlushProcessDataCache` is a DIFFERENT, kernel-SVC API and is not what
  this call goes through). So the vault pattern's "align the range yourself (start down, end up) and stay
  within the allocation" is done here by hand: absolute start `& ~31`, absolute end `+31 & ~31`, both
  clamped into `[sVboRaw, sVboRaw + sVboCap)`. The clamp is load-bearing, not decoration — `sVbo` sits
  0..239 B into an allocation of `sVboCap = VBO_BYTES + VF_STRIDE_LCM` bytes and `240 % 32 == 16`, so a
  bare round-up can run up to 16 B past what is owned; `vboReserve` caps `sVboOff` at `VBO_BYTES`, so
  every written byte is still inside the clamped range. Guarded `sVbo && sVboOff` (init OOM / empty
  frame); `sVboCap` is set from the SAME expression as the `linearAlloc` (`gfx_citro3d.cpp:859`) so the
  bound cannot drift from the allocation. Simulated off-device (`/tmp/phase8_impl2/flush_align_test.c`).
T2 already flushed the span expansion (`tgfx_c3d.c:4505` `GSPGPU_FlushDataCache`) and the white tex
(`gfx_citro3d.cpp:847`); these two paths were the gap. **T1 shipped the identical gap** (`../turok`
`tgfx_c3d.c:969` tile-with-no-flush) and the real fix is on T1's **UNMERGED** branch `fix/3ds-effect-visuals`
— commits `30bf1822` (tex flush), `cc01e452` (VBO flush), `ea325465` (gate) — **not** T1 HEAD `2588b7f7`.
PD flushes every CPU→linear write (`../perfect_dark/port/src/pdgfx_c3d.cpp:1538-1544, 2291-2292, 7963`;
IPC-cost note `:2250`). Device effect NOT_TESTED until todo-25.

**Defect 4 — adaptive heap split + real `g_heap*` telemetry.**
New `port/src/t2_heapsplit_3ds.c`: a strong `__system_allocateHeaps` lifted from T1
`../turok/port/src/sys_3ds.c:51-159`, plus the nine `g_heap*` telemetry globals **moved out of the stub** (they
were inert zeros in `t2_plat3ds_stub.c`; now WRITTEN here). The pure split arithmetic lives in
`port/include/t2_heap_split_model.h` (`t2_heap_split_model(avail,&out)`) so it is host-testable without a device;
the ARM override calls it, then does the `svcControlMemory` linear alloc (halve-retry ≥1 MiB), the main-heap
alloc, and — the load-bearing line — `mappableInit(OS_MAP_AREA_BEGIN, OS_MAP_AREA_END)` (vault
`30-architecture/patterns/3ds-adaptive-linear-heap-and-mappableinit-trap.md`: omit it and `mappableAlloc`
(gspInit/C3D) returns NULL → data abort at FAR=0x800). `t2_plat3ds_stub.c` drops the 9 `g_heap*` rows
(31→22 definitions; header + §2 comment updated). `linheap_3ds.c` stale `Makefile.3ds` comment → `port/cmake/c3d.cmake`.
Host unit test (`/tmp/phase8_impl/heap_split_test.c`, includes the shipped header) checks T1's vectors
8 MB / 16 MB / ~25 MB OG / ~124 MB New-3DS + a monotonicity sweep (lin never drops as `avail` grows — the
clamped-not-stepped ramps) + the degenerate `lin==0` guard: **6 checks, 0 failures**.
**Budget coherence: WITHDRAWN as a claim, recorded as a T25 blocker.** The earlier draft of this entry
asserted the retained/tex-pool budgets "fit the Old-3DS linear floor"; the arithmetic says otherwise and
nothing here is measured. At `avail` = 25 MB the model gives `safety` 3,276,800 B, `usable` 22,937,600 B,
`main_rsv` 10,485,760 B and **`lin` = 12,451,840 B = 11.875 MiB** — already BELOW the ~12 MB the draft
assumed, and that is the whole linear heap BEFORE the two fixed linear consumers are subtracted: the C3D
command buffer (`gfx_3ds.c:114` `C3D_Init(C3D_DEFAULT_CMDBUF_SIZE * 16)` = 262,144×16 = 4,194,304 B,
`linearAlloc` in citro3d `base.c:86`) and the streaming VBO (`VBO_BYTES + VF_STRIDE_LCM` = 1,573,104 B),
which together leave ~6.4 MiB. Against that, `c3d_texpool_frame` (`tgfx_c3d.c:432-442`) wants to keep
`C3D_RET_BUDGET_KB`(2 MiB) + `C3D_TEXPOOL_RESERVE_KB`(8 MiB) = **10 MiB** free and floors the pool at
`C3D_TEXPOOL_MIN_BUDGET_KB` = **4 MiB**, while `c3d_exp_alloc_lin` separately refuses any span while
`linearSpaceFree() < bytes + C3D_RET_RESERVE_KB`(4 MiB). 10 MiB of keep + a 4 MiB floor + a 4 MiB span
reserve **cannot all fit in ~6.4 MiB**: the pool collapses to its 4 MiB floor and span admission
starves first. Consequences for T25 (measure, then tune — no code change here): the Old-3DS split,
`C3D_DEFAULT_CMDBUF_SIZE * 16`, `VBO_MAX_VERTS`, `C3D_TEXPOOL_RESERVE_KB` and `C3D_RET_RESERVE_KB` are
one coupled budget and must be tuned together against `g_heapLin` / `linearSpaceFree()` /
`plat3dsHeapLargestFree` on hardware. Every number in this paragraph is model arithmetic, NOT_TESTED.

**Heap / owner allocation census (for the ledger).**
| allocation | heap | owner | create | release |
|---|---|---|---|---|
| `__ctru_linear_heap` | FCRAM | startup (todo-24 override) | `__system_allocateHeaps` | never |
| `__ctru_heap` (newlib) | FCRAM | startup | same | never |
| screen framebuffers | VRAM | gfx | `gfx_3ds.c:98` `gfxInit(...,true)` (NOT gfxInitDefault — Forsaken lesson) | `gfxExit` (todo-25) |
| render targets ×3 | VRAM | gfx | `gfx_3ds.c:131-135` | `gfxExit` |
| C3D cmd buffer | linear | citro3d | `gfx_3ds.c:114` `C3D_Init` (size from measurement — PD **P2**: overflow is a silent `svcBreak`) | `C3D_Fini` (todo-25) |
| `sVboRaw` streaming VBO | linear | gfx_citro3d | `gfx_citro3d.cpp:856` | never |
| `sWhiteTex` | linear | gfx_citro3d | `gfx_citro3d.cpp:844` (+flush `:847`) | **never deleted** (lives to `C3D_Fini`) |
| texture image | linear | owner ledger `TGFX_RES_TEX` | adopt `tgfx_c3d.c:1246/1302` | end-frame flush → refs0 → held? retire : `C3D_TexDelete` |
| retained mesh span | linear | ledger `TGFX_RES_MESH` + resid `TGFX_RK_SPAN` | `c3d_exp_alloc_lin` `tgfx_c3d.c:148` | `c3d_exp_drop` → retire list |
| staging lists / ledger / light pool | main (malloc) | tgfx_common | stage | reset at `tgfx_native_end_frame` |
`vramAlloc/vramFree` are NOT covered by the linear lock (init-only callers — acceptable until a runtime render
target appears). The linear lock itself is PD **P5** (`linheap_3ds.c`, link-time `--wrap` triple — todo-25 link line).

**Defects 2/3 — owner-ledger ↔ C3D frame-order contract (verify + document; near-zero code).**
Already wired end-to-end; the ACTUAL frame order (corrected from the plan's looser wording) is:
`stage` → `gfx_citro3d_end_frame` (replay both eyes / swap) → `gfx_citro3d_finish_render` (latch top+bottom FB,
`C3D_FrameEnd`) → `tgfx_native_end_frame` (`tgfx_owner_flush()` at `tgfx_common.c:2900`, AFTER the replay — never
mid-frame, vault `10-projects/turok/findings/pd-revision-4-resource-ownership.md`) → next `C3D_FrameBegin(SYNCDRAW)`
(`gfx_citro3d.cpp:920`) → `tgfx_c3d_retire_drain()` (`gfx_citro3d.cpp:922`, GPU idle after SYNCDRAW). Adopt at
create: TEX `tgfx_c3d.c:1246/1302`, MESH `:1377/1481`. Frame-hold: `C3D_FRAME_TEX_OWNER` token `tgfx_c3d.c:3603`,
`c3d_tex_hold` `:3612` (a texture named by queued/executing cmds gets `refs++` so it cannot die mid-frame).
Retire-before-publish (PD **P6**): `c3d_retire_reserve` gates span publish (`tgfx_c3d.c:158`), `c3d_tex_retire_reserve`
gates image publish (`tgfx_c3d.c:1055`, `:352`). Stereo right-eye resubmit drops every native shadow at list start
(PD **P15**, not P5 — the plan mis-cited P5, which is the linearAlloc lock). **Erratum:** the plan's claim that
`tgfx_resid_trim` has "no 3DS call site" is FALSE — it is called at `tgfx_c3d.c:451` (TEX pool) and `:472` (SPAN);
no todo-25 wiring recommendation is needed. **T25 frame loop MUST call `tgfx_native_end_frame` after
`gfx_citro3d_end_frame`** or releases never drain.

**Defects 6/7 — split-screen N-view: the zero-scissor flip.**
`port/src/tgfx_common.c` `turok_native_fill_state` used to `#if !defined(PLATFORM_3DS)` snapshot the getters and
`#else` zero `d->vp`/`d->sc` (todo-16 wrote it when the getters were GL-only, `gl/03_frame_state.inc:187-188`;
decisions.md:532-534 recorded the flip as todo-24). A zeroed rect is `esc={0,0,0,0}`, which is
value-identical to `c3d_clipall` (`tgfx_c3d.c:750`); `c3d_pick_scissor` (`tgfx_c3d.c:771`) passes a
non-NULL `esc` straight through and returns `c3d_clipall` only for NULL, so either way the rect that
reaches the transport is `{0,0,0,0}` with `scissorOn = true` (`gfx_citro3d.cpp:541-543`). `applyViewport`
then rotates it into panel space (`gfx_citro3d.cpp:437-450`: `left = scY`, `right = scY + scH`,
`top = TOP_H - (scX + scW)`, `bottom = TOP_H - scX`, `TOP_H` = 400) and emits
**`C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 400, 0, 400)`** — `left == right == 0` and `top == bottom == 400`,
so `top` (400) > `bottom - 1` (399): an empty box = **clip everything**. (The earlier draft wrote the
mapped call as `C3D_SetScissor(NORMAL,0,0,0,0)`; that is the rect, not the call — corrected here and in
the `tgfx_common.c:2003-2012` comment.)
The branch is removed; both arms now call `tgfx_get_viewport(d->vp); tgfx_get_scissor(d->sc);` (getters exist on
both arms — C3D pair `tgfx_c3d.c:795-796`, declared `turok_gfx.h:311-312`). **GL behaviour is byte-identical:**
the host (GL-arm) preprocessed output of `tgfx_common.c` is byte-identical to baseline (the removed `#else` was
dead on host), so host goldens are unchanged by construction. The remapped `C3D_SetScissor` empty-box clip-all
assumption is NOT_TESTED on hardware (top risk; verify first boot frame at todo-25). Host selftests
`TUROK_SELFTEST=clip,frame,dcr,vp` → 17/5/15/17 PASS (vp staging is host-only, `#if !defined(PLATFORM_3DS)`).

**Defect 5 — frame-locked capture.**
New `port/src/t2_capture_3ds.c`: `plat3dsCaptureTopFB` / `plat3dsCaptureBottomFB` lifted from T1
`../turok/port/src/sys_3ds.c:521-566` — P6 PPM writer, BGR8→RGB swap, `GSPGPU_InvalidateDataCache` over the
image (the GPU wrote it), write-`.tmp`-then-rename so a half-written frame is never copied. The TOP latch already
existed (`gfx_citro3d_frame_output`, `gfx_citro3d.cpp:1276`, latched at `:1297` before `C3D_FrameEnd`). Added a
frame-locked BOTTOM latch (`sOutBottomLeft/W/H` captured at `gfx_citro3d.cpp:1300`, before `C3D_FrameEnd`) +
`gfx_citro3d_frame_output_bottom` getter — never `gfxGetFramebuffer(BOTTOM)` after swap (the vault
`a-capture-that-reads-a-live-swapped-buffer-names-the-latch-frame-not-the-pixel-frame.md` rule). Both screens are
`GSP_BGR8_OES` (`gfx_3ds.c:98`), so the swap is correct for both; the **bottom stride/packing on hardware is
NOT_TESTED** (no T1 precedent; assumes tight BGR8 `w*h*3` like the top). Trigger wiring (env equivalent of host
`T2_SHOT`, called from the todo-25 frame loop after `finish_render`) and Mandarine/hardware runbook are
todo-25/todo-26. No runtime claim: nothing calls the capture yet.

**Boundaries handed on.** todo-25: link line (`--wrap` triple + `3dsx.specs` + `--gc-sections -Map`), platform
runtime, frame-loop wiring (incl. `tgfx_native_end_frame` ordering + capture trigger), Mandarine `BOOT_OK`.
todo-26: runbook/soak. **OPEN scope call (unchanged):** `tgfx_mesh_create_f`/`TGFX3DS_VF_MESHF` (deferred from
todo-22, `decisions.md:1335`) needs a VF_DYN-stride-24 span + queue variant + `gfx_citro3d_lin_first` stride fix
(`gfx_citro3d.cpp:495-499` hardcodes VF_MESH/16; `native_queue_retained` `:556-559`); it is NOT a heap/capture/
split-screen prerequisite — recommend deferring to the skinned-mesh parity item.

**NOT_TESTED (no claims).** No link, no `.elf`, no `.3dsx`, no boot, no emulator, no device capture. The heap
split, both cache flushes, the split-screen clip flip, and the capture writer are compile-only. Empty-scissor
clip-all, tex-upload/VBO flush device effect, bottom capture stride, and the granted `g_heapMainSize` on Old-3DS
all need todo-25 hardware. Undefined-symbol delta from todo-24 is **10** references, unchanged by this
revision, and each has a named provider (all verified with `arm-none-eabi-nm` against the installed
archives, not inferred): libcitro3d `C3D_TexFlush`; libctru `__ctru_heap` (`B`) / `__ctru_heap_size` (`V`) /
weak `__system_allocateHeaps` (`W`) — all three in `libctru.a:allocateHeaps.o`; that weak symbol is exactly
what todo-24's strong override replaces, and that object is also what newly *references* `fake_heap_start` /
`fake_heap_end`, `mappableInit`, `svcControlMemory` and `svcBreak`. The other three libctru providers are
separate objects: `svcControlMemory` (`svc.o`, `T`), `mappableInit` (`mappable.o`, `T`),
`GSPGPU_InvalidateDataCache` (`gspgpu.o`, `T`); newlib `libc.a` `remove` / `rename`; devkitARM
**`libsysbase.a`** `fake_heap_start` / `fake_heap_end` (`libsysbase_libsysbase_a-malloc_vars.o`, `B`) and
`__getreent` (`libsysbase_libsysbase_a-getreent.o`, `T`) — **not**
`crt0.o`/`3dsx.specs`, which supply the 9 startup symbols and nothing here. `__getreent` and the three
`__real_linear*` are **pre-existing baseline references, not todo-24 delta**: `__real_linear*` are
linker-generated by the `--wrap` triple (0 hits in `libctru.a`), and `svcBreak` is likewise already in
the baseline probe — it is NOT part of the 10. No new T2 source obligation.

## 2026-12-22: todo-25a — first 3DS link: the whole game cross-builds, the project owns the linker script, and the ELF + .3dsx link with 0 undefined references (LINK ONLY — no boot)

Scope: plan `/tmp/t2out/phase9_runtime/PLAN.md` rev7 §1.3/§3/§4/§5, T25a. Build dir
`/tmp/phase9_impl/build_3ds` (`-DT2_BUILD_3DS=ON`, `port/cmake/toolchains/devkitarm-3ds.cmake`,
arm-none-eabi-gcc 15.2.0). Everything below is a link/ABI/contract result; **no boot, no Mandarine, no
device capture, no ARM pixel comparison is claimed** (todo-25b/25c).

**D-25a-1 — the project owns the 3DS linker script, and it is selected through specs, not a second `-T`.**
`ld` **concatenates** `-T` scripts, so adding the project script on the driver line does not replace
devkitPro's `3dsx.ld` — it appends to it. `port/cmake/3ds/t2_3dsx.specs.in` therefore replaces the
`*link:` line wholesale (`-T @T2_3DS_LD@ -d --emit-relocs --use-blx --gc-sections`) and the link line
carries only `-specs=<build>/t2_3dsx.specs` (configured from the `.in` by `port/cmake/link3ds.cmake`).
Proof it took: `grep -c 3dsx.ld turok2.map` = 0, and `__executable_start` exists in the ELF as `A`
(0x100000) although the stock `3dsx.ld` does not define it (`grep -c` = 0 measured).
`port/cmake/3ds/t2_3ds.ld` is the stock script plus exactly two `PROVIDE`s, and **where** they sit is the
finding, not the symbol names: `PROVIDE(__executable_start = __start__)` must be at `SECTIONS` top level
immediately after `. = __start__;` — inside `.text` it evaluates to the section's *runtime* address
(0x200000 measured), which makes the code range empty; and `PROVIDE(etext = .)` must be the last
statement **inside** `.text` — at top level it evaluates at the end of the image and equals
`__bss_end__`, which makes DATA look like code. Both bounds feed `IsCodePointer`
(`BinaryRange.c:344/347`), whose result `AI.c:348` guards and `:355` calls, so both failure directions
are live code. Measured after the fix: `.text 0x00100000 + 0x1baa58` = `etext` 0x2baa58 exactly; 1 T
symbol outside the range (`etext` itself); 0 D/B/R symbols inside it.

**D-25a-2 — `-fno-short-enums` is a global C switch for the cross build, and the vendored citro3d is
deliberately left at the devkitPro default.** Measured on this toolchain with one TU through both
compilers: devkitARM gcc **packs** a 2-value enum to 1 byte by default (`enum S{A,B}` → 1,
`struct{char;enum S}` → 2) while clang reads it as 4 with and without the flag — the two compilers
disagree *by default*, and the game's structs, its `-1` enum sentinels and the gendata layout all assume
4. So `port/CMakeLists.txt` adds `add_compile_options($<$<COMPILE_LANGUAGE:C>:-fno-short-enums>)` inside
the `T2_BUILD_3DS` branch, before the game-side includes; 331 of 383 ARM TUs carry it. The 52 that do
not are the vendored citro3d C (51) + its 1 C++ TU: citro3d sits next to `libctru`, and `libctru.a`,
`libcitro3d.a` and devkitPro's `crtbegin.o` are all `Tag_ABI_enum_size: small` (measured with
`readelf -A`), so matching them is the smaller exposure. Consequence: the linker warning
`uses 32-bit enums yet the output is to use variable-size enums` is **permanent** and cannot be silenced
while the game C needs `int` enums — it is expected output, not a defect. Audited exposure at the
T2↔citro3d boundary: citro3d's public headers declare exactly two enums (`C3D_ClearBits`,
`C3D_TexEnvMode`), both bit-flag enums, neither appears in any struct (`C3D_TexEnv` is u16/u32 bitfields)
and neither appears in any T2 source — so nothing is *measured* to break, and the boundary audit is
explicitly a todo-25b item.

**D-25a-3 — `gendata.py` learned a cross host layout without touching the N64 side.** `--host-target`
alone is not enough: devkitARM keeps its sysroot in the GCC driver's specs, so it never appears on the
compile line and `clang -target arm-none-eabi` cannot find `stdio.h`. Added `--target-arg` (repeatable,
applied to the **host-layout parse only** — the `mips-linux-gnu` parse keeps exactly the args it had, so
every N64-side comparison is unchanged), `--nm` (the archive census needs `arm-none-eabi-nm`), and
`_parse_args` now drops the ARM `-m*` driver flags that `compile_commands.json` carries (`-march=`,
`-mtune=`, `-mcpu=`, `-mfpu=`, `-mfloat-abi=`, `-mtp=`, `-marm`, `-mthumb`, `-mword-relocations`, …)
because the triple is given explicitly; `-m32`/`-m64` are deliberately NOT in the list. `-fno-short-enums`
is kept (it comes from the game's own flags and the parse must match the objects). Output went to
`port/gen-arm/`; the committed `port/gen/` (x86-64 layout, feeds the goldens) is untouched and the host
`T2_GEN_DIR` cache still resolves to it. gendata does **not** validate `--host-target` — a typo silently
falls back to the host layout — so the ABI probe (void* 4, long 4, enum 4, double 8, unsigned char,
`__ARM_ARCH` 6, identical through gcc and clang) is the proof, not the option string.

**D-25a-4 — the layout twins that assumed "host == 64-bit" are now keyed on pointer width.** Two
`#ifdef TARGET_PORT` twins in `src/us/code/CStaticObject/CStaticObject.c` (`DrawnProp`, `SpawnSource`)
and the rumble stand-in sizing in `include/structs/controller.h` encoded *the host's 64-bit* layout, so
on a 32-bit port target they disagreed with `CStaticObject` (measured ARM: `CompactProp`/`PlacedProp`
140 vs 144, `DrawnProp` matrix at 44 vs 40, `SpawnSource` 152 vs 144). They now branch on
`T2_HOST_PTR64` (`port/include/port_shim.h`: defined when `TARGET_PORT && __SIZEOF_POINTER__ == 8`), so
the 32-bit port takes the N64 branch, which is the correct one. `T2_STATIC_OBJECT_CHECK` in
`include/structs/level_actor.h` relaxed its size test from `==` to `<=` — the twins only need to be no
larger than `CStaticObject`, and the field-offset asserts are what actually pin the layout. The
`SpawnSource` asserts moved **out** of the layout branch so they also run on a 32-bit port target (they
were host-only before). All of this lives in branches the N64 build never compiles, and that is proven,
not argued: the three files preprocess **byte-identical** to HEAD under the N64 macro set.

**D-25a-5 — the ARM data census differs from the host in exactly two explainable ways.** 1885 ARM vs
1893 host data symbols. The 12 host-only symbols are all display lists (`gRdpInitDL`, `gRspInitDL`,
`sShadowQuadDL`, `sShadowQuadDL2`, 4× `sTextureLoadDL_*`, `sDecalSetupDList`, `D_800AB0D8`) and **no
object in either game archive references them** (`nm -A --undefined-only`: host 0, ARM 0). They are in
`port/gen/` only because it was generated before the draw code changed; a fresh host run emits none of them. The 4 ARM-only symbols are extra alias views created because
4-byte pointers shrink some structs. Pointer slots 4227 → 3886 (relocated 3086 → 2745, null 1118 = 1118,
**unresolved 23 = 23**: the unresolved set did not grow). `bss byte views given twice their N64 size`
went 24 → 25: gendata doubles those tails unconditionally, which is a safety margin for 64-bit hosts and
harmless extra zero fill at 32 bits. `functions referenced from data` 916 → 733 for the same
display-list reason.

**D-25a-6 — the libc/libctru shadow census from the vault pattern is clean.**
`30-architecture/patterns/a-bare-metal-games-own-memset-shadows-newlib-and-hangs-libctru-before-main.md`
prescribes intersecting the game objects' defined symbols with `libc.a`, `libm.a` and `libctru.a` before
the first boot, because a game's own `memset` silently replaces newlib's for the whole image and hangs
libctru pre-`main`. Run on the seven ARM archives: **0** hits against `libc.a`, **0** against `libm.a`,
**1** against `libctru.a` — `__system_allocateHeaps`, which is `W` (weak) in libctru and the intended
strong override from todo-24 (`port/src/t2_heapsplit_3ds.c`). No `--allow-multiple-definition` anywhere;
the forced relink reports 0 multiple definitions.

**D-25a-7 — three new provider TUs, each a documented refusal rather than a fake.**
`port/src/t2_glctx_3ds.c` (void no-op `t2_gl_make_current_here`/`t2_gl_release_current`: the C3D backend
has no per-thread GL context to move), `port/src/tgfx_mesh_f_3ds.c` (`tgfx_mesh_create_f` returns
`TGFX_NULL`, `tgfx_mesh_update_verts_f` no-ops) and `port/src/t2_main3ds.c` (a `main()` that logs
"todo-25a LINK SCAFFOLD main: no boot, no frame loop (todo-25b)" and returns). The mesh provider is the
honest shape: it means **`T2_SKIN_MESH` must stay OFF on 3DS and no fmt1 claim exists** — a stub that
pretended to retain a mesh would have manufactured a capability. `port/src/t2_plat3ds_stub.c` also lost
its `gScreenWidth`/`gScreenHeight` rows: the generated data owns those symbols (`data_rodata.c` defines
them as the ROM's 320/240), and a second definition in the stub is exactly the collision the vault note
above warns about. Compile-gap guards, all inside port-only code: `T2_HAVE_DLADDR` (`__linux__ ||
__APPLE__`) around the `dlfcn.h`/`Dl_info`/`dladdr` uses in `port/game/t2det.c` and `port/game/t2debug.c`
(3DS has no `dlfcn.h`; the bare `ra` form is used there), `#if defined(__linux__)` around `<sys/mman.h>`
in `port/runtime/t2ultra.c`, and one hoisted `int i;` for `-std=gnu89` in `port/game/t2native_render.c`.

**D-25a-8 — `make verify` is NOT run, and the substitute proof is named.** `tools/sn64/` is absent from
this checkout (no `cc1`, no `asn64.exe`) and `make verify` stops at the first asm rule
(`src/us/asm/boot.s:26: Error: can't open macro.inc for reading`), so the ROM SHA1
(`fb0400f2…06f1`) is **unproven here**. The substitute: the only three N64-side files touched preprocess
byte-identically to HEAD with the N64 macro set (`cpp -P -undef -lang-c -D_LANGUAGE_C -DF3DEX_GBI_2
-D__GNUC__=2 -DGAME_VERSION="us" -I. -Iinclude -Ius/include -nostdinc`, 0 diff lines each). Whoever runs
the matched-C gate still owes `make verify` on a tree that has `tools/sn64`.

**Host regression, measured.** `ninja -C /tmp/t2build -j8 turok2 t2_vp_harness` rebuilt 272/272 (the
shared headers changed) and the five goldens are byte-identical: default/NOSHADOW/NOMESHCACHE
`4525fa3e96335656`, NOSKIN `bbce72e6cab8bfd2`, NOLITVERT `a93bb58560c73b15` (`/tmp/phase9_impl/gold/`,
canonical `/tmp/phase4_impl/run.sh`). Selftests `clip,frame,owner,rendermodes,dcr,tex,vp,decoder,skinmesh,lit`
→ 17/5/15/17 + 15/675/35/46/62/5+45 PASS, swoosh OK, rc=0. Two capture-invocation traps cost real time
and are recorded so nobody re-derives them: the golden recipe needs `--game --draw --no-window
--archive /tmp/t2out/turok2.o2r --rom baserom.us.z64 --pak-blank --skip-pak-check --input "START@4400
A@4500 A@4700 A@4800"` plus `T2_BASELINE_IA16=1` (without `--game`/`--draw` the binary runs the
window/test-DL path, whose framebuffer check fails on this host's 3840×2160 display **on the pristine
baseline binary too** — A/B verified), and the shot file is named after the *drawn* frame, which lands
every 3 VIs, so `T2_SHOT_EVERY=13201` yields `.13202.ppm` unless `T2_DRAW_FROM=13198` aligns the
cadence as the canonical script does.

## 2026-12-22: todo-25b/c — the 3DS build boots in Mandarine, runs the game loop, and captures a correct frame

Result: `tools/t2_emu_check.sh` prints `VERDICT: BOOT_OK`, 0 unmapped accesses, and the frame-locked top-screen
capture at presented frame 330 is the "CONTROLLER PAK NOT FOUND" screen with correct background, font and layout
(95,310 of 96,000 pixels non-black). libctru pthreads need no replacement: libsysbase's pthread layer runs the t2os
baton, and the five `[tls]` lines in boot.log show a distinct `tSelf` per thread.

**D-25b-1 — `gendata.py` had two 32-bit layout defects; D-25a-5's pointer counts were a symptom.** (1) The pointer
size was hardcoded to 8, so ARM records had the wrong stride (`gCollisionSetupTable` 0x24 instead of 0x28) and
`CCollisionSetup__Construct` wrote through garbage pointers (27 unmapped writes at 0x0020B044). (2) The "integer or
an address" test was "is it 8 bytes wide", which cannot separate `uptr` from `u32` when both are 4. Accepting every
u32 turned flag words into null pointers (`m_dwFlags`); accepting none dropped 341 real relocations (the third pointer
of every `sMantidQueenModeTable` record). `uptr`/`sptr` are now parsed as `long` in a 32-bit layout parse, so the type
decides. Check: a fresh host run and the ARM run both relocate 3081 slots, and the ordered pointer targets of all
1477 shared symbols are identical (3086 in the older `port/gen/` report: 5 words of display lists no code uses now). Host output is byte-identical to the HEAD generator's
on all 7 files. The pointer-size probe runs in its own process: loading libclang in the parent made every forked
worker's initializer raise, and `Pool` respawned them forever.

**D-25b-2 — the asset archive is mounted before `T2Port_Boot`.** All engine cartridge reads go through `T2Asset`
(`port/runtime/t2loader.c`). The 3DS main never opened a backend, so the first read called `abort()` on a game thread,
which hangs without a message. `turok2.cfg` has a new `archive` key (default `sdmc:/3ds/turok2/turok2.o2r`). Measured
cost of the index and swap table: 5.7 MB of main heap.

**D-25b-3 — failures are visible without a debugger.** stderr goes to `sdmc:/3ds/turok2/stderr.log` unbuffered, and
`t2os_run_until_idle` prints the thread table once if no thread goes idle for 3 s (3DS only; the host wait is unchanged).

**D-25b-4 — the emulator harness is isolated.** It uses its own `XDG_DATA_HOME`, because Mandarine's log is shared by
every instance on the machine and a co-tenant's crash line could become our verdict. `--data` allows parallel runs,
`--stall` ends a hung boot after 15 s of boot.log silence, and a failed boot no longer waits for a capture.

**D-25b-5 — `t2ultra_load_rom` streams only when the allocation fails.** A directory, an empty file or a short read
still returns -1. The streaming path itself is NOT_TESTED: assets go through `T2Asset`, and `piDma` stays 0 on the 3DS.

**NOT_TESTED:** real hardware; Old-3DS memory (Mandarine grants a 24.7 MB main heap, 17.6 MB in use at frame 600);
audio (off); input; 3D stereo; bottom-screen capture stride (the screen is black at frame 330); any frame past 600.
`port/gen-arm/` is ROM content and is gitignored like `port/gen/`.

**D-25b-6 — a frame that is not presented stages nothing.** `T2_DRAW_FROM` skipped the replay but not the staging, so
the list grew to its 65,534 cap and the first presented frame replayed all of it (`[drawstats] f=0 draws=65534`; captures
at frames 1801 and 2101 showed the legal screen of frame 300). `tgfx_native_stage_enable` now switches staging off, and
both frame loops turn it on `T2_STAGE_LEAD` (8) VI frames before the first presented one. Older captures whose first
drawn frame was the captured one are suspect; the goldens were not (they are the second drawn frame, and unchanged).

**D-25b-7 — fog on the 3DS follows the GL rule** (G_FOG and a fog-blending render mode). The Turok 1 default (G_FOG alone)
over-fogged Turok 2: mean error against the PC at attract frames 1801/2101/2403 went 13.5/10.5/18.2 -> 4.2/3.9/10.0.
The `natfog` knob is gone.

**D-25b-8 — build level.** The 3DS game code was compiled at -O0 (no build type): 34 ms of logic per VI frame in
Mandarine, 11.5 ms at -O2, now the default. On the PC, -O3 crashed in `T2R_DrawDecalQuad`: clang relies on the x86-64
rule that a global array of 16 bytes or more is 16-byte aligned, and the generated `gUnitQuadVtx` was not. It joins the
`ALIGN16` list in `gendata.py`. (Aligning every array breaks the game, as the note on that list says; measured again.)

**D-25b-9 — scripted runs on the 3DS.** `port/runtime/t2inputscript.c` holds the PC's `--input` parser, now shared, so one
script replays on both. New `turok2.cfg` keys: `input`, `env`, `skip_pak`, `start_mode`, `draw_from`, `capture_more`,
`capture_only`. The circle pad's Y sign was inverted (`-cp.dy`); it now matches `../turok/port/src/input_3ds.c`.

**Known 3DS defect (closed by D-26-1):** a dark dashed gap crossed the Acclaim logo (attract frames 1140-1500), absent on the PC.

## 2026-12-22: todo-27/28/29 — the game builds no display lists

**D-28-1 — what went.** `gDList`, `Gfx`, `include/gfx.h`, `include/gbi_t2.h`, the RSP task's list, FIFO, yield and
microcode fields, the static display lists' declarations, `port/tests/gbi`, and the N64 `#else` branches that wrote
commands (AutomapDraw, CCamera, ModelSweep, CEngineApp). The vm2 twins (compiled, never linked) take the bodies vm1
already had. The interpreter's switches in the PC program (`T2_NATIVE_GBI`, `T2_DLDUMP*`, `T2_DLCHECK`) have nothing left to
read and go with todo-30. A frame still sends one task, or two with the automap open: the task only times the frame.

**D-28-2 — the cache arena got the buffers back.** GfxPool_Alloc no longer allocates the display and line lists and the
32 KB RSP FIFO. `CFrameData` lost its list pointers; `m_nCacheLocks` (gEvenOdd) names the frame's set of cache locks,
which the N64 derived by comparing the list pointer with `gDisplayList0`.

**D-28-3 — `port/gen` and `port/gen-arm` must be regenerated when a struct inside a global changes.** `CFrameData` is
part of `gEngineApp`; with the old data its aliases (gScene, ...) pointed at the wrong bytes and the boot crashed in
`CPlayer__SetupActors`.

**D-29-1 — a mesh lives as long as the cache block it was decoded from.** Every block CCache frees goes through
`CCache__FreeData`, which calls `T2R_CacheBlockFreed`; the slot's mesh is handed to the owner ledger, so a draw staged
this frame still replays. In the golden run 10 of 14 level flushes found nothing left to do. The frame locks stay: they
no longer protect the renderer, but they order the evictions, and the game's timing depends on that order.

**D-28-4 — owner's decision, 2026-12-22: this branch does not keep the matched N64 build.** It is the PC and 3DS port;
the display-list code goes for good. The build had been broken here since `22592b47` (todo 1-17: 18 files with unguarded
`T2R_*` calls), and the ROM needs that
code, so todo-36 is closed as not applicable, not as passed. The census and the options:
docs/reviews/gbi-census-and-matching-decision.md.

**D-28-5 — owner's decision, 2026-12-22: `native-renderer` becomes `main` at the end.** Today's `main` (`0e190001`, also
tag `pre-native-baseline`) is first kept as a permanent branch with the matching source and `make verify`. Not before
todo 26-40 are done and the 3DS build has run on hardware, and only when the owner says so. Until then nothing from this
branch is merged into `main`.

**Gate:** `tools/check_no_gbi.sh [binary]` (comments may name N64 commands, code may not use them). Clean, source and binary, since todo-30.

## 2026-12-22: todo-30 — no display-list interpreter in the PC program

**D-30-1 — one window, ours.** `port/app/t2window.cpp` is the program's window (SDL3, OpenGL) and implements
`Ship::Window`; libultraship stays for archives, config, controllers and sound. Its Fast3D library is no longer linked, and
`offscreen_gl.*`, `testdl.c`, the interpreter's options and its `T2_*` switches are gone. `--no-window` draws with the
same renderer into a plain 640x480 window without the player's settings, so captures test the code the player sees. It is a
visible window and needs a display: run it on a private Xvfb, never on the user's screen.

**D-30-2 — what that costs.** The renderer needs a GL 3.1 compatibility context. macOS offers no such context, so the
Mac app cannot open its window until the renderer runs on a core profile; the Metal and D3D11 backends went with Fast3D.
Accepted for this branch: the targets are the Linux PC and the 3DS.

**D-30-3 — a run without `--draw` needs no GL.** Texture and mesh creates return no handle until `gfx_init` has run
(`gfx_is_live`); before, `--game --no-window` without `--draw` crashed on the first texture. Staging is off in such a run.

**D-30-4 — SIGINT/SIGTERM end the game loop.** libultraship's handler calls `exit()` inside the signal handler, which
deadlocked against the game's threads: runs outlived their `timeout` by 40 minutes. The first signal now leaves through the
loop (exit code 128 + signal); a second one, or 5 s without an exit, ends the process without saving the config (for
example while the first launch's controls box is open). Without `--game` the signal ends the process at once.

**Gate:** `tools/check_no_gbi.sh <binary>` clean. **NOT_TESTED:** a real monitor and GPU, Wayland, high-DPI, physical
gamepads, file drop, sound with the window open, macOS, Windows.
**Open:** `t2audio_test --archive` passes, but with `--song N` it fails (rc 1): songs 0 to 6 come out nearly silent. The game itself
produces sound in every second of a 1500-frame run; whether its music is right was not checked.

## 2026-12-22: the data image is not 16-byte aligned, and the compiler must be told

**D-30-5 — `DATA_ALIGN4` on 132 `extern` array declarations.** The x86-64 ABI lets a compiler assume that a global array of
16 bytes or more is 16-byte aligned. The game's data keeps its N64 addresses (gendata.py), so 128 arrays were not, and
clang (-O2 and -O3) read some with aligned SSE instructions: any draw with a blend state set (`gBlendState_m_Color`) crashed, first
seen at frame ~7500 of the attract sequence. Moving the arrays is no option, since the game relies on neighbours (todo 25).
The same cause made the unit quad crash at todo 25; that one symbol stays in `ALIGN16`.
**Gate:** `tools/port/check_align.py <build dir> <binary>` compares what clang assumes with the linked addresses.

## 2026-12-22: todo-26 — the 3DS matches the PC, starts a game, and fits an Old 3DS's memory (emulator)

**D-26-1 — picture parity.** Six causes, one commit each: draws after a depth clear were forced to write depth (a Turok 1
workaround; the logo gap), the cut-out threshold (0xC0, now the PC's 0.19 with opaque survivors), no back-face culling, 2-D
pixel-centre ties, geometry between the eye and the near plane, no mip chains. At 400x240, slider at 0, sound off, the mean
error against the PC is at most 0.17 in the intro frames measured, 0.42 at frame 5700; it was 1.2 to 5.9.

**D-26-2 — a new game crashed the 3DS.** `Controller.c` released the pak lock at "the state byte's address + 8", its N64
neighbour. The 3DS had the two the other way round: GCC reorders file-scope variables. The lock is now named: that
is the fix. The data image is also compiled with `-fno-toplevel-reorder`, which keeps the order but not the distances (the lock is 4
bytes from the state byte on ARM, 8 on the PC). A text search found no other live code that depends on a distance. A send to a bad message queue now stops with the queue and the caller.

**D-26-3 — the heap split is this game's own.** ../turok's reserve (10 to 16 MB of main heap) fits a game that keeps its heaps in a
40 MB .bss. This one needs 19 MB of main heap: with an Old 3DS's memory it stopped at boot, out of memory. The reserve is now
26 to 32 MB. No emulator run had shown it, because Mandarine gives a .3dsx 96 MB; `-DT2_EMU_OLD3DS=ON` takes the difference
away. The Old 3DS figure is 64 MB minus the image, which is what ../turok's console logs add up to.

**D-26-4 — hardware scripts are ported and locked.** `tools/hw_*.sh` from ../turok; `hw_guard.sh` is unchanged and refuses until the
owner creates `run-data/HARDWARE_ALLOWED`. Runbook: docs/port/3DS.md.

**Open:** warp 7602 shows three floor objects only on the 3DS (about 160 pixels, cause unknown).
**NOT_TESTED:** a console; the memory of later levels; sound, live input, stereo, split screen.

## 2026-12-22: todo-31 — the switches are gone, and what they measured

**D-31-0 — compare a native frame with the baseline's NEXT drawn frame.** The GBI binary shows a picture one drawn frame
late: native 3001 matches baseline 3005 at MAE 0.85, and baseline 3001 at 5.95. Same-number comparisons are only right while
nothing moves, so older MAE figures for moving attract frames are too high (3601: 11.94 by number, 1.44 paired). The
idle gameplay frame 13201 is not affected.

Measured on 28 paired frames, 15 attract (1203-5404) and 13 gameplay with walking and turning (12602-16203). Mean MAE and share
of exact pixels against the GBI binary:

| arm | attract | gameplay | frames better / worse |
|---|---|---|---|
| all off (before) | 0.8989, 64.78% | 0.5798, 69.80% | |
| fog and shade bytes (`QFOG`+`QLIT`) | 0.8988, 64.80% | 0.5774, 70.30% | 10 / 0 against all off |
| + `LITTRUNC` | 0.8961, 65.32% | 0.5755, 70.53% | 18 / 3 against the row above |
| + `TEXGENTRUNC` | 0.8988, 64.80% | 0.5774, 70.30% | 2 / 5 |
| + `SKIN_MESH` | 0.8804, 64.90% | 0.5774, 70.30% | 8 / 0 |
| + `LITZERO` | identical | identical | 0 / 0 |
| **shipped** | **0.8775, 65.44%** | **0.5755, 70.53%** | 19 / 3 |

**D-31-1 — fog factor, GL shade and CPU shade are cut to bytes as the interpreter cut them.** The three frames where the
CPU truncation scores worse (5404, 13203, 13503; by 0.0009-0.0033) lose nothing real: the pixels that change belong to the
weapon, and the baseline does not show the weapon there. It drops the depth clear before the weapon, so the weapon
disappears into a near wall; we keep the clear, as the N64 does (todo-12). In 5404 exact pixels rise from 60.83% to 61.71%. How often it scores better depends on
the route: on the reviewer's 30 gameplay frames, mostly facing a wall, it was worse on 22, by at most 0.004, again mainly weapon
pixels where the baseline has no weapon.
The 3DS shares the CPU shade. Its shader does not truncate fog or GPU shade; there the values stay in float up to the TEV.

**D-31-2 — a zero light direction gives zero.** No captured frame changes. It keeps a NaN out of the PICA.

**D-31-3 — one path for skinned models, and it culls.** `T2_SKIN_MESH` looked better only because retained meshes cull back
faces and dynamic draws did not: single triangles showed on the creature's head and hands (frame 3001, 2126 pixels, mean
error 14.0 there against 0.31). `tgfx_draw_dyn_mvp` now culls by the material's flag, and the arm went: the 3DS never had it (it would
have dropped the models). `tgfx_mesh_create_f` and `tgfx_mesh_update_verts_f` stay in the GL backend with their selftest,
unused by the game, for the performance pass. The C3D dynamic draw culls the same way (it dropped
the flag to follow the old GL draw). `T2_TEXGENTRUNC` was worse on 5 frames and better on 2, so the generated texture coordinate stays in float.

**D-31-4 — falsifiers without switches.** `t2_vp_harness planted` stages both views under one rect and must find view A
empty; the zero-direction test computes the bare 0/0 next to the guard; the shade test counts the rows that rounding would fail.

**D-31-5 — two more, found in review.** `T2_NOTRANS` (it skipped the translucent pass) and `T2_LEGACY_BATCHKEY` (an older sort key) were
read by the game source, where the gate did not look. Both are gone and the gate reads `src/us` now.

**Gate:** `tools/check_no_switches.sh`.

## 2026-12-23: todo-33 — the whole game against the old build

**D-33-0 — method.** One scripted run plays the game from a new game to the good ending (`fullrun.py --cheats-on 4`, 290,000 frames,
nearly every level). `T2_DET_LOG=1` in the interpreter build (`pre-native-baseline`) and in this one: 580,000 lines, identical. So
nothing in the game's own logic changed. Pictures: 144 moments, one every 2000 frames, each paired with the old build's next drawn frame (D-31-0).

**D-33-1 — nothing is cut at the near plane, only at the eye.** Two of the 144 pairs were wrong: standing against a wall, the player
looked through it. The meshes were cut at the near plane, 16 units from the eye; F3DEX2.NoN does not clip there and the RDP draws
what is nearer at the nearest depth. Todo-10 had left this open ("census decides") and the census never stood at a wall. GL now cuts at
`TGFX_EYE_W` and `GL_DEPTH_CLAMP` does the rest. The PICA has no clamp: the 3DS draws the part between the eye and the near plane as a
second piece with its depth pinned, for meshes as for dynamic geometry (D-26-1). It is rare in play: 2 of 1,529 frames of walking
through eight levels. Checked at the two places (levels 135 and 60): error against the old build 26.7 before, 1.8 now, and that is the weapon;
3DS against PC 0.003 and 0.079.

**What is left in the pairs** is the weapon at a wall: the old build lost it there, the N64 and this port do not (todo-12).

## 2026-12-23: todo-32, 34, 35, 37 — gates, playthrough, memory checker, swap

**D-32-1 — one command.** `tools/port/gates.sh <build dir>` runs every PC check (no display lists, no switches, alignment, self-tests,
five golden pictures) in about ten seconds on displays of its own, and builds first. A golden changes only together with docs/STATUS.md and its reason here.

**D-34-1 — the whole game with every frame drawn.** The route of D-33-0 in four parts, each drawing its own quarter: 290,000 frames, rc 0,
state identical to the reference of D-35-2 throughout, the good ending included. Built from `4a89afd0`.

**D-35-1 — the whole game under AddressSanitizer** (`T2_ASAN=ON`, the same route, 120 of every 1500 frames drawn, `T2_TEX_VERIFY` on: no
texture slot was ever stale). It found three bugs, none in the renderer, all older than it: a saved note read past its image, the note
name check read one character too many, and the menu poll callback was called without its menu. After the fixes the whole run ends with rc
0, no report and the state of the reference in D-35-2. Built from `4a89afd0`. The self-tests and a four-player match are clean too.

**D-35-2 — menus on a 64-bit host.** Eight more menu callbacks used N64 offsets (found in review). All views of `Menu` in `src/us/vm1` have
been checked against the struct since; `PakMenu_IsSavePortalMenu` and `PakMenu_GetPort` still have N64 offsets, and no caller; other modules were checked by the port's own `n64viewcheck.py` rounds, not again here. These fixes change the game's state against the old build:
2,460 of the 580,000 lines, one actor hash while a save portal is open. The old build with the same fixes in its menus gives the new
build's state in all 580,000 lines, so the reference for D-34-1 and D-35-1 is that one, not the plain `pre-native-baseline`.

**D-37-1 — swapping no longer blocks.** The note about `SDL_GL_SwapWindow` hanging under Xvfb is out of date: 900 frames with real swaps end
with rc 0, with the window and with `--no-window`. `T2_NO_SWAP=1` is only faster. The swap interval is 0; tearing and pacing on a real
monitor are NOT_TESTED.

## 2026-12-23: todo-40 — cross-check with ../perfect-dark-native

All 15 pitfalls of its `docs/lift/turok-hal.md` section 4 apply here. Thirteen are handled in the code (checked by reading, not by our
notes); two are partly open: P11 (stereo) and P12 (the cost on an Old 3DS), which need a console.

**D-40-1 — what it found: textures were uploaded again every second frame** (its render-api section 5.8: load once). Fixed by giving a
texture the life of its cache block, as D-29-1 did for meshes. 2,332 uploads in 400 frames before, 68 after.

**Still open from the cross-check, to look at on a console, in this order:**
1. Cut-out threshold: a blue rim on leaves (D-26-1).
2. Stereo: the game culls for one eye, so things may vanish at the edge of the other. Slider up, turn slowly.
3. Streaks on walls with a texture repeated many times: PICA coordinates have 24 bits, and Mandarine does not show it.
4. A viewport partly off the screen is made smaller, not moved (`gfx_citro3d.cpp:427`). No such viewport has been seen.

**Sources adopted** (PDN = ../perfect-dark-native, PD = ../perfect_dark):

| ours | from |
|---|---|
| todo-9 deferred release | PDN render-api 5.8, turok-hal P6; PD 3ds_native_gfx_spec 9.2, 9.3, 9.8 |
| todo-10 near clip | PDN D16, D56, turok-hal C-06; PD `gfx_pc.cpp`. Corrected by D-33-1 |
| todo-11 render modes | PDN D64, render-api 5.4, 5.7, 5.12 |
| todo-12 depth clear by rectangle | PDN D65, render-api 5.2, 5.3, P9 |
| todo-13 to 15 textures, HUD, effects | PDN D65, render-api 5.4, 5.7, 5.8, 5.12 |
| todo-16, 17 views, retained lists | PDN render-api 5.2, D84, P2, P6, P12 |
| todo-18, 21 decoder, combiner table | PDN render-api 5.5, recipes 0.5, D64, D65, D67, D68, P7 |
| todo-22 to 24 3DS backend, flushes, heap, capture | PDN turok-hal; PD `gfx_citro3d.cpp`, `pdgfx_c3d.cpp`; vault: 3ds-adaptive-linear-heap |
| todo-26 memory cap in the emulator | PD (`PD_EMU_AVAIL_CAP_KB`), through the vault note on the Old 3DS boot fit |
| todo-26 hardware scripts | ../turok, which has them from PD |
| texture slots (D-40-1) | PDN render-api 5.8 |

## 2026-12-23: split screen, played for real (closes todo-16's NOT_TESTED)

**D-16-L1 — multiplayer had never run in the 64-bit port, so the fixes below are to the port, not to the renderer.** All of them
crash or corrupt memory in the GBI baseline too:
- The "none" label lost its terminator in the generated data, because an address-only label sits inside the string. The menu then printed
  over the texts behind it. `gendata.py` now takes a string's own size when it is larger.
- The character menu's model record had only its N64 address. It is generated now and translated in `Menu_Construct`.
- Pointers cut to 32 bits: `MenuModel_DrawSelected/Unselected`, `CharacterMenu_SelectCharacter`, `NameEntryMenu_Confirm`.
- N64 offsets into `Menu` and `CPlayer`: `StatsMenu_SaveProfile`, `StatsMenu_Done`, `FinalScoreMenu_Poll`; the pause menu's resolution
  text was written next to its field.

**`port/gen` and `port/gen-arm` must be regenerated**, after a build has rewritten the `hostified/` files. With old data the character
menu reads address 0.

**D-16-L2 — the renderer needed no change.** Compared with a copy of the baseline that has the same fixes and the same input script: the
game state is identical in every frame (two and four players; blood lust and team blood past the end of the 10 minutes, frag tag, which
has no time limit by default, for 44,000 frames). Pictures at 640x480 against the baseline's next drawn frame: two players 0.20-0.29, four players 0.24-0.29, the same in
both halves of the picture; 0.59 on the join screens (text edges). The 3DS with an Old 3DS's memory against the PC at 400x240: 0.10-0.13, at most 3 pixels off by more than 16. It used 18.8 MB
of its 27 MB main heap, and 8.3 MB of 27.6 MB linear.
**Known differences from the baseline:** a fired bolt is lighter in its first frame (cause not looked for), and a weapon stays visible close to a
wall (D-31-1).
**NOT_TESTED:** multiplayer sound, real controllers 2 to 4 (the 3DS has none), the save of a multiplayer profile to a pak.
