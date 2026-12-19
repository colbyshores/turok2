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
