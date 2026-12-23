#ifndef STRUCTS_FRAME_H
#define STRUCTS_FRAME_H

/* One frame in flight (Turok 3's CFrameData, references/turok3/include/
 * tengine.h; 8 bytes longer here: the word at 0x128). The engine keeps three
 * in a ring through m_pPrev / m_pNext (CEngineApp.m_FrameData, structs/
 * game.h; set up by CEngineApp__Construct). gEngineApp_m_pCurrentFrameData (CEngineApp.m_pCurrentFrameData)
 * is the frame being built; CEngineApp__Update copies it to gFrameData, the frame
 * CEngineApp__Draw finishes and sends (m_Msg) to the RSP task queue gGfxFrameMessageQueue.
 * On the N64 a frame also carried its two display lists (0x114..0x120); here the draws are staged
 * through t2native.h and only the frame's set of cache locks is left of them. */

#include "common.h"
#ifdef TARGET_PORT
#include "structs/sched.h"
#endif

/* The message the scheduler gets when the frame is done (an OSScMsg,
 * Turok 3's GFXMsg). */
typedef struct CFrameMsg {
    /* 0x00 */ s16 m_Type;               /* 2 at start (CEngineApp__Construct) */
    /* 0x02 */ u8 unk2[0x20 - 0x2];
} CFrameMsg; /* size 0x20 */

typedef struct CFrameData {
    /* 0x000 */ u8 m_SunFrame[0x20];     /* CSunFrameData (CSunFrameData__Construct) */
#ifdef TARGET_PORT
    OSScTask m_Task;                     /* structs/sched.h: the host scheduler's task */
    OSScTask m_LineTask;
#else
    /* 0x020 */ u8 m_Task[0x68];         /* OSScTask */
    /* 0x088 */ u8 m_LineTask[0x68];     /* OSScTask */
#endif
    /* 0x0F0 */ CFrameMsg m_Msg;         /* sent to gGfxFrameMessageQueue when the frame is done */
    /* 0x110 */ uptr m_pFrameBuffer;     /* its colour image (gCFB[i]); an address */
    /* 0x114 */ s32 m_nCacheLocks;       /* gEvenOdd: which lock bit of CCache its blocks have */
    /* 0x118 */ u8 pad118[0x124 - 0x118];
    /* 0x124 */ u32 m_nPredictTicks;     /* the retraces the frame took (gNextTicks) */
    /* 0x128 */ s32 m_bLines;            /* the automap is drawn, in a second task (Automap_IsShown) */
    /* 0x12C */ struct CFrameData *m_pPrev;
    /* 0x130 */ struct CFrameData *m_pNext;
    /* 0x134 */ u8 unk134[0x140 - 0x134];
} CFrameData; /* size 0x140 */

/* Read as a plain pointer, gEngineApp_m_pCurrentFrameData makes some files schedule their code
 * differently from the ROM: CCamera__Advance, Render_DrawTextLines, CEngineApp__Draw and
 * CEngineApp__ClearDepthRect read it as gEngineApp.m_pCurrentFrameData (structs/game.h,
 * the same address), Automap_Draw keeps a local array declaration. */
extern CFrameData *gEngineApp_m_pCurrentFrameData;    /* the frame being built */

/* A screen mode, as Video_SetMode / func_0042456C start it: gVideoModes holds
 * the NTSC modes, then the PAL/MPAL ones (gVideoModesPAL, a symbol of its own
 * that some files use), each indexed by the resolution set gResolution
 * (1 with the expansion pak). */
typedef struct VideoMode {
    /* 0x00 */ s32 width;
    /* 0x04 */ s32 height;
    /* 0x08 */ s32 unk8;
    /* 0x0C */ s32 unkC;
    /* 0x10 */ s32 unk10;
    /* 0x14 */ s32 unk14;
    /* 0x18 */ s32 unk18;
} VideoMode; /* size 0x1C */

extern VideoMode gVideoModes[2][5] DATA_ALIGN4;
extern VideoMode gVideoModesPAL[5] DATA_ALIGN4;

/* The graphics pool gPoolBuffers (GfxPool_Alloc / GfxPool_Clear / GfxPool_Free): the
 * cache blocks of the three colour frame buffers, the depth buffer and the audio heap (structs/cache.h CMemEntry; was GfxPool). */
typedef struct CGfxPool {
    /* 0x00 */ s32 ready;
    /* 0x04 */ u32 pad4[2];                 /* the display lists' and the RSP FIFO's blocks on the N64 */
    /* 0x0C */ struct CMemEntry *fb[3];     /* gCFB */
    /* 0x18 */ struct CMemEntry *depth;     /* gDepthBuffer */
    /* 0x1C */ struct CMemEntry *vtx;       /* gAudioHeapBase */
} CGfxPool; /* size 0x20 */

#endif
