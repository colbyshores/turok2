#!/usr/bin/env python3
"""Regenerate port/src/t2_cc_selectors.c -- the Turok 2 combine-mode selector table.

Todo-21 (HAL Phase 5).  This is the single authority for that file: it is NOT to be hand-edited.

PROVENANCE
----------
Source of truth: Turok 2 (US) `Render_SetCombineMode`.

  * function VMA 0x207A70 = ROM file offset 0x8670   (.text delta 0x1FF400, docs/VRAM-LAYOUT.md)
  * guard `gCurrentCombineMode` 0x800AB880 (0x207A74 `lui $v0,0x800b` + `lw -0x4780($v0)`)
  * bound check `sltiu $v0,$a0,0x2a` at 0x207A7C -> 42 cases (0..41)
  * jump table VMA 0x800A5210 = ROM 0xA5E10 (.rodata delta 0x7FFFF400): 42 DISTINCT targets,
    no table aliasing
  * display-list cursor global 0x800D8E24 (`lui $a0,0x800e` + `addiu $a0,-0x71dc`)
  * common tail 0x207FD0: `move $v1,$v0 / addiu $v0,+8 / sw $v0,($a0) / sw $a2,($v1)
    / sw $a1,4($v1) / jr $ra`

Every case appends ONE 64-bit G_SETCOMBINE entry through one of three emit shapes, all of which
put the second word in a DELAY SLOT -- a decoder that ignores delay slots loses 9 of the 42
second words:

  (a) standard           -- `j 0x207fd0`, the w1 `ori` sits in that jump's delay slot
  (b) cases 10/16/29/41  -- `j 0x207fc0` (cursor-fetch prologue, falls into 0x207fd0); the w1 `ori`
                       sits in that jump's delay slot (0x207FCC)
  (c) cases 13/19/27/33/34 -- w0 is built in `$a1` (not `$a2`) and the case jumps to 0x207C48 or
                       0x207C58; w1 comes from `addiu $v0,$zero,K` (sign-extended) and is stored
                       by `sw $v0,4($a0)` in the `jr $ra` delay slot at 0x207C60

Case 30 is the only fall-through in the function: it stores its own entry FCFFFFFF/FFFDFCFE at
0x207E6C/0x207E70 and has NO `jr $ra`, so it falls into case 31 (0x207E74), which appends a SECOND
entry FCFFFFFF/FFFEFD7E through the common tail.  A case-30 call therefore writes two consecutive
G_SETCOMBINE commands and the effective RDP state is case 31's (last write wins).  The table stores
the EFFECTIVE word; the discarded first word is emitted alongside it as `g_turok_cc_discarded30`
so the C selftest can pin the difference.

`--rom baserom.us.z64` re-derives every word straight from the ROM with a delay-slot-aware
mini-emulator (pure stdlib, no capstone) and fails loudly on any drift from the pinned table below,
so the pinned data stays provably ROM-derived without making the ROM a build-time requirement.

NORMALIZATION (raw field -> port selector)
------------------------------------------
The port's GL combiner evaluator uses libultra's FULL mux numbering (see the legend in
port/src/gl/02_program.inc: `cc_rgb` :174-191, `cc_a` :194-203).  libultra writes `G_CCMUX_0`
(= 31) into an rgb slot with `_SHIFTL(value, shift, width)`, which TRUNCATES it to the field, so
each rgb field's all-ones value means ZERO, not `G_CCMUX_COMBINED_ALPHA`:

    a, b  4-bit  -> raw 0xF  ==  G_CCMUX_0 (31)
    c     5-bit  -> raw 0x1F ==  G_CCMUX_0 (31)   (already 31: identity)
    d     3-bit  -> raw 0x7  ==  G_CCMUX_0 (31)   (NOT G_CCMUX_COMBINED_ALPHA = 7)

The rule is DERIVED from the macro truncation (field all-ones == G_CCMUX_0 >> width), never
hardcoded per row.  Raw d_rgb == 7 occurs in 18 rows (3, 4, 12, 13, 14, 15, 16, 17, 19, 20, 21,
23, 27, 33, 34, 36, 37, 40); copying the 7 verbatim would silently turn "add zero" into "add the
previous cycle's alpha" on those rows.

Alpha slots are copied VERBATIM: `G_ACMUX_0` is 7, which already fits the 3-bit field, so the same
truncation rule is the identity there.  `G_CCMUX_1` stays 6 in both readings.

USAGE
-----
    python3 tools/gen_cc_selectors.py --check          # verify the on-disk file (exit 1 on drift)
    python3 tools/gen_cc_selectors.py --write          # regenerate the file
    python3 tools/gen_cc_selectors.py --rom baserom.us.z64   # re-prove the pinned raw words
    python3 tools/gen_cc_selectors.py --dump           # print the decoded table (review aid)
"""

