/* GENERATED FILE -- do not edit by hand. Todo-21 (HAL Phase 5).
 *
 * Producer:  tools/gen_cc_selectors.py
 *   verify:  python3 tools/gen_cc_selectors.py --check
 *   rewrite: python3 tools/gen_cc_selectors.py --write
 *   re-prove the raw words from the ROM:
 *            python3 tools/gen_cc_selectors.py --rom baserom.us.z64
 *
 * Source: Turok 2 (US) Render_SetCombineMode, VMA 0x207A70 = ROM 0x8670 (.text delta
 * 0x1FF400), 42 cases (sltiu 0x2a at 0x207A7C), jump table of 42 distinct targets at
 * VMA 0x800A5210 = ROM 0xA5E10. Every case appends one 64-bit G_SETCOMBINE entry and the
 * second word always sits in a delay slot (three emit shapes -- see the generator
 * docstring). Case 30 has no `jr $ra` and falls through into case 31, so it appends TWO
 * entries and the effective state is case 31's; row 30 below therefore equals row 31.
 *
 * Raw fields are normalized to the G_CCMUX/G_ACMUX symbol values the native combiner
 * shader expects: an rgb field's all-ones value is libultra's G_CCMUX_0 (31) truncated
 * into the field -- a/b 4-bit 0xF, c 5-bit 0x1F, d 3-bit 0x7 -- and alpha slots are
 * verbatim (G_ACMUX_0 is already 7). Row layout: cycle-0 rgb a,b,c,d, cycle-0 alpha
 * A,B,C,D, then cycle-1 rgb and alpha. Mux numbering: lib/ultralib/include/PR/gbi.h
 * :444-476; field packing: gbi.h:3045-3059; port evaluator: port/src/gl/02_program.inc
 * cc_rgb :174-191, cc_a :194-203.
 */
#include "turok_gfx.h"

/* The EFFECTIVE raw G_SETCOMBINE pair per engine combine id, exactly as the ROM emits it
 * (for case 30 this is the second, surviving entry). The `recipes` selftest re-decodes
 * these with an independent C implementation of the normalization above and compares the
 * result against g_turok_cc_selectors, so a hand edit of the selector table fails. */
const unsigned int g_turok_cc_rawwords[TGFX_CC_COUNT][2] = {
    { 0xFC30C3FFu, 0x5FFEFE38u }, /* 0 */
    { 0xFC30C3FFu, 0x5F16FE3Fu }, /* 1 */
    { 0xFC3097FFu, 0x5FFEFE38u }, /* 2 */
    { 0xFC30C204u, 0x5FFEFFF8u }, /* 3 */
    { 0xFC309604u, 0x5FFEFFF8u }, /* 4 */
    { 0xFC26A1FFu, 0x1FFC923Cu }, /* 5 */
    { 0xFCFF97FFu, 0xFFFCFE38u }, /* 6 */
    { 0xFCFF97FFu, 0xFF14FE3Fu }, /* 7 */
    { 0xFCFF96ACu, 0xF0FCFE38u }, /* 8 */
    { 0xFCFF96A4u, 0xF0FCFE38u }, /* 9 */
    { 0xFCFF97FFu, 0xFF14FF7Fu }, /* 10 */
    { 0xFCFF96ACu, 0xF00CFE3Fu }, /* 11 */
    { 0xFC26A004u, 0x1FFC93FCu }, /* 12 */
    { 0xFC1217FFu, 0xFFFFFE38u }, /* 13 */
    { 0xFC1217FFu, 0xFF17FE3Fu }, /* 14 */
    { 0xFC1216ACu, 0xF0FFFE38u }, /* 15 */
    { 0xFC1217FFu, 0xFF17FF7Fu }, /* 16 */
    { 0xFC1216ACu, 0xF00FFE3Fu }, /* 17 */
    { 0xFCFFFFFFu, 0xFFFDF638u }, /* 18 */
    { 0xFC327FFFu, 0xFFFFF638u }, /* 19 */
    { 0xFC327FFFu, 0xFF17F63Fu }, /* 20 */
    { 0xFC327EACu, 0xF0FFF638u }, /* 21 */
    { 0xFCFFFEA4u, 0xF0FDF638u }, /* 22 */
    { 0xFC327FFFu, 0xFF17F77Fu }, /* 23 */
    { 0xFCFF97FFu, 0xFF2CFE7Fu }, /* 24 */
    { 0xFCFFFFFFu, 0xFFFDF6FBu }, /* 25 */
    { 0xFC511BFFu, 0x3FFDFE38u }, /* 26 */
    { 0xFC12ABFFu, 0xFFFFFE38u }, /* 27 */
    { 0xFCFFFFFFu, 0xFFFE793Cu }, /* 28 */
    { 0xFC309661u, 0x552EFF7Fu }, /* 29 */
    { 0xFCFFFFFFu, 0xFFFEFD7Eu }, /* 30 */
    { 0xFCFFFFFFu, 0xFFFEFD7Eu }, /* 31 */
    { 0xFC50C2A1u, 0x44867F3Fu }, /* 32 */
    { 0xFC127E24u, 0xFFFFF9FCu }, /* 33 */
    { 0xFCFF97FFu, 0xFFFFFE38u }, /* 34 */
    { 0xFC26FE60u, 0x15FCF778u }, /* 35 */
    { 0xFC322007u, 0xF5FF937Bu }, /* 36 */
    { 0xFC522067u, 0xF0FF923Bu }, /* 37 */
    { 0xFCFF97FFu, 0xFFFF7E38u }, /* 38 */
    { 0xFCFF99FFu, 0xFFFF7E38u }, /* 39 */
    { 0xFC121824u, 0xFF33FFFFu }, /* 40 */
    { 0xFC30C261u, 0x5586FF7Fu }, /* 41 */
};

