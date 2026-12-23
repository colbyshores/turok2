// t2window.cpp - the port's one window; see t2window.h.
#include "t2window.h"

#include <libultraship/libultraship.h>

#include <SDL3/SDL.h>
#include <imgui.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>

#include "libultraship/controller/controldeck/ControlDeck.h"
#include "ship/config/Config.h"
#include "ship/config/ConsoleVariable.h"
#include "ship/core/Context.h"
#include "ship/window/FileDrop.h"
#include "ship/window/Window.h"

#include "t2native_app.h"

namespace {

// LUS's key codes (KbScancode, the PC's set 1 scan codes) by SDL scancode. The right-hand keys and
// the grey cursor block carry 0x100, the keypad's cursor keys do not.
const SDL_Scancode kLusToSdl[] = {
    // clang-format off
    SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_ESCAPE, SDL_SCANCODE_1, SDL_SCANCODE_2, // 0x00
    SDL_SCANCODE_3, SDL_SCANCODE_4, SDL_SCANCODE_5, SDL_SCANCODE_6,
    SDL_SCANCODE_7, SDL_SCANCODE_8, SDL_SCANCODE_9, SDL_SCANCODE_0,
    SDL_SCANCODE_MINUS, SDL_SCANCODE_EQUALS, SDL_SCANCODE_BACKSPACE, SDL_SCANCODE_TAB,
    SDL_SCANCODE_Q, SDL_SCANCODE_W, SDL_SCANCODE_E, SDL_SCANCODE_R, // 0x10
    SDL_SCANCODE_T, SDL_SCANCODE_Y, SDL_SCANCODE_U, SDL_SCANCODE_I,
    SDL_SCANCODE_O, SDL_SCANCODE_P, SDL_SCANCODE_LEFTBRACKET, SDL_SCANCODE_RIGHTBRACKET,
    SDL_SCANCODE_RETURN, SDL_SCANCODE_LCTRL, SDL_SCANCODE_A, SDL_SCANCODE_S,
    SDL_SCANCODE_D, SDL_SCANCODE_F, SDL_SCANCODE_G, SDL_SCANCODE_H, // 0x20
    SDL_SCANCODE_J, SDL_SCANCODE_K, SDL_SCANCODE_L, SDL_SCANCODE_SEMICOLON,
    SDL_SCANCODE_APOSTROPHE, SDL_SCANCODE_GRAVE, SDL_SCANCODE_LSHIFT, SDL_SCANCODE_BACKSLASH,
    SDL_SCANCODE_Z, SDL_SCANCODE_X, SDL_SCANCODE_C, SDL_SCANCODE_V,
    SDL_SCANCODE_B, SDL_SCANCODE_N, SDL_SCANCODE_M, SDL_SCANCODE_COMMA, // 0x30
    SDL_SCANCODE_PERIOD, SDL_SCANCODE_SLASH, SDL_SCANCODE_RSHIFT, SDL_SCANCODE_PRINTSCREEN,
    SDL_SCANCODE_LALT, SDL_SCANCODE_SPACE, SDL_SCANCODE_CAPSLOCK, SDL_SCANCODE_F1,
    SDL_SCANCODE_F2, SDL_SCANCODE_F3, SDL_SCANCODE_F4, SDL_SCANCODE_F5,
    SDL_SCANCODE_F6, SDL_SCANCODE_F7, SDL_SCANCODE_F8, SDL_SCANCODE_F9, // 0x40
    SDL_SCANCODE_F10, SDL_SCANCODE_NUMLOCKCLEAR, SDL_SCANCODE_SCROLLLOCK, SDL_SCANCODE_HOME,
    SDL_SCANCODE_UP, SDL_SCANCODE_PAGEUP, SDL_SCANCODE_KP_MINUS, SDL_SCANCODE_LEFT,
    SDL_SCANCODE_KP_5, SDL_SCANCODE_RIGHT, SDL_SCANCODE_KP_PLUS, SDL_SCANCODE_END,
    SDL_SCANCODE_DOWN, SDL_SCANCODE_PAGEDOWN, SDL_SCANCODE_INSERT, SDL_SCANCODE_DELETE, // 0x50
    SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_NONUSBACKSLASH, SDL_SCANCODE_F11,
    SDL_SCANCODE_F12, SDL_SCANCODE_PAUSE, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_LGUI,
    SDL_SCANCODE_RGUI, SDL_SCANCODE_APPLICATION, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN,
    SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN, // 0x60
    SDL_SCANCODE_F13, SDL_SCANCODE_F14, SDL_SCANCODE_F15, SDL_SCANCODE_F16,
    SDL_SCANCODE_F17, SDL_SCANCODE_F18, SDL_SCANCODE_F19, SDL_SCANCODE_UNKNOWN,
    SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN,
    SDL_SCANCODE_INTERNATIONAL2, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_INTERNATIONAL1, // 0x70
    SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN,
    SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_INTERNATIONAL4, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_INTERNATIONAL5,
    SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_INTERNATIONAL3,
    // clang-format on
};
const SDL_Scancode kRightHand[][2] = { { SDL_SCANCODE_KP_ENTER, SDL_SCANCODE_RETURN },
                                       { SDL_SCANCODE_RALT, SDL_SCANCODE_LALT },
                                       { SDL_SCANCODE_RCTRL, SDL_SCANCODE_LCTRL },
                                       { SDL_SCANCODE_KP_DIVIDE, SDL_SCANCODE_SLASH } };
const SDL_Scancode kKeypad[][2] = { { SDL_SCANCODE_KP_7, SDL_SCANCODE_HOME },
                                    { SDL_SCANCODE_KP_8, SDL_SCANCODE_UP },
                                    { SDL_SCANCODE_KP_9, SDL_SCANCODE_PAGEUP },
                                    { SDL_SCANCODE_KP_4, SDL_SCANCODE_LEFT },
                                    { SDL_SCANCODE_KP_6, SDL_SCANCODE_RIGHT },
                                    { SDL_SCANCODE_KP_1, SDL_SCANCODE_END },
                                    { SDL_SCANCODE_KP_2, SDL_SCANCODE_DOWN },
                                    { SDL_SCANCODE_KP_3, SDL_SCANCODE_PAGEDOWN },
                                    { SDL_SCANCODE_KP_0, SDL_SCANCODE_INSERT },
                                    { SDL_SCANCODE_KP_PERIOD, SDL_SCANCODE_DELETE },
                                    { SDL_SCANCODE_KP_MULTIPLY, SDL_SCANCODE_PRINTSCREEN } };

struct KeyTable {
    int lus[SDL_SCANCODE_COUNT] = {};
    KeyTable() {
        for (size_t i = 1; i < std::size(kLusToSdl); i++) {
            if (kLusToSdl[i] != SDL_SCANCODE_UNKNOWN) {
                lus[kLusToSdl[i]] = (int)i;
            }
        }
        for (auto& k : kRightHand) {
            lus[k[0]] = lus[k[1]] + 0x100;
        }
        for (auto& k : kKeypad) {
            lus[k[0]] = lus[k[1]];
            lus[k[1]] += 0x100;
        }
    }
};
const KeyTable kKeys;

class T2Window : public Ship::Window {
  public:
    T2Window(std::shared_ptr<Ship::Config> config, std::shared_ptr<Ship::ConsoleVariable> cvars)
        : Ship::Window(std::move(config)), mCvars(std::move(cvars)) {
    }

