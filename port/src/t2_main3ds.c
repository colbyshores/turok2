/* t2_main3ds.c — the 3DS runtime main: config, boot, renderer init, frame loop, capture (todo-25b).
 *
 * WHAT THIS IS.  The real platform main that replaces the todo-25a link scaffold. It reproduces,
 * on new 3DS code, the host bring-up and frame order: the host `T2NativeApp_*` (port/native/
 * t2native_app.c) and the frame pump in port/app/game.cpp are host-only (SDL/GL), so this file is
 * the 3DS mirror of their contract. The frame-order contract is the invariant (todo-25 plan §5.2,
 * item-24 decisions.md:1535-1548); the init order is plan §5.1 REV-4 (CONFIG FIRST).
 *
 * INIT ORDER (plan §5.1):
 *   1. SD dirs + config load BEFORE any gfx call — gfx_3ds/gfx_citro3d/tgfx_c3d read g_cfg_*
 *      DURING init (T1 precedent ../turok/port/src/turok_main.c:305).
 *   2. T2Port_SetContHooks BEFORE T2Port_Boot — t2ultra_configure (called by T2Port_Boot via
 *      t2boot.c:189) calls t2pif_configure internally with its own static cont_bits (t2ultra.c:648,
 *      :652-655); main must NOT call t2pif_configure itself (plan §5.1 step 2 correction).
 *   3. T2Port_Boot with the FULL T2PortConfig (all nine fields, t2port.h:26-38).
 *   4. The renderer through the HAL, not raw gfxInit/C3D_Init: tgfx_native_init -> gfx_init
 *      (wapi=gfx_3ds, rapi=gfx_citro3d_api, 400x240 literal — gfx_3ds_get_dimensions is STATIC,
 *      plan §5.1 F4) -> tgfx_init -> gfx_start_frame (sets g_turok_aspect from 400/240 BEFORE the
 *      first staging; c3d_ws_pillarbox/tgfx_hud_ndc read it — plan §5.1 E9).
 * libctru's default __appInit already ran srvInit/aptInit/hidInit/fsInit/archiveMountSdmc before
 * main (plan §5.1: no hidInitialize(), no explicit archiveMountSdmc() — T2 does not override
 * __appInit). __system_allocateHeaps is T2's own (port/src/t2_heapsplit_3ds.c).
 *
 * FRAME LOOP (plan §5.2, host game.cpp:841/1026/1086-1087): pump the game INSIDE T2Port_Frame
 * (the gfx task is STAGED there, before any gfx_start_frame), then take the task and run the
 * frame lifecycle ONLY on the task that ENDS the frame. With the automap open the engine submits
 * TWO gfx tasks per game frame (world list, then the L3DEX line list); running the lifecycle per
 * task opened a fresh cleared frame for the line task and replayed an EMPTY staging list — the
 * automap-black bug the endsFrame gate prevents (game.cpp:1072-1085). The lifecycle goes through
 * the PUBLIC gfx_* methods only (rapi/wapi static callbacks dispatch internally):
 *   gfx_start_frame -> tgfx_native_frame_open -> tgfx_native_replay_all
 *     -> gfx_end_frame (rapi end_frame + wapi swap no-ops + finish_render: latch top+bottom FB,
 *        THEN C3D_FrameEnd — gfx_citro3d.cpp:1292-1305)
 *     -> tgfx_native_end_frame (owner flush, AFTER the replay — tgfx_c3d.c:3597-3598)
 * The next gfx_start_frame's C3D_FrameBegin(C3D_FRAME_SYNCDRAW) waits for the prior frame and
 * retires the previous staging generation (gfx_citro3d.cpp:922). SYNCDRAW is also the frame
 * pacing: 60 Hz when drawing.
 *
 * CAPTURE (plan §5.2 / §1.5 G5): frame-locked, INDEPENDENT of g_cfg_capture_frame/g_cfg_gpuprobe
 * (those gate the TUROK_CMDDUMP command dump, which this build does not define). The trigger is
 * the `capture` config knob (t2cfg3ds.h); the write happens AFTER gfx_end_frame's finish_render
 * latched both framebuffers, reading the LATCHED buffers via gfx_citro3d_frame_output[_bottom]
 * (the one-frame-loose fix — vault a-capture-that-reads-a-live-swapped-buffer-...), tmp->rename
 * atomic publish (t2_capture_3ds.c).
 *
 * BOOT MARKER (plan §5.6): one line worded for the runbook to grep, emitted when the game loop is
 * provably live — the FIRST gfx task taken (the game's mainproc ran and staged a draw; T1's
 * analogue is "A: reset block done" inside tengine). It goes through plat3dsBootLogForce, so no
 * config value can hide it. Evidence lines (init done, per-N-frame census) go through the same
 * unconditional channel; the [tgfx3ds] instruments stay gated by g_cfg_debug.
 *
 * STATUS: NOT_TESTED on hardware (todo-26). Mandarine evidence in docs/STATUS.md todo-25b/25c.
 */
