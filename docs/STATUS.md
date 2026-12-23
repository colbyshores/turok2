# Native renderer migration status

Paused: 2026-12-17
Phase: 1 (native renderer imported and running on PC; visual parity in progress)
Branch: native-renderer (baseline tag: pre-native-baseline, no commits yet — all work in working tree)
Reference: ../turok (read-only) at 2588b7f7 (todo-22 import HEAD; the PD lift doc
pins the older 21b8154d, and the previous pin here, f31efd7, was stale)
Baseline parity capture: /tmp/t2out/base.ppm (600-frame headless run, frame 301 legal screen)
Current goldens (since todo-31; sha256, first 16 digits). Recipe: `--game --draw --no-window --pak-blank --skip-pak-check`,
`T2_NO_SWAP=1`, `T2_DRAW_FROM` three frames before the shot.

| frame | input | sha256 |
|---|---|---|
| 13201 | `START@4400 A@4500 A@4700 A@4800` | `9c54af2c17406c8f` |
| 13201 with the map (file `.13202`) | the same and `L@13100` | `84a32282859d3636` |
| 1201 | none | `073992ab0167e524` |
| 1801 | none | `8fa97b79ec5e352c` |
| 2101 | none | `b781d2fd7d1de3ca` |
| 3DS 1201 / 1801 / 2403 in Mandarine | none | `438d7f216733defb` / `167ce76410092201` / `2870e835b4a27b34` |

Superseded: `4525fa3e...` and everything older. Compare with the GBI binary's next drawn frame, not the same number (D-31-0).

## Environment
- Build dir: /tmp/t2build (target: turok2), local toolchain: /tmp/t2sys
- Build env:
  - PATH=/tmp/t2sys/bin:/tmp/t2sys/root/usr/bin:$PATH
  - CPATH=/tmp/t2sys/root/usr/include
  - LIBRARY_PATH=/tmp/t2sys/root/usr/lib/x86_64-linux-gnu:/usr/lib/gcc/x86_64-linux-gnu/13
  - LD_LIBRARY_PATH=/tmp/t2sys/root/usr/lib/x86_64-linux-gnu:/tmp/t2sys/root/usr/lib/llvm-18/lib:/usr/lib/gcc/x86_64-linux-gnu/13
  - ninja -C /tmp/t2build -j8 turok2
- Headless captures: `DISPLAY=:601 T2_NO_SWAP=1 T2_DRAW_FROM=13198 T2_SHOT=... T2_SHOT_EVERY=13201 ... --frames 13205`
- Baseline build: /tmp/t2base_build/app/turok2
- Never use DISPLAY=:1 (see AGENTS.md)

## Completed
- Imported renderer into port/include, port/src, port/src/gl, port/fast3d; port/cmake/native.cmake target t2_native linked into turok2.
- Patched port/fast3d/gfx_opengl.cpp and SDL3 window backend port/fast3d/t2_window_sdl2.cpp.
- Added native bridge/app: port/game/t2native_render.c, port/native/t2native_app.c, port/native/t2_render_globals.c, port/include/t2model.h, t2native.h, t2native_app.h.
- Implemented frame begin/end, matrices, projection, lights, fog, viewport/scissor, fill/clear, texture decode (CI8, CI4+RGBA16, CI4+IA16, RGBA32, RGBA16 mip, I4 mip, HUD I4/RGBA16+I4 mask/I8), HUD tile/fill, decals, dynamic tris/fills, model packed-stream decode, static mesh cache, skinned bone transform, CPU lighting/shade.
- Converted game rendering paths to native bridge across Render, Texture, CCamera, CScene, CGameObjectInstance, DLightsLoad, ModelSweep, Hud, CEngineApp_engine, CPlayer, CParticle, CEmitter, Trail, AutomapDraw, Video, MenuItem, Cinema, CCache (partial debug paths).
- Fixed GL thread context switching; native captures render (previous issue: black frames).
- Fixed ASAN cache[32] overflow via relative-offset T2ModelPart descriptors and 64-entry caches.
- Fixed ModelSweep missing v->pos assignment.
- 42-row combiner table port/src/t2_cc_selectors.c (TGFX_CC_T2_36..41), render modes TGFX_RM_T2_27..30.
- Todo 13 (texture parity): CI4+IA16 baseline LoadBlock clamp is DEFAULT-ON and generalized to every fmt-3 bank
  (h_eff = min(h, 2048/w): 64x64->32, 128x32->16, 32x128->64); opt out with T2_FULL_IA16=1 or T2_BASELINE_IA16=0
  (T2_BASELINE_IA16=1 keeps its old meaning). HUD kind-1 NULL-mask hole closed (decode fails instead of uploading
  uninitialized mask bytes). Kinds 4/5 mip chains: documented DEFER (zero US ROM assets, baseline forces base mip,
  HAL has no mip API). Selftest TUROK_SELFTEST=tex (35 checks). See docs/decisions.md todo-13.