import argparse
import difflib
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
OUT_PATH = os.path.join(REPO, "port", "src", "t2_cc_selectors.c")

# ---------------------------------------------------------------------------
# ROM geometry (see the module docstring)
# ---------------------------------------------------------------------------
ROM_TEXT_VMA = 0x207A70
ROM_TEXT_OFF = 0x8670
ROM_JT_OFF = 0xA5E10
CC_CASE_COUNT = 42

# ---------------------------------------------------------------------------
# libultra mux symbols -- verbatim from ../turok/lib/ultralib/include/PR/gbi.h:444-476
# (T1's ultralib; the T2 ROM was built against the same numbering and the port shader uses the
# same numbers -- port/src/gl/02_program.inc:171-203).
# ---------------------------------------------------------------------------
G_CCMUX = {
    "COMBINED": 0, "TEXEL0": 1, "TEXEL1": 2, "PRIMITIVE": 3, "SHADE": 4, "ENVIRONMENT": 5,
    "CENTER": 6, "SCALE": 6, "COMBINED_ALPHA": 7, "TEXEL0_ALPHA": 8, "TEXEL1_ALPHA": 9,
    "PRIMITIVE_ALPHA": 10, "SHADE_ALPHA": 11, "ENV_ALPHA": 12, "LOD_FRACTION": 13,
    "PRIM_LOD_FRAC": 14, "NOISE": 7, "K4": 7, "K5": 15, "1": 6, "0": 31,
}
G_ACMUX = {
    "COMBINED": 0, "TEXEL0": 1, "TEXEL1": 2, "PRIMITIVE": 3, "SHADE": 4, "ENVIRONMENT": 5,
    "LOD_FRACTION": 0, "PRIM_LOD_FRAC": 6, "1": 6, "0": 7,
}
CC_ZERO = G_CCMUX["0"]          # 31
AC_ZERO = G_ACMUX["0"]          # 7

# Field widths, from GCCc0w0/GCCc1w0/GCCc0w1/GCCc1w1 (gbi.h:3045-3059):
#   w0[23:20]=a_rgb0  [19:15]=c_rgb0  [14:12]=A_a0  [11:9]=C_a0  [8:5]=a_rgb1  [4:0]=c_rgb1
#   w1[31:28]=b_rgb0  [27:24]=b_rgb1  [23:21]=A_a1  [20:18]=C_a1  [17:15]=d_rgb0  [14:12]=B_a0
#      [11:9]=D_a0  [8:6]=d_rgb1  [5:3]=B_a1  [2:0]=D_a1
W_RGB_AB = 4
W_RGB_C = 5
W_RGB_D = 3