    void Close() override {
        mRunning = false;
    }
    bool IsRunning() override {
        return mRunning;
    }
    void HandleEvents() override {
        // the gamepad events stay in the queue for T2Controls_PollHotplug
        SDL_Event ev;
        SDL_PumpEvents();
        while (SDL_PeepEvents(&ev, 1, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_GAMEPAD_ADDED - 1) > 0) {
            HandleEvent(ev);
        }
        while (SDL_PeepEvents(&ev, 1, SDL_GETEVENT, SDL_EVENT_GAMEPAD_REMOVED + 1, SDL_EVENT_LAST) > 0) {
            HandleEvent(ev);
        }
        GetMouseStateManager()->StartFrame(); // hides an idle pointer
    }

    // The renderer owns the frame (T2NativeApp_Frame*), and there is no GUI.
    void RunGuiOnly() override {
    }
    void StartFrame() override {
    }
    void EndFrame() override {
    }
    bool IsFrameReady() override {
        return true;
    }
    uintptr_t GetGfxFrameBuffer() override {
        return 0;
    }
    void SetResolutionMultiplier(float) override {
    }
    void SetMsaaLevel(uint32_t) override {
    }
    bool CanDisableVerticalSync() override {
        return true;
    }

    // In points, as SDL_CreateWindow takes them: the config's size comes back unchanged at the next launch.
    uint32_t GetWidth() override {
        int w = 0;
        SDL_GetWindowSize(mWnd, &w, nullptr);
        return (uint32_t)w;
    }
    uint32_t GetHeight() override {
        int h = 0;
        SDL_GetWindowSize(mWnd, nullptr, &h);
        return (uint32_t)h;
    }
    float GetAspectRatio() override {
        return GetCurrentAspectRatio();
    }
    int32_t GetPosX() override {
        int x = 0;
        SDL_GetWindowPosition(mWnd, &x, nullptr);
        return x;
    }
    int32_t GetPosY() override {
        int y = 0;
        SDL_GetWindowPosition(mWnd, nullptr, &y);
        return y;
    }
    void SetCurrentDimensions(uint32_t width, uint32_t height) override {
        SDL_SetWindowSize(mWnd, (int)width, (int)height);
    }
    void SetCurrentDimensions(uint32_t width, uint32_t height, int32_t posX, int32_t posY) override {
        SDL_SetWindowPosition(mWnd, posX, posY);
        SDL_SetWindowSize(mWnd, (int)width, (int)height);
    }
    void SetCurrentDimensions(bool isFullscreen, uint32_t width, uint32_t height) override {
        SetFullscreen(isFullscreen);
        SetCurrentDimensions(width, height);
    }
    void SetCurrentDimensions(bool isFullscreen, uint32_t width, uint32_t height, int32_t posX,
                              int32_t posY) override {
        SetFullscreen(isFullscreen);
        SetCurrentDimensions(width, height, posX, posY);
    }
    Ship::WindowRect GetPrimaryMonitorRect() override {
        const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(SDL_GetDisplayForWindow(mWnd));
        return mode != nullptr ? Ship::WindowRect{ 0, 0, mode->w, mode->h } : Ship::WindowRect{ 0, 0, 0, 0 };
    }
    uint32_t GetCurrentRefreshRate() override {
        const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(mWnd));
        return mode != nullptr && mode->refresh_rate > 0.0f ? (uint32_t)std::lround(mode->refresh_rate) : 60;
    }

