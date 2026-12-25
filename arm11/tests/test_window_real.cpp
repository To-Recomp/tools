// SPDX-License-Identifier: GPL-3.0-or-later
// The window on a real video driver (an X server, nested or virtual): created and mapped, sized, drawn, and, with `--input`, driven by the real key
// and mouse events another process sends (window_real.sh: xdotool). Prints what it saw; exit 0 only when everything expected happened.
//   test_window_real DRIVER [--input | --pad]
// `--pad`: waits for a game controller SDL really opened (window_pad.sh makes one with tests/devices/vpad.py through /dev/uinput) and for the buttons,
// the D-pad, the stick and the triggers it sends to arrive as the 3DS input.
// Without a display server the window cannot be created: skipped (exit code 77).
#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "arm11host/window.hpp"
#include "check.hpp"

using namespace arm11host;
using ctrhle::key_bit;

int main(int argc, char** argv) {
    const char* driver = argc > 1 ? argv[1] : "x11";
    const bool want_input = argc > 2 && std::strcmp(argv[2], "--input") == 0;
    const bool want_pad = argc > 2 && std::strcmp(argv[2], "--pad") == 0;
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, driver);
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    std::string err;
    auto w = Window::create(1, "window-real", err);
    if (!w) {
        std::fprintf(stderr, "test_window_real: no window (%s): skipped\n", err.c_str());
        return 77;
    }
    const char* got = SDL_GetCurrentVideoDriver();
    CHECK(got && std::strcmp(got, driver) == 0);
    std::printf("driver %s\n", got ? got : "?");

    // two flat screens (top red, bottom blue); the window is 400x480 at scale 1 and shows them at the 3DS layout
    ctrhle::pica::Image top, bottom;
    top.width = 400, top.height = 240, top.rgba.resize(400 * 240 * 4);
    bottom.width = 320, bottom.height = 240, bottom.rgba.resize(320 * 240 * 4);
    for (size_t i = 0; i < top.rgba.size(); i += 4) top.rgba[i] = 255, top.rgba[i + 1] = 0, top.rgba[i + 2] = 0, top.rgba[i + 3] = 255;
    for (size_t i = 0; i < bottom.rgba.size(); i += 4) bottom.rgba[i] = 0, bottom.rgba[i + 1] = 0, bottom.rgba[i + 2] = 255, bottom.rgba[i + 3] = 255;
    float ww = 0, wh = 0;
    const Uint64 t_draw = SDL_GetTicks();
    for (int f = 0; f < 2; f++) {
        CHECK(w->pump());
        w->present(&top, &bottom);
    }
    std::printf("2 presents in %llu ms\n", (unsigned long long)(SDL_GetTicks() - t_draw));
    w->size(ww, wh);
    CHECK(ww == 400.0f && wh == 480.0f);
    std::printf("size %gx%g\nSHOWN\n", ww, wh);
    std::fflush(stdout);
    if (want_pad) {
        int n = 0;
        for (Uint64 t0 = SDL_GetTicks(); SDL_GetTicks() - t0 < 15000 && n == 0;) {
            CHECK(w->pump());
            SDL_free(SDL_GetGamepads(&n));
            SDL_Delay(20);
        }
        std::printf("gamepads %d\nPAD\n", n);
        std::fflush(stdout);
        CHECK(n > 0);
        const uint32_t want = key_bit("A") | key_bit("LEFT") | key_bit("START") | key_bit("ZL") | key_bit("R");
        uint32_t seen = 0;
        int max_x = 0, max_y = 0;
        for (Uint64 t0 = SDL_GetTicks(); SDL_GetTicks() - t0 < 20000 && !((seen & want) == want && max_x >= 100 && max_y >= 100);) {
            CHECK(w->pump());
            const ctrhle::Input in = w->input();
            seen |= in.buttons;
            max_x = std::max<int>(max_x, in.circle_x), max_y = std::max<int>(max_y, in.circle_y);
            SDL_Delay(1);
        }
        std::printf("seen %08x stick %d,%d\n", seen, max_x, max_y);
        CHECK((seen & want) == want);
        CHECK(max_x >= 100 && max_y >= 100);
        return check_result();
    }
    if (!want_input) return check_result();

    // wait for a real Start key (Return) and a touch on the bottom screen, sent from outside
    bool start = false, touch = false;
    int tx = -1, ty = -1;
    for (Uint64 t0 = SDL_GetTicks(); SDL_GetTicks() - t0 < 20000 && !(start && touch);) {
        CHECK(w->pump());  // no `present` here: with a vsync that waits for a compositor frame it can block for a second
        const ctrhle::Input in = w->input();
        if (in.buttons & key_bit("START")) start = true;
        if (in.touching) touch = true, tx = in.touch_x, ty = in.touch_y;
        SDL_Delay(5);
    }
    std::printf("start %d touch %d at %d,%d\n", start, touch, tx, ty);
    CHECK(start);
    CHECK(touch && tx >= 8 && tx <= 12 && ty >= 18 && ty <= 22);
    return check_result();
}