# ---------------------------------------------------------------------------
# PINNED RAW WORDS -- the effective G_SETCOMBINE pair each engine combine id leaves in the RDP.
# Re-provable with --rom; `n` is the number of DL entries the case emits (2 only for case 30).
# ---------------------------------------------------------------------------
RAW = [
    # case  w0          w1          n  tail / note
    (0,  0xFC30C3FF, 0x5FFEFE38, 1, ""),
    (1,  0xFC30C3FF, 0x5F16FE3F, 1, ""),
    (2,  0xFC3097FF, 0x5FFEFE38, 1, ""),
    (3,  0xFC30C204, 0x5FFEFFF8, 1, ""),
    (4,  0xFC309604, 0x5FFEFFF8, 1, ""),
    (5,  0xFC26A1FF, 0x1FFC923C, 1, ""),
    (6,  0xFCFF97FF, 0xFFFCFE38, 1, ""),
    (7,  0xFCFF97FF, 0xFF14FE3F, 1, ""),
    (8,  0xFCFF96AC, 0xF0FCFE38, 1, ""),
    (9,  0xFCFF96A4, 0xF0FCFE38, 1, ""),
    (10, 0xFCFF97FF, 0xFF14FF7F, 1, "shape (b): j 0x207fc0, w1 ori in the j delay slot 0x207fcc"),
    (11, 0xFCFF96AC, 0xF00CFE3F, 1, ""),
    (12, 0xFC26A004, 0x1FFC93FC, 1, ""),
    (13, 0xFC1217FF, 0xFFFFFE38, 1, "shape (c): j 0x207c48, w1 = addiu $zero,K stored in the "
                                    "jr $ra delay slot 0x207c60"),
    (14, 0xFC1217FF, 0xFF17FE3F, 1, ""),
    (15, 0xFC1216AC, 0xF0FFFE38, 1, ""),
    (16, 0xFC1217FF, 0xFF17FF7F, 1, "shape (b): j 0x207fc0, w1 ori in the j delay slot"),
    (17, 0xFC1216AC, 0xF00FFE3F, 1, ""),
    (18, 0xFCFFFFFF, 0xFFFDF638, 1, ""),
    (19, 0xFC327FFF, 0xFFFFF638, 1, "shape (c): j 0x207c58, w1 in the jr $ra delay slot"),
    (20, 0xFC327FFF, 0xFF17F63F, 1, ""),
    (21, 0xFC327EAC, 0xF0FFF638, 1, ""),
    (22, 0xFCFFFEA4, 0xF0FDF638, 1, ""),
    (23, 0xFC327FFF, 0xFF17F77F, 1, ""),
    (24, 0xFCFF97FF, 0xFF2CFE7F, 1, ""),
    (25, 0xFCFFFFFF, 0xFFFDF6FB, 1, ""),
    (26, 0xFC511BFF, 0x3FFDFE38, 1, ""),
    (27, 0xFC12ABFF, 0xFFFFFE38, 1, "shape (c): j 0x207c48, w1 in the jr $ra delay slot"),
    (28, 0xFCFFFFFF, 0xFFFE793C, 1, ""),
    (29, 0xFC309661, 0x552EFF7F, 1, "shape (b): j 0x207fc0, w1 ori in the j delay slot"),
    (30, 0xFCFFFFFF, 0xFFFEFD7E, 2, "CRUX: emits TWO entries. #1 FCFFFFFF/FFFDFCFE stored at "
                                    "0x207e6c/0x207e70, then NO jr $ra -> falls through into case "
                                    "31 at 0x207e74, which emits #2 FCFFFFFF/FFFEFD7E through the "
                                    "common tail (0x207fdc/0x207fe0). Last write wins, so the "
                                    "effective state is case 31's and this row IS row 31."),
    (31, 0xFCFFFFFF, 0xFFFEFD7E, 1, ""),
    (32, 0xFC50C2A1, 0x44867F3F, 1, ""),
    (33, 0xFC127E24, 0xFFFFF9FC, 1, "shape (c): j 0x207c58, w1 in the jr $ra delay slot"),
    (34, 0xFCFF97FF, 0xFFFFFE38, 1, "shape (c): j 0x207c48, w1 in the jr $ra delay slot"),
    (35, 0xFC26FE60, 0x15FCF778, 1, ""),
    (36, 0xFC322007, 0xF5FF937B, 1, ""),
    (37, 0xFC522067, 0xF0FF923B, 1, ""),
    (38, 0xFCFF97FF, 0xFFFF7E38, 1, ""),
    (39, 0xFCFF99FF, 0xFFFF7E38, 1, ""),
    (40, 0xFC121824, 0xFF33FFFF, 1, ""),
    (41, 0xFC30C261, 0x5586FF7F, 1, "shape (b): j 0x207fc0, w1 ori in the j delay slot"),
]

# Case 30's discarded first entry (see the RAW note for case 30).
DISCARDED30 = (0xFCFFFFFF, 0xFFFDFCFE)

# Rows whose raw d_rgb slot is 7 (== truncated G_CCMUX_0).  Pinned so a normalization regression
# that reads the 7 as G_CCMUX_COMBINED_ALPHA is caught instead of silently changing 18 rows.
D7_ROWS = [3, 4, 12, 13, 14, 15, 16, 17, 19, 20, 21, 23, 27, 33, 34, 36, 37, 40]

# Selector positions, in the row order fields() emits:
#   0..3   cycle-0 rgb a,b,c,d      4..7   cycle-0 alpha A,B,C,D
#   8..11  cycle-1 rgb a,b,c,d     12..15  cycle-1 alpha A,B,C,D
RGB_SLOTS = (0, 1, 2, 3, 8, 9, 10, 11)
ALPHA_SLOTS = (4, 5, 6, 7, 12, 13, 14, 15)

# Exact (row, slot) occurrences of TEXEL1 / LOD_FRACTION -- the TEX1/LOD surface docs/decisions.md
# todo-21 hands to the 3DS TEV lowering (todo-23).  Positions, not just row membership, so moving a
# selector to another slot or the other cycle fails --check instead of silently re-labelling that
# surface.  LOD_FRACTION is rgb-only: G_ACMUX_LOD_FRACTION is 0 (it aliases COMBINED) and the alpha
# fields are 3-bit, so 13 cannot be stored in an alpha slot at all.
TEX1_RGB_SLOTS = [(5, 0), (12, 0), (26, 2), (35, 0)]
TEX1_ALPHA_SLOTS = [(5, 4), (12, 4), (27, 4), (36, 4), (37, 4)]
LOD_RGB_SLOTS = [(5, 2), (12, 2), (35, 2)]


