# Turok 2 3DS workspace notes

## Desktop testing display
- Never launch test/game windows on screen 1 (`DISPLAY=:1`): that is the user's workspace.
- Use a secondary X display instead, e.g. `DISPLAY=:601` (Xvfb :601, `XAUTHORITY` not needed there; :1 uses `/run/user/1000/gdm/Xauthority`). Other secondary Xvfb displays (:701, ...) are also acceptable.
- Native renderer window position can be set with `T2_WINDOW_X` / `T2_WINDOW_Y` if needed.

## Model roles and adversarial verification

Project subagents live in `.kilo/agent/`:

| Agent | Model | Role |
|---|---|---|
| `t2-qwen-research` | `litellm/qwen` | read-only research: code archaeology, docs, root-cause reading |
| `t2-qwen-draft` | `litellm/qwen` | design/migration drafts and docs only (no source edits) |
| `t2-qwen-builder` | `litellm/qwen` | implementation: source edits, builds, captures, tests |
| `t2-verifier` | `litellm/deepseek-v4.1-flash-cc` | independent adversarial verification of all qwen output |

Rules:
- At most **3 concurrent `litellm/qwen` agents** (research + draft + builder combined) at
  any time. Start the next one only when a slot frees.
- Every `litellm/qwen` result must pass `t2-verifier` **before it is accepted, merged, or
  committed**. Verification is independent: read the real diff (`git status --short`,
  `git diff`), rerun the build (`ninja -C /tmp/t2build -j8 turok2`, or `make verify` for
  matched-C), and rerun the captures/frame diffs when visuals were claimed.
- Qwen agents cannot self-approve. A qwen claim of "fixed/passing/parity" is a claim to be
  checked, never evidence. A qwen agent never verifies its own or another qwen agent's work.
- The verifier does not silently fix qwen work — it reports defects with `path:line` and
  repro commands; the originating qwen agent fixes and resubmits.
- Do not commit until the verifier returns `APPROVED` for the exact diff being committed.
- Agent definitions are loaded at session start. In the session that created them (or after
  any edit to `.kilo/agent/*.md`), pass the model explicitly on Task calls
  (`litellm/qwen` / `litellm/deepseek-v4.1-flash-cc`) or restart Kilo so the new agents load.
- Verifier runs on `litellm/deepseek-v4.1-flash-cc`, not on qwen, so the check is
  cross-model by construction.

## Autonomous 40-item migration checklist

The migration runs to completion without stopping at checkpoints. Labels `T01`..`T40` are
stable: assigned once, never reused or renumbered.

### Policy
- Work autonomously through every item until all 40 are completed.
- Each item has a stable label `T01`..`T40`, assigned once and never reused.
- Status is recorded in this checklist and in the Kilo todo list; keep the two in sync.
- Do not stop at checkpoints. Stop only for a tool failure, a permission block, or a real
  blocker, and file an explicit report when you do.
- Every production output goes through `t2-verifier` before commit.
- Each completed stage gets its own git commit with rationale, evidence, and PD (Perfect
  Dark) / vault citations.
- Untested behavior is documented as `NOT_TESTED`, never fabricated or claimed as passing.

### Status legend
`COMPLETED` = verified and committed · `IN PROGRESS` = active now · `PENDING` = not started

