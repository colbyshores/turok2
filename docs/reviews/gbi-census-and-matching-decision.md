# GBI census, and the decision it needs (2026-12-22)

**Finding: the checklist assumes the matched N64 build still works on this branch. It does not, and has not since
commit `22592b47` (todo 1-17).** That commit replaced the display-list code of 18 files instead of gating it.

**Decided by the owner on 2026-12-22: option B (section 4).** Matching stays on `main`, which becomes a permanent branch
of its own when `native-renderer` takes over the name `main` at the end of the migration.

## 1. Census of the emitters

Method: every C file under `src/us` (209) preprocessed with the N64 macro set (no `TARGET_PORT`), counting stores to a
command's first word, whether through `Gfx`, `GFX_CMD` or a word pointer. Files that no longer preprocess were counted again
with empty stand-ins for the missing headers, because the failure cuts their text short. 66 stores are not graphics
(62 audio `Acmd`, 4 in `Color.c`) and are left out.

| Tree | Graphics commands, N64 arm | Files that no longer preprocess for the N64 |
|---|---|---|
| tag `pre-native-baseline` | 803 | 0 |
| `22592b47` (todo 1-17) | 47 | 18 |
| `3243e5c8` (todo 25) | 47 | 18 |
| uncommitted todo 27-29 (`a57e7f15`) | 0 | 22 |

- At HEAD the other 191 files preprocess to exactly the baseline's text. The 18 include a port
  header unconditionally (`t2native.h`; ModelSweep: `t2model.h`): CScene, ModelSweep, Trail, Hud, CCache, CPlayer, CParticle, CEngineApp_engine, CCamera, CEmitter,
  CGameObjectInstance, DLightsLoad, Render, Texture, AutomapDraw, vm1 Cinema (func_0040F240), vm1 MenuItem
  (func_00413230), vm1 Video.
- Largest baseline emitters: Render 196, Hud 185, Texture 60, CCamera 58, CEngineApp_engine 53, Trail 35, CScene 32,
  AutomapDraw 32.
- What still emits at `3243e5c8`: vm2 Cinema 23, MenuItem 7, Video 4 (compiled, never linked), and N64-only branches in
  AutomapDraw (12) and CCamera (1).
- Static `Gfx[]` arrays: none in the C sources. They exist only as ROM data that `gendata.py` can emit: `gRspInitDL`,
  `gRdpInitDL`, `sTextureLoadDL_Detail`, `_DetailMirror`, `_Mode2`, `_Mode3`, `_I16`, `sHudGlyph16x16LoadDL`,
  `sShadowQuadDL`, `sShadowQuadDL2`, `sDecalSetupDList`. Nothing references them, so current generated data has none.

`make verify` was not run: `tools/sn64` is not in this checkout.

## 2. Route in use

Stage at the emit site, the Turok 1 shape. The drawing code calls `T2R_*` where it used to write commands (about 222
calls), and the draws are replayed from the staged list. Nothing extracts draws from a display list. The Fast3D
interpreter is still linked into the PC program at `3243e5c8`: every windowed run creates it with `Fast3dWindow`, but it draws
only with the switch `T2_NATIVE_GBI` or the test list. The 3DS build has none in its CMake files.

## 3. Order of the remaining work

| Step | Finish line | State |
|---|---|---|
| vm2 Cinema, MenuItem, Video | 0 commands | written, uncommitted |
| Frame plumbing: list pointers, RSP task fields, list buffers | no `gDList`, `Gfx` or list buffer in the port arm | written, uncommitted |
| Restore the 18 N64 arms (only if matching is kept) | N64 text equal to the baseline's in all 209 files | not started |
| Interpreter out of the PC program | no `Fast::Interpreter` symbol; one window that takes input | commit `2114132e` on `t30-no-fast3d`, in review |

## 4. The decision: is matching kept on this branch?

The two instructions conflict. The original spec wants the GBI, its headers and all dead code gone from this repo. The
later constraint wants the matched build byte-identical, with old code gated rather than deleted.

| | A. Keep matching | B. Matching lives on `main` and the tag |
|---|---|---|
| Work | Put the baseline code back in the 18 files under `#ifndef TARGET_PORT`; keep `gfx.h` and `gbi_t2.h`; redo todo 27-29 as gates | Commit todo 27-29 as written |
| Proof | N64 text equal to the baseline's, 0 lines, in 209 files; then `make verify` where `tools/sn64` exists | none needed here; `main` keeps `make verify` |
| Spec's "no GBI in the source" | Holds for the port arm only | Holds once todo 27-30 are in |
| Cost later | Every change to a drawing file has to keep two arms | Fixes to matched code go to `main`; merging them conflicts in the 18 files. The N64 Makefile here cannot build |
| Todo 36 | Can pass | Closed as not applicable |

Recommendation: **B**. Matching is complete on `main` according to its README and docs (`make verify`
cannot run here), the original spec asks for the removal, and A brings back
803 commands nobody runs here. This branch can still replace
`main` later: the matching source then keeps a branch of its own.

## 5. A/B against MonkeyWars (pinned commits)

Counts are `git grep` over `code/`: call sites of `gSP*`/`gDP*` macros, without definitions and `gbi.h`.

| Commit | Meaning | Turok 2 equivalent |
|---|---|---|
| `8f03243d^` | interpreter present, game emits lists | tag `pre-native-baseline` |
| `0d9e77ab^` | interpreter gone, extractor bridges | none: Turok 2 never extracted |
| `14c08fc5^` | extractor gone, 32 call sites left | `3243e5c8` is closest (47 commands left), except that Turok 2 still links the interpreter |
| `14c08fc5`, `b1e942d1` | game emits nothing (0 at `b1e942d1`) | the uncommitted todo 27-29 |

After `14c08fc5` they deleted the N64 shim (`965db881`). Turok 2 took the other order: game code first, interpreter last.

The request gives other totals, probably from other search patterns: 131 sites at `14c08fc5^` (here 32 calls, or 254 when
every mention counts) and 1,183 in 35 files in RageWarsDecomp at `eb066af` (here 1,200 in 38).

**Shared code with Rage Wars: yes.** The matched Turok 2 source has 526 notes of the form "The same code in Turok 2; symbols
renamed to Turok 2's by tools/import_ref.py" (477 in `src/us`, 49 in `src/port_libultra`), and its docs say that source
rebuilds the ROM. About 135 of the notes credit thejunkman9000's decomp, the others AbuN64/ragewars-decomp. Function names
do not show it: in the `Class_Method` style only 6 are common with MoAttic/RageWarsDecomp, since each project chose its own.
Compare by structure and constants, not by name.
