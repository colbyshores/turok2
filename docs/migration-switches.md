# Migration switches

None are left (todo 31, 2026-12-22). No environment variable or build option selects between two ways to draw.
`tools/check_no_switches.sh` fails if the renderer reads a variable that is not in its list.

## What became permanent

| was | now | decision |
|---|---|---|
| `T2_BASELINE_IA16`, `T2_FULL_IA16` | CI4+IA16 textures keep the interpreter's 2048-texel load limit | todo-13 |
| `T2_QFOG`, `T2_QLIT` | GL cuts the fog factor and the shade to bytes per vertex | D-31-1 |
| `T2_LITTRUNC` | the CPU shade of skinned models is cut to bytes, not rounded | D-31-1 |
| `TUROK_NATIVE_LITZERO` | a zero light direction gives a zero coefficient, not NaN | D-31-2 |
| `T2_SKIN_MESH` | removed; its gain was back-face culling, which dynamic draws now do | D-31-3 |
| `T2_TEXGENTRUNC` | removed, not adopted | D-31-3 |

Removed without replacement, since they only broke the picture on purpose: `T2_NO*`, `T2_SKIP_*`, `T2_SKIN_NOTEXGEN`,
`T2_DEBUG_FRAME/MAT/MESH/SKIN_ALL/FLOOR`, `T2_DUMP508`, `T2_F3PT`, `T2_POINT`, `T2_QSCALE`, `TUROK_NATIVE_FORCE_AA`,
`_NODCLEAR`, `_DCRWHOLE`, `_VPSCGLOBAL`, `_SKIPMESH`, `_ONLYMESH`, `_RANGE`, `_IDBUF`.

## What remains: read-only instruments

They print or capture and leave the picture alone. On the 3DS the `TUROK_*` ones read as unset.

| variable | prints or does |
|---|---|
| `T2_DEC_CENSUS`, `T2_CCMENSUS=1`, `T2_RMCENSUS` | geometry cache, combine modes, render modes in use |
| `T2_GEO_FORCE_RELOAD=N` | drops the geometry cache every N frames (leak probe) |
| `TUROK_SELFTEST=clip,frame,...` | the renderer's selftests (`port/include/turok_env.h`) |
| `TUROK_NATIVE_MESHLOG*`, `_DYNLOG`, `_DYNFRAME`, `_WATCH*` | per-draw logs; which draw changed one pixel |
| `TUROK_TEX_CENSUS`, `_CLIPCENSUS`, `_DRAWSTATS`, `_STAGEHASH`, `_MEMW`, `_STATETRACE*`, `_CAPONCE_CHECK`, `_P1VERIFY` | logs and self-checks |
| `T2_DEBUG_GL`, `TUROK_CAPTURE_DEPTH`, `T2_NO_SWAP`, `T2_WINDOW_X/Y` | GL errors, depth capture, headless runs, window place |

Not a migration switch: `renderstub` in the 3DS `turok2.cfg` stops all GPU work, to time the CPU alone.
