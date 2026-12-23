/* t2_config_3ds.c — the 3DS config port: the 13 config knobs + a small SD loader (todo-25b).
 *
 * OWNERSHIP (todo-25 plan §5.3, rev 6 F4 / rev 7).  This file OWNS the ten `g_cfg_*` definitions that
 * were inert zero placeholders in port/src/t2_plat3ds_stub.c (the rows are DELETED there, not
 * shadowed — a second definition of a strong symbol is a hard multiple-definition and
 * `--allow-multiple-definition` is banned, c3d.cmake:17).  The three render globals
 * (`g_cfg_sectcull` / `g_cfg_widescreen` / `g_cfg_renderstub`) stay DEFINED where they are
 * (port/native/t2_render_globals.c, shared with the host build); this port SETS them at runtime in
 * t2cfg3dsLoad(), before gfx_init/tgfx_init read them (plan §5.1 step 1: config BEFORE any gfx
 * call, because gfx_3ds/gfx_citro3d/tgfx_c3d read g_cfg_* DURING init — T1 precedent
 * ../turok/port/src/turok_main.c:305).
 *
 * THE FOUR NON-ZERO DEFAULTS (plan §1.3, item-22 review condition 1): the stub zeros silently
 * flipped behaviour — `g_cfg_c3ddiet` 0 selects the STOCK citro3d submission path, not the
 * reference diet mode 7; the `g_cfg_stereo_z/w` sentinel is `>= 0` (gfx_citro3d.cpp:144-145), so a
 * zero stub passed the sentinel and applied a ZERO SHEAR instead of falling back to the compiled
 * STEREO_SHEAR_Z/W; `g_cfg_stereo_strength` has a `> 0` gate (:146), so zero applied no scaling.
 * The reference defaults (T1 config.c:101/117/119/121) are restored here.  `g_cfg_sectcull = 1` /
 * `g_cfg_widescreen = 1` / `g_cfg_renderstub = 0` per plan §1.3 (0 would silently disable section
 * culling and Hor+; renderstub=1 is a debug kill-switch that suppresses ALL GPU output).
 *
 * `g_cfg_debug` DEFAULTS 1 on this target: the boot log is the ONLY diagnostic channel a .3dsx has
 * (no stdout), and the plan §5.6 gate trap is explicit — with debug 0 the marker never writes and
 * BOOT_OK is undetectable.  A turok2.cfg line `debug 0` still silences it.  The BOOT marker and the
 * capture result lines bypass the gate entirely (plat3dsBootLogForce, port/src/t2_sys3ds.c).
 *
 * NOT OWNED HERE: `g_cfg_capture_frame` / `g_cfg_gpuprobe` (the 14th/15th knobs).  They are
 * referenced ONLY under `TUROK_CMDDUMP` (gfx_citro3d.cpp:967-1057) and this build does NOT
 * build-define `TUROK_CMDDUMP` (plan §5.3 branch, stated explicitly: the cmd-dump path stays
 * NOT_TESTED and out of scope; if a later item enables it, that item owns both symbols AND the two
 * hardcoded `sdmc:/3ds/turok/` dump paths, which are T1's directory, not T2's `3ds/turok2/`).
 * The frame-locked PPM capture reads NEITHER knob (plan §1.5/G5): its trigger is the `capture`
 * runtime knob below, consumed by the frame loop in port/src/t2_main3ds.c.
 *
 * FILE FORMAT: `key value` per line, `#` starts a comment, whitespace-separated; unknown keys are
 * logged once each and ignored (a typo must not silently change a default).  A missing file is not
 * an error: the defaults below ARE the shipped configuration.
 */
#ifdef PLATFORM_3DS

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "t2cfg3ds.h"
#include "t2inputscript.h"

/* ── the renderer knobs moved out of t2_plat3ds_stub.c (owner: this file) ───────────────────────────── */
int   g_cfg_debug = 1;             /* gates the [tgfx3ds] instruments + the gated boot-log channel;
                                    * 1 by default on 3DS (see header: the gate trap) */
