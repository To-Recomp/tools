// SPDX-License-Identifier: GPL-3.0-or-later
#include "arm11host/window.hpp"

#include <SDL3/SDL.h>

#include "ctrhle/pica_gl.hpp"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace arm11host {

namespace {

// SDL's X11 driver waits for the MapNotify of a new window with no limit. A desktop whose window manager never maps X windows (observed: KWin's
// rootless Xwayland session that stopped mapping them) leaves SDL_CreateWindow blocked for ever with no message. This ends such a run with the
// reason and the way out; the other drivers never take long enough to notice it.
class MapWatchdog {
public:
    explicit MapWatchdog(int seconds) {
        const char* drv = SDL_GetCurrentVideoDriver();
        if (!drv || std::strcmp(drv, "x11") != 0) return;
        thread_ = std::thread([this, seconds] {
            std::unique_lock<std::mutex> lock(m_);
            if (cv_.wait_for(lock, std::chrono::seconds(seconds), [this] { return done_; })) return;
            std::fprintf(stderr,
                         "3ds-run: the X11 window was not mapped within %d s: the window manager of this X server does not map new windows. "
                         "Use another video driver (SDL_VIDEODRIVER=wayland, or unset it) or another DISPLAY.\n",
                         seconds);
            std::fflush(stderr);
            std::_Exit(3);
        });
    }
    ~MapWatchdog() {
        if (!thread_.joinable()) return;
        {
            std::lock_guard<std::mutex> lock(m_);
            done_ = true;
        }
        cv_.notify_one();
        thread_.join();
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    bool done_ = false;
    std::thread thread_;
};

Control key_control(SDL_Scancode s, bool& known) {
    known = true;
    switch (s) {
        case SDL_SCANCODE_A: return Control::A;
        case SDL_SCANCODE_S: return Control::B;
        case SDL_SCANCODE_Z: return Control::X;
        case SDL_SCANCODE_X: return Control::Y;
        case SDL_SCANCODE_Q: return Control::L;
        case SDL_SCANCODE_W: return Control::R;
        case SDL_SCANCODE_1: return Control::ZL;
        case SDL_SCANCODE_2: return Control::ZR;
        case SDL_SCANCODE_RETURN: return Control::Start;
        case SDL_SCANCODE_BACKSPACE: return Control::Select;
        case SDL_SCANCODE_T: return Control::Up;
        case SDL_SCANCODE_G: return Control::Down;
        case SDL_SCANCODE_F: return Control::Left;
        case SDL_SCANCODE_H: return Control::Right;
        case SDL_SCANCODE_UP: return Control::PadUp;
        case SDL_SCANCODE_DOWN: return Control::PadDown;
        case SDL_SCANCODE_LEFT: return Control::PadLeft;
        case SDL_SCANCODE_RIGHT: return Control::PadRight;
        default: known = false; return Control::A;
    }
}

Control button_control(SDL_GamepadButton b, bool& known) {
    known = true;
    switch (b) {
        case SDL_GAMEPAD_BUTTON_EAST: return Control::A;
        case SDL_GAMEPAD_BUTTON_SOUTH: return Control::B;
        case SDL_GAMEPAD_BUTTON_NORTH: return Control::X;
        case SDL_GAMEPAD_BUTTON_WEST: return Control::Y;
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return Control::L;
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return Control::R;
        case SDL_GAMEPAD_BUTTON_START: return Control::Start;
        case SDL_GAMEPAD_BUTTON_BACK: return Control::Select;
        case SDL_GAMEPAD_BUTTON_DPAD_UP: return Control::Up;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return Control::Down;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return Control::Left;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return Control::Right;
        default: known = false; return Control::A;
    }
}

}  // namespace

struct Window::Impl {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    bool opengl = false;
    SDL_Texture* tex[2] = {nullptr, nullptr};
    ControllerState pad;
    std::map<SDL_JoystickID, SDL_Gamepad*> gamepads;
    float stick_x = 0, stick_y = 0;  // raw left stick, -1..1 (y down as SDL reports it)
    bool mouse_down = false;
    ScreenLayout layout;