# ---------------------------------------------------------------------------
# decode
# ---------------------------------------------------------------------------
def norm_rgb(raw, width):
    """Raw rgb field -> port selector.  libultra truncates G_CCMUX_0 (31) into the field, so the
    field's all-ones value means ZERO.  Derived from the field width, never from a per-row table."""
    return CC_ZERO if raw == ((1 << width) - 1) else raw


def norm_alpha(raw):
    """Alpha slots are verbatim: G_ACMUX_0 (7) already fits the 3-bit field."""
    return raw


def raw_fields(w0, w1):
    """Split a raw G_SETCOMBINE pair into its un-normalized fields (port row order keys)."""
    lo = w0 & 0xFFFFFF                      # w0[23:0] are the mux bits; w0[31:24] == 0xFC
    return {
        "a0": (lo >> 20) & 0xF, "c0": (lo >> 15) & 0x1F, "A0": (lo >> 12) & 7, "C0": (lo >> 9) & 7,
        "a1": (lo >> 5) & 0xF, "c1": lo & 0x1F,
        "b0": (w1 >> 28) & 0xF, "b1": (w1 >> 24) & 0xF, "A1": (w1 >> 21) & 7, "C1": (w1 >> 18) & 7,
        "d0": (w1 >> 15) & 7, "B0": (w1 >> 12) & 7, "D0": (w1 >> 9) & 7,
        "d1": (w1 >> 6) & 7, "B1": (w1 >> 3) & 7, "D1": w1 & 7,
    }


def fields(w0, w1):
    """Raw G_SETCOMBINE pair -> the 16 normalized selectors in port row order:
    cycle-0 rgb a,b,c,d; cycle-0 alpha A,B,C,D; cycle-1 rgb a,b,c,d; cycle-1 alpha A,B,C,D."""
    r = raw_fields(w0, w1)
    return [norm_rgb(r["a0"], W_RGB_AB), norm_rgb(r["b0"], W_RGB_AB),
            norm_rgb(r["c0"], W_RGB_C), norm_rgb(r["d0"], W_RGB_D),
            norm_alpha(r["A0"]), norm_alpha(r["B0"]), norm_alpha(r["C0"]), norm_alpha(r["D0"]),
            norm_rgb(r["a1"], W_RGB_AB), norm_rgb(r["b1"], W_RGB_AB),
            norm_rgb(r["c1"], W_RGB_C), norm_rgb(r["d1"], W_RGB_D),
            norm_alpha(r["A1"]), norm_alpha(r["B1"]), norm_alpha(r["C1"]), norm_alpha(r["D1"])]


def rows():
    return [(case, w0, w1, n, note, fields(w0, w1)) for (case, w0, w1, n, note) in RAW]