#ifdef PLATFORM_3DS

#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfx_api.h"                 /* gfx_init / gfx_start_frame / gfx_end_frame, GfxInitSettings */
#include "gfx_3ds.h"                 /* extern struct GfxWindowManagerAPI gfx_3ds */
#include "gfx_citro3d.h"             /* extern struct GfxRenderingAPI gfx_citro3d_api */
#include "turok_gfx.h"               /* tgfx_native_* / tgfx_init */
#include "t2port.h"                  /* T2Port_Boot / T2Port_Frame / T2Port_TakeGfxTask / hooks */
#include "t2cfg3ds.h"
#include "t2inputscript.h"
#include "t2native_app.h"            /* T2_STAGE_LEAD */
#include "t2asset.h"                 /* T2Asset_OpenArchive */

/* platform runtime (port/src/t2_sys3ds.c) */
extern void plat3dsBootLog(const char *msg);
extern void plat3dsBootLogForce(const char *msg);
extern void t2sys3dsInitDirs(void);
extern u64  t2sys3dsHeld(void);
extern void t2sys3dsNotePresented(void);
extern void plat3dsHeapProbe(const char *tag);
#ifdef T2_HW_AUTOQUIT
extern void t2sys3dsHarnessArm(void);
extern void t2sys3dsHarnessDone(void);
#endif
/* capture writer (port/src/t2_capture_3ds.c, todo-24; trigger wired here) */
extern int  plat3dsCaptureTopFB(const char *path);
extern int  plat3dsCaptureBottomFB(const char *path);
/* scheduler seam (port/game/t2sched.c:557; same local-decl style as port/app/game.cpp:684) */
extern int  T2Sched_TaskEndsFrame(const void *ostask);
extern void T2Port_DebugSwitches(int skipPak, int startMode);   /* port/game/t2debug.c */
extern void T2Port_StartWarp(int frame, const char *spec);
extern void T2Port_Teleport(int frame, const char *spec);

static int sVi;   /* the VI frame about to run, 0-based: the input script's clock, as on the PC */
/* pause-menu quit (set by gfx_3ds.c:216 via the pause menu; HOME-close exits inside handle_events) */
extern int  g_turok_quit_requested;

#define T2_SD_DIR      "sdmc:/3ds/turok2"
#define T2_CFG_PATH    T2_SD_DIR "/turok2.cfg"
#define T2_CAP_TOP     T2_SD_DIR "/frame_capture.ppm"
#define T2_CAP_BOTTOM  T2_SD_DIR "/frame_capture_bottom.ppm"

/* ══════════════════════════════ controller hooks (plan §5.4) ════════════════════════════════════
 * hidScanInput() runs once per frame in input3dsScan (gfx_3ds_handle_events -> t2_sys3ds.c); the
 * hooks below translate the last scan into the N64 OSContPad layout (u16 button LE at +0, s8 x at
 * +2, s8 y at +3, 6 bytes per pad — the layout t2ultra.c osContGetReadData clears and fills).
 * Button bits are the libultra space the game's own Controller.c consumes (A 0x8000, B 0x4000,
 * Z 0x2000, START 0x1000, D 0x0800/0x0400/0x0200/0x0100, C 0x0008/0x0004/0x0002/0x0001,
 * L 0x0020, R 0x0010 — cross-checked against the game's menu triplets in Controller.c:476-506
 * and T1's proven table ../turok/port/src/input_3ds.c:21-35). The New-3DS C-stick arrives as
 * digital KEY_CSTICK_* through hidScanInput (no irrst needed for the digital path).
 * INERT BY DESIGN for todo-25: the BOOT_OK scope needs no input (plan §5.4 "an inert pad still
 * reaches BOOT_OK"); gameplay feel of this mapping is NOT_TESTED. */
static s8 cpad_axis(int v)   /* circle pad ~±156 -> N64 stick ±80 with a deadzone (T1 scale) */
{
    int a;
    if (v > -8 && v < 8) return 0;
    a = v * 80 / 156;
    if (a > 80) a = 80;
    if (a < -80) a = -80;
    return (s8) a;
}

