#ifndef GLOBALS_UCODE_H
#define GLOBALS_UCODE_H

/* The RSP microcode the audio manager names (PR/rspboot.h, aspMain), 0x800BC330-0x800BFF50:
 * text and data starts, typed u64[] as the SDK declares them. */

#include "common.h"

extern u64 rspbootTextStart[];
extern u64 gspF3DEX_NoN_fifoTextStart[]; /* where rspboot's text ends */
extern u64 aspMainTextStart[];
extern u64 aspMainDataStart[];

#endif
