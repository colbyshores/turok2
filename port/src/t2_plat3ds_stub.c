/* t2_plat3ds_stub.c — T2-owned LINK LEDGER for the 3DS renderer archive (todo-22).
 *
 * WHAT THIS FILE IS.  The 3DS renderer target (`t2_native3ds`) is a STATIC ARCHIVE, and item 22's
 * contract is compile-and-archive only: no link, no `.elf`, no `.3dsx`, no boot.  The imported
 * backend still *references* symbols whose real owners are the platform runtime that item 22
 * deliberately does NOT import (reference `sys_3ds.c`, `input_3ds.c`, `audio_3ds.c`, `config.c`,
 * `os_shim.c`, `turok_gfx.c` — all out of scope here).  Without these definitions the undefined
 * symbol list is a wall of noise and the §5.5b link probe cannot separate "not imported yet" from
 * "genuinely missing".  So every one of them gets a named, zero-or-sentinel definition HERE, and the
 * ledger has an owner per row.
 *
 * WHAT THIS FILE IS NOT.  It is not a platform runtime and it implements no behaviour.  Every
 * function below is INERT: it does nothing and returns the neutral value.  There is no simulated
 * audio, no synthesised input, no fake heap accounting, no pretend boot log.  Each row names the
 * item that replaces it.  NOTHING HERE IS TESTED — nothing links or boots in item 22, and the
 * `g_cfg_debug` stub in particular means the backend's debug instruments (including the todo-22
 * selftest extensions) never execute.  Recorded as NOT_TESTED, not as passing.
 *
 * Ledger source: the measured undefined-symbol list of the 12-object + 2-shader `t2_native3ds` set
 * (plan §3.4 / §5.5b), NOT a reading of the reference sources.  Counts AFTER todo-24: 10 `g_cfg_*`
 * + 10 platform symbols + 2 screen globals = 22 definitions.  (The 9 `g_heap*` rows that used to make
 * this 31 moved to port/src/t2_heapsplit_3ds.c, where the real adaptive allocator WRITES them — see §2.)
 *
 * Two rows are deliberately NOT zero, because a zero would silently flip a predicate:
 *   · gScreenWidth / gScreenHeight — `tgfx_depth_clear_full_target` (tgfx_common.c:3260-3261)
 *     falls back to the 319/239 test and `tgfx_adjust_rect` (tgfx_frame.c:127-128) to the 320/240
 *     fallback when these are <= 0, so a zero stub would change both.  Stubbed with the runtime
 *     values 480/360 (gResolution = 1), which is what the real game data publishes.
 *   · g_padbind_capture_action — the reference initialises it to -1 (config.c:302), i.e. "no
 *     rebind in flight"; 0 would be a real button id.
 *
 * The converse also holds and is recorded rather than hidden: FOUR of the ten `g_cfg_*` rows below are
 * zero although the reference default is NOT zero (item-22 review condition 1).  They stay zero
 * because this file is a COMPILE-AND-ARCHIVE link ledger — nothing links, boots or reads them in item
 * 22 — and a placeholder that copies a tuning value would imply the value was chosen here.  It was
 * not: the real defaults are owned by the todo-25 config port.  See §1 for the per-row difference.
 */

#include <stdint.h>

/* ══════════════════════ 1. turok.cfg knobs — owner: the config port (todo-25) ══════════════════
 * ★ item-22 review condition 1 — these are INERT ZERO PLACEHOLDERS, NOT the reference defaults.
 *   Six of the ten happen to match the reference default; FOUR DO NOT, and the difference is stated
 *   per row below rather than papered over with "zero is the default":
 *       g_cfg_c3ddiet            reference 7   (config.c:101)  ← stub 0
 *       g_cfg_stereo_z           reference -1.0f (config.c:117) ← stub 0
 *       g_cfg_stereo_w           reference -1.0f (config.c:119) ← stub 0
 *       g_cfg_stereo_strength    reference  3.0f (config.c:121) ← stub 0
 *   The `g_cfg_stereo_*` sentinel is `>= 0.f` (gfx_citro3d.cpp:144-145), so ZERO PASSES the sentinel:
 *   a zero stub selects a ZERO SHEAR, it does NOT fall back to the compiled-in STEREO_SHEAR_Z /
 *   STEREO_SHEAR_W (0.10f / 0.006f, :128-129) the way the reference's -1.0f does.  Likewise the
 *   strength test is `> 0.f` (:146), so a zero stub applies no scaling at all where the reference
 *   default 3.0f scales both terms.  And `g_cfg_c3ddiet = 0` selects the STOCK citro3d draw path,
 *   not the reference's diet mode 7.
 *   None of that is behaviour here: nothing links or boots in item 22, so every row is inert and
 *   compile-only.  The real defaults are a todo-25 deliverable — the config port owns them, and when
 *   it lands it replaces these definitions (and their values) wholesale.
 * NOT stubbed, because nothing in this target references them: g_cfg_capture_frame, g_cfg_gpuprobe,
 * g_cfg_linstress (measured absent from the set — adding them would be dead weight). */
