/* t2_heap_split_model.h — the PURE arithmetic of the 3DS adaptive heap split (todo-24).
 *
 * WHY A SEPARATE HEADER.  The real override lives in port/src/t2_heapsplit_3ds.c and is ARM-only: it
 * calls svcControlMemory / mappableInit and is compiled ONLY into the `t2_native3ds` archive (no host
 * build, no link until todo-25).  But the *decision* it makes — how a free application-FCRAM region is
 * divided between the kernel safety margin, the newlib main heap and the linear (GPU) heap — is plain
 * integer arithmetic that must be reviewable and testable OFF the device.  So the arithmetic is lifted
 * here as a dependency-free `static inline` function with no libctru include, and the ARM override calls
 * it.  A host unit test (see docs/STATUS.md todo-24 evidence) includes THIS header and checks the same
 * numbers the console will compute, without a device.
 *
 * LIFT SOURCE (read-only T1): ../turok/port/src/sys_3ds.c:51-159 (strong __system_allocateHeaps).
 * Vault pattern 30-architecture/patterns/3ds-adaptive-linear-heap-and-mappableinit-trap.md.  The
 * clamped-not-stepped SAFETY / MAIN_RSV ramps and the `main_rsv <= usable/2` continuity clamp are the
 * fixes for the two non-monotonic cliffs T1 measured (a tier cliff is the same bug class as the flat
 * constant that caused the original boot hang); the model below keeps T1's arithmetic; only the
 * main-heap reserve is this game's own.
 *
 * NOT_TESTED on a console. -DT2_EMU_OLD3DS=ON gives the emulator the Old 3DS's region (t2_heapsplit_3ds.c). */
#ifndef T2_HEAP_SPLIT_MODEL_H
#define T2_HEAP_SPLIT_MODEL_H

#include <stdint.h>

/* One computed split. Field names mirror the g_heap* telemetry so the boot log and the model agree. */
typedef struct {
    uint32_t avail;      /* page-rounded free application FCRAM the split was computed from */
    uint32_t safety;     /* FCRAM left UNMAPPED for kernel thread-TLS + GSP/APT shared maps */
    uint32_t main_rsv;   /* main-heap reserve actually applied (already clamped to <= usable/2) */
    uint32_t usable;     /* avail - safety (or avail/2 on a degenerate region) */
    uint32_t lin_want;   /* linear (GPU) heap size requested: post LIN_CAP + page-align, pre halve-retry */
    uint32_t lin;        /* == lin_want in the pure model; the runtime may halve it on svcControlMemory failure */
    uint32_t main_size;  /* newlib main (malloc) heap size = (usable - lin) page-rounded */
    int      degenerate; /* 1 when lin == 0: the caller MUST svcBreak rather than boot with a 0-byte GPU heap */
} t2_heap_split;

/* Compute the split for a given free application region `avail_in` (bytes). Pure: no allocation, no
 * libctru call, no globals. After ../turok/port/src/sys_3ds.c:53-146. */
static inline void t2_heap_split_model(uint32_t avail_in, t2_heap_split *out)
{
    const uint32_t MB       = 1024u * 1024u;
    const uint32_t LIN_CAP  = 56u * MB;      /* GPU/linear heap ceiling (citro3d textures live here) */
    uint32_t avail = avail_in & ~0xFFFu;     /* page-round down, exactly as the runtime does */
    uint32_t safety, main_rsv_cfg, usable, main_rsv, lin;

    /* Kernel margin: avail/8, clamped to [2MB, 16MB]. Clamped (smooth) not stepped (a step at the
     * 48MB boundary once made the linear heap LOSE ~9MB as the region GREW). */
    safety = (avail / 8u) & ~0xFFFu;
    if (safety < (2u * MB))  safety = (2u * MB);
    if (safety > (16u * MB)) safety = (16u * MB);

    /* newlib main-heap reserve: 3/8 of avail, clamped to [26MB, 32MB]. NOT ../turok's [10MB, 16MB]: that game keeps
     * its heaps in a 40 MB .bss, this one in malloc (8 MB game arena, archive index and swap plans, thread stacks).
     * Measured in Mandarine: main 19.2 MB, linear 6 MB. The Old 3DS has 64 MB minus the image: avail = 62.7 MB here
     * (../turok's console logs: image 40,736,420 + avail 26,361,856 = 64 MB), which gives main 26 and linear 26.4 MiB. */
    main_rsv_cfg = (avail / 8u * 3u) & ~0xFFFu;
    if (main_rsv_cfg < (26u * MB)) main_rsv_cfg = (26u * MB);
    if (main_rsv_cfg > (32u * MB)) main_rsv_cfg = (32u * MB);

    /* Fail-safe usable: never let the margin eat the region. */
    usable = (avail > safety + (2u * MB)) ? (avail - safety) : (avail / 2u);

    /* Continuity clamp: reserve at most HALF of usable, so the two branches of the old
     * `usable > MAIN_RSV ? usable-MAIN_RSV : usable/2` meet instead of stepping (that step dropped lin
     * 1280x for one extra page). */
    main_rsv = (main_rsv_cfg < usable / 2u) ? main_rsv_cfg : (usable / 2u);

    lin = usable - main_rsv;
    if (lin > LIN_CAP) lin = LIN_CAP;
    lin &= ~0xFFFu;

    out->avail      = avail;
    out->safety     = safety;
    out->main_rsv   = main_rsv;
    out->usable     = usable;
    out->lin_want   = lin;
    out->lin        = lin;                 /* halve-retry is a runtime concern, not a model concern */
    out->main_size  = (usable - lin) & ~0xFFFu;
    out->degenerate = (lin == 0u);
}

#endif /* T2_HEAP_SPLIT_MODEL_H */
