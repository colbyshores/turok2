/* t2inputscript.h: scripted input on port 1 (docs/port/INPUT.md section 3), shared by the PC
 * (--input) and the 3DS (turok2.cfg `input`), so one script replays the same run on both.
 *   BUTTON@F        press BUTTON for T2_INPUT_HOLD frames from frame F on
 *   BUTTON@F1..F2   hold BUTTON from frame F1 to F2 (inclusive)
 *   SX=V@F1..F2     stick X = V (-128..127, + = right) over the range (SY: + = up)
 * Buttons: A B Z START DU DD DL DR L R CU CD CL CR. Entries are separated by commas or white
 * space; "@FILE" reads them from a file (# comments). Overlapping stick entries: the last wins. */
#ifndef T2INPUTSCRIPT_H
#define T2INPUTSCRIPT_H

#ifdef __cplusplus
extern "C" {
#endif

#define T2_INPUT_HOLD 4

/* Adds the entries of spec to the script. 0, or -1 after a message on stderr. */
int T2Input_Parse(const char *spec);
/* The libultra button bits the script holds in this frame. */
unsigned short T2Input_Buttons(int frame);
/* 1, with x/y set for the scripted axes, when a stick entry covers this frame. */
int T2Input_Stick(int frame, signed char *x, signed char *y);

#ifdef __cplusplus
}
#endif
#endif
