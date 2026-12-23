/* t2cfg3ds.h — the 3DS runtime config port (todo-25b). Owner: port/src/t2_config_3ds.c.
 * The 10 `g_cfg_*` renderer knobs are plain globals (externs below); the runtime knobs (ROM path,
 * arena, frame budget, capture trigger, ...) travel in T2Cfg3DS, read once by the frame loop. */
#ifndef T2CFG3DS_H
#define T2CFG3DS_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct T2Cfg3DS {
    const char *romPath;      /* game ROM on SD */
    const char *archivePath;  /* turok2.o2r on SD (tools/assets/mkarchive.py): every engine cartridge read */
    const char *pakDir;       /* controller-pak directory (pakMode 0 only) */
    unsigned arenaMB;         /* game arena size in MB (the 32 MB host default does not fit the 3DS main heap) */
    int frames;               /* frame budget; 0 = run until quit */
    int captureFrame;         /* PPM capture of the first frame presented at or after this VI frame; -1 = off */
    int captureMore[16];      /* further capture frames (`capture_more N`, ascending): frame_capture.<N>.ppm */
    int captureMoreN;
    int captureOnly;          /* 1 = present only around the capture frames, like T2_DRAW_FROM on the PC */
    int audio;                /* 1 = sound world on (ndsp output stays inert; this drives the game side) */
    int verbose;              /* T2PortConfig.verbose */
    int pakMode;              /* T2_PAK_FILE/BLANK/NONE (t2port.h) */
    int drawFrom;             /* present from this VI frame on (0 = all): reach a late scene without drawing the way */
    int skipPak;              /* 1 = leave the controller-pak check as "continue without saving" (--skip-pak-check) */
    int startMode;            /* engine mode to start in, -1 = normal boot (--start-mode) */
    int draw;                 /* 0 = no frame lifecycle (logic-only bring-up aid) */
} T2Cfg3DS;

const T2Cfg3DS *t2cfg3ds(void);
/* Load `path` (missing file = defaults, not an error). Returns the number of lines applied.
 * MUST run before any gfx/tgfx call: gfx_3ds/gfx_citro3d/tgfx_c3d read g_cfg_* DURING init. */
int t2cfg3dsLoad(const char *path);

/* The renderer knobs owned by the config port (definitions in t2_config_3ds.c). */
extern int   g_cfg_debug;
extern int   g_cfg_selftest;
extern int   g_cfg_c3ddiet;
extern int   g_cfg_memlog;
extern int   g_cfg_bottom_backlight;
extern int   g_cfg_stereo_swap;
extern float g_cfg_stereo_z;
extern float g_cfg_stereo_w;
extern float g_cfg_stereo_strength;

#ifdef __cplusplus
}
#endif
#endif /* T2CFG3DS_H */