# ---------------------------------------------------------------------------
# invariants -- checked here AND mirrored in the C selftest (T2R_CcSelectorsSelftest)
# ---------------------------------------------------------------------------
def check_invariants():
    errs = []
    rs = rows()
    if len(rs) != CC_CASE_COUNT:
        errs.append("expected %d rows, got %d" % (CC_CASE_COUNT, len(rs)))
    for i, (case, w0, w1, n, note, row) in enumerate(rs):
        if case != i:
            errs.append("row %d: case field is %d" % (i, case))
        if (w0 >> 24) != 0xFC:
            errs.append("row %d: w0 top byte is 0x%02X, not G_SETCOMBINE 0xFC" % (i, w0 >> 24))
        if n not in (1, 2):
            errs.append("row %d: unexpected DL entry count %d" % (i, n))
        for v in row:
            if not 0 <= v <= 31:
                errs.append("row %d: selector %d out of range" % (i, v))
    # case 30: two entries, effective == case 31, and the table stores the EFFECTIVE word
    if rs[30][3] != 2:
        errs.append("row 30 must emit 2 DL entries")
    if rs[30][5] != rs[31][5]:
        errs.append("row 30 must equal row 31 (case 30 falls through, last write wins)")
    if (rs[30][1], rs[30][2]) != (rs[31][1], rs[31][2]):
        errs.append("row 30 must store case 31's EFFECTIVE raw word")
    disc = fields(*DISCARDED30)
    if disc == rs[30][5]:
        errs.append("the discarded case-30 word must NOT decode to the effective row 30")
    diff = [k for k in range(16) if disc[k] != rs[30][5][k]]
    if diff != [3, 11]:
        errs.append("discarded row-30 word differs from the effective row at %s, expected [3, 11] "
                    "(d_rgb0/d_rgb1: PRIM 3 vs ENV 5)" % diff)
    # raw-word aliasing: exactly one alias pair, {30, 31}
    alias = {}
    for case, w0, w1, n, note, row in rs:
        alias.setdefault((w0, w1), []).append(case)
    dup = {k: v for k, v in alias.items() if len(v) > 1}
    if list(dup.values()) != [[30, 31]]:
        errs.append("raw-word aliasing changed: %s" %
                    dict(("%08X/%08X" % k, v) for k, v in dup.items()))
    # d-slot normalization: the pinned 18 rows are exactly the rows with a raw d slot of 7, and
    # every one of them normalizes to 31 (== G_CCMUX_0), never to 7 (== COMBINED_ALPHA).
    got = [case for case, w0, w1, n, note, row in rs
           if raw_fields(w0, w1)["d0"] == 7 or raw_fields(w0, w1)["d1"] == 7]
    if got != D7_ROWS:
        errs.append("raw d==7 rows changed: %s (pinned %s)" % (got, D7_ROWS))
    for case in D7_ROWS:
        row = rs[case][5]
        rf = raw_fields(rs[case][1], rs[case][2])
        if rf["d0"] == 7 and row[3] != CC_ZERO:
            errs.append("row %d d_rgb0 raw 7 did not normalize to 31" % case)
        if rf["d1"] == 7 and row[11] != CC_ZERO:
            errs.append("row %d d_rgb1 raw 7 did not normalize to 31" % case)
    # row 35 (the two-tile LOD blend the kind-4/5 path selects): CYCLE-0 rgb is
    # (TEXEL1-TEXEL0)*LOD_FRACTION+TEXEL0 with an alpha row whose d slot is PRIMITIVE (A = PRIM.a,
    # NOT TEXEL0.a); cycle 1 lerps PRIM over ENV by that result ((PRIM-ENV)*COMBINED+ENV).
    r35 = rs[35][5]
    if r35[0:4] != [G_CCMUX["TEXEL1"], G_CCMUX["TEXEL0"], G_CCMUX["LOD_FRACTION"],
                    G_CCMUX["TEXEL0"]]:
        errs.append("row 35 cycle-0 rgb is not (TEXEL1-TEXEL0)*LOD_FRACTION+TEXEL0: %s" % r35[0:4])
    if r35[8:12] != [G_CCMUX["PRIMITIVE"], G_CCMUX["ENVIRONMENT"], G_CCMUX["COMBINED"],
                     G_CCMUX["ENVIRONMENT"]]:
        errs.append("row 35 cycle-1 rgb is not (PRIM-ENV)*COMBINED+ENV: %s" % r35[8:12])
    if r35[7] != G_ACMUX["PRIMITIVE"]:
        errs.append("row 35 cycle-0 alpha d is not PRIMITIVE: %s" % r35)
    if r35[15] != G_ACMUX["COMBINED"]:
        errs.append("row 35 cycle-1 alpha d is not COMBINED: %s" % r35)
    # Rows that read the second tile / the LOD fraction (documented in docs/decisions.md todo-21).
    # The scan covers EVERY selector position -- rgb a,b,c,d of BOTH cycles for TEXEL1 and
    # LOD_FRACTION, alpha A,B,C,D of BOTH cycles for TEXEL1 -- not only the a/c slots the shipped
    # rows happen to read, so a re-derivation that moves a selector to another slot or the other
    # cycle is caught.  The exact (row, slot) pairs are pinned; the row sets below are DERIVED from
    # that full scan, so the documented row lists and the positions cannot drift apart.
    tex1_rgb_slots = [(c, s) for c, w0, w1, n, note, r in rs for s in RGB_SLOTS if r[s] == 2]
    tex1_alpha_slots = [(c, s) for c, w0, w1, n, note, r in rs for s in ALPHA_SLOTS if r[s] == 2]
    lod_slots = [(c, s) for c, w0, w1, n, note, r in rs for s in RGB_SLOTS if r[s] == 13]
    bad_alpha_lod = [(c, s) for c, w0, w1, n, note, r in rs for s in ALPHA_SLOTS if r[s] == 13]
    if bad_alpha_lod:
        errs.append("decoded LOD_FRACTION (13) in alpha slots %s: G_ACMUX has no 13 and the alpha"
                    " fields are 3-bit, so this is a decoder bug" % bad_alpha_lod)
    if tex1_rgb_slots != TEX1_RGB_SLOTS:
        errs.append("TEXEL1-in-rgb (row, slot) occurrences changed: %s (expected %s)"
                    % (tex1_rgb_slots, TEX1_RGB_SLOTS))
    if tex1_alpha_slots != TEX1_ALPHA_SLOTS:
        errs.append("TEXEL1-in-alpha (row, slot) occurrences changed: %s (expected %s)"
                    % (tex1_alpha_slots, TEX1_ALPHA_SLOTS))
    if lod_slots != LOD_RGB_SLOTS:
        errs.append("LOD_FRACTION-in-rgb (row, slot) occurrences changed: %s (expected %s)"
                    % (lod_slots, LOD_RGB_SLOTS))
    tex1_rgb = sorted({c for c, s in tex1_rgb_slots})
    tex1_a = sorted({c for c, s in tex1_alpha_slots})
    lod = sorted({c for c, s in lod_slots})
    if tex1_rgb != [5, 12, 26, 35]:
        errs.append("TEXEL1-in-rgb rows changed: %s (expected [5, 12, 26, 35])" % tex1_rgb)
    if tex1_a != [5, 12, 27, 36, 37]:
        errs.append("TEXEL1-in-alpha rows changed: %s (expected [5, 12, 27, 36, 37])" % tex1_a)
    if lod != [5, 12, 35]:
        errs.append("LOD_FRACTION-in-rgb rows changed: %s (expected [5, 12, 35])" % lod)
    return errs