    bool SupportsWindowedFullscreen() override {
        return true;
    }
    bool IsFullscreen() override {
        // SDL's answer, not the last request: a window manager can refuse it or switch by itself
        return (SDL_GetWindowFlags(mWnd) & SDL_WINDOW_FULLSCREEN) != 0;
    }
    void SetFullscreen(bool on) override {
        if (on == IsFullscreen()) {
            return;
        }
        SaveWindowToConfig(); // the size and place to come back to
        if (on) {
            // the desktop's own mode as an exclusive one, or a borderless window (gSdlWindowedFullscreen 1)
            SDL_DisplayMode mode = {};
            const SDL_DisplayID display = SDL_GetDisplayForWindow(mWnd);
            const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(display);
            const bool exclusive = mCvars->GetInteger("gSdlWindowedFullscreen", 0) == 0 && desktop != nullptr &&
                                   SDL_GetClosestFullscreenDisplayMode(display, desktop->w, desktop->h,
                                                                       desktop->refresh_rate, true, &mode);
            SDL_SetWindowFullscreenMode(mWnd, exclusive ? &mode : nullptr);
        }
        if (!SDL_SetWindowFullscreen(mWnd, on)) {
            fprintf(stderr, "window: fullscreen %d: %s\n", on ? 1 : 0, SDL_GetError());
        }
    }

    void SetCursorVisibility(bool visible) override {
        if (visible) {
            SDL_ShowCursor();
        } else {
            SDL_HideCursor();
        }
    }
    void SetMousePos(Ship::Coords pos) override {
        SDL_WarpMouseInWindow(mWnd, (float)pos.x, (float)pos.y);
    }
    Ship::Coords GetMousePos() override {
        float x = 0.0f, y = 0.0f;
        SDL_GetMouseState(&x, &y);
        return { (int32_t)x, (int32_t)y };
    }
    Ship::Coords GetMouseDelta() override {
        float x = 0.0f, y = 0.0f;
        SDL_GetRelativeMouseState(&x, &y);
        return { (int32_t)x, (int32_t)y };
    }
    Ship::CoordsF GetMouseWheel() override {
        const Ship::CoordsF wheel = mWheel;
        mWheel = { 0.0f, 0.0f };
        return wheel;
    }
    bool GetMouseState(Ship::MouseBtn btn) override {
        return (SDL_GetMouseState(nullptr, nullptr) & (1u << btn)) != 0;
    }
    bool IsMouseCaptured() override {
        return SDL_GetWindowRelativeMouseMode(mWnd);
    }
    void SetMouseCapture(bool capture) override {
        SDL_SetWindowRelativeMouseMode(mWnd, capture);
        // relative mode alone keeps the pointer in the window, not in its middle
        const SDL_Rect centre = { (int)GetWidth() / 2 - 1, (int)GetHeight() / 2 - 1, 2, 2 };
        SDL_SetWindowMouseRect(mWnd, capture ? &centre : nullptr);
        SDL_GetRelativeMouseState(nullptr, nullptr); // the motion until now is not a look
    }
    const char* GetKeyName(int32_t scancode) override {
        for (int i = 0; i < SDL_SCANCODE_COUNT; i++) {
            if (kKeys.lus[i] == scancode) {
                return SDL_GetScancodeName((SDL_Scancode)i);
            }
        }
        return "";
    }