    void window_size(float& w, float& h) {
        int iw = 0, ih = 0;
        SDL_GetWindowSize(window, &iw, &ih);
        w = float(iw), h = float(ih);
    }
    void update_touch(float px, float py, bool press) {
        uint16_t x = 0, y = 0;
        if (press && !mouse_down && !layout.touch_at(px, py, false, x, y)) return;  // a press starts a touch only on the bottom screen
        if (!press && !mouse_down) return;
        if (layout.touch_at(px, py, true, x, y)) {
            mouse_down = true;
            pad.set_touch(true, x, y);
        }
    }
    void handle(SDL_Event& e, bool& quit) {
        switch (e.type) {
            case SDL_EVENT_QUIT: case SDL_EVENT_WINDOW_CLOSE_REQUESTED: quit = true; break;
            case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: {
                if (e.key.repeat) break;
                if (e.key.scancode == SDL_SCANCODE_ESCAPE && e.key.down && (e.key.mod & SDL_KMOD_CTRL)) quit = true;
                bool known;
                const Control c = key_control(e.key.scancode, known);
                if (known) pad.set(c, e.key.down);
                break;
            }
            case SDL_EVENT_GAMEPAD_ADDED:
                if (!gamepads.count(e.gdevice.which))
                    if (SDL_Gamepad* g = SDL_OpenGamepad(e.gdevice.which)) gamepads[e.gdevice.which] = g;
                break;
            case SDL_EVENT_GAMEPAD_REMOVED: {
                auto it = gamepads.find(e.gdevice.which);
                if (it != gamepads.end()) SDL_CloseGamepad(it->second), gamepads.erase(it);
                stick_x = stick_y = 0;
                pad.set_stick(0, 0);
                break;
            }
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP: {
                bool known;
                const Control c = button_control(SDL_GamepadButton(e.gbutton.button), known);
                if (known) pad.set(c, e.gbutton.down);
                break;
            }
            case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
                const float v = std::clamp(float(e.gaxis.value) / 32767.0f, -1.0f, 1.0f);
                switch (e.gaxis.axis) {
                    case SDL_GAMEPAD_AXIS_LEFTX: stick_x = v; pad.set_stick(stick_x, -stick_y); break;
                    case SDL_GAMEPAD_AXIS_LEFTY: stick_y = v; pad.set_stick(stick_x, -stick_y); break;
                    case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: pad.set(Control::ZL, v > 0.5f); break;
                    case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: pad.set(Control::ZR, v > 0.5f); break;
                    default: break;
                }
                break;
            }
            case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP:
                if (e.button.button != SDL_BUTTON_LEFT) break;
                if (renderer) SDL_ConvertEventToRenderCoordinates(renderer, &e);
                if (e.button.down) {
                    update_touch(e.button.x, e.button.y, true);
                } else if (mouse_down) {
                    mouse_down = false;
                    pad.set_touch(false, 0, 0);
                }
                break;
            case SDL_EVENT_MOUSE_MOTION:
                if (!mouse_down) break;
                if (renderer) SDL_ConvertEventToRenderCoordinates(renderer, &e);
                update_touch(e.motion.x, e.motion.y, false);
                break;
            default: break;
        }
    }
};

