/* t2_capture_3ds.c — frame-locked 3DS framebuffer capture to PPM (todo-24).
 *
 * WHAT THIS IS.  A compile-and-archive capture writer lifted from the hardware-verified T1 reference
 * ../turok/port/src/sys_3ds.c:521-566 (plat3dsCaptureTopFB), plus a bottom-screen variant.  It reads the
 * framebuffer the LAST frame's own display transfer wrote (via gfx_citro3d_frame_output[_bottom], which
 * latches BEFORE C3D_FrameEnd and waits on the GPU queue) and writes a plain P6 PPM.  This is deliberately
 * NOT the emulator's wall-clock screenshot: a screenshot lands on whatever frame the host happens to show,
 * so two arms of the same scene differ by a noise floor above the PC gate.  Capturing at a render-frame
 * index known to both arms makes `mae`/`bad_pct` mean what they mean on PC.
 *
 * WHY THE LATCH MATTERS (vault 30-architecture/patterns/
 * a-capture-that-reads-a-live-swapped-buffer-names-the-latch-frame-not-the-pixel-frame.md).  The guest
 * framebuffer is BGR8 (gfxInit(GSP_BGR8_OES,...) in gfx_3ds.c:98), so R/B are swapped for a normal PPM.
 * gfxGetFramebuffer AFTER a VBlank wait names the OTHER buffer (the frame before) once the queue's finish
 * callback has swapped; which buffer a naive capture got depended on GPU time against VBlank, so on
 * hardware it changed with build layout.  The latch in gfx_citro3d_finish_render fixes the frame; the D-cache
 * is invalidated over the image because the GPU (not the CPU) wrote it.
 *
 * SCOPE / STATUS.  COMPILE-AND-ARCHIVE ONLY (todo-24): the object is in `t2_native3ds`, but NOTHING CALLS
 * it yet.  The frame trigger (env equivalent of the host T2_SHOT, called from the todo-25 frame loop after
 * finish_render) and the Mandarine/hardware runbook are todo-25/todo-26.  No boot, no device, no `.3dsx`
 * here.  The TOP path mirrors T1's hardware-verified writer; the BOTTOM path is a T2 addition with NO T1
 * precedent — its on-hardware stride/packing is NOT_TESTED (it assumes the same tight BGR8 w*h*3 layout
 * the top uses).  A failed fopen is logged, not silently returned: absence must not read as zero.
 */
#ifdef PLATFORM_3DS

#include <stdio.h>
#include <3ds.h>

/* Frame-locked framebuffer accessors, defined in gfx_citro3d.cpp (extern "C"). Each waits on the GPU
 * queue and returns the buffer the last frame's transfer wrote, plus its dimensions (NULL before frame 1). */
extern u8 *gfx_citro3d_frame_output(u16 *w, u16 *h);
extern u8 *gfx_citro3d_frame_output_bottom(u16 *w, u16 *h);

/* Boot/diagnostic log (owner: platform runtime; inert stub today, real SD writer at todo-25). */
extern void plat3dsBootLog(const char *msg);

/* Write one framebuffer to `path` as a P6 PPM, swapping the guest BGR8 to RGB. `fb` is the frame-locked
 * buffer, `w`x`h` its dimensions, `tag` names the screen in the log line. Returns 0 on success, negative
 * on failure (-1 no frame, -2 fopen, -3 rename). Writes a sibling .tmp then rename()s so the harness can
 * never copy a half-written frame (a partial PPM reads as "the arms differ"). Lifted T1 sys_3ds.c:521-566. */
static int capture_fb_ppm(const u8 *fb, u16 w, u16 h, const char *path, const char *tag)
{
    long nonblack = 0, i, n;
    char b[600];   /* sized to hold two full path operands (tmp + path) without -Wformat-truncation */
    char tmp[256];
    FILE *f;

    if (!fb) {
        snprintf(b, sizeof b, "[capture] FAILED: no %s frame output yet", tag);
        plat3dsBootLog(b);
        return -1;
    }
    n = (long) w * h * 3;
    /* The GPU wrote this buffer; the ARM D-cache may hold stale lines. Invalidate before reading. */
    GSPGPU_InvalidateDataCache((void *) fb, (u32) n);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    f = fopen(tmp, "wb");
    if (!f) {
        snprintf(b, sizeof b, "[capture] FAILED: fopen('%s')", tmp);
        plat3dsBootLog(b);
        return -2;
    }
    fprintf(f, "P6\n%u %u\n255\n", (unsigned) w, (unsigned) h);
    for (i = 0; i + 2 < n; i += 3) {
        unsigned char r = fb[i + 2], g = fb[i + 1], bl = fb[i];   /* BGR8 -> RGB */
        unsigned char rgb[3] = { r, g, bl };
        fwrite(rgb, 1, 3, f);
        if (r | g | bl) nonblack++;
    }
    fclose(f);
    remove(path);                        /* rename() on FAT is not guaranteed to replace */
    if (rename(tmp, path) != 0) {
        snprintf(b, sizeof b, "[capture] FAILED: rename('%s' -> '%s')", tmp, path);
        plat3dsBootLog(b);
        return -3;
    }
    snprintf(b, sizeof b, "[capture] frame-locked %s-fb %ux%u nonblack=%ld -> %s",
             tag, (unsigned) w, (unsigned) h, nonblack, path);
    plat3dsBootLog(b);
    return 0;
}

/* Capture the top-left eye framebuffer the last frame wrote. `path` is supplied by the caller (todo-25
 * frame loop; T1 convention: a fixed sdmc path the caller removes before a run). Lifted T1 plat3dsCaptureTopFB. */
int plat3dsCaptureTopFB(const char *path)
{
    u16 w = 0, h = 0;
    u8 *fb = gfx_citro3d_frame_output(&w, &h);
    return capture_fb_ppm(fb, w, h, path, "top");
}

/* Capture the bottom-screen framebuffer the last frame wrote. Same frame-lock and BGR8 swap as the top.
 * ★ NOT_TESTED: no T1 precedent; the bottom's on-hardware stride/packing is assumed tight BGR8 w*h*3 like
 * the top and must be confirmed at todo-25/26 before its output is trusted by a compare harness. */
int plat3dsCaptureBottomFB(const char *path)
{
    u16 w = 0, h = 0;
    u8 *fb = gfx_citro3d_frame_output_bottom(&w, &h);
    return capture_fb_ppm(fb, w, h, path, "bottom");
}

#endif /* PLATFORM_3DS */
