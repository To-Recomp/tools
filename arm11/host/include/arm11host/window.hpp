// SPDX-License-Identifier: GPL-3.0-or-later
// A window with the two 3DS screens (SDL3). Keyboard, game controller and mouse become a `ctrhle::Input` through `ControllerState`:
//   keyboard   circle pad: arrow keys; D-pad: T F G H; A S Z X = A B X Y; Q W = L R; 1 2 = ZL ZR; Enter = Start; Backspace = Select
//   controller left stick = circle pad, D-pad, buttons by position on the pad (east = A, south = B, north = X, west = Y), shoulders = L R,
//              triggers = ZL ZR, Start, Back = Select. Nothing on a controller moves a pointer: it drives the game's own selection.
//   mouse      the left button touches the bottom screen under the pointer (a drag that leaves the screen keeps touching its edge)
// Only compiled when CMake finds SDL3 (ARM11_SDL); the pure parts are in frontend.hpp.
#pragma once
#include <memory>
#include <string>

#include "arm11host/frontend.hpp"
#include "ctrhle/pica.hpp"

namespace arm11host {

class Window {
public:
    // `scale` sizes the initial window (integer multiples of 400x480); empty `err` on success. With `opengl` the window is made for the OpenGL GPU
    // backend (it draws the screens itself, see `native_window` and `Hle::present_screens`): `present` then does nothing.
    static std::unique_ptr<Window> create(int scale, const std::string& title, std::string& err, bool opengl = false);
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    // Handles the pending events; false once the window was closed (or Escape pressed with Ctrl held).
    bool pump();
    // What the keyboard, controller and mouse hold now.
    ctrhle::Input input() const;
    // The SDL_Window (for the OpenGL backend), and where the two screens are in it (window units, as `ctrhle::pica::PresentRect`).
    void* native_window() const;
    bool uses_opengl() const;
    ScreenLayout layout() const;
    void size(float& w, float& h) const;
    // Draws the screens (null: black). `capture` receives the window's pixels as shown (RGBA, top row first).
    void present(const ctrhle::pica::Image* top, const ctrhle::pica::Image* bottom, ctrhle::pica::Image* capture = nullptr);

private:
    struct Impl;
    explicit Window(Impl* i);
    std::unique_ptr<Impl> impl_;
};

}  // namespace arm11host
