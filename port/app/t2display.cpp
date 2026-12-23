// t2display.cpp - the resolution and the shape of the game frame in a player's window (t2display.h).
#include "t2display.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <SDL3/SDL_video.h>

#include <libultraship/libultraship.h>

#include "t2native_app.h"

// port/native/t2_render_globals.c: tgfx_frame.c draws at this size and scales the frame into the
// window, centred; equal to the window's, it draws straight into the window.
extern "C" int g_turok_internal_w, g_turok_internal_h;

namespace {
const char* kRenderScale = "gT2RenderScale";
const char* kKeepAspect = "gAdvancedResolution.Enabled"; // LUS's name, from the configs that exist
} // namespace

void T2Display_RegisterSettings(bool save) {
    CVarRegisterFloat(kRenderScale, 1.0f);
    // Round 19 (h4): the game frame stays 4:3 in a window of any shape (pillarbox / letterbox, black
    // bars). The game clears and letterboxes only its own 4:3 part, so in a 16:9 or 16:10 window (a
    // resized window, fullscreen on a MacBook) the bars at the sides showed stale frames and 3D drawn
    // past the game's edges (MACOS.md 21).
    CVarRegisterInteger(kKeepAspect, 1);
    if (save) {
        CVarSave();
    }
}

void T2Display_Update(float overrideScale) {
    int w = 0, h = 0;
    if (!SDL_GetWindowSizeInPixels(static_cast<SDL_Window*>(T2NativeApp_Window()), &w, &h) || w <= 0 || h <= 0) {
        return;
    }
    const int winW = w, winH = h;
    if (CVarGetInteger(kKeepAspect, 1)) {
        w = std::min(winW, (int)std::lround(winH * 4 / 3.0));
        h = std::min(winH, (int)std::lround(winW * 3 / 4.0));
    }
    float scale = overrideScale > 0.0f ? overrideScale : CVarGetFloat(kRenderScale, 1.0f);
    scale = std::clamp(scale > 0.0f ? scale : 1.0f, 0.25f, 4.0f);
    w = (int)std::lround(w * scale);
    h = (int)std::lround(h * scale);
    if (w != g_turok_internal_w || h != g_turok_internal_h) {
        printf("window: %dx%d pixels, render scale %.2f: the game frame at %dx%d\n", winW, winH, scale, w, h);
        g_turok_internal_w = w;
        g_turok_internal_h = h;
    }
}