int   g_cfg_selftest;              /* init-time selftest dispatch (0 = off; cfg `selftest 1`) */
int   g_cfg_c3ddiet = 7;           /* citro3d submission-diet mode word — reference default (T1 config.c:101) */
int   g_cfg_memlog;                /* heap/linear logging */
int   g_cfg_bottom_backlight;      /* bottom-screen backlight policy */
int   g_cfg_stereo_swap;           /* 0 = corrected depth, 1 = old inverted */
float g_cfg_stereo_z = -1.0f;      /* sentinel `>=0` — -1 falls back to compiled STEREO_SHEAR_Z (T1 :117) */
float g_cfg_stereo_w = -1.0f;      /* same sentinel (T1 :119) */
float g_cfg_stereo_strength = 3.0f;/* `>0` gate — reference scale (T1 :121) */

/* The three render globals live in t2_render_globals.c (shared with the host); the externs for
 * setting them at runtime: */
extern int g_cfg_sectcull;
extern int g_cfg_widescreen;
extern int g_cfg_renderstub;

/* ── runtime knobs (frame loop / boot), owned by the 3DS main (t2_main3ds.c reads this struct) ──
 * The T2Cfg3DS type itself lives in port/include/t2cfg3ds.h so the frame loop and this file agree
 * on one definition. */
static char sRomPath[128]   = "sdmc:/3ds/turok2/baserom.us.z64";
static char sArchivePath[128] = "sdmc:/3ds/turok2/turok2.o2r";
static char sPakDir[128]    = "sdmc:/3ds/turok2/saves";

static T2Cfg3DS sCfg = {
    sRomPath, sArchivePath, sPakDir,
    8u,        /* arenaMB: the main heap is 26 MB on an Old 3DS (t2_heap_split_model.h) and holds this,
                * the archive index and swap plans and 5 thread stacks (5 x 512 KiB); 19 MB in use.  The
                * host's 32 MB default (t2boot.c:188) CANNOT fit — plan §7. */
    0,         /* frames: unlimited (the runbook kills the emulator; HOME-close also exits) */
    300,       /* captureFrame: frame-locked PPM at presented frame 300 (T1's cfg used 300 too) */
    { 0 }, 0, 0,   /* captureMore, captureMoreN, captureOnly */
    0,         /* audio: plan §5.1 — audio=0 for the BOOT_OK scope */
    0,         /* verbose */
    2,         /* pakMode: T2_PAK_NONE — no SD save writes in the bring-up scope */
    0,         /* drawFrom */
    0,         /* skipPak */
    -1,        /* startMode */
    1          /* draw */
};

const T2Cfg3DS *t2cfg3ds(void) { return &sCfg; }

/* Boot log (owner: t2_sys3ds.c). Declared locally: turok_port.h's 3DS branch is force-included on
 * the GAME TUs only, and this file is a platform TU. */
extern void plat3dsBootLog(const char *msg);

static int cfg_int(const char *v, int base16)
{
    return (int) strtol(v, NULL, base16 ? 16 : 10);
}

