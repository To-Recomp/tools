// SPDX-License-Identifier: GPL-3.0-or-later
// The SDL window on the dummy video driver, driven by synthetic SDL events: keyboard, game controller and mouse become the input the title sees.
#include <SDL3/SDL.h>

#include "arm11host/window.hpp"
#include "check.hpp"

using namespace arm11host;
using ctrhle::key_bit;

namespace {

void key(SDL_Scancode s, bool down) {
    SDL_Event e{};
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    e.key.scancode = s;
    e.key.down = down;
    SDL_PushEvent(&e);
}
void gbutton(SDL_GamepadButton b, bool down) {
    SDL_Event e{};
    e.type = down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
    e.gbutton.button = b;
    e.gbutton.down = down;
    SDL_PushEvent(&e);
}
void gaxis(SDL_GamepadAxis a, int value) {
    SDL_Event e{};
    e.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
    e.gaxis.axis = a;
    e.gaxis.value = Sint16(value);
    SDL_PushEvent(&e);
}
void mouse_button(float x, float y, bool down) {
    SDL_Event e{};
    e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.down = down;
    e.button.x = x, e.button.y = y;
    SDL_PushEvent(&e);
}
void mouse_move(float x, float y) {
    SDL_Event e{};
    e.type = SDL_EVENT_MOUSE_MOTION;
    e.motion.x = x, e.motion.y = y;
    SDL_PushEvent(&e);
}

}  // namespace

int main() {
    std::string err;
    auto w = Window::create(1, "test", err);
    if (!w) {
        std::fprintf(stderr, "window: %s\n", err.c_str());
        return 1;
    }
    CHECK(w->pump());
    CHECK(w->input() == ctrhle::Input{});

    key(SDL_SCANCODE_A, true), key(SDL_SCANCODE_RETURN, true), key(SDL_SCANCODE_T, true);
    CHECK(w->pump());
    CHECK_EQ(w->input().buttons, key_bit("A") | key_bit("START") | key_bit("UP"));
    key(SDL_SCANCODE_A, false), key(SDL_SCANCODE_RETURN, false), key(SDL_SCANCODE_T, false);
    key(SDL_SCANCODE_RIGHT, true), key(SDL_SCANCODE_Q, true);
    CHECK(w->pump());
    CHECK_EQ(w->input().buttons, key_bit("L"));
    CHECK_EQ(w->input().circle_x, ctrhle::kCirclePadMax);
    key(SDL_SCANCODE_RIGHT, false), key(SDL_SCANCODE_Q, false);
    CHECK(w->pump());
    CHECK(w->input() == ctrhle::Input{});

    // game controller: buttons by position, D-pad, left stick = circle pad (y up), triggers = ZL / ZR
    gbutton(SDL_GAMEPAD_BUTTON_EAST, true), gbutton(SDL_GAMEPAD_BUTTON_SOUTH, true), gbutton(SDL_GAMEPAD_BUTTON_DPAD_LEFT, true);
    gbutton(SDL_GAMEPAD_BUTTON_START, true), gbutton(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, true);
    gaxis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 32767);
    gaxis(SDL_GAMEPAD_AXIS_LEFTX, 32767);
    gaxis(SDL_GAMEPAD_AXIS_LEFTY, -32767);  // SDL: up is negative
    CHECK(w->pump());
    CHECK_EQ(w->input().buttons, key_bit("A") | key_bit("B") | key_bit("LEFT") | key_bit("START") | key_bit("R") | key_bit("ZL"));
    CHECK(w->input().circle_x == 110 && w->input().circle_y == 110);
    gaxis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 0);
    gaxis(SDL_GAMEPAD_AXIS_LEFTX, 0), gaxis(SDL_GAMEPAD_AXIS_LEFTY, 0);
    gbutton(SDL_GAMEPAD_BUTTON_EAST, false), gbutton(SDL_GAMEPAD_BUTTON_SOUTH, false), gbutton(SDL_GAMEPAD_BUTTON_DPAD_LEFT, false);
    gbutton(SDL_GAMEPAD_BUTTON_START, false), gbutton(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, false);
    CHECK(w->pump());
    CHECK(w->input() == ctrhle::Input{});
    gbutton(SDL_GAMEPAD_BUTTON_WEST, true), gbutton(SDL_GAMEPAD_BUTTON_NORTH, true), gbutton(SDL_GAMEPAD_BUTTON_BACK, true);
    CHECK(w->pump());
    CHECK_EQ(w->input().buttons, key_bit("Y") | key_bit("X") | key_bit("SELECT"));
    gbutton(SDL_GAMEPAD_BUTTON_WEST, false), gbutton(SDL_GAMEPAD_BUTTON_NORTH, false), gbutton(SDL_GAMEPAD_BUTTON_BACK, false);
    CHECK(w->pump());

    // mouse: only the bottom screen is touched (window 400x480 at scale 1: the bottom screen starts at x 40, y 240); a drag outside keeps the edge
    mouse_button(100, 100, true);  // top screen
    CHECK(w->pump());
    CHECK(!w->input().touching);
    mouse_button(40 + 10, 240 + 20, true);
    CHECK(w->pump());
    CHECK(w->input().touching && w->input().touch_x == 10 && w->input().touch_y == 20);
    mouse_move(40 + 400, 240 + 100);
    CHECK(w->pump());
    CHECK(w->input().touching && w->input().touch_x == 319 && w->input().touch_y == 100);
    mouse_button(40 + 400, 240 + 100, false);
    CHECK(w->pump());
    CHECK(!w->input().touching);

    // drawing with images of the right and of a wrong size and with none
    ctrhle::pica::Image top, bottom;
    top.width = 400, top.height = 240, top.rgba.assign(400 * 240 * 4, 255);
    bottom.width = 320, bottom.height = 240, bottom.rgba.assign(320 * 240 * 4, 128);
    w->present(&top, &bottom);
    w->present(&bottom, &top);
    w->present(nullptr, nullptr);

    // closing
    SDL_Event q{};
    q.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&q);
    CHECK(!w->pump());
    w.reset();
    return check_result();
}
