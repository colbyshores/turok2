/* t2_plat3ds_stub.c — T2-owned LINK LEDGER for the 3DS renderer archive (todo-22, rows retired
 * by todo-25b).
 *
 * WHAT THIS FILE IS.  The 3DS renderer target (`t2_native3ds`) was, from item 22 to todo-25a, a
 * compile-and-archive target with no link: the imported backend referenced symbols whose real
 * owners did not exist yet, and every one of them got a named, zero-or-sentinel definition HERE so
 * the undefined-symbol census could separate "not imported yet" from "genuinely missing".
 *
 * WHAT IT IS NOW (todo-25b).  The platform runtime landed, and the plan §1.3/§5.3 ownership rule is
 * REPLACE/DELETE, never shadow: every row whose owner arrived was DELETED from this file (a second
 * strong definition is a hard multiple-definition; `--allow-multiple-definition` is banned,
 * c3d.cmake:17).  Retired here, with their new owners:
 *   · the 10 `g_cfg_*` rows            → port/src/t2_config_3ds.c (the config port; reference
 *                                        defaults restored: c3ddiet 7, stereo_z/w -1.0f,
 *                                        stereo_strength 3.0f, debug 1 on 3DS — plan §1.3/§5.6)
 *   · plat3dsBootLog                   → port/src/t2_sys3ds.c (real SD writer, append+fflush per
 *                                        line to sdmc:/3ds/turok2/boot.log; gated channel +
 *                                        unconditional marker channel, plan §5.6)
 *   · plat3dsHeapProbe/LargestFree     → port/src/t2_sys3ds.c (real newlib mallinfo + bisection,
 *                                        plan §2.6 P4)
 *   · input3dsScan                     → port/src/t2_sys3ds.c (hidScanInput per frame)
 *   · turokGfxRenderFrame              → port/src/t2_sys3ds.c (REAL presented-frame ordinal; the
 *                                        stub's `return 0` pinned every frame to ordinal 0 and
 *                                        broke the once-per-frame dedupe/throttle at
 *                                        tgfx_c3d.c:256/1207/1214 — plan §1.3)
 *   · gScreenWidth / gScreenHeight     → deleted at todo-25a: the ARM-generated game data
 *                                        publishes both as STRONG symbols (320/240) — see §4.
 *   · the 9 `g_heap*` rows             → moved at todo-24 to port/src/t2_heapsplit_3ds.c, where
 *                                        the real adaptive allocator WRITES them.
 *
 * WHAT REMAINS is five rows whose owner is deliberately still inert for the todo-25 scope, each
 * with its reason:
 *   · g_turok_phase — freeze-watchdog breadcrumb (WRITTEN by gfx_citro3d.cpp:1090/1142/1244/1248,
 *     never read in this target); a data placeholder, the initial value says what it is.
 *   · g_turok_quit_requested — pause-menu "quit game" flag (set at gfx_3ds.c:216, read at :220 and
 *     by the frame loop); the game/HOME path writes it, nothing needs to initialise it.
 *   · g_padbind_capture_action — deliberately NOT zero: the reference initialises it to -1
 *     (config.c:302), "no rebind in flight"; 0 would be a real button id.
 *   · audioClose / audioThreadStop — audio teardown. The ndsp OUTPUT device stays inert for todo-25
 *     (plan §5.5: "no ndsp needed to reach the game loop"), so there is no audio thread to stop and
 *     no device to close. A no-op teardown of nothing is honest; a fake audio stack would not be.
 *
 * NOT stubbed: g_cfg_capture_frame, g_cfg_gpuprobe, g_cfg_linstress.  Owner and branch, stated
 * explicitly (todo-25 plan §1.3/G5, branch CHOSEN at todo-25b): the first two are referenced ONLY
 * under `TUROK_CMDDUMP` (gfx_citro3d.cpp:967 externs :973/:974, gate :979) and the T2 3DS build
 * DOES NOT build-define `TUROK_CMDDUMP` — so the default build references neither symbol and
 * neither is defined anywhere.  The cmd-dump path (including its two hardcoded `sdmc:/3ds/turok/`
 * dump paths at :983/:1057, which are T1's directory, not T2's `3ds/turok2/`) is NOT_TESTED and
 * out of scope; whoever turns the macro on owns both symbols (capture_frame default -1 = dump
 * off, gpuprobe default 0) AND those paths.  The frame-locked PPM capture (port/src/
 * t2_capture_3ds.c, wired by the todo-25b frame loop) reads NEITHER knob — its trigger is the
 * `capture` runtime knob in port/src/t2_config_3ds.c.  g_cfg_linstress is the linear-heap stress
 * diagnostic and is likewise unreferenced in this target. */

#include <stdint.h>

/* ══════════════════ platform data rows — still inert, reasons above ═══════════════════════════ */

/* Freeze-watchdog phase breadcrumb (reference os_shim.c).  WRITTEN by gfx_citro3d.cpp:1090/1142/
 * 1244/1248, never read in this target, so it only has to exist and be writable. */
volatile const char *g_turok_phase = "stub_no_platform_runtime";

/* Pause-menu "quit game" flag (reference os_shim.c; set at gfx_3ds.c:216, read at :220). */
int g_turok_quit_requested;

/* Pad-rebind capture slot.  -1 = "no capture in flight" (reference config.c:302).  NOT zero. */
int g_padbind_capture_action = -1;

/* Audio teardown (reference audio_3ds.c).  Inert: no audio thread exists to stop (ndsp output is
 * out of the todo-25 scope; the game-side audio module port/audio IS linked). */
void audioClose(void) { }
void audioThreadStop(void) { }

/* ══════════════ retired §4 history — game/data bring-up globals (todo-25a) ════════════════════
 * gScreenWidth / gScreenHeight were `int32_t` 480/360 here while nothing else in the 3DS image
 * defined them (game.cmake / data.cmake were skipped under T2_BUILD_3DS).  todo-25a puts the
 * ARM-regenerated `turok2_data` on the link line, and the generated data publishes BOTH as STRONG
 * symbols with the game's own initial values — port/gen-arm/data_rodata.c:
 *   `unsigned char gScreenWidth[4]  = {0x40,0x1,0,0}`  = 320
 *   `unsigned char gScreenHeight[4] = {0xF0,0x0,0,0}`  = 240
 * so the stub rows were BOTH a value conflict (480/360 vs the game's 320/240) and a hard
 * multiple-definition, and `--allow-multiple-definition` is banned (c3d.cmake:17).  The rows are
 * therefore deleted, not shadowed: the generated data is the single owner, exactly as on the host.
 * Read in-set by tgfx_common.c:3260-3261 and tgfx_frame.c:127-128; tgfx_common.c:2380/2470 overwrite
 * them with 480/360 at runtime, which is host behaviour and unchanged. */