# ---------------------------------------------------------------------------
# ROM re-extraction (delay-slot aware, stdlib only)
# ---------------------------------------------------------------------------
def _s16(v):
    return v - 0x10000 if v >= 0x8000 else v


def _mips_decode(word):
    """Decode only the opcodes that appear in the 42 case bodies and the three tails:
    lui, ori, addiu, addu/or (as `move`), sll, lw, sw, j, jr, nop."""
    op = (word >> 26) & 0x3F
    rs = (word >> 21) & 0x1F
    rt = (word >> 16) & 0x1F
    rd = (word >> 11) & 0x1F
    sh = (word >> 6) & 0x1F
    fn = word & 0x3F
    if op == 0:
        if word == 0:
            return ("nop",)
        if fn == 0x00:
            return ("sll", rt, rd, sh)
        if fn == 0x08:
            return ("jr", rs)
        if fn == 0x21:
            return ("addu", rd, rs, rt)
        if fn == 0x25:
            return ("or", rd, rs, rt)
        raise ValueError("unsupported SPECIAL 0x%02X at raw word 0x%08X" % (fn, word))
    if op == 0x02:
        return ("j", word & 0x03FFFFFF)
    if op == 0x09:
        return ("addiu", rt, rs, _s16(word & 0xFFFF))
    if op == 0x0D:
        return ("ori", rt, rs, word & 0xFFFF)
    if op == 0x0F:
        return ("lui", rt, word & 0xFFFF)
    if op == 0x23:
        return ("lw", rt, rs, _s16(word & 0xFFFF))
    if op == 0x2B:
        return ("sw", rt, rs, _s16(word & 0xFFFF))
    raise ValueError("unsupported opcode 0x%02X at raw word 0x%08X" % (op, word))


def _rom_word(rom, vma):
    return struct.unpack_from(">I", rom, ROM_TEXT_OFF + (vma - ROM_TEXT_VMA))[0]


def _emu_step(regs, cursor_regs, ins, stores):
    k = ins[0]
    if k == "nop":
        return
    if k == "lui":
        regs[ins[1]] = (ins[2] << 16) & 0xFFFFFFFF
        cursor_regs.discard(ins[1])
    elif k == "ori":
        regs[ins[1]] = (regs.get(ins[2], 0) & 0xFFFF0000) | ins[3]
        cursor_regs.discard(ins[1])
    elif k in ("addiu", "addu"):
        rs_val = 0 if ins[2] == 0 else regs.get(ins[2], 0)
        other = ins[3] if k == "addiu" else (0 if ins[3] == 0 else regs.get(ins[3], 0))
        regs[ins[1]] = (rs_val + other) & 0xFFFFFFFF
        was_cursor = ins[2] in cursor_regs
        cursor_regs.discard(ins[1])
        # `move $d,$s` is addu/or $d,$s,$zero: it COPIES the display-list cursor, so the
        # destination inherits the cursor mark. That mark is what tells a DL store apart from
        # the cursor update in the three tails.
        if k == "addu" and ins[3] == 0 and was_cursor:
            cursor_regs.add(ins[1])
    elif k == "or":
        regs[ins[1]] = (regs.get(ins[2], 0) | regs.get(ins[3], 0)) & 0xFFFFFFFF
        was_cursor = ins[2] in cursor_regs
        cursor_regs.discard(ins[1])
        if ins[3] == 0 and was_cursor:
            cursor_regs.add(ins[1])
    elif k == "sll":
        regs[ins[1]] = ((regs.get(ins[2], 0) << ins[3]) & 0xFFFFFFFF) if ins[3] \
            else regs.get(ins[2], 0)
        cursor_regs.discard(ins[1])
    elif k == "lw":
        regs[ins[1]] = 0            # the display-list cursor fetch: `lw $v0,($a0)`
        cursor_regs.add(ins[1])
    elif k == "sw":
        base, off, val = ins[2], ins[3], regs.get(ins[1], 0)
        if base in cursor_regs and off in (0, 4):
            stores.append((off, val))


