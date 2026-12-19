# Migration switches

Every switch added during the migration must be registered here with owner and removal phase, and deleted with its subsystem's GBI code when parity passes.

| switch | values | what it does | owner / removal phase |
|---|---|---|---|
| `TUROK_NATIVE_NODCLEAR` | `1` | Suppress the mid-frame depth-clear executor entirely: `tgfx_clear_depth_apply` early-returns for every staged clear and prints one `[dcr]` suppression log per run. Control arm (todo 12): separates "the clear was never needed" from "removing it was safe". `port/src/gl/03_frame_state.inc`. | todo-12 A/B arm; removable once the branch-A owner decision (`docs/decisions.md` todo-12 entry) is settled |
| `TUROK_NATIVE_DCRWHOLE` | `1` | The PRE-CHANGE whole-target depth clear for EVERY staged rect (not merely disabling the full-target arm): every staged clear replays the pre-change GL sequence, so the pre-change frames must reproduce byte for byte. Regression A/B arm for the rect-scoped clear (todo 12). `port/src/gl/03_frame_state.inc`. | todo-12 A/B arm; removable when the rect arm is accepted |
| `TUROK_NATIVE_VPSCGLOBAL` | `1` | Replay applies the frame's FINAL build-time viewport/scissor globals to EVERY staged draw (the pre-todo-16 behaviour: every view replays at the main camera's full-target rect, so a split-screen view's draws land in the last view's clip). The record's own captured `vp`/`sc` are ignored. Reproduces the pre-fix frames byte for byte. Regression A/B arm for per-record viewport/scissor (todo 16). `port/src/tgfx_common.c` `tgfx_native_replay`. | todo-16 A/B arm; removable when per-record staging is accepted |
| `T2_BASELINE_IA16` | `1` / `0` | CI4+IA16 (fmt-3) baseline `gDPLoadBlock` truncation. **Unset or `1` = clamp ON** (default): every fmt-3 bank uploads `h_eff = min(h, 2048/w)` when `2048 < w*h <= 4096` (64x64->32, 128x32->16, 32x128->64), matching the baseline's `G_TX_LDBLK_MAX_TXL` line clamp; `0` = upload the full decoded height. `port/game/t2native_render.c` `t2_dbg_init` -> `s_cfg.baseline_ia16` via `t2_ia16_clamp_decide`. | todo-13; removable when the clamp is accepted as the only arm (`docs/decisions.md` todo-13) |
| `T2_FULL_IA16` | `1` / `0` | Opt out of the baseline clamp regardless of `T2_BASELINE_IA16`: `1` uploads the full decoded IA16 height (the pre-todo-13 render, golden `3f05f96d...2f4a`); `0` forces the clamp even if `T2_BASELINE_IA16=1`. Precedence (`t2_ia16_clamp_decide`, `port/game/t2native_render.c:182-187`) tests `T2_BASELINE_IA16=0` FIRST, so **`T2_BASELINE_IA16=0` wins over `T2_FULL_IA16`** (`T2_BASELINE_IA16=0 T2_FULL_IA16=0` = unclamped); otherwise `T2_FULL_IA16` decides. Same reader as above. | todo-13 control arm; removable with `T2_BASELINE_IA16` |

All three `TUROK_NATIVE_*` arms are host-only (`turok_env.c` reads no environment on 3DS), registered
as `TENV_NATIVE_NODCLEAR` / `TENV_NATIVE_DCRWHOLE` / `TENV_NATIVE_VPSCGLOBAL`, and inert by default
(`TUROK_NATIVE_VPSCGLOBAL` parses via `turokEnvHasWord(..., "1")`: only the value `1` arms it). `TUROK_SELFTEST` gained the `dcr` word (depth-clear rect
mapping + record-carrying selftest, `tgfx_common.c` `tgfx_depthclear_selftest`) and the `vp` word
(per-record viewport/scissor capture + the screen-space effective-clip classification selftest,
`tgfx_common.c` `tgfx_vp_selftest`; the synthetic split-screen proof is the separate
`t2_vp_harness` executable, `port/tests/t2_vp_harness.c`).

The two `T2_*_IA16` switches are host-only debug-config reads cached once in `t2_dbg_init` (no per-draw
`getenv`), unlike the two depth-clear arms above they are **not inert by default**: the clamp they control is ON
unless explicitly opted out (`T2_BASELINE_IA16=0` or `T2_FULL_IA16=1`), which is the point of the switch.
`TUROK_SELFTEST` gained the `tex` word (clamp table, env-decision table, HUD kind-1 NULL-mask decode,
`port/game/t2native_render.c` `T2R_TextureSelftest`).
