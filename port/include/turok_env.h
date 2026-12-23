/* turok_env.h -- the read-only instruments of the renderer, behind one table. None may change the
 * picture (tools/check_no_switches.sh).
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
    TENV_NATIVE_WATCH,          /* TUROK_NATIVE_WATCH: "x,y" pixel to trace */
    TENV_NATIVE_WATCH_FRAME,    /* TUROK_NATIVE_WATCH_FRAME: frame the watch fires on */
    TENV_NATIVE_WATCH_SIZE,     /* TUROK_NATIVE_WATCH_SIZE: "WxH" capture size of the watch */
    TENV_NATIVE_WATCH_ALL,      /* TUROK_NATIVE_WATCH_ALL: cover-probe every mesh */
    TENV_NATIVE_DYNLOG,         /* TUROK_NATIVE_DYNLOG: log dynamic draws */
    TENV_NATIVE_DYNFRAME,       /* TUROK_NATIVE_DYNFRAME: "N" or "N-": frame gate of DYNLOG */
    TENV_DRAWSTATS,             /* TUROK_DRAWSTATS: one [drawstats] line per replayed frame */
    TENV_STAGEHASH,             /* TUROK_STAGEHASH: one [stagehash] line per replayed frame (host) */
    TENV_CAPONCE_CHECK,         /* TUROK_CAPONCE_CHECK: self-check of the cached light publish and MP */
    TENV_SELFTEST,              /* TUROK_SELFTEST: comma list of renderer self-tests to run: clip,frame,owner,rendermodes,dcr,tex,vp,decoder,skinmesh,lit,recipes */
    TENV_MEMW,                  /* TUROK_MEMW: N = a [memw] residency line every N frames, plus [memlvl] (host) */
    TENV_P1VERIFY,              /* TUROK_P1VERIFY: re-run the in-stage cull test and report any disagreement
                                 * with the hoisted one (item 1, docs/merge-evidence/p1-hoisted-cull.md) */
    TENV_CLIPCENSUS,            /* TUROK_CLIPCENSUS: near-plane drop census - one [clipcensus] line per frame
                                 * with straddle/shell/behind buckets per drop site (turok_gfx.h); the value
                                 * doubles as the MP-sample budget (1 = the default 4 samples per bucket) */
    TENV_COUNT
} TurokEnvId;

const char *turokEnv(TurokEnvId id);

/* 1 when `name` is one of the comma-separated words of the variable's value, else 0. */
int turokEnvHasWord(TurokEnvId id, const char *name);

#endif