std::unique_ptr<Window> Window::create(int scale, const std::string& title, std::string& err, bool opengl) {
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        err = std::string("SDL_Init: ") + SDL_GetError();
        return nullptr;
    }
    scale = std::max(1, scale);
    std::unique_ptr<Window> w(new Window(new Impl));
    Impl& i = *w->impl_;
    i.opengl = opengl;
    if (opengl) ctrhle::pica::gl_set_context_attributes();
    {
        MapWatchdog watchdog(20);
        i.window = SDL_CreateWindow(title.c_str(), 400 * scale, 480 * scale, SDL_WINDOW_RESIZABLE | (opengl ? SDL_WINDOW_OPENGL : 0));
    }
    if (!i.window) {
        err = std::string("SDL_CreateWindow: ") + SDL_GetError();
        return nullptr;
    }
    if (!opengl) {
        i.renderer = SDL_CreateRenderer(i.window, nullptr);
        if (!i.renderer) {
            err = std::string("SDL_CreateRenderer: ") + SDL_GetError();
            return nullptr;
        }
        SDL_SetRenderVSync(i.renderer, 1);
    }
    for (int s = 0; s < 2 && !opengl; s++) {
        i.tex[s] = SDL_CreateTexture(i.renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, s ? 320 : 400, 240);
        if (!i.tex[s]) {
            err = std::string("SDL_CreateTexture: ") + SDL_GetError();
            return nullptr;
        }
        SDL_SetTextureScaleMode(i.tex[s], SDL_SCALEMODE_NEAREST);
    }
    int n = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&n)) {
        for (int k = 0; k < n; k++)
            if (SDL_Gamepad* g = SDL_OpenGamepad(ids[k])) i.gamepads[ids[k]] = g;
        SDL_free(ids);
    }
    float fw, fh;
    i.window_size(fw, fh);
    i.layout = ScreenLayout::fit(fw, fh);
    return w;
}

Window::Window(Impl* i) : impl_(i) {}

Window::~Window() {
    if (!impl_) return;
    for (auto& g : impl_->gamepads) SDL_CloseGamepad(g.second);
    for (SDL_Texture* t : impl_->tex)
        if (t) SDL_DestroyTexture(t);
    if (impl_->renderer) SDL_DestroyRenderer(impl_->renderer);
    if (impl_->window) SDL_DestroyWindow(impl_->window);
    SDL_Quit();
}

bool Window::pump() {
    bool quit = false;
    SDL_Event e;
    while (SDL_PollEvent(&e)) impl_->handle(e, quit);
    float w, h;
    impl_->window_size(w, h);
    impl_->layout = ScreenLayout::fit(w, h);
    return !quit;
}

void* Window::native_window() const { return impl_->window; }
bool Window::uses_opengl() const { return impl_->opengl; }
ScreenLayout Window::layout() const { return impl_->layout; }
void Window::size(float& w, float& h) const { impl_->window_size(w, h); }

ctrhle::Input Window::input() const { return impl_->pad.input(); }

void Window::present(const ctrhle::pica::Image* top, const ctrhle::pica::Image* bottom, ctrhle::pica::Image* capture) {
    Impl& i = *impl_;
    if (i.opengl) return;  // the GPU backend draws into the window
    const ctrhle::pica::Image* imgs[2] = {top, bottom};
    SDL_SetRenderDrawColor(i.renderer, 0, 0, 0, 255);
    SDL_RenderClear(i.renderer);
    const ScreenLayout::Rect* rects[2] = {&i.layout.top, &i.layout.bottom};
    for (int s = 0; s < 2; s++) {
        const ctrhle::pica::Image* img = imgs[s];
        if (!img || img->rgba.size() < size_t(img->width) * img->height * 4 || img->width != (s ? 320u : 400u) || img->height != 240) continue;
        SDL_UpdateTexture(i.tex[s], nullptr, img->rgba.data(), int(img->width * 4));
        const SDL_FRect dst{rects[s]->x, rects[s]->y, rects[s]->w, rects[s]->h};
        SDL_RenderTexture(i.renderer, i.tex[s], nullptr, &dst);
    }
    if (capture) {
        if (SDL_Surface* raw = SDL_RenderReadPixels(i.renderer, nullptr)) {
            if (SDL_Surface* s = SDL_ConvertSurface(raw, SDL_PIXELFORMAT_RGBA32)) {
                capture->width = uint32_t(s->w), capture->height = uint32_t(s->h), capture->rgba.resize(size_t(s->w) * size_t(s->h) * 4);
                for (int y = 0; y < s->h; y++) std::memcpy(&capture->rgba[size_t(y) * size_t(s->w) * 4], static_cast<uint8_t*>(s->pixels) + size_t(y) * size_t(s->pitch), size_t(s->w) * 4);
                SDL_DestroySurface(s);
            }
            SDL_DestroySurface(raw);
        }
    }
    SDL_RenderPresent(i.renderer);
}

}  // namespace arm11host