int g_cfg_debug;              /* gates every [tgfx3ds] instrument, incl. todo-22's selftest rows */
int g_cfg_selftest;           /* init-time selftest dispatch */
int g_cfg_natfog;             /* native fog path select */
int g_cfg_c3ddiet;            /* citro3d submission-diet mode word; INERT 0 = stock path, ref default 7 */
int g_cfg_memlog;             /* heap/linear logging */
int g_cfg_bottom_backlight;   /* bottom-screen backlight policy */
int g_cfg_stereo_swap;        /* 0 = corrected depth, 1 = old inverted */
float g_cfg_stereo_z;         /* stereo shear z; sentinel is `>=0`, so INERT 0 = zero shear (ref -1.0f) */
float g_cfg_stereo_w;         /* stereo shear w; same sentinel (ref -1.0f = compiled STEREO_SHEAR_W) */
float g_cfg_stereo_strength;  /* stereo shear scale; `>0` gate, so INERT 0 = no scaling (ref 3.0f) */

/* ═════════════════ 2. heap ledger globals — MOVED OUT (todo-24): owned by t2_heapsplit_3ds.c ══
 * The nine `g_heap*` telemetry globals that used to be inert zeros here are now DEFINED and WRITTEN by
 * the real adaptive allocator in port/src/t2_heapsplit_3ds.c (a strong __system_allocateHeaps lifted
 * from T1 sys_3ds.c:51-159).  They are no longer stubs: gfx_citro3d.cpp:835-841 now reads the numbers
 * the split actually computed (still inert at link time — nothing links until todo-25).  The
 * `--wrap=linearAlloc/linearFree/linearMemAlign` triple that feeds the linear-lock counters is still a
 * LINK-line owner (todo-25) — see the `__real_linear*` rows in the plan ledger.  Stub count 31 → 22. */

/* ══════════════════ 3. platform entry points — owner: the platform runtime (todo-25) ══════════
 * Each is INERT.  They exist so the archive's undefined list is empty for these names; the real
 * implementations arrive with sys_3ds.c / input_3ds.c / audio_3ds.c / os_shim.c / turok_gfx.c. */

/* Boot/diagnostic log (reference sys_3ds.c writes sdmc:/3ds/turok/boot.log).  Declared for the
 * whole tree in port/include/turok_port.h:53-55 and used UNGATED via TUROK_TRACE, so it MUST be
 * defined on this target.  Inert: dropping a trace line is not a behaviour, and pretending to
 * write to an SD card that is not mounted would be. */
void plat3dsBootLog(const char *msg) { (void)msg; }

/* Heap probes (turok_port.h:54-55).  Inert / 0 = "unknown", which is what the callers print. */
void plat3dsHeapProbe(const char *tag) { (void)tag; }
unsigned int plat3dsHeapLargestFree(void) { return 0u; }

/* Freeze-watchdog phase breadcrumb (reference os_shim.c).  WRITTEN by gfx_citro3d.cpp:1090/1142/
 * 1244/1248, never read in this target, so it only has to exist and be writable.  The initial value
 * says what it is. */
volatile const char *g_turok_phase = "stub_no_platform_runtime";

/* Pause-menu "quit game" flag (reference os_shim.c; set at gfx_3ds.c:216, read at :220). */
int g_turok_quit_requested;

/* Input scan (reference input_3ds.c).  Inert: no pad state is synthesised. */
void input3dsScan(void) { }

/* Pad-rebind capture slot.  -1 = "no capture in flight" (reference config.c:302).  NOT zero. */
int g_padbind_capture_action = -1;

/* Audio teardown (reference audio_3ds.c).  Inert: no audio thread exists to stop. */
void audioClose(void) { }
void audioThreadStop(void) { }

/* The reference's per-frame render entry (reference turok_gfx.c:160) — T2 has NO counterpart at
 * all, because T2's frame owner is the HAL (`tgfx_frame.c` / the native replay).  It is referenced
 * from tgfx_c3d.c:253/304/1158 as a frame ordinal.  Returning 0 means "no reference frame number
 * available"; the callers use it only in diagnostic prints.  todo-25 either gives it a real owner
 * or removes the call sites with the rest of the reference frame owner. */
int turokGfxRenderFrame(void) { return 0; }

/* ══════════════ 4. game/data bring-up globals — owner: the game data build (todo-25) ══════════
 * The matched-C definition is GENERATED game data (port/gen/data_rodata.c:9604), which
 * `T2_BUILD_3DS=ON` does not build (game.cmake / data.cmake are skipped).  Read in-set by
 * tgfx_common.c:3260-3261 and tgfx_frame.c:127-128.  MUST NOT BE ZERO — see the file header. */
int32_t gScreenWidth  = 480;
int32_t gScreenHeight = 360;