static int cont3dsInit(uint8_t *bits)
{
    *bits = (uint8_t) T2Input_Pads();   /* port 1, and the ports a script names */
    return 0;
}

static void cont3dsRead(void *pads)
{
    u64 h = t2sys3dsHeld();
    circlePosition cp = { 0, 0 };
    u16 b = 0;
    u8 *p = (u8 *) pads;
    int i;

    if (h & KEY_A)      b |= 0x8000;
    if (h & KEY_B)      b |= 0x4000;
    if (h & KEY_SELECT) b |= 0x2000;   /* Z (T1 input_3ds.c:24) */
    if (h & KEY_START)  b |= 0x1000;
    if (h & KEY_DUP)    b |= 0x0800;
    if (h & KEY_DDOWN)  b |= 0x0400;
    if (h & KEY_DLEFT)  b |= 0x0200;
    if (h & KEY_DRIGHT) b |= 0x0100;
    if (h & KEY_L)      b |= 0x0020;
    if (h & KEY_R)      b |= 0x0010;
    if (h & KEY_CSTICK_UP)    b |= 0x0008;
    if (h & KEY_CSTICK_DOWN)  b |= 0x0004;
    if (h & KEY_CSTICK_LEFT)  b |= 0x0002;
    if (h & KEY_CSTICK_RIGHT) b |= 0x0001;

    hidCircleRead(&cp);
    b |= T2Input_Buttons(0, sVi);
    memcpy(p + 0, &b, 2);              /* ARM is little-endian, like the N64 pad field here */
    p[2] = (u8) cpad_axis(cp.dx);
    p[3] = (u8) cpad_axis(cp.dy);      /* both are + = up (../turok/port/src/input_3ds.c:122) */
    T2Input_Stick(0, sVi, (signed char *) p + 2, (signed char *) p + 3);
    for (i = 1; i < 4; i++) {
        if (!(T2Input_Pads() >> i & 1)) continue;
        b = T2Input_Buttons(i, sVi);
        memcpy(p + i * 6, &b, 2);
        p[i * 6 + 2] = p[i * 6 + 3] = p[i * 6 + 4] = 0;
        T2Input_Stick(i, sVi, (signed char *) p + i * 6 + 2, (signed char *) p + i * 6 + 3);
    }
}

/* The present gate for scripted runs. Textures and buffers of a scene are created while it is
 * drawn, so a few frames before the captured one are presented too. */
#define T2_CAP_LEAD 6
static int present_now(const T2Cfg3DS *cfg, int vi, int nextMore)
{
    if (vi < cfg->drawFrom) return 0;
    if (!cfg->captureOnly) return 1;
    return (cfg->captureFrame >= 0 && vi >= cfg->captureFrame - T2_CAP_LEAD && vi <= cfg->captureFrame + T2_CAP_LEAD) ||
           (nextMore < cfg->captureMoreN && vi >= cfg->captureMore[nextMore] - T2_CAP_LEAD);
}