  protected:
    void OnInit(const nlohmann::json& initArgs) override {
        Ship::Window::OnInit(initArgs);
        mWnd = static_cast<SDL_Window*>(T2NativeApp_Window());
        SDL_SetWindowMinimumSize(mWnd, 320, 240);
        SetFullscreenScancode(GetConfig()->GetInt("Shortcuts.Fullscreen", Ship::KbScancode::LUS_KB_F11));
        SetMouseCaptureScancode(GetConfig()->GetInt("Shortcuts.MouseCapture", Ship::KbScancode::LUS_KB_F2));
        // the ControlDeck asks ImGui whether it has the keyboard, without checking for a context
        if (ImGui::GetCurrentContext() == nullptr) {
            ImGui::CreateContext();
        }
        if (GetConfig()->GetBool("Window.Fullscreen.Enabled", false)) {
            SetFullscreen(true);
        }
    }

  private:
    void HandleEvent(const SDL_Event& ev) {
        switch (ev.type) {
            case SDL_EVENT_KEY_DOWN:
            case SDL_EVENT_KEY_UP:
                HandleKey(ev.key.scancode < SDL_SCANCODE_COUNT ? kKeys.lus[ev.key.scancode] : 0, ev.key.down);
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP:
                if (ev.button.button >= 1 && ev.button.button <= Ship::LUS_MOUSE_BTN_COUNT) {
                    ControllerGetControlDeck()->ProcessMouseButtonEvent(ev.button.down,
                                                                        (Ship::MouseBtn)(ev.button.button - 1));
                }
                break;
            case SDL_EVENT_MOUSE_WHEEL:
                mWheel = { ev.wheel.x, ev.wheel.y };
                break;
            case SDL_EVENT_DROP_FILE:
                GetContext()->GetChildren().GetFirst<Ship::FileDrop>()->SetDroppedFile(ev.drop.data);
                break;
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED: // macOS sends no SDL_EVENT_QUIT for it
            case SDL_EVENT_QUIT:
                Close();
                break;
        }
    }
    void HandleKey(int key, bool down) {
        if (!down && key == GetFullscreenScancode()) {
            ToggleFullscreen();
        }
        if (!down && key == GetMouseCaptureScancode()) {
            SetMouseCapture(!IsMouseCaptured());
        }
        SetLastScancode(down ? key : -1);
        ControllerGetControlDeck()->ProcessKeyboardEvent(down ? Ship::LUS_KB_EVENT_KEY_DOWN : Ship::LUS_KB_EVENT_KEY_UP,
                                                         (Ship::KbScancode)key);
    }

    std::shared_ptr<Ship::ConsoleVariable> mCvars;
    SDL_Window* mWnd = nullptr;
    Ship::CoordsF mWheel = { 0.0f, 0.0f };
    bool mRunning = true;
};

} // namespace

bool T2Window_Open(const std::shared_ptr<Ship::Config>& config) {
    T2NativeAppWindow win = { 640, 480 };
    if (config != nullptr) {
        win.width = config->GetInt("Window.Width", 640);
        win.height = config->GetInt("Window.Height", 480);
        win.x = config->GetInt("Window.PositionX", 100);
        win.y = config->GetInt("Window.PositionY", 100);
        win.positioned = win.hostEvents = 1;
    }
    if (const char* size = getenv("T2_WINDOW_SIZE"); size != nullptr) {
        sscanf(size, "%dx%d", &win.width, &win.height);
    }
    if (win.width <= 0 || win.height <= 0) {
        win.width = 640;
        win.height = 480;
    }
    return T2NativeApp_Init(&win) != 0;
}

std::shared_ptr<Ship::Window> T2Window_Make(std::shared_ptr<Ship::Config> config,
                                            std::shared_ptr<Ship::ConsoleVariable> cvars) {
    return std::make_shared<T2Window>(std::move(config), std::move(cvars));
}
