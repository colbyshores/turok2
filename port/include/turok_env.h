/* turok_env.h -- the environment switches the port reads, behind one table.
 *
 * The table is read once, on the first turokEnv() call. turokEnv() returns the variable's value or
 * NULL when it is unset; an empty value is returned as "". On 3DS no variable is ever set, so every
 * lookup returns NULL. */
#ifndef TUROK_ENV_H
#define TUROK_ENV_H

typedef enum TurokEnvId {
    TENV_TEX_CENSUS,            /* TUROK_TEX_CENSUS: log every texture create with a content sum */
    TENV_NATIVE_MESHLOG,        /* TUROK_NATIVE_MESHLOG: mesh indices to log per draw ("-1" = all) */
    TENV_NATIVE_MESHLOG_FRAME,  /* TUROK_NATIVE_MESHLOG_FRAME: restrict MESHLOG to one native frame */
    TENV_NATIVE_IDBUF,          /* TUROK_NATIVE_IDBUF: paint each native draw with its mesh handle */
    TENV_NATIVE_WATCH,          /* TUROK_NATIVE_WATCH: "x,y" pixel to trace */
    TENV_NATIVE_WATCH_FRAME,    /* TUROK_NATIVE_WATCH_FRAME: frame the watch fires on */
    TENV_NATIVE_WATCH_SIZE,     /* TUROK_NATIVE_WATCH_SIZE: "WxH" capture size of the watch */
    TENV_NATIVE_WATCH_ALL,      /* TUROK_NATIVE_WATCH_ALL: cover-probe every mesh */
    TENV_NATIVE_SKIPMESH,       /* TUROK_NATIVE_SKIPMESH: mesh handles to skip */
    TENV_NATIVE_ONLYMESH,       /* TUROK_NATIVE_ONLYMESH: draw only these mesh handles */
    TENV_NATIVE_DYNLOG,         /* TUROK_NATIVE_DYNLOG: log dynamic draws */
    TENV_NATIVE_DYNFRAME,       /* TUROK_NATIVE_DYNFRAME: "N" or "N-": frame gate of DYNLOG */
    TENV_KILLALL,               /* TUROK_KILLALL: kill every active enemy from frame 100 */
    TENV_REGENLOG,              /* TUROK_REGENLOG: log the TUROK_KILLALL kills */
    TENV_REGENSTATE,            /* TUROK_REGENSTATE: trace a regenerated enemy's combat state */
    TENV_FORCERUN,              /* TUROK_FORCERUN: force the run/walk overlay on */
    TENV_AUDIO_LOCKSTEP,        /* TUROK_AUDIO_LOCKSTEP: PC: N synth frames per presented frame, no audio thread */
    TENV_VOICESTATS,            /* TUROK_VOICESTATS: report voice-engine statistics at exit */
    TENV_VOICE_SOFT,            /* TUROK_VOICE_SOFT: test hook, "auxonly" or "drymute" (soft voice engine) */
    TENV_VOICEPACK,             /* TUROK_VOICEPACK: path of the voice pack (PC; 3DS uses romfs/sdmc) */
    TENV_WAVEDUMP,              /* TUROK_WAVEDUMP: directory to dump decoded voice waves into */
    TENV_DRAWSTATS,             /* TUROK_DRAWSTATS: one [drawstats] line per replayed frame */
    TENV_STAGEHASH,             /* TUROK_STAGEHASH: one [stagehash] line per replayed frame (host) */
    TENV_CAPONCE_CHECK,         /* TUROK_CAPONCE_CHECK: self-check of the cached light publish and MP */
    TENV_RETAIN_CHECK,          /* TUROK_RETAIN_CHECK: 1 = WORLD-RETAIN replay-vs-slow-path check, 2 = counters (host) */
    TENV_SECT_CHECK,            /* TUROK_SECT_CHECK: 1 = SECTION-FAST replay-vs-slow-path check, 2 = counters (host) */
    TENV_NATIVE_RANGE,          /* TUROK_NATIVE_RANGE: "a,b" replays only staged records [a,b) */
    TENV_SELFTEST,              /* TUROK_SELFTEST: comma list of renderer self-tests to run: clip,frame,owner,rendermodes,dcr,tex,vp,decoder,skinmesh,lit,recipes */
    TENV_MEMW,                  /* TUROK_MEMW: N = a [memw] residency line every N frames, plus [memlvl] (host) */
    TENV_P1VERIFY,              /* TUROK_P1VERIFY: re-run the in-stage cull test and report any disagreement
                                 * with the hoisted one (item 1, docs/merge-evidence/p1-hoisted-cull.md) */
    TENV_CLIPCENSUS,            /* TUROK_CLIPCENSUS: near-plane drop census - one [clipcensus] line per frame
                                 * with straddle/shell/behind buckets per drop site (turok_gfx.h); the value
                                 * doubles as the MP-sample budget (1 = the default 4 samples per bucket) */
    TENV_NATIVE_NODCLEAR,       /* TUROK_NATIVE_NODCLEAR: "1" = suppress the mid-frame depth-clear executor
                                 * entirely (early return, one suppression log per run). Control arm, todo 12:
                                 * separates "the clear was never needed" from "removing it was safe". */
    TENV_NATIVE_DCRWHOLE,       /* TUROK_NATIVE_DCRWHOLE: "1" = the PRE-CHANGE whole-target depth clear for
                                 * EVERY staged rect (not merely disabling the full-target arm) - reproduces
                                 * the pre-change frames byte for byte. Regression A/B arm, todo 12. */
    TENV_NATIVE_VPSCGLOBAL,     /* TUROK_NATIVE_VPSCGLOBAL: "1" = replay applies the frame's FINAL build-time
                                 * viewport/scissor globals to EVERY staged draw (the pre-todo-16 behaviour:
                                 * every view replays at the main camera's full-target rect). Reproduces the
                                 * pre-fix frames byte for byte. Regression A/B arm, todo 16. */
    TENV_NATIVE_LITZERO,        /* TUROK_NATIVE_LITZERO: "1" = a ZERO-LENGTH light / look-at
                                 * direction publishes a zero coefficient instead of the baseline's
                                 * 0/0 NaN (turok_normalize3 in tgfx_common.c). The baseline
                                 * NormalizeVector has no zero guard either, and on GL the NaN is
                                 * inert (the consumer's `d > 0` test is false for NaN), so this is
                                 * C3D-readiness, not a parity fix. Default OFF, host-only (inert on
                                 * 3DS). todo-20 S6. */
    TENV_COUNT
} TurokEnvId;

const char *turokEnv(TurokEnvId id);

/* 1 when `name` is one of the comma-separated words of the variable's value, else 0. */
int turokEnvHasWord(TurokEnvId id, const char *name);

#endif
