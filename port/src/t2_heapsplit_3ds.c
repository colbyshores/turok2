/* t2_heapsplit_3ds.c — T2's adaptive 3DS heap split + real g_heap* telemetry (todo-24).
 *
 * WHAT THIS IS.  A strong override of libctru's weak `__system_allocateHeaps`, lifted from the
 * hardware-verified T1 reference ../turok/port/src/sys_3ds.c:51-159, plus the nine `g_heap*` telemetry
 * globals that used to be inert zeros in t2_plat3ds_stub.c (they are now WRITTEN here).  libctru's
 * default split dumps almost the whole application region into the newlib MAIN heap and starves the
 * LINEAR (GPU) heap where citro3d textures live; this override reserves the main heap the port actually
 * needs and hands the surplus to the linear heap, computed ADAPTIVELY from the free application region
 * so a smaller region (Old 3DS) scales the GPU heap DOWN instead of starving main.
 *
 * WHY THE ARITHMETIC IS IN A HEADER.  The split decision is pure integer math and lives in
 * port/include/t2_heap_split_model.h so it is host-testable without a device (docs/STATUS.md todo-24
 * evidence runs it against T1's vectors).  This file only does the libctru side: read the free region,
 * call the model, map the two heaps, and — the load-bearing line a naive override forgets —
 * mappableInit().
 *
 * ★ THE mappableInit TRAP (vault 30-architecture/patterns/3ds-adaptive-linear-heap-and-mappableinit-trap.md).
 * An override REPLACES libctru's default allocator, which also initialises the mappable VA region.  If
 * this function does not call mappableInit(OS_MAP_AREA_BEGIN, OS_MAP_AREA_END) itself, mappableAlloc()
 * (gspInit's GSP shared memory, and C3D) returns NULL and gspInit dereferences it -> data abort at boot
 * (FAR=0x800).  It is the last line here for that reason; do not "tidy" it away.
 *
 * STATUS. Runs in Mandarine, also with the Old 3DS's region (-DT2_EMU_OLD3DS=ON). NOT_TESTED on a console.
 */
#ifdef PLATFORM_3DS

#include <stdint.h>
#include <3ds.h>                 /* osGetMemRegionFree, svcControlMemory, svcBreak, mappableInit, __ctru_* */

#include "t2_heap_split_model.h"

/* libctru/crt0-provided heap globals (env.h exposes only the *_size ones inside inline accessors). */
extern u32 __ctru_heap, __ctru_heap_size, __ctru_linear_heap, __ctru_linear_heap_size;
extern char *fake_heap_start, *fake_heap_end;

/* ★ BOOT-TIME HEAP-SPLIT TELEMETRY (moved here from t2_plat3ds_stub.c, which zeroed them).  These run
 * before any filesystem or socket exists, so __system_allocateHeaps cannot log; it records the split
 * here and gfx_citro3d_init prints it as `[heap] ...` once the log channel is up (gfx_citro3d.cpp:835).
 * A wrong split is otherwise invisible until the GPU writes over the code segment.  Types match the
 * stub's uint32_t so the reader's printf casts are unchanged. */
uint32_t g_heapAvail, g_heapUsable, g_heapLinWant, g_heapLin, g_heapLinTries;
uint32_t g_heapLinBase, g_heapMain, g_heapMainSize, g_heapAppBase;

void __system_allocateHeaps(void)   /* strong -> overrides libctru's weak default (link is todo-25) */
{
    t2_heap_split sp;
    u32 avail = osGetMemRegionFree(MEMREGION_APPLICATION) & ~0xFFFu;
    Result linRes;
    u32 tmp;

#ifdef T2_EMU_OLD3DS
    /* Emulator builds only (-DT2_EMU_OLD3DS=ON): Mandarine gives a .3dsx a 96 MB application region whatever console it
     * emulates; the Old 3DS has 64 MB. Leaving the difference unmapped gives the split the console's `avail`. */
    if (osGetMemRegionSize(MEMREGION_APPLICATION) > (64u << 20))
        avail -= osGetMemRegionSize(MEMREGION_APPLICATION) - (64u << 20);
#endif

    /* No osGetMemRegionAddress in this libctru; the address of this very function is the honest proxy
     * for where the image's .text actually landed (T1 sys_3ds.c:56). */
    g_heapAppBase = (u32)(uintptr_t)&__system_allocateHeaps;
    g_heapAvail   = avail;

    /* All the arithmetic is the host-tested model; nothing here decides a size by hand. */
    t2_heap_split_model(avail, &sp);
    g_heapUsable  = sp.usable;
    g_heapLinWant = sp.lin_want;

    /* Fail closed on a zero-size linear heap: a 0-byte svcControlMemory would boot the port with a
     * 0-byte GPU heap — the same silent failure this function exists to refuse (T1 sys_3ds.c:99). */
    if (sp.degenerate) svcBreak(USERBREAK_PANIC);

    linRes = svcControlMemory(&__ctru_linear_heap, 0, 0, sp.lin, MEMOP_ALLOC_LINEAR, MEMPERM_READWRITE);
    /* Halve on retry: guarantees termination (strictly decreasing, explicit no-progress break) and that
     * 1 MiB is reached whenever lin started above 1 MiB. It is a safety net, not a search (a size between
     * two halvings is never tried) — accepted, per T1 sys_3ds.c:126-139. */
    while (R_FAILED(linRes) && sp.lin > (1u << 20)) {
        u32 next = (sp.lin / 2u) & ~0xFFFu;
        if (next < (1u << 20)) next = (1u << 20);
        if (next == sp.lin) break;                    /* no progress possible — do not spin */
        g_heapLinTries++;
        sp.lin = next;
        linRes = svcControlMemory(&__ctru_linear_heap, 0, 0, sp.lin, MEMOP_ALLOC_LINEAR, MEMPERM_READWRITE);
    }
    if (R_FAILED(linRes)) svcBreak(USERBREAK_PANIC);  /* no linear heap => no GPU, do not continue */
    __ctru_linear_heap_size = sp.lin;
    g_heapLin     = sp.lin;
    g_heapLinBase = (u32)__ctru_linear_heap;

    /* main (malloc) heap = the rest of `usable` (NOT all of `avail` — that is the whole point), sized
     * from the FINAL lin so a halve-retry returns the freed bytes to main (T1 sys_3ds.c:144-151). */
    __ctru_heap      = OS_HEAP_AREA_BEGIN;
    __ctru_heap_size = (sp.usable - sp.lin) & ~0xFFFu;
    g_heapMain     = (u32)__ctru_heap;
    g_heapMainSize = (u32)__ctru_heap_size;
    tmp = 0;
    if (R_FAILED(svcControlMemory(&tmp, __ctru_heap, 0, __ctru_heap_size, MEMOP_ALLOC, MEMPERM_READWRITE)))
        svcBreak(USERBREAK_PANIC);                    /* cannot run without a main heap */

    fake_heap_start = (char *)__ctru_heap;
    fake_heap_end   = fake_heap_start + __ctru_heap_size;

    /* ★ REQUIRED (see file header): an override must initialise the mappable VA region itself, or
     * mappableAlloc() (gspInit / C3D) returns NULL and boot aborts in GSP. */
    mappableInit(OS_MAP_AREA_BEGIN, OS_MAP_AREA_END);
}

#endif /* PLATFORM_3DS */