/* ══════════════════════════════ main ════════════════════════════════════════════════════════════ */
int main(void)
{
    static const T2PortContHooks hooks = { cont3dsInit, cont3dsRead };
    struct GfxInitSettings settings;
    T2PortConfig bootCfg;
    const T2Cfg3DS *cfg;
    unsigned long pumps = 0, presented = 0;
    int markerDone = 0, captured = 0, nextMore = 0;
    unsigned long long bootMs = osGetTime();
    char b[256];

    /* ── 1. SD dirs + CONFIG FIRST (plan §5.1 REV-4) ─────────────────────────────────────────── */
    t2sys3dsInitDirs();
    plat3dsBootLogForce("T2 3DS: main entered (pre-config)");
#ifdef T2_HW_AUTOQUIT
    t2sys3dsHarnessArm();
#endif
    /* The runtime reports through stderr (t2_log_once, t2os fatal(), missing placeholders), which has
     * no device in a 3dsx: without this a fatal() is a silent exit. Unbuffered: abort() does not flush. */
    if (freopen(T2_SD_DIR "/stderr.log", "w", stderr) != NULL)
        setvbuf(stderr, NULL, _IONBF, 0);
    {
        int n = t2cfg3dsLoad(T2_CFG_PATH);
        snprintf(b, sizeof b, "[cfg] turok2.cfg: %d line(s) applied", n);
        plat3dsBootLogForce(b);
    }
    cfg = t2cfg3ds();
    snprintf(b, sizeof b,
             "[cfg] rom=%s arena=%uMB frames=%d capture=%d audio=%d verbose=%d pak=%d draw=%d",
             cfg->romPath, cfg->arenaMB, cfg->frames, cfg->captureFrame, cfg->audio,
             cfg->verbose, cfg->pakMode, cfg->draw);
    plat3dsBootLogForce(b);
    plat3dsHeapProbe("pre-boot");

    /* ── 2. controller hooks BEFORE boot (t2ultra_configure configures the PIF internally) ───── */
    T2Port_SetContHooks(&hooks);

    /* ── 2b. the asset archive BEFORE boot: mainproc reads the cartridge index at once
     *    (T2Port_ReadAsset, port/runtime/t2loader.c), and aborts when no backend is open. ───── */
    if (T2Asset_OpenArchive(cfg->archivePath) != 0) {
        snprintf(b, sizeof b, "T2 3DS: FATAL archive %s: %s", cfg->archivePath, T2Asset_Error());
        plat3dsBootLogForce(b);
        return 1;
    }
    snprintf(b, sizeof b, "[asset] %s: %u units, byte swap %d", cfg->archivePath,
             (unsigned) T2Asset_UnitCount(), T2Asset_SwapActive());
    plat3dsBootLogForce(b);
    plat3dsHeapProbe("archive");

    /* ── 3. T2Port_Boot: arena, ROM, t2os, mainproc (plan §5.1 step 3, all nine fields) ──────── */
    memset(&bootCfg, 0, sizeof bootCfg);
    bootCfg.romPath   = cfg->romPath;
    bootCfg.arenaSize = cfg->arenaMB << 20;
    bootCfg.lowMemory = 0;              /* the sStackAlloc/pthread_attr_setstack path is FATAL on
                                         * 3DS (plan §2.3 H1a: __syscall_thread_create rejects a
                                         * non-zero stackaddr with EINVAL) — never set it here. */
    bootCfg.verbose   = cfg->verbose;
    bootCfg.audio     = cfg->audio;
    bootCfg.mainEntry = NULL;           /* non-NULL is a test hook */
    bootCfg.pakMode   = cfg->pakMode;
    bootCfg.pakDir    = cfg->pakDir;
    bootCfg.pakPorts  = 0;              /* port 1 only */
    if (T2Port_Boot(&bootCfg) != 0) {
        snprintf(b, sizeof b, "T2 3DS: FATAL T2Port_Boot failed (rom=%s arena=%uMB)",
                 cfg->romPath, cfg->arenaMB);
        plat3dsBootLogForce(b);
        return 1;
    }
    plat3dsHeapProbe("post-boot");

    /* ── 4. the renderer through the HAL (plan §5.1 step 4; host T2NativeApp_Init shape) ─────── */
    memset(&settings, 0, sizeof settings);
    settings.wapi = &gfx_3ds;
    settings.rapi = &gfx_citro3d_api;
    settings.window_settings.title = "Turok 2: Seeds of Evil";
    settings.window_settings.width = 400;      /* literal: gfx_3ds_get_dimensions is STATIC
                                                * (gfx_3ds.c:197, plan §5.1 F4) */
    settings.window_settings.height = 240;
    settings.window_settings.centered = true;
    settings.window_settings.allow_hidpi = false;
    tgfx_native_init();
    gfx_init(&settings);
    tgfx_init();
    gfx_start_frame();     /* sets g_turok_aspect from 400/240 before the first staging (E9) */
    plat3dsBootLogForce("T2 3DS: init done (config + boot + renderer, 400x240)");

    /* ── frame loop (plan §5.2; host game.cpp:841/1026/1086-1087) ────────────────────────────── */
    plat3dsBootLogForce("T2 3DS: frame loop entered");
    for (;;) {
        T2PortTask task;
        int hadTask, got, endsFrame;

        if (cfg->frames > 0 && (int) pumps >= cfg->frames) break;
#ifdef T2_HW_AUTOQUIT
        if (osGetTime() - bootMs >= T2_HW_AUTOQUIT * 1000ull) break;
#endif
        if (g_turok_quit_requested) break;   /* pause-menu quit; HOME-close exits inside
                                              * gfx_3ds_handle_events (gfx_3ds.c:220-238) */

        /* a. pump: SP/DP completions, timers, one VI retrace, and THE GAME RUNS IN HERE — the
         *    gfx task is staged before any gfx_start_frame (game.cpp:841). */
        sVi = (int) pumps;
        if (cfg->skipPak || cfg->startMode >= 0) T2Port_DebugSwitches(cfg->skipPak, cfg->startMode);
        if (getenv("T2_START_WARP") != NULL) T2Port_StartWarp((int) pumps + 1, getenv("T2_START_WARP"));   /* as game.cpp */
        if (getenv("T2_TELEPORT") != NULL) T2Port_Teleport((int) pumps + 1, getenv("T2_TELEPORT"));
        for (got = 1; got <= T2_STAGE_LEAD && !present_now(cfg, (int) pumps + got, nextMore); got++) {}
        tgfx_native_stage_enable(got <= T2_STAGE_LEAD);
        T2Port_Frame();
        pumps++;

        if (pumps % 300 == 0) {
            T2PortStats st;
            T2Port_GetStats(&st);
            snprintf(b, sizeof b,
                     "[census] ms=%llu pumps=%lu presented=%lu gfx=%llu audio=%llu piDma=%llu "
                     "piKB=%llu vi=%llu switches=%llu missing=%llu",
                     (unsigned long long) osGetTime() - bootMs, pumps, presented, (unsigned long long) st.gfxTasks,
                     (unsigned long long) st.audioTasks, (unsigned long long) st.piDmas,
                     (unsigned long long) (st.piBytes >> 10), (unsigned long long) st.viSwaps,
                     (unsigned long long) st.switches,
                     (unsigned long long) st.missingCalls);
            plat3dsBootLogForce(b);
            plat3dsHeapProbe("census");
        }

        /* b. take the gfx task started during the pump (game.cpp:1026). */
        hadTask = T2Port_TakeGfxTask(&task);
        got = hadTask && cfg->draw;
        if (got && !markerDone) {
            markerDone = 1;
            plat3dsBootLogForce("A: T2 3DS game loop live (first gfx task received)");
        }

        /* c. only the LAST_TASK ends/presents (game.cpp:1086; automap two-task black-bug gate). */
        endsFrame = !hadTask || T2Sched_TaskEndsFrame(task.task);

        /* d. the lifecycle, public methods only (game.cpp:1087). */
        if (cfg->draw && present_now(cfg, (int) pumps, nextMore) && (got || hadTask) && endsFrame) {
            gfx_start_frame();
            tgfx_native_frame_open();
            tgfx_native_replay_all();
            gfx_end_frame();          /* finish_render latches top+bottom, then C3D_FrameEnd */
            tgfx_native_end_frame();  /* owner flush AFTER the replay (never mid-frame) */
            t2sys3dsNotePresented();  /* real render-frame ordinal for the tgfx_c3d dedupe sites */
            presented++;
            if (nextMore < cfg->captureMoreN && (int) pumps >= cfg->captureMore[nextMore]) {
                char path[64];
                snprintf(path, sizeof path, T2_SD_DIR "/frame_capture.%d.ppm", cfg->captureMore[nextMore++]);
                snprintf(b, sizeof b, "[capture] at VI frame %d: rc=%d %s", (int) pumps, plat3dsCaptureTopFB(path), path);
                plat3dsBootLogForce(b);
            }
            /* frame-locked capture AFTER the latch (plan G5: independent of CMDDUMP knobs). */
            if (cfg->captureFrame >= 0 && !captured && (int) pumps >= cfg->captureFrame) {
                int rt, rb;
                captured = 1;
                rt = plat3dsCaptureTopFB(T2_CAP_TOP);
                rb = plat3dsCaptureBottomFB(T2_CAP_BOTTOM);
                snprintf(b, sizeof b, "[capture] at VI frame %d: top rc=%d bottom rc=%d "
                         "(bottom stride NOT_TESTED)", (int) pumps, rt, rb);
                plat3dsBootLogForce(b);
            }
        } else if (hadTask && endsFrame) {
            tgfx_native_end_frame();   /* not presented: drop the staged draws, or they pile up */
        }
    }

    snprintf(b, sizeof b, "T2 3DS: exiting after %lu pumps / %lu presented", pumps, presented);
    plat3dsBootLogForce(b);
    gfx_3ds.close();     /* C3D_Fini + gfxExit — stops the GSP event thread before exit
                          * (T1 quit-crash lesson, gfx_3ds.c:221-237); HOME-close takes the same
                          * path inside handle_events. */
#ifdef T2_HW_AUTOQUIT
    t2sys3dsHarnessDone();
#endif
    return 0;
}

#endif /* PLATFORM_3DS */