/* Case 30 stores this entry FIRST (0x207E6C/0x207E70), then falls through into case 31 and
 * overwrites it. It is kept only so the selftest can pin that the table stores the
 * surviving word, not the discarded one: the two differ in d_rgb0/d_rgb1 (PRIM vs ENV). */
const unsigned int g_turok_cc_discarded30[2] = { 0xFCFFFFFFu, 0xFFFDFCFEu };

const unsigned char g_turok_cc_selectors[TGFX_CC_COUNT][16] = {
    {  3,  5,  1,  5,  4,  7,  1,  7, 31, 31, 31,  0,  7,  7,  7,  0 }, /* 0 */
    {  3,  5,  1,  5,  4,  7,  1,  7, 31, 31, 31,  0,  0,  7,  5,  7 }, /* 1 */
    {  3,  5,  1,  5,  1,  7,  3,  7, 31, 31, 31,  0,  7,  7,  7,  0 }, /* 2 */
    {  3,  5,  1,  5,  4,  7,  1,  7,  0, 31,  4, 31,  7,  7,  7,  0 }, /* 3 */
    {  3,  5,  1,  5,  1,  7,  3,  7,  0, 31,  4, 31,  7,  7,  7,  0 }, /* 4 */
    {  2,  1, 13,  1,  2,  1,  0,  1, 31, 31, 31,  0,  7,  7,  7,  4 }, /* 5 */
    { 31, 31, 31,  1,  1,  7,  3,  7, 31, 31, 31,  0,  7,  7,  7,  0 }, /* 6 */
    { 31, 31, 31,  1,  1,  7,  3,  7, 31, 31, 31,  0,  0,  7,  5,  7 }, /* 7 */
    { 31, 31, 31,  1,  1,  7,  3,  7,  5,  0, 12,  0,  7,  7,  7,  0 }, /* 8 */
    { 31, 31, 31,  1,  1,  7,  3,  7,  5,  0,  4,  0,  7,  7,  7,  0 }, /* 9 */
    { 31, 31, 31,  1,  1,  7,  3,  7, 31, 31, 31,  5,  0,  7,  5,  7 }, /* 10 */
    { 31, 31, 31,  1,  1,  7,  3,  7,  5,  0, 12,  0,  0,  7,  3,  7 }, /* 11 */
    {  2,  1, 13,  1,  2,  1,  0,  1,  0, 31,  4, 31,  7,  7,  7,  4 }, /* 12 */
    {  1, 31,  4, 31,  1,  7,  3,  7, 31, 31, 31,  0,  7,  7,  7,  0 }, /* 13 */
    {  1, 31,  4, 31,  1,  7,  3,  7, 31, 31, 31,  0,  0,  7,  5,  7 }, /* 14 */
    {  1, 31,  4, 31,  1,  7,  3,  7,  5,  0, 12,  0,  7,  7,  7,  0 }, /* 15 */
    {  1, 31,  4, 31,  1,  7,  3,  7, 31, 31, 31,  5,  0,  7,  5,  7 }, /* 16 */
    {  1, 31,  4, 31,  1,  7,  3,  7,  5,  0, 12,  0,  0,  7,  3,  7 }, /* 17 */
    { 31, 31, 31,  3,  7,  7,  7,  3, 31, 31, 31,  0,  7,  7,  7,  0 }, /* 18 */
    {  3, 31,  4, 31,  7,  7,  7,  3, 31, 31, 31,  0,  7,  7,  7,  0 }, /* 19 */
    {  3, 31,  4, 31,  7,  7,  7,  3, 31, 31, 31,  0,  0,  7,  5,  7 }, /* 20 */
    {  3, 31,  4, 31,  7,  7,  7,  3,  5,  0, 12,  0,  7,  7,  7,  0 }, /* 21 */
    { 31, 31, 31,  3,  7,  7,  7,  3,  5,  0,  4,  0,  7,  7,  7,  0 }, /* 22 */
    {  3, 31,  4, 31,  7,  7,  7,  3, 31, 31, 31,  5,  0,  7,  5,  7 }, /* 23 */
    { 31, 31, 31,  1,  1,  7,  3,  7, 31, 31, 31,  1,  1,  7,  3,  7 }, /* 24 */
    { 31, 31, 31,  3,  7,  7,  7,  3, 31, 31, 31,  3,  7,  7,  7,  3 }, /* 25 */
    {  5,  3,  2,  3,  1,  7,  5,  7, 31, 31, 31,  0,  7,  7,  7,  0 }, /* 26 */
    {  1, 31,  5, 31,  2,  7,  5,  7, 31, 31, 31,  0,  7,  7,  7,  0 }, /* 27 */
    { 31, 31, 31,  4,  7,  7,  7,  4, 31, 31, 31,  4,  7,  7,  7,  4 }, /* 28 */
    {  3,  5,  1,  5,  1,  7,  3,  7,  3,  5,  1,  5,  1,  7,  3,  7 }, /* 29 */
    { 31, 31, 31,  5,  7,  7,  7,  6, 31, 31, 31,  5,  7,  7,  7,  6 }, /* 30 */
    { 31, 31, 31,  5,  7,  7,  7,  6, 31, 31, 31,  5,  7,  7,  7,  6 }, /* 31 */
    {  5,  4,  1,  4,  4,  7,  1,  7,  5,  4,  1,  4,  4,  7,  1,  7 }, /* 32 */
    {  1, 31,  4, 31,  7,  7,  7,  4,  1, 31,  4, 31,  7,  7,  7,  4 }, /* 33 */
    { 31, 31, 31, 31,  1,  7,  3,  7, 31, 31, 31,  0,  7,  7,  7,  0 }, /* 34 */
    {  2,  1, 13,  1,  7,  7,  7,  3,  3,  5,  0,  5,  7,  7,  7,  0 }, /* 35 */
    {  3, 31,  4, 31,  2,  1,  0,  1,  0,  5,  7,  5,  7,  7,  7,  3 }, /* 36 */
    {  5, 31,  4, 31,  2,  1,  0,  1,  3,  0,  7,  0,  7,  7,  7,  3 }, /* 37 */
    { 31, 31, 31,  6,  1,  7,  3,  7, 31, 31, 31,  0,  7,  7,  7,  0 }, /* 38 */
    { 31, 31, 31,  6,  1,  7,  4,  7, 31, 31, 31,  0,  7,  7,  7,  0 }, /* 39 */
    {  1, 31,  4, 31,  1,  7,  4,  7,  1, 31,  4, 31,  1,  7,  4,  7 }, /* 40 */
    {  3,  5,  1,  5,  4,  7,  1,  7,  3,  5,  1,  5,  4,  7,  1,  7 }, /* 41 */
};
