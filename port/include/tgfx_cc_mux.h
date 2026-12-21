/* tgfx_cc_mux.h — the raw Fast3D colour-/alpha-combiner selector ids the game's selector table rows
 * carry, as the GBI-free native (C3D) planner needs them.
 *
 * WHY THIS FILE EXISTS (item 22, plan §3.1 gap G0)
 * ------------------------------------------------
 * The imported C3D backend (`port/src/tgfx_c3d.c`) classifies the game's RAW `G_CCMUX_*` /
 * `G_ACMUX_*` selector integers straight into PICA combine sources, the way the Fast3D route goes
 * selector -> SHADER_* -> TEV. In the reference tree that include resolved to
 * `lib/ultralib/include/PR/gbi.h` (its mux block is `:444-476`). Turok 2 deliberately has no
 * `lib/ultralib` and `include/gbi_t2.h` defines no mux macros, so the import cannot use that path:
 * vendoring `PR/gbi.h` would drag the whole libultra GBI surface into T2, contradicting the
 * de-libultra policy `gbi_t2.h` exists to enforce and widening the GBI-removal item. This header is
 * the minimal surface instead: the 24 constants the imported file actually references, values copied
 * verbatim from `PR/gbi.h:444-476`, and nothing else.
 *
 * These are plain integers, not an enum, and they are NOT a T2 render-state contract: they name the
 * contents of `g_turok_cc_selectors` rows only. T2's own combiner ids stay `TGFX_CC_*` in
 * `port/include/turok_gfx.h`.
 *
 * EXACTNESS: the token set was measured from the imported file with
 *   grep -oE "G_[AC]CMUX_[A-Z0-9_]+" port/src/tgfx_c3d.c | sort -u    -> exactly these 24 names
 * and compiling that file against this header produced no missing-macro error (plan §5.5 V4).
 *
 * THREE OF THESE ARE COMMENT-ONLY IN THE IMPORT AND MUST NOT BECOME `case` LABELS:
 *   G_CCMUX_CENTER, G_ACMUX_LOD_FRACTION, G_ACMUX_PRIM_LOD_FRAC
 * They alias values already used as labels (G_CCMUX_1 == G_CCMUX_CENTER == 6;
 * G_ACMUX_COMBINED == G_ACMUX_LOD_FRACTION == 0; G_ACMUX_1 == G_ACMUX_PRIM_LOD_FRAC == 6), so using
 * them in a switch would be a duplicate-case compile error — which is why the import's classifiers
 * use only the non-aliasing names.
 */

#ifndef TGFX_CC_MUX_H
#define TGFX_CC_MUX_H

/* Colour combiner constants (verbatim: PR/gbi.h:444-463, the subset the import references). */
#define G_CCMUX_COMBINED        0
#define G_CCMUX_TEXEL0          1
#define G_CCMUX_TEXEL1          2
#define G_CCMUX_PRIMITIVE       3
#define G_CCMUX_SHADE           4
#define G_CCMUX_ENVIRONMENT     5
#define G_CCMUX_CENTER          6   /* == G_CCMUX_1; comment-only in the import, never a case label */
#define G_CCMUX_TEXEL0_ALPHA    8
#define G_CCMUX_TEXEL1_ALPHA    9
#define G_CCMUX_PRIMITIVE_ALPHA 10
#define G_CCMUX_SHADE_ALPHA     11
#define G_CCMUX_ENV_ALPHA       12
#define G_CCMUX_1               6
#define G_CCMUX_0               31

/* NOT DEFINED ON PURPOSE — `G_CCMUX_LOD_FRACTION == 13` (PR/gbi.h:458).
 * Nothing in the imported set references it, so defining it would be dead surface. T2 already pins
 * the value where it matters: as the bare integer 13 in selector row 35
 * (`port/src/t2_cc_selectors.c:116`) and as a comment only
 * (`port/game/t2native_render.c:3546`, where the name appears only inside a comment), because T2
 * deliberately avoids libultra symbol names for id 35 (`port/include/turok_gfx.h:116-129`). If the TEV-lowering item
 * later needs the symbol, adding one `#define` here is a one-line change with no ABI effect. */

/* Alpha combiner constants (verbatim: PR/gbi.h:466-475). */
#define G_ACMUX_COMBINED        0
#define G_ACMUX_TEXEL0          1
#define G_ACMUX_TEXEL1          2
#define G_ACMUX_PRIMITIVE       3
#define G_ACMUX_SHADE           4
#define G_ACMUX_ENVIRONMENT     5
#define G_ACMUX_LOD_FRACTION    0   /* == G_ACMUX_COMBINED; comment-only in the import */
#define G_ACMUX_PRIM_LOD_FRAC   6   /* == G_ACMUX_1; comment-only in the import */
#define G_ACMUX_1               6
#define G_ACMUX_0               7

#endif /* TGFX_CC_MUX_H */