- Phase 0 docs created: AGENTS.md, docs/decisions.md, docs/migration-switches.md, docs/inventory/*, docs/reviews/.
- Captures: /tmp/t2out/nat600.ppm, /tmp/t2out/nat_game.ppm.13201.ppm; baseline title /tmp/t2out/base600.ppm, gameplay /tmp/t2out/base_game.ppm.13201.ppm.
- Todo 18 (HAL Phase 2 decoder unification): the two packed-stream decoders (static `t2_part_mesh`, skinned
  `t2_stage_skinned_part`) and the two scanners (`T2Model_PackedLength`/`PackedVertexCount`) now share one opcode-step
  parser `t2_op_step` and one decode core `t2_packed_decode` (port/game/t2native_render.c). `TGfxVtxN64.flag` bone
  overload removed (flag=0 pad; GL ignores, C3D overwrites w=1). Level-reload flush at frame-begin on the
  `(gScene.m_nLevel, gScene.m_pLevelHeader)` pair OR a `gFrameCountGameplay` decrease (catches same-index reloads),
  plus a bounded LRU backstop `T2_GEO_SLOT_MAX 8192`; released owner tokens freed at the next frame-begin. Shade/transform
  count keyed on load-source lineage (shade = load events, not loads+mods). int64 UV stays unclamped in the core; the
  int16 clamp lives only in the static map (D-1 documented divergence). No matched-C edit. Selftest TUROK_SELFTEST=decoder
  (46 checks). Goldens byte-identical: default/NOSHADOW/NOMESHCACHE = 4525fa3e..9d3d (MAE 0.5602), NOSKIN = bbce72e6..4845,
  NOLITVERT = a93bb585..3d64; census tri_skip=0 unknown=0; force-reload flush pixel-neutral. See docs/decisions.md todo-18.
- Todo 19 (HAL Phase 3a retained FLOAT skinned mesh, `T2_SKIN_MESH` default OFF): HAL meshes carry a vertex-format
  tag (0 s16 / 1 float `TGfxVtxDyn` alias); atomic `tgfx_mesh_create_f`/`tgfx_mesh_update_verts_f`/`tgfx_mesh_format`
  with `(hash,fmt)` dedup and owner-ledger-aware rollback; every s16-stride reader fmt-guarded; clip/project paths
  fmt-aware sharing one CPU uv expression (`turok_uv_cpu`); CLIPCENSUS per-format with `fmt=` tags. Game bridge:
  skinned geo slots (kind-tagged, pointer+hash persistent key WITHOUT light bytes, per-frame {frame,ctx} claim,
  decode only on slot miss, TEXGEN/ni<=0 carve-outs before slot work, owner-aware rollback). Goldens byte-identical
  with the arm off (4525fa3e / bbce72e6 / a93bb585); A/B `T2_SKIN_MESH=1` frame 13201 differs by exactly 1 px
  (562,368, max delta 4, PSNR 93.15) — arm stays OFF, mesh-vs-dyn near-clip/cull policy is a separate todo. rev4 verification: goldens re-captured byte-identical, forced flush (`T2_GEO_FORCE_RELOAD=4003` -> `[geocensus] flush frame=4003 why=force slots=244`) pixel-neutral on the skinned arm (capture 13201 byte-identical `708eec033515d3d1`; dedup-hit stale-buffer fix), ASAN re-run clean.
  Selftest `TUROK_SELFTEST=skinmesh` (62 checks: + mesh-live leak baseline, + expanded uv vectors) + full suite PASS; census frame-1378 A/B decode 110->0,
  shade 4228->3479; force-reload leak probe bounded; ASAN clean (selftest + 1500-frame boot). UNTESTED in vivo:
  fmt-1 near-clip straddle path (fmt=1 census zero at benchmark frames), claim ctx-conflict (ctxconf=0 in vivo);
  C3D float-format contract documented only (no C3D source in repo). ★ todo-22 correction: that
  parenthetical was true when todo-19 was written and is now STALE — the C3D/PICA backend and
  `tgfx_mesh_format` DO exist in this repo since todo-22 (`port/src/tgfx_c3d.c`,
  `port/fast3d/gfx_citro3d.cpp`, vendored `lib/citro3d`, built by `port/cmake/c3d.cmake` as the
  `t2_native3ds` archive). What is still true: the fmt-1 `TGFX3DS_VF_MESHF` attribute path is
  UNIMPLEMENTED (todo-22 imports the backend at its own fmt-0 vertex layout and leaves the fmt-1
  attribute variant to todo-23), so it stays NOT_TESTED and deferred to T23-T25. See
  docs/decisions.md todo-19 / todo-22.
- Todo 20 (HAL Phase 4 CPU lighting / TEXGEN, five arms all default OFF): mode-0 CPU shade split into a pure
  `t2_skin_shade_mode0` with an integer-accumulator arm (`T2_LITTRUNC`) — measured 2177/921600 samples change by
  exactly ±1 and MAE 0.5602 -> 0.5605, i.e. marginally WORSE, so it does NOT explain the ±1 shade residual.
  The two dead shader selects `u_qlit` / `u_qfog` are now armed (`T2_QLIT` / `T2_QFOG`) through new GL-visible
  accessors (the GL TUs cannot see `s_cfg`). `T2_QFOG=1` IMPROVES parity (MAE 0.5602 -> 0.5264, exactly-equal channel samples
  63.506% -> 66.855%; exactly-equal whole pixels 38.295% -> 44.857%) and is a measured candidate follow-up, NOT adopted. `T2_QLIT=1` is inert AT FRAME 13201
  ONLY (0 of 120000 material binds in that capture carry `TGFX_MF_LIGHTING`, so the shader lighting block never
  runs there; staging census: 6488 `flags=100f` + 3159 `100e` of 220090 skinned builds) — at attract frame 1201
  it changes 383 px / 1149 samples (max delta 1) and IMPROVES that frame's MAE 0.217173 -> 0.216825, so it is a
  second measured candidate, still default OFF. Texgen gains the baseline's S10.5 trunc on BOTH producers —
  shader (`u_qtexgen` + raw-scale `u_texgenMult`) and the CPU twin `turok_uv_cpu_texgen` in `clipv_uv`
  (`T2_TEXGENTRUNC`) — inert at 13201 ONLY: at attract frame 1201 it changes 7609 px / 14965 samples
  (max delta 3, a centred 312x109 band = the reflect-map attract element) and the frame MAE goes
  0.217173 -> 0.217429, i.e. slightly WORSE, so the plan's E4 criterion (require the MAE to DROP on a
  reflect-map-on-screen scene) FAILS, the arm stays OFF and the trunc's unmodelled tile shift/shiftt + tile
  origin + raw-scale mapping are open to investigate. (The earlier "attract 201/601/1201 identical /
  pixel-untested" reading came from a capture script that dropped its env arguments and measured
  default-vs-default; script fixed, numbers re-measured — docs/decisions.md todo-20 rev6.) Frames 201/601 are
  byte-identical with the arm on and are the same image as each other. Vault
  `10-projects/turok/findings/texgen-reflection-map-seam.md` covers the 13201/w0/w2000/w6000 inertness only.
  Zero-direction light arm `TUROK_NATIVE_LITZERO` (inert at 13201 and 1201): the DEFAULT already matches the
  baseline — both `turok_normalize3` and `Interpreter::NormalizeVector` (interpreter.cpp:1368-1373) do
  `v[i] /= s` with no zero guard, so a zero direction publishes NaN in both; arming writes an exact zero, an
  INTENTIONAL C3D-readiness divergence, not a parity fix, and arms only when a comma-separated word equals "1" (`turokEnvHasWord` splits on commas and matches any word, so `1,2` arms it; scalar `0`/`2`/`7`/garbage/unset leave it off). Interpreter
  dirty-flag comments corrected against `interpreter.cpp:1466` / `:2242-2282` / `:2285-2288`. Mode-1 renormalize-to-127
  exempted by measurement (throwaway skip-renormalize capture byte-identical) but shown load-bearing by a host
  int8 residual study (89.14% of near-unit normals change, mean 2.65, max 7). Goldens byte-identical with every
  arm off (4525fa3e / bbce72e6 / a93bb585 / 708eec03), re-captured after the rev6 fixes. Selftest
  `TUROK_SELFTEST=lit` (5 + 45 checks: the shade sweep denominator is now a true 256x3 = 768 samples) + full suite
  PASS; `t2_vp_harness` all modes rc=0; warning parity vs pristine measured with each file's own
  compile_commands.json command (tgfx_common.c 26/26, t2native_render.c 3/3, turok_env.c 0/0); full clean
  rebuild 0 errors. NOT_RUN: `make verify`
  (no matched-C files touched), ASAN. See docs/decisions.md todo-20.

- **todo-21 (HAL Phase 5) — the combine selector table is now GENERATED from the ROM, with a drift selftest and an
  emit census.** `port/src/t2_cc_selectors.c` is produced by `tools/gen_cc_selectors.py` (stdlib-only; `--check`
  fails on drift, `--write` regenerates, `--rom baserom.us.z64` re-derives every raw word with a delay-slot-aware
  mini-emulator) from `Render_SetCombineMode` (VMA 0x207A70 = ROM 0x8670, 42 cases, jump table of 42 distinct
  targets at ROM 0xA5E10). **One shipped-table defect, and it is the only row the regeneration changed: row 30.**
  **(1)** case 30 has no `jr $ra` and falls through into case 31, so it emits TWO `G_SETCOMBINE` entries and the last
  write wins — the table stored the DISCARDED word (`d_rgb` slots PRIMITIVE instead of ENVIRONMENT); row 30 now equals
  row 31 and the discarded word is kept as `g_turok_cc_discarded30` for the selftest. Two further rules are
  requirements on the **generator/decoder**, not shipped defects — the old table already held the right values, but a
  naive re-derivation would not: **(2)** every case puts its second word in a DELAY SLOT (three emit shapes), so a
  delay-slot-blind decode loses 9 of 42 second words; **(3)** an rgb `d` slot of 7 is libultra's `G_CCMUX_0` (31)
  truncated into the 3-bit field, NOT `G_CCMUX_COMBINED_ALPHA` (also 7) — 18 rows carry a raw 7 there and the old
  table already normalized all 18 to 31; the rule is derived from the field width, never hardcoded.
  `TGFX_CC_MODULATERGBA` renamed to `TGFX_CC_T2_35`: libultra's pairs are `G_CC_MODULATERGB == G_CC_MODULATEI`
  (`TEXEL0,0,SHADE,0, 0,0,0,SHADE`) and `G_CC_MODULATERGBA == G_CC_MODULATEIA` (`TEXEL0,0,SHADE,0,
  TEXEL0,0,SHADE,0`) (gbi.h:481-485), and the ROM's case 35 is NEITHER — it is the kind-4/5 two-tile LOD blend
  `(TEXEL1-TEXEL0)*LOD_FRACTION+TEXEL0` with alpha = prim.a (not `TEXEL0.a`); the symbol had zero references, and the
  S10 HUD comment claimed a dependency that does not exist. New `TUROK_SELFTEST=recipes` (`T2R_CcSelectorsSelftest`,
  990 checks PASS) re-decodes the pinned raw words with an independent C implementation and pins the case-30
  fall-through, the 18-row `d == 7` set, id 35's formulas, the TEXEL1/LOD_FRACTION row sets AND their exact selector
  slots (scanned over all 16 positions: rgb a,b,c,d of both cycles, alpha A,B,C,D of both cycles), and the setter
  round-trip; `_Static_assert` pins the enum numbering. New `T2_CCMENSUS` (value-parsed, inert by default,
  pixel-neutral) prints all 42 rows at exit: `set` counts every write of an id into `R.combine_id`, repeated
  same-id `T2R_SetupMaterial` writes included — only `Render_SetCombineMode` callers apply the `gCurrentCombineMode`
  early-out. Frame 13201 emits **16/42** ids (134 621 writes, 0 out-of-range), attract 1201 emits 10/42; **id 34 IS
  reachable** (`T2R_DrawShadowQuad` :2637 call at :2642, `T2R_DecalBegin` :3069 call at :3074 — 309 writes), so the
  unreachable set is 30/31/38/39 only, correcting the research report.
  **DEFERRED `NOT_TESTED`:** the TEX1/`LOD_FRACTION` second-tile LOD level — `Texture.c:126-146` computes `level` then
  discards it, `Texture_Load` ignores it, the US ROM has no kind 4/5 assets (`{0:1831,1:3,2:1,3:4}`) and the census
  shows ids 35/36/37 never emitted, so no capturable scene can falsify an LOD model. Goldens byte-identical:
  default/NOSHADOW/NOMESHCACHE `4525fa3e`, NOSKIN `bbce72e6`, NOLITVERT `a93bb585`, `T2_SKIN_MESH=1` `708eec03`,
  attract 1201 `1e6cd146`. NOT_RUN: `make verify` (no matched-C files touched), ASAN.
  **rev2 (verifier APPROVED-WITH-CONDITIONS):** the claims above were re-measured — the shipped table had ONE defect
  (row 30), not three (the delay-slot and `d == 7 → 31` rules are generator/decoder requirements; the old table
  already held those values); `set` counts every `R.combine_id` write including repeated same-id material writes; the
  TEXEL1/LOD predicates now scan all 16 selector positions and pin `(row, slot)` occurrences (990 checks, row sets
  unchanged); stale line refs corrected. Goldens re-captured byte-identical. See docs/decisions.md todo-21 rev2.

- **todo-22 — HAL Phase 6: C3D/PICA backend + 3DS shaders imported into CMake (COMPILE-AND-ARCHIVE
  ONLY).** Vendored `lib/citro3d` (devkitPro/citro3d v1.7.1 / `9f21cf7`, zlib, PROVENANCE kept) and
  imported the reference backend at `../turok` `2588b7f7` (MIT `port/fast3d/LICENSE.txt`, Emill /
  MaikelChan; T2 root is CC0, T1 root MIT, PD `docs/lift/turok-hal.md` §0 rules the Turok HAL the
  owner's own work / MIT). New build system: `port/cmake/c3d.cmake` +
  `port/cmake/toolchains/devkitarm-3ds.cmake`, and `port/CMakeLists.txt` now branches on
  `T2_BUILD_3DS` (host include order untouched; the `T2_ASAN` block is `if(TARGET …)`-guarded, which
  also fixes the pre-existing `-DT2_ASAN=ON -DT2_BUILD_GAME_LIB=OFF` configure error).
  Targets: `t2_citro3d` (51 TUs, citro3d's own flags), `t2_c3d_shaders` (picasso + bin2s, both
  `.shbin`, both generated headers as real OUTPUTs, both `.o` as real target sources),
  `t2_native3ds` (13 TUs + the 2 shader `.o`, STATIC). Measured: `ninja -C /tmp/t2build_3ds
  t2_citro3d t2_c3d_shaders t2_native3ds` rc 0; host `ninja -C /tmp/t2build -j8 turok2
  t2_vp_harness` unchanged (no host TU recompiles — no host source is in the delta); host selftests
  `TUROK_SELFTEST=clip,frame,dcr,vp` → 17/5/15/17 PASS; cross-configure needs no `-D` beyond the
  toolchain file and `T2_BUILD_3DS=ON`; V7 shader-regen gate passes end-to-end (regen + consumer
  recompile + `no work to do`). Undefined-symbol probe (§5.5b method, report-only scratch link) is
  down from the plan's 44 to **12**: 9 supplied by `-specs=3dsx.specs` and 3 `__real_linear*` by the
  `--wrap` triple — i.e. every source obligation is now owned.
  **Explicitly NOT claimed:** no link, no `.elf`, no `.3dsx`, no boot, no emulator run, no pixel
  capture (link is todo-25). The selftest extensions and the rect-scoped depth clear are
  compile-only / `NOT_TESTED` (`g_cfg_debug` is a stub). The 3DS record clip WAS zeroed on the 3DS arm
  then, so every 3DS record carried `esc = {0,0,0,0}` = CLIP-ALL; todo-24 has since removed that branch and
  both arms now snapshot `tgfx_get_viewport`/`tgfx_get_scissor`. See the todo-24 entry below and
  docs/decisions.md todo-22/todo-24.
 - **todo-23 — C3D T2 selector/render-mode classification, line expansion, F3DEX2 clip
   (COMPILE-AND-ARCHIVE ONLY, same scope as todo-22).** Source: only `port/src/tgfx_c3d.c` changed
   (+721/−40 by `git diff --numstat` as of round 5 — the figure moves each round; read it from the command; round 5 is comment-only, no behavior change); plus these two docs. Six fixes: **F1** TEV read-slot gating (`nread` = 1/2/3 by combine
   func, unread slots filled `GPU_PRIMARY_COLOR`) drops the C-stage const-collide 32→0 on its own
   (need_literal 46→10, splits still 19); **F2** mix-split guard excludes `C3D_S_PREV` (splits 19→18 and
   const-collide 0→1 — the survivor is the deferred 5-stage cc=35 cyc1 case, NOT_TESTED); **F3** render
   ids 27..30 wired into `c3d_mat_apply` (T2_27/29/30→XLU blend+no-dw, T2_28→TEX_EDGE_NODEPTH on the
   (blend,dw,at_en)=(1,0,1) TUPLE only — its cutout rule differs: C3D at_ref=0xC0 no force vs GL
   alpha>0.19→1-else-discard, device-verify/NOT_TESTED), `rendermode_cmp.py` 0 divergent of 32 (was 4),
   id-27 preset stays pinned (todo-11); **F4** `c3d_expand_lines` takes `evp[4]` via `c3d_pick_viewport`
   (400×240 fallback), C3D applies aspect/pillarbox vs GL (which divides immediately,
   gl/08_draw_dyn.inc:125-126), path dead both arms, width formula unverified, and **which arm matches the
   reference on the aspect axis is NOT claimed** (the `gfx_pc.cpp:1724-1728` citation an earlier draft used
   stays RETRACTED, but for the right reason now: `../perfect_dark/port/fast3d/gfx_pc.cpp` **does** exist
   (1.67 MB / 26,606 lines) and the `../perfect-dark-native/run-data/reviews/p1-b04/` copy is byte-identical
   to it, so "no such local file" was false — what holds is that the cited lines are texture-upload code,
   the file has **no** `LINE3D`/`gfx_sp_line3d` rasteriser at all, and its aspect step is
   `gfx_adjust_x_for_aspect_ratio` at `:19479`; `../perfect-dark-native/port/fast3d/gfx_pc.cpp` does not
   exist). `line_agree.py` mirrors the two C3D helpers but runs them at the **identity**
   drawstate (st_ao=0, asc=1, arat=1, afb=0, widescreen off), so its PASS is a shared-arithmetic check,
   **not** cross-arm parity, and it does **not** measure the 2-D divergence; **F5** CPU near-plane
   straddle clip IMPLEMENTED (compile-only): both transports cut straddling triangles on the shared
   guard-band plane `D=z+w*(1+GB)>=0` and re-submit survivors in OBJECT space (`c3d_clip_mesh_object` /
   `c3d_clip_dyn_object`), all-BEHIND drop, straddle fans via `tgfx_clip_fan_indices`. Guard-band
   direction stated exactly: on `D=0`, `z/w = -(1+GB)` and `z+w = -GB*w < 0`, so the cut plane is
   **outside** the hardware near boundary (`z+w=0`) on the **camera/near** side — **closer to the eye**
   than the hardware near plane (T2 near 16 → `D=0` at eye distance **15.9992132 < 16**), NOT
   farther/behind it — and the PICA clipper removes that sliver. A cut vertex is NOT "strictly inside" the
   volume (an earlier code comment had this backwards twice: first "strictly inside", then "farther from
   the eye"); the **predicate code itself was correct and is unchanged**. Census print
   `[tgfx3ds] near: strad=%d behind=%d btri=%d` — strad/behind count **draws** and are **disjoint** (a
   straddling draw whose cut survives nothing counts in `behind` only; it used to be counted in both),
   btri counts the wholly-behind **triangles** dropped inside a clipped draw and is credited before that
   survival test, so no dropped triangle is lost (counter order mirrored and checked on the host by
   `counter_order.c`: old `strad=1 skip=1`, new `strad=0 skip=1`, `btri=3` in both). The GL-style clip-space submission variant
   (float-x4 attr + `pre_xform` shader bool) is NOT taken (out of file set, unnecessary). **F5 LIMITATION
   (do not read as bit-identical to GL):** the float identity `mvp(lerp(A,B,t)) == lerp(mvp(A),mvp(B),t)`
   is exact, but the s16 path **requantizes** the cut vertex's x/y/z/s/t to int16, so the submitted mesh
   vertex is a bounded **approximation** of GL's float clip-space cut (≤0.5 object unit per axis, ≤1/64
   texel in s/t); the float dyn path has no requantization and is float-equal. Measured, not assumed:
   with the plane off the int16 grid the worst submitted mesh residual is −0.36990 against a derived
   tolerance of 0.5, the dyn residual is 2.2e-16. Separately, `cn` is a UNION (rgba bytes | int8 normal)
   and the cut lerps it UNSIGNED, so a LIT mesh's cut-edge normal is a **known defect** (walks the biased
   byte across the sign bit); left as-is (device-visible to change) and recorded NOT_TESTED. **F6**
   `fmt!=0` refusal guard comment names the missing float-mesh APIs deferred to todo-24. Three new
   selftests (`c3d_splitprev_selftest`, `c3d_fmtrefusal_selftest`, `c3d_nearclip_object_selftest`); the
   near-clip one now covers BOTH transports, initialises every field incl. `flag`, builds a true `D=0`
   vector via `mp[14]` (the old `(int16)(-(1+GB))` truncated to −1 and tested `D=+GB`, never the boundary),
   asserts the fan seam, and bounds the plane residual per transport. item-22 2-D-fill question RESOLVED:
   `tgfx_2d_fill` passes `TGFX_NULL` so the live path is always `TGFX_CC_PRIMITIVE`, textured T2_35 arm
   dead (gate: `grep -n 'c3d_2d_quad(' port/src/tgfx_c3d.c` matches the definition, the comment mentions
   and exactly **one call site** — one call site, not one grep line; filtering the definition and the `*`
   comment lines leaves exactly 1 line). Plan space corrected to
   42×32=1344 plans (2688 cycle-type), not 42×31/1302.
   Measured: cross configure with an **absolute** `-DCMAKE_TOOLCHAIN_FILE=$PWD/port/cmake/toolchains/
   devkitarm-3ds.cmake` (a relative one resolves against the build dir and fails — reproduced), then
   `ninja -C /tmp/phase7_impl4/build t2_citro3d t2_c3d_shaders t2_native3ds` rc 0 fresh (68 edges) and rc 0
   incremental (only the 2 pre-existing benign bin2s EOF-comment warnings; archives 51/15 objects, no
   link/.elf/.3dsx); `-Wall -Wextra` recompile of `tgfx_c3d.c` at **`-O0`** rc 0, 0 new warnings (only the
   pre-existing `any_stage` unused warning at `:2269`, which is still there); host
   `ninja -C /tmp/t2build turok2 t2_vp_harness` = no work to do
   (3DS-only change); `t2_vp_harness` selftests clip 17/0, frame 5/0, dcr 15/0, vp 17/0 PASS; host clip
   model `clip_model.py` **22 checks / 0 failures** (both transports, guard-band direction, fan seam,
   int16 requantization bound, object==clip parity affine + perspective); the near-clip C gate's
   arithmetic also RUNS on the host via a verbatim-extraction harness (`mk_near_harness.py`) — 24 checks
   PASS, unchanged from round 3; the new host checks `guardband_dist.c` (guard-band direction, 12 checks
   PASS), `counter_order.c` (near-clip counter order, 7 checks PASS) and `linefmt.c` (selftest status-line
   width: 187 as shipped / 260 pessimistic, which is why the `char line[192]` became `char line[320]`) are
   `gcc -Wall -Wextra` clean; `linefmt192.c` reproduces GCC's own `-Wformat-truncation` proof on the old
   192-byte destination ("output between 261 and 264 bytes into a destination of size 192").
   **NOT claimed:** no link, `.elf`, `.3dsx`, boot, emulator, or pixel capture; C3D selftests are
   compile-only in the target / NOT_TESTED (no hardware/Citra), and the mesh cut is an approximation of
   GL's, not bit-identical. See docs/decisions.md todo-23.
 - **todo-24 — C3D heap/FCRAM adaptive split, owner-ledger frame-order contract, split-screen clip flip,
   frame-locked capture (COMPILE-AND-ARCHIVE ONLY, same scope as todo-22/23).** Five workstreams, all compile-only:
   (1) **GPU cache coherency** — added the two missing CPU→linear flushes: `C3D_TexFlush(&t->tex)` after the
   RGBA8 tile in `c3d_tex_upload` (`tgfx_c3d.c:1085`) and a per-frame `GSPGPU_FlushDataCache(sVbo, ...)` at the
   head of `gfx_citro3d_end_frame` (`gfx_citro3d.cpp:1117-1125`, covers both eyes + bottom). Vault
   `3ds-effect-visibility-hardware-cache-and-uv-clamp.md` §2 + `pica200-out-of-range-uv-and-gpu-cache-coherency.md`
   §3; T1's fix is on UNMERGED branch `fix/3ds-effect-visuals` (30bf1822/cc01e452/ea325465), not T1 HEAD.
   (2) **Heap split** — new `port/src/t2_heapsplit_3ds.c` (strong `__system_allocateHeaps` lifted from T1
   `sys_3ds.c:51-159`, incl. the mandatory `mappableInit`) + pure host-testable `t2_heap_split_model` in
   `port/include/t2_heap_split_model.h`; the 9 `g_heap*` telemetry globals moved out of `t2_plat3ds_stub.c`
   (31→22). Host unit test: 6 checks (T1 vectors 8/16/~25/~124 MB + monotonicity + degenerate guard) PASS.
   (3) **Split-screen** — removed the `PLATFORM_3DS` zero-scissor branch in `tgfx_common.c` `turok_native_fill_state`
   so both arms snapshot `tgfx_get_viewport/scissor`; the old zero rect was CLIP-ALL on C3D. Host GL preprocessed
   output byte-identical → goldens unchanged by construction. (4) **Capture** — new `port/src/t2_capture_3ds.c`
   (top+bottom PPM writer, BGR8 swap + D-cache invalidate) + frame-locked bottom FB latch in `finish_render`.
   (5) **Owner-ledger frame-order contract** documented (stage→end_frame replay→finish_render latch/FrameEnd→
   `tgfx_native_end_frame` owner flush→next FrameBegin(SYNCDRAW)→retire drain); corrected the false "no
   `tgfx_resid_trim` call site" claim (callers `tgfx_c3d.c:451`/`:472`).
   Measured: cross `ninja -C /tmp/phase8_impl2/build t2_citro3d t2_c3d_shaders t2_native3ds` rc 0 (rev2 clean build,
   only the 2 expected `bin2s` warnings); `t2_native3ds` archive 15→17 members; host `ninja -C /tmp/t2build
   turok2 t2_vp_harness` no work; selftests `clip,frame,dcr,vp` → 17/5/15/17 PASS; heap model host test PASS;
   `-Wall -Wextra` on the touched files: new files clean, only pre-existing warnings (`any_stage` tgfx_c3d.c:2291,
   7× `%u` at gfx_citro3d.cpp:907, plus tgfx_common.c `:3337` `-Wmisleading-indentation` (`if (done) return;
   done = 1;`) and `:3103` `-Wunused-variable` `s_p1_diverge`). Undefined-symbol delta = 10 refs, all satisfied
   by the todo-25 link line.
   **NOT claimed:** no link, `.elf`, `.3dsx`, boot, emulator, or device capture (link is todo-25). Empty-scissor
   clip-all, both flush effects, bottom-capture stride, and Old-3DS `g_heapMainSize` are NOT_TESTED. See
   docs/decisions.md todo-24.

25. **todo-25a — the first 3DS link: the whole game cross-builds and links into an ELF and a .3dsx.**
    Link only: no boot, no emulator, no frame. `cmake -B /tmp/phase9_impl/build_3ds -S port
    -DCMAKE_TOOLCHAIN_FILE=<abs>/port/cmake/toolchains/devkitarm-3ds.cmake -DT2_BUILD_3DS=ON` then
    `ninja -C /tmp/phase9_impl/build_3ds` builds 383 ARM TUs (331 with `-fno-short-enums`; the 52 without
    are the vendored citro3d C + its 1 C++ TU — deliberate, see docs/decisions.md todo-25a) into
    `t2_citro3d`, `t2_native3ds`, `turok2_game`, `t2runtime`, `t2audio`, `t2asset`, `turok2_data`,
    `t2placeholders` and links `turok2.elf` + `turok2.3dsx`.
    Measured: `arm-none-eabi-size turok2.elf` = text 1899016, data 171952, bss 2626440 (dec 4697408);
    `file` = "ELF 32-bit LSB executable, ARM, EABI5 version 1 (SYSV), statically linked"; `nm -u` = 4
    symbols, all WEAK (`__register_frame_info`, `__deregister_frame_info` from crtbegin, `userAppInit`,
    `userAppExit` — libctru's crt0 calls both weakly, so a bare `main()` is legal); 0 undefined
    references, 0 multiple definitions (forced relink after deleting the ELF); `turok2.3dsx` starts
    `3DSX`. Link contract: the link line carries `-specs=<build>/t2_3dsx.specs` and NO devkitPro
    `-T`; `grep -c 3dsx.ld turok2.map` = 0; `__executable_start` = 0x100000 (an A symbol the stock
    3dsx.ld does NOT define — measured `grep -c` = 0 — so its presence proves the project script ran) and
    `etext` = 0x2baa58, exactly `.text 0x00100000 + 0x1baa58` from the map, so
    `IsCodePointer`'s [__executable_start, etext) covers all code (1 T symbol outside: `etext` itself) and
    0 D/B/R symbols fall inside it. `--wrap=linearAlloc,--wrap=linearMemAlign,--wrap=linearFree` yields
    `__wrap_linearAlloc`/`__wrap_linearFree` (no `linearMemAlign` alias: nothing calls it).
    Data: `tools/port/gendata.py` now supports a cross layout (`--host-target arm-none-eabi`,
    `--target-arg` for the sysroot/resource includes the devkitARM GCC driver keeps in its specs, `--nm`
    for `arm-none-eabi-nm`, and `_parse_args` drops the ARM `-m*` driver flags) and wrote `port/gen-arm/`
    (7 files) — the host `port/gen/` is untouched and still feeds the host build (`T2_GEN_DIR` cache =
    `port/gen`). ABI proof, same TU through both compilers: clang with the injected sysroot and
    devkitARM gcc 15.2.0 agree on void* = 4, long = 4, int = 4, double = 8, char unsigned = 1,
    `__ARM_ARCH` = 6, and enum = 4 ONLY with `-fno-short-enums` (gcc's default packs a 2-value enum to 1
    byte, clang's default is 4 — the two compilers disagree by default, which is why the flag is global).
    Census vs the host data: 1885 ARM vs 1893 host data symbols; the 12 host-only symbols are ALL display
    lists (`gRdpInitDL`, `gRspInitDL`, `sShadowQuadDL`, `sShadowQuadDL2`, `sTextureLoadDL_*`,
    `sDecalSetupDList`, `D_800AB0D8`) and no ARM object references any of them (`nm -A --undefined-only`
    on both game archives: host 0, ARM 0) — the ARM image has no GBI/Fast3D consumer; the 4 ARM-only
    symbols (`gEngineApp_m_Settings_unk180`, `sCCacheDesc_Header`, `sRegionNormal_y`, `sRegionNormal_z`)
    are extra alias views created because 32-bit pointers shrink some structs. Report deltas: pointer
    slots 4227→3886 (relocated 3086→2745, null 1118 = 1118, unresolved 23 = 23 — unresolved did NOT grow),
    display lists 11→0 for the same reason, `bss byte views given twice their N64 size` 24→25 (the doubling
    is unconditional in gendata: harmless extra zero fill on a 32-bit host).
    Host side unchanged: `ninja -C /tmp/t2build -j8 turok2 t2_vp_harness` rebuilt 272/272 (headers changed)
    and the five goldens are BYTE-IDENTICAL — default/NOSHADOW/NOMESHCACHE `4525fa3e96335656`,
    NOSKIN `bbce72e6cab8bfd2`, NOLITVERT `a93bb58560c73b15` (`/tmp/phase9_impl/gold/`, canonical
    `/tmp/phase4_impl/run.sh` recipe); selftests `clip,frame,owner,rendermodes,dcr,tex,vp,decoder,skinmesh,lit`
    → 17/5/15/17 + 15/675/35/46/62/5+45 PASS, swoosh OK, rc=0; `t2_vp_harness` rc=0. The three N64-side
    edits (`include/structs/controller.h`, `include/structs/level_actor.h`,
    `src/us/code/CStaticObject/CStaticObject.c`) preprocess BYTE-IDENTICAL to HEAD under the N64 macro set
    (`cpp -P -undef -lang-c -D_LANGUAGE_C -DF3DEX_GBI_2 -D__GNUC__=2 -DGAME_VERSION="us" -I. -Iinclude
    -Ius/include -nostdinc`, 0 diff lines on all three), so the matched-C input is unchanged.
    **NOT claimed / NOT_TESTED:** `make verify` did NOT run — `tools/sn64/` is absent from this checkout and
    `make verify` dies at the first asm rule (`src/us/asm/boot.s:26: Error: can't open macro.inc`), so the
    ROM SHA1 is unproven here and the preprocessor identity above is the substitute evidence. No boot, no
    Mandarine, no device capture, no pixel comparison on ARM (todo-25b/25c). The linker's
    `uses 32-bit enums yet the output is to use variable-size enums` warning is permanent and measured:
    devkitPro ships `crtbegin.o`, `libctru.a` and `libcitro3d.a` with `Tag_ABI_enum_size: small` while the
    game C needs `int`; the only two public citro3d enums (`C3D_ClearBits`, `C3D_TexEnvMode`) are bit-flag
    enums that appear in no struct and in no T2 source, so no exposure is measured — but the boundary is
    unaudited and belongs to todo-25b. `T2_SKIN_MESH` must stay OFF on 3DS: `tgfx_mesh_create_f` returns
    `TGFX_NULL` in `port/src/tgfx_mesh_f_3ds.c`, so there is no fmt1 claim. Temporary toggles added: none.

26. **todo-25b/c — BOOT_OK in Mandarine.** The 3DS image boots, runs the game loop and captures a correct frame
    (pak-warning screen, presented frame 330) with 0 unmapped accesses. Supersedes the pointer-slot counts of the
    todo-25a entry: the ARM data had a wrong record stride and lost 341 relocations, both fixed in `gendata.py`.
    Run: `tools/t2_emu_check.sh --capture-frame 330 --capture-out <file.ppm>` (needs the game archive, `T2_ARCHIVE=`).
    Jungle cutscene (skinned iguana, foliage, fog) matches the PC. Host goldens and all selftests unchanged. NOT_TESTED: hardware, Old-3DS memory, audio, input, stereo.
    See docs/decisions.md todo-25b/c.

- **todo-27/28/29 — the game builds no display lists; meshes live as long as their cache block.** Goldens unchanged on the PC
  and the 3DS. docs/decisions.md D-28-1 to D-29-1.
- **todo-30 — the interpreter is out of the PC program; one window (`port/app/t2window.cpp`).** `tools/check_no_gbi.sh
  <binary>` is clean. macOS cannot open the window for now (D-30-2). NOT_TESTED list: D-30.

- **todo-26 — the 3DS build matches the PC picture, starts a new game, and boots and plays 10800 frames with an Old 3DS's memory, all
  in Mandarine.** Runbook docs/port/3DS.md; docs/decisions.md D-26-1 to D-26-4. NOT_TESTED: a console.

## Active investigation (resume here)
1. Translucent floor/water mismatch: material flags=0x54c, comb=4, rend=1, prim (196,196,208,255),
   env (15,32,55,0), scale (8192,8192). Default frame diff mean ~8.52, quadrants
   [1.76, 1.93, 14.09, 15.24]; with T2_NOSHADOW=1 T2_NODECAL=1 mean ~7.38,
   quadrants [1.76, 1.93, 10.16, 15.66].
   Combine row 4: cycle1 RGB=(PRIM-ENV)*TEX0+ENV, alpha=TEX0.a*PRIM.a.
   Check TextureInfo format/frame/palette against ROM decoder and render-mode blending.
2. Skinned weapon/hand right side wrong (dark/white-gray vs baseline brown glove);
   T2_SKIN_NOTEXGEN produced byte-identical output. Positions truncated to s16,
   normals not transformed in all paths, pose hash re-decodes per draw.
3. T2R_DrawShadowQuad uses I8 16x16 shadow texture + T2R_DrawDecalQuad but currently worsens
   parity; keep T2_NOSHADOW until fixed.
4. Toggle findings: T2_NOHUD negligible; T2_NOSKIN worse bottom-right; T2_NODECAL no change;
   T2_NOMESHCACHE no change; T2_NODYN slight top-left gain; T2_NOTEXGEN no change;
   T2_NOFOG worse; T2_NOCULL no change; T2_NOLITVERT huge regression; T2_NOTRANS black translucent pixels.

## Open switches
- See docs/migration-switches.md (temporary debug toggles in t2native_render.c still need cleanup).
- **todo-31 — no switches left.** Fog and shade are cut to bytes, dynamic draws cull back faces (skinned models showed stray
  triangles), a zero light direction gives zero. docs/migration-switches.md, docs/decisions.md D-31.

## Blockers
- SDL_GL_SwapWindow blocks under Xvfb/Mesa/llvmpipe without T2_NO_SWAP=1; real display/swap validation pending.
- Split-screen/WS-H unsupported: CScene__BuildGeometryDisplayList is a no-op. The "no per-record viewport
  capture" half of this blocker is CLOSED — todo-24 made BOTH arms snapshot the staged viewport/scissor into
  every record, so per-record rects exist on 3DS too; what remains is the missing N-view display-list build,
  and the C3D per-record clip is compile-only / NOT_TESTED on hardware.
- Deferred alpha/shadow parity unimplemented (T2R_BeginDeferredAlpha stub).
- ASAN not rerun after descriptor/cache fixes; last working build T2_ASAN=OFF.
- 3DS Old-3DS linear-heap BUDGET is a todo-25 blocker (model arithmetic, not a device result): at
  `avail` = 25 MB the split grants `lin` = 12,451,840 B = 11.875 MiB, and the two fixed linear consumers
  booked before any texture is admitted are the C3D command buffer (4,194,304 B) and the streaming VBO
  (1,573,104 B) — ~6.4 MiB left, which cannot simultaneously satisfy the tex-pool `keep` of 10 MiB, its
  4 MiB floor and the 4 MiB span reserve. The split, `C3D_DEFAULT_CMDBUF_SIZE * 16`, `VBO_MAX_VERTS`,
  `C3D_TEXPOOL_RESERVE_KB` and `C3D_RET_RESERVE_KB` must be tuned together on hardware at todo-25.
  See docs/decisions.md todo-24 "Budget coherence".
- 3DS backend IMPORTED AND COMPILING (todo-22 import + todo-23 classification + todo-24 heap/flush/clip/capture,
  all compile-and-archive only): vendored citro3d 1.7.1
  + the C3D/PICA backend + both PICA shader pipelines build for ARM as static archives
  (`t2_citro3d`, `t2_native3ds` [17 members], `t2_c3d_shaders`). todo-23 wired render ids 27..30, gated TEV
  read-slots, excluded PREV from mix-splits, threaded the line viewport, and implemented the CPU near-plane straddle clip (object-space,
  mesh+dyn). todo-24 added the adaptive heap split + real `g_heap*` telemetry, the two missing GPU cache flushes
  (tex upload + streaming VBO), the split-screen zero-scissor flip, and the frame-locked capture writer — all
  compile-only. todo-25a CLOSED the link half: `turok2.elf` + `turok2.3dsx` link with 0 undefined
  references (see the todo-25a entry above). Boot and the pthreads
  question are closed (item 26). Still open: the device tuning of the heap budget. See the todo-22/23/24/25a entries in
  `docs/decisions.md` for the compile-only contract and the NOT_TESTED list.

## Next actions
1. Texture verification gaps left open by todo-13 (see docs/decisions.md todo-13): the 128x32/32x128 fmt-3 clamp
   shapes and the palette-cycling path (pass % palettes) are unexercised by the current capture harness - a warp
   that draws model 95 (bank 1665) and a scene that passes a nonzero batch pass to a palettes>1 bank would close them.
2. Rerun ASAN; update docs; commit on native-renderer.
