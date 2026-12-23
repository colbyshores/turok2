/* t2_sys3ds.c — the 3DS platform runtime rows the renderer archive references (todo-25b).
 *
 * OWNERSHIP.  These are the platform rows of the todo-22 link ledger (port/src/t2_plat3ds_stub.c
 * §3) whose owner the plan §1.3 names as "the platform runtime": plat3dsBootLog (the BOOT_OK
 * channel), plat3dsHeapProbe / plat3dsHeapLargestFree, input3dsScan, turokGfxRenderFrame, and the
 * __stacksize__ override.  The rows are DELETED from the stub, not shadowed (plan §5.3 F4: a
 * second strong definition is a hard multiple-definition; --allow-multiple-definition is banned).
 *
 * LIFT SOURCE (read-only T1): ../turok/port/src/sys_3ds.c — __stacksize__ :26, boot-log path
 * constants :192-193, plat3dsBootLog :298+, heap probe :215+.  T2's paths are `3ds/turok2/`, not
 * T1's `3ds/turok/` (plan §6 SD layout).
 *
 * THE BOOT-LOG GATE (plan §5.6).  T1's plat3dsBootLog returns early on !g_cfg_debug, and with the
 * default 0 the marker NEVER writes — the plan calls this a gate trap.  T2 splits the channel:
 *   · plat3dsBootLog()      — gated by g_cfg_debug like T1 (keeps per-frame [tgfx3ds] instruments
 *                             silenceable); the config port defaults g_cfg_debug to 1 on 3DS.
 *   · plat3dsBootLogForce() — unconditional; the BOOT marker and the capture result lines use it,
 *                             so BOOT_OK and a capture verdict can NEVER be lost to a config value.
 * Both write append+fflush per line (T1: "a data-abort can't lose the trail") plus
 * svcOutputDebugString (Luma; Mandarine does not surface it pre-sdmc — T1 note — so the SD file is
 * the channel the runbook reads).
 *
 * turokGfxRenderFrame (plan §1.3): the stub's `return 0` pinned every frame to ordinal 0 and
 * broke the once-per-frame dedupe/throttle at tgfx_c3d.c:256/1207/1214.  The real ordinal is the
 * PRESENTED-frame counter the frame loop bumps (t2sys3dsNotePresented) — one increment per frame
 * that ran the full lifecycle, i.e. per frame the dedupe/throttle call sites actually describe.
 */
#ifdef PLATFORM_3DS

#include <3ds.h>
#include <malloc.h>
#include <reent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

/* ═════════════════════════════════ main thread stack ════════════════════════════════════════════
 * 2 MB; overrides libctru's WEAK 32 KB default (T1 sys_3ds.c:26 — "the deep cart/asset loader
 * chain overflows libctru's default 32 KB stack -> heap free-list corruption / data-abort").
 * T2's main thread does not run the game (mainproc is its own t2os thread), but it does run
 * config load + gfx/C3D init (shader compilation) + the frame pump, and the value is proven by T1.
 * The kernel allocates it from the application region BEFORE main, so it does not compete with the
 * newlib heap; it does reduce the `avail` the heap split sees (t2_heapsplit_3ds.c). */
unsigned int __stacksize__ = 2u * 1024u * 1024u;

/* ═════════════════════════════════ boot log ═════════════════════════════════════════════════════ */
#define T2_BOOTLOG_DIR  "sdmc:/3ds/turok2"
#define T2_BOOTLOG_PATH "sdmc:/3ds/turok2/boot.log"

/* The g_cfg_* knobs are owned by port/src/t2_config_3ds.c (todo-25b). */
extern int g_cfg_debug;

/* ★ THREAD SAFETY (a T2 difference from T1, which ran the game inline on one thread): the boot log
 * is written from the PLATFORM thread AND the game threads (the [tls] proof lines from the t2os
 * trampoline, TUROK_TRACE from game code). devkitARM's fatfs/sdmc is NOT thread-safe, so every
 * fopen..fclose is serialised under a LightLock (libctru; vault
 * 60-references/3ds-platform/arm11/03-multicore-threading.md). LightLock_Init is idempotent-safe
 * to call; initialising statically avoids a first-call race. */
static LightLock s_bootlog_lock;   /* BSS-zero == LightLock_Init (libctru's Init is `*lock = 0`) */

static void bootlog_write(const char *msg)
{
    FILE *f;
    if (msg == NULL) return;
    svcOutputDebugString(msg, (int) strlen(msg));   /* Luma debug console (NOT surfaced by
                                                     * Mandarine pre-sdmc — T1 — so this is a
                                                     * bonus channel, not the evidence channel) */
    LightLock_Lock(&s_bootlog_lock);
    f = fopen(T2_BOOTLOG_PATH, "a");
    if (f == NULL) {          /* no SD: nothing else can be done; the caller cannot fail */
        LightLock_Unlock(&s_bootlog_lock);
        return;
    }
    fputs(msg, f);
    fputc('\n', f);
    fflush(f);
    fclose(f);
    LightLock_Unlock(&s_bootlog_lock);
}

void plat3dsBootLog(const char *msg)
{
    if (!g_cfg_debug) return;   /* T1's gate (sys_3ds.c:303-304); the 3DS config port defaults
                                 * g_cfg_debug to 1 so the gate never hides the boot by default */
    bootlog_write(msg);
}

/* The unconditional channel: the BOOT marker + capture results. See header for why. */
void plat3dsBootLogForce(const char *msg)
{
    bootlog_write(msg);
}