### Checklist
- **T01** Capture verified baseline captures and HAL trace manifest — COMPLETED
- **T02** HAL Phase 1a: parse-once renderer env config — COMPLETED
- **T03** Wire HAL owner selftest dispatch and validate — COMPLETED
- **T04** HAL Phase 1b: remove render-id heuristic and hardcoded mode literals — COMPLETED
- **T05** HAL Phase 1c: retire duplicate T2RState fields using HAL state publication — COMPLETED
- **T06** Finish floor/water pattern residual after MODIFYVTX fix — COMPLETED
- **T07** Fix shadow quad parity — COMPLETED
- **T08** Implement deferred-alpha as staged material pass — COMPLETED
- **T09** Fix skinned weapon/hand rendering correctness — COMPLETED
- **T10** Re-derive F3DEX2 near-clip plane and verify clip parity — COMPLETED
- **T11** Add AA/RA render-mode axis and validate all 31 modes — COMPLETED
- **T12** Implement rect-scoped depth clear (HAL and GL) — COMPLETED
- **T13** Complete texture kinds 4/5 mip chains, palette animation, HUD masks — COMPLETED
- **T14** Finish HUD/2D, automap lines, menus, cinema, font seams — COMPLETED
- **T15** Finish particles, emitters, trails, decals, sky, sun/flare, screen effects — COMPLETED
- **T16** Implement split-screen N-view staging and replay — COMPLETED
- **T17** Implement retained self-patched scene geometry sub-list (documented superseded single-player / NOT_TESTED split-screen 2P follow-ups) — COMPLETED (documented supersession; 2P split-screen NOT_TESTED)
- **T18** HAL Phase 2: unify packed-stream decoder and fix bone flag overload — COMPLETED
- **T19** HAL Phase 3: move skinned parts to retained TGfxMesh plus update_verts — COMPLETED
- **T20** HAL Phase 4: align CPU lighting and TEXGEN with HAL light coefficients — COMPLETED
- **T21** HAL Phase 5: complete recipe tables, TEX1/LOD, index35 alias, generator — COMPLETED
- **T22** HAL Phase 6: import C3D/PICA backend and 3DS shaders into CMake — COMPLETED
- **T23** C3D: classify T2 selectors/render modes, line expansion, F3DEX2 clip — COMPLETED (compile-and-archive only; C3D selftests/device capture NOT_TESTED; link/elf/3dsx remain T24/T25)
- **T24** C3D: integrate 3DS heap/FCRAM, owner ledger, split-screen, capture — COMPLETED (compile-and-archive only; 3DS heap/FCRAM, split-screen vp/sc, capture device behavior NOT_TESTED; link/elf/3dsx remain T25)
- **T25** 3DS runtime: resolve libctru pthreads and Mandarine BOOT_OK capture — COMPLETED (BOOT_OK + correct frame in Mandarine; hardware, Old-3DS memory, audio, input, stereo NOT_TESTED)
- **T26** Adapt Mandarine runbook and hardware soak/cycle/perf scripts — COMPLETED (emulator; the hardware scripts are ported but have not run: owner decides)
- **T27** GBI removal: convert remaining GBI emitters across all files — COMPLETED
- **T28** GBI removal: delete gDList/GFX opcodes and static display-list generators — COMPLETED
- **T29** GBI removal: map CCache lock lifetime to owner ledger — COMPLETED (split-screen NOT_TESTED)
- **T30** Remove Fast3D interpreter and unlink it from native PC build — COMPLETED (real monitor/GPU, Wayland, gamepads, macOS, Windows NOT_TESTED)
- **T31** Remove temporary debug toggles and update switches doc — COMPLETED
- **T32** Adapt and pass verification gates: census, no_fast3d, golden captures — COMPLETED (`tools/port/gates.sh`)
- **T33** Run headless golden captures against baseline — COMPLETED (144 pairs over the whole game; docs/decisions.md D-33)
- **T34** Run scripted whole-game playthrough with draw enabled — COMPLETED
- **T35** Rerun ASAN build and tests and fix findings — COMPLETED
- **T36** Re-run matched-C make verify and confirm identical ROM — NOT APPLICABLE on this branch (owner, 2026-12-22: matching lives on `main`; docs/decisions.md D-28-4)
- **T37** Verify non-blocking swap or document secondary-display path — COMPLETED (Xvfb; a real monitor NOT_TESTED)
- **T38** Update status, decisions, inventory, and spec docs; final deepseek verification — COMPLETED
- **T39** Commit verified changes after deepseek approval — COMPLETED
- **T40** Cross-check findings against ../perfect-dark-native and record adopted/cherry-picked sources in docs/decisions.md — COMPLETED

### Branches (owner's decisions, 2026-12-22)
- `native-renderer` is the PC and 3DS port. It does not build the N64 ROM; do not restore display-list code here.
- `main` holds the matching source. Do not merge this branch into it.
- After T40 and a run on real hardware, and only when the owner says so: keep `main` as a permanent matching branch, then
  make `native-renderer` the new `main`. No agent renames branches or pushes on its own.

### Notes
- Agent definitions load at session start; after editing `.kilo/agent/*.md`, restart Kilo or
  pass the model explicitly on Task calls so the new agents load.
- Maintain the Kilo todo list with `todowrite`/`todoread` and make one commit per stage.
- Untested/parked behavior follows the written-handoff pattern (park the residual, document
  it as `NOT_TESTED`, let the loop move on) — see vault note
  `50-tooling/park-a-stubborn-residual-with-a-written-handoff-before-the-loop-moves-on.md`.
- This task is documentation only: no source edits were made here.
