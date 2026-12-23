// t2display.h - the player's display settings (round 18 g4): the resolution and the shape the game
// frame is drawn at.
#pragma once

// The CVars (turok2.cfg.json, section "CVars"):
//   gT2RenderScale  the game frame's resolution as a multiple of the window's PIXELS (default 1:
//                   a retina window draws at its full pixel resolution; 0.5 = half, 2 = 2x
//                   supersampled). Clamped to 0.25..4.
//   gAdvancedResolution.Enabled  1: the game frame stays 4:3 in a window of any shape, 0: it fills
//                   the window.
void T2Display_RegisterSettings(bool save);

// Before each drawn frame: the renderer's internal size (g_turok_internal_w/h) from the window's
// size in pixels now, times gT2RenderScale, or `overrideScale` when > 0 (--render-scale).
void T2Display_Update(float overrideScale);