/* Create the SD directory tree. Called by main() before the first log line (FAT has no mkdir -p,
 * so each level is created in order; EEXIST is the normal case and every error is ignored — a
 * missing directory shows up as a missing boot.log, which the runbook treats as NO_LOG). */
void t2sys3dsInitDirs(void)
{
    mkdir("sdmc:/3ds", 0777);
    mkdir(T2_BOOTLOG_DIR, 0777);
}

/* ═════════════════════════════ heap probes (T1 sys_3ds.c:215+ shape) ════════════════════════════
 * plat3dsHeapLargestFree: newlib's "free bytes" cannot answer "is a block this large available";
 * bisect with trial mallocs under the allocator lock (T1's method, MDK-style probe). */
unsigned int plat3dsHeapLargestFree(void)
{
    struct mallinfo mi = mallinfo();
    struct _reent *r = _REENT;
    unsigned int lo = 0;
    unsigned int hi = (unsigned int) mi.fordblks;
    if (hi == 0) return 0;
    __malloc_lock(r);
    while (hi - lo > 4096u) {
        unsigned int mid = lo + (hi - lo) / 2u;
        void *trial = _malloc_r(r, mid);
        if (trial != NULL) {
            _free_r(r, trial);
            lo = mid;
        } else {
            hi = mid;
        }
    }
    __malloc_unlock(r);
    return lo;
}

void plat3dsHeapProbe(const char *tag)
{
    struct mallinfo mi = mallinfo();
    char b[192];
    snprintf(b, sizeof b,
             "[heap-probe] %s: arena=%d used=%d free=%d largest=%u linearFree=%u",
             tag != NULL ? tag : "-", mi.arena, mi.uordblks, mi.fordblks,
             plat3dsHeapLargestFree(), (unsigned) linearSpaceFree());
    plat3dsBootLog(b);
}

/* ═════════════════════════════ input scan ═══════════════════════════════════════════════════════
 * Called by gfx_3ds_handle_events every frame (gfx_3ds.c:241).  One hidScanInput() per frame,
 * results published for the controller hooks in t2_main3ds.c (the game reads pads through
 * T2Port_SetContHooks; the hooks run on the GAME thread, this runs on the platform thread — the
 * shared words are single-word reads, benign tearing at worst, and a missed frame of pad state is
 * not a correctness property). */
static u64 s_held;
static u64 s_down;

void input3dsScan(void)
{
    hidScanInput();
    s_held = hidKeysHeld();
    s_down = hidKeysDown();
}

u64 t2sys3dsHeld(void) { return s_held; }
u64 t2sys3dsDown(void) { return s_down; }

/* ═════════════════════════════ render-frame ordinal ═════════════════════════════════════════════
 * The real frame ordinal the ledger row promised (see header). Bumped by the frame loop once per
 * PRESENTED frame (after the ending task's lifecycle), read by tgfx_c3d.c's dedupe/throttle sites
 * and (under TUROK_CMDDUMP only, not this build) the cmd-dump gate. */
static volatile int s_renderFrame;

int turokGfxRenderFrame(void) { return s_renderFrame; }
void t2sys3dsNotePresented(void) { s_renderFrame++; }

#ifdef T2_HW_AUTOQUIT
/* ═════════════════════════════ unattended hardware runs (tools/hw_cycle.sh) ═════════════════════
 * Only in builds configured with -DT2_HW_AUTOQUIT=<seconds>. The run ends by itself, writes the
 * marker the host polls for, and names the netload stub as the next program, so that the console
 * listens for the next build again. As in ../turok/port/src/sys_3ds.c: hb:ldr SetTarget and argv,
 * then a plain exit; never an APT jump, which wedged the Old 3DS there. */
#define T2_HW_DONE_PATH T2_BOOTLOG_DIR "/hw_done.txt"

void t2sys3dsHarnessArm(void)
{
    remove(T2_HW_DONE_PATH);     /* a marker of an earlier run must not end this one */
}

void t2sys3dsHarnessDone(void)
{
    static const char path[] = "/3ds/netload_stub.3dsx";
    static char argvbuf[0x400];
    Handle hbldr;
    u32 *cmd;
    Result rc;
    FILE *f = fopen(T2_HW_DONE_PATH, "w");
    if (f != NULL) {
        fprintf(f, "done tick=%llu\n", (unsigned long long) svcGetSystemTick());
        fclose(f);
    }
    if (R_FAILED(svcConnectToPort(&hbldr, "hb:ldr"))) return;   /* no Luma loader: exit to the menu */
    cmd = getThreadCommandBuffer();
    cmd[0] = IPC_MakeHeader(2, 0, 2);
    cmd[1] = IPC_Desc_StaticBuffer(sizeof path, 0);
    cmd[2] = (u32) path;
    rc = svcSendSyncRequest(hbldr);
    if (R_SUCCEEDED(rc)) rc = (Result) cmd[1];
    if (R_SUCCEEDED(rc)) {
        ((u32 *) argvbuf)[0] = 1;
        snprintf(argvbuf + 4, sizeof argvbuf - 4, "sdmc:%s", path);
        cmd[0] = IPC_MakeHeader(3, 0, 2);
        cmd[1] = IPC_Desc_StaticBuffer(sizeof argvbuf, 1);
        cmd[2] = (u32) argvbuf;
        svcSendSyncRequest(hbldr);
    }
    svcCloseHandle(hbldr);
}
#endif

#endif /* PLATFORM_3DS */