def _emu_case(rom, vma, limit=200):
    """Walk one case body executing delay slots; return the G_SETCOMBINE entries it appends."""
    regs, cursor_regs, stores = {}, set(), []
    addr = vma
    steps = 0
    while steps < limit:
        ins = _mips_decode(_rom_word(rom, addr))
        if ins[0] == "jr":
            _emu_step(regs, cursor_regs, _mips_decode(_rom_word(rom, addr + 4)), stores)
            break
        if ins[0] == "j":
            _emu_step(regs, cursor_regs, _mips_decode(_rom_word(rom, addr + 4)), stores)
            addr = (addr & 0xF0000000) | (ins[1] << 2)
            steps += 2
            continue
        _emu_step(regs, cursor_regs, ins, stores)
        addr += 4
        steps += 1
    else:
        raise ValueError("case at 0x%X did not terminate in %d steps" % (vma, limit))
    if len(stores) % 2:
        raise ValueError("case at 0x%X stored %d DL words (expected pairs)" % (vma, len(stores)))
    return [(stores[i][1], stores[i + 1][1]) for i in range(0, len(stores), 2)]


def rom_extract(path):
    """Re-derive the 42 effective (w0, w1) pairs from the ROM: [(case, w0, w1, n_entries)]."""
    rom = rom_open(path)
    if len(rom) < ROM_JT_OFF + 4 * CC_CASE_COUNT:
        raise ValueError("%s is too small to be the US ROM" % path)
    targets = [struct.unpack_from(">I", rom, ROM_JT_OFF + 4 * i)[0] for i in range(CC_CASE_COUNT)]
    if len(set(targets)) != CC_CASE_COUNT:
        raise ValueError("jump table aliases: %d distinct targets of %d"
                         % (len(set(targets)), CC_CASE_COUNT))
    return [(i, e[-1][0], e[-1][1], len(e)) for i, e in
            ((i, _emu_case(rom, t)) for i, t in enumerate(targets))]


def check_rom(path):
    errs = []
    try:
        got = rom_extract(path)
    except (OSError, ValueError) as exc:
        return ["ROM extract failed: %s" % exc]
    for (case, w0, w1, n), pin in zip(got, RAW):
        if (case, w0, w1, n) != pin[0:4]:
            errs.append("case %d: ROM gave %08X/%08X n=%d, pinned %08X/%08X n=%d"
                        % (case, w0, w1, n, pin[1], pin[2], pin[3]))
    disc = _emu_case(rom_open(path),
                     struct.unpack_from(">I", rom_open(path), ROM_JT_OFF + 4 * 30)[0])[0]
    if disc != DISCARDED30:
        errs.append("case 30 first entry is %08X/%08X, pinned %08X/%08X"
                    % (disc[0], disc[1], DISCARDED30[0], DISCARDED30[1]))
    return errs


_ROM_CACHE = {}


def rom_open(path):
    if path not in _ROM_CACHE:
        with open(path, "rb") as f:
            _ROM_CACHE[path] = f.read()
    return _ROM_CACHE[path]


