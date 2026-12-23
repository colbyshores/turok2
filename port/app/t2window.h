// t2window.h - the port's one window (docs/port/QUICKSTART.md): the native renderer's SDL window
// as the Ship::Window that LUS's ControlDeck, FileDrop and Context work with.
#pragma once

#include <memory>

namespace Ship {
class Config;
class ConsoleVariable;
class Window;
} // namespace Ship

// Opens the renderer's window. With a config: a player's window, at the config's size and position
// (Window.Width/Height, PositionX/Y), its events read by T2Window_Make's object. Null: 640x480 and
// no input (--no-window --draw). T2_WINDOW_SIZE=WxH wins over both. False: no window or no OpenGL.
bool T2Window_Open(const std::shared_ptr<Ship::Config>& config);

// The Ship::Window over it. Init() needs the open window; ~Context saves its geometry to the
// config, so T2NativeApp_Shutdown comes after the Context is gone.
std::shared_ptr<Ship::Window> T2Window_Make(std::shared_ptr<Ship::Config> config,
                                            std::shared_ptr<Ship::ConsoleVariable> cvars);