/* One `key value` line. Returns 1 when the key was known. */
static int cfg_apply(const char *key, const char *val)
{
    if      (!strcmp(key, "debug"))             g_cfg_debug = cfg_int(val, 0);
    else if (!strcmp(key, "selftest"))          g_cfg_selftest = cfg_int(val, 0);
    else if (!strcmp(key, "c3ddiet"))           g_cfg_c3ddiet = cfg_int(val, 0);
    else if (!strcmp(key, "memlog"))            g_cfg_memlog = cfg_int(val, 0);
    else if (!strcmp(key, "bottom_backlight"))  g_cfg_bottom_backlight = cfg_int(val, 0);
    else if (!strcmp(key, "stereo_swap"))       g_cfg_stereo_swap = cfg_int(val, 0);
    else if (!strcmp(key, "stereo_z"))          g_cfg_stereo_z = (float) strtod(val, NULL);
    else if (!strcmp(key, "stereo_w"))          g_cfg_stereo_w = (float) strtod(val, NULL);
    else if (!strcmp(key, "stereo_strength"))   g_cfg_stereo_strength = (float) strtod(val, NULL);
    else if (!strcmp(key, "sectcull"))          g_cfg_sectcull = cfg_int(val, 0);
    else if (!strcmp(key, "widescreen"))        g_cfg_widescreen = cfg_int(val, 0);
    else if (!strcmp(key, "renderstub"))        g_cfg_renderstub = cfg_int(val, 0);
    else if (!strcmp(key, "rom"))               { strncpy(sRomPath, val, sizeof sRomPath - 1);
                                                  sRomPath[sizeof sRomPath - 1] = 0; }
    else if (!strcmp(key, "archive"))           { strncpy(sArchivePath, val, sizeof sArchivePath - 1);
                                                  sArchivePath[sizeof sArchivePath - 1] = 0; }
    else if (!strcmp(key, "pakdir"))            { strncpy(sPakDir, val, sizeof sPakDir - 1);
                                                  sPakDir[sizeof sPakDir - 1] = 0; }
    else if (!strcmp(key, "arena_mb"))          sCfg.arenaMB = (unsigned) cfg_int(val, 0);
    else if (!strcmp(key, "frames"))            sCfg.frames = cfg_int(val, 0);
    else if (!strcmp(key, "capture"))           sCfg.captureFrame = cfg_int(val, 0);
    else if (!strcmp(key, "capture_more")) {
        if (sCfg.captureMoreN == (int) (sizeof sCfg.captureMore / sizeof sCfg.captureMore[0])) return 0;
        sCfg.captureMore[sCfg.captureMoreN++] = cfg_int(val, 0);
    }
    else if (!strcmp(key, "capture_only"))      sCfg.captureOnly = cfg_int(val, 0);
    else if (!strcmp(key, "audio"))             sCfg.audio = cfg_int(val, 0);
    else if (!strcmp(key, "verbose"))           sCfg.verbose = cfg_int(val, 0);
    else if (!strcmp(key, "pak"))               sCfg.pakMode = cfg_int(val, 0);
    else if (!strcmp(key, "draw_from"))         sCfg.drawFrom = cfg_int(val, 0);
    else if (!strcmp(key, "skip_pak"))          sCfg.skipPak = cfg_int(val, 0);
    else if (!strcmp(key, "start_mode"))        sCfg.startMode = cfg_int(val, 0);
    else if (!strcmp(key, "input"))             return T2Input_Parse(val) == 0;   /* repeatable */
    else if (!strcmp(key, "env"))               /* `env NAME=VALUE`: a debug switch of the game code */
        return putenv(strdup(val)) == 0;
    else if (!strcmp(key, "draw"))              sCfg.draw = cfg_int(val, 0);
    else return 0;
    return 1;
}

/* Load `path` (missing file = defaults, not an error). Every applied line is logged so boot.log
 * records the EXACT configuration the frame ran under. Returns the number of lines applied. */
int t2cfg3dsLoad(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[256];
    int applied = 0;

    /* The three render globals get their 3DS defaults BEFORE the file is opened, so a missing or
     * truncated cfg still cannot leave section culling / Hor+ silently off (plan §1.3: left at the
     * archive's 0 they are SILENTLY DISABLED). A cfg line may still override each one. */
    g_cfg_sectcull = 1;
    g_cfg_widescreen = 1;
    g_cfg_renderstub = 0;

    if (f == NULL) {
        plat3dsBootLog("[cfg] no turok2.cfg — defaults (debug=1 c3ddiet=7 sectcull=1 widescreen=1 "
                       "stereo -1/-1/3 renderstub=0 arena 8MB capture=300 audio=0 pak=none)");
        return 0;
    }
    while (fgets(line, sizeof line, f) != NULL) {
        char *hash = strchr(line, '#');
        char *key, *val, *nl;
        if (hash != NULL) *hash = 0;
        nl = strpbrk(line, "\r\n");
        if (nl != NULL) *nl = 0;
        key = line;
        while (*key == ' ' || *key == '\t') key++;
        val = strpbrk(key, " \t");
        if (val == NULL || *key == 0) continue;
        *val = 0;
        val++;
        while (*val == ' ' || *val == '\t') val++;
        if (*val == 0) continue;
        if (!cfg_apply(key, val)) {
            char b[160];
            snprintf(b, sizeof b, "[cfg] UNKNOWN key '%s' (ignored)", key);
            plat3dsBootLog(b);
            continue;
        }
        applied++;
    }
    fclose(f);
    return applied;
}

#endif /* PLATFORM_3DS */