# ---------------------------------------------------------------------------
# emit
# ---------------------------------------------------------------------------
def emit():
    rs = rows()
    L = []
    a = L.append
    a("/* GENERATED FILE -- do not edit by hand. Todo-21 (HAL Phase 5).")
    a(" *")
    a(" * Producer:  tools/gen_cc_selectors.py")
    a(" *   verify:  python3 tools/gen_cc_selectors.py --check")
    a(" *   rewrite: python3 tools/gen_cc_selectors.py --write")
    a(" *   re-prove the raw words from the ROM:")
    a(" *            python3 tools/gen_cc_selectors.py --rom baserom.us.z64")
    a(" *")
    a(" * Source: Turok 2 (US) Render_SetCombineMode, VMA 0x207A70 = ROM 0x8670 (.text delta")
    a(" * 0x1FF400), 42 cases (sltiu 0x2a at 0x207A7C), jump table of 42 distinct targets at")
    a(" * VMA 0x800A5210 = ROM 0xA5E10. Every case appends one 64-bit G_SETCOMBINE entry and the")
    a(" * second word always sits in a delay slot (three emit shapes -- see the generator")
    a(" * docstring). Case 30 has no `jr $ra` and falls through into case 31, so it appends TWO")
    a(" * entries and the effective state is case 31's; row 30 below therefore equals row 31.")
    a(" *")
    a(" * Raw fields are normalized to the G_CCMUX/G_ACMUX symbol values the native combiner")
    a(" * shader expects: an rgb field's all-ones value is libultra's G_CCMUX_0 (31) truncated")
    a(" * into the field -- a/b 4-bit 0xF, c 5-bit 0x1F, d 3-bit 0x7 -- and alpha slots are")
    a(" * verbatim (G_ACMUX_0 is already 7). Row layout: cycle-0 rgb a,b,c,d, cycle-0 alpha")
    a(" * A,B,C,D, then cycle-1 rgb and alpha. Mux numbering: lib/ultralib/include/PR/gbi.h")
    a(" * :444-476; field packing: gbi.h:3045-3059; port evaluator: port/src/gl/02_program.inc")
    a(" * cc_rgb :174-191, cc_a :194-203.")
    a(" */")
    a('#include "turok_gfx.h"')
    a("")
    a("/* The EFFECTIVE raw G_SETCOMBINE pair per engine combine id, exactly as the ROM emits it")
    a(" * (for case 30 this is the second, surviving entry). The `recipes` selftest re-decodes")
    a(" * these with an independent C implementation of the normalization above and compares the")
    a(" * result against g_turok_cc_selectors, so a hand edit of the selector table fails. */")
    a("const unsigned int g_turok_cc_rawwords[TGFX_CC_COUNT][2] = {")
    for case, w0, w1, n, note, row in rs:
        a("    { 0x%08Xu, 0x%08Xu }, /* %d */" % (w0, w1, case))
    a("};")
    a("")
    a("/* Case 30 stores this entry FIRST (0x207E6C/0x207E70), then falls through into case 31 and")
    a(" * overwrites it. It is kept only so the selftest can pin that the table stores the")
    a(" * surviving word, not the discarded one: the two differ in d_rgb0/d_rgb1 (PRIM vs ENV). */")
    a("const unsigned int g_turok_cc_discarded30[2] = { 0x%08Xu, 0x%08Xu };" % DISCARDED30)
    a("")
    a("const unsigned char g_turok_cc_selectors[TGFX_CC_COUNT][16] = {")
    for case, w0, w1, n, note, row in rs:
        a("    {%s }, /* %d */" % (",".join("%3d" % v for v in row), case))
    a("};")
    a("")
    return "\n".join(L)


def read_if_exists(path):
    if not os.path.exists(path):
        return None
    with open(path, "r") as f:
        return f.read()


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--check", action="store_true",
                    help="fail (exit 1) with a diff if the on-disk file differs from the generated one")
    ap.add_argument("--write", action="store_true", help="write the generated file")
    ap.add_argument("--dump", action="store_true", help="print the decoded table")
    ap.add_argument("--rom", metavar="PATH", help="re-derive the pinned raw words from a ROM and "
                                                 "fail on any drift")
    ap.add_argument("--out", default=OUT_PATH, help="output path (default port/src/t2_cc_selectors.c)")
    args = ap.parse_args()

    errs = check_invariants()
    for e in errs:
        sys.stderr.write("INVARIANT FAIL: %s\n" % e)

    if args.rom:
        rerrs = check_rom(args.rom)
        for e in rerrs:
            sys.stderr.write("ROM DRIFT: %s\n" % e)
        if not rerrs:
            print("ROM re-proof OK: %s -- all %d effective raw pairs and the case-30 double emit "
                  "match the pinned table" % (args.rom, CC_CASE_COUNT))
        errs += rerrs

    if args.dump:
        for case, w0, w1, n, note, row in rows():
            print("%2d %08X/%08X n=%d %s" % (case, w0, w1, n, row))

    text = emit()
    if args.write:
        old = read_if_exists(args.out)
        with open(args.out, "w") as f:
            f.write(text)
        print("wrote %s (%d bytes, %s)" % (args.out, len(text),
                                           "unchanged" if old == text else "changed"))
    if args.check:
        old = read_if_exists(args.out)
        if old is None:
            sys.stderr.write("CHECK FAIL: %s does not exist\n" % args.out)
            return 1
        if old != text:
            sys.stderr.write("CHECK FAIL: %s is out of date\n" % args.out)
            for line in difflib.unified_diff(old.splitlines(True), text.splitlines(True),
                                             "on-disk", "generated"):
                sys.stderr.write(line)
            return 1
        print("CHECK OK: %s matches tools/gen_cc_selectors.py (%d rows)" % (args.out, len(rows())))
    if not (args.write or args.check or args.dump or args.rom):
        sys.stdout.write(text)
    return 1 if errs else 0


if __name__ == "__main__":
    sys.exit(main())
