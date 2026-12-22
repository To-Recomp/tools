// SPDX-License-Identifier: GPL-3.0-or-later
#include "arm11host/frontend.hpp"

#include <algorithm>
#include <cmath>

namespace arm11host {

ctrhle::Input InputScript::at(double t) const {
    ctrhle::Input in;
    double stick_at = -1, touch_at = -1;
    for (const Event& e : events_) {
        if (t < e.at || t >= e.at + e.duration) continue;
        switch (e.kind) {
            case Kind::Key: in.buttons |= e.bit; break;
            case Kind::Stick:
                if (e.at >= stick_at) stick_at = e.at, in.circle_x = int16_t(std::clamp(e.x, -ctrhle::kCirclePadMax, ctrhle::kCirclePadMax)), in.circle_y = int16_t(std::clamp(e.y, -ctrhle::kCirclePadMax, ctrhle::kCirclePadMax));
                break;
            case Kind::Touch:
                if (e.at >= touch_at) touch_at = e.at, in.touching = true, in.touch_x = uint16_t(std::clamp<int>(e.x, 0, ctrhle::kTouchWidth - 1)), in.touch_y = uint16_t(std::clamp<int>(e.y, 0, ctrhle::kTouchHeight - 1));
                break;
        }
    }
    return in;
}

double InputScript::end() const {
    double end = 0;
    for (const Event& e : events_) end = std::max(end, e.at + e.duration);
    return end;
}

ScreenLayout ScreenLayout::fit(float w, float h) {
    ScreenLayout l;
    constexpr float kTopW = 400, kBottomW = 320, kH = 240;
    l.scale = std::max(0.0f, std::min(w / kTopW, h / (2 * kH)));
    // whole numbers when there is room: pixels stay square and crisp
    if (l.scale >= 1) l.scale = std::floor(l.scale);
    const float total_h = 2 * kH * l.scale, y0 = (h - total_h) / 2;
    l.top = {(w - kTopW * l.scale) / 2, y0, kTopW * l.scale, kH * l.scale};
    l.bottom = {(w - kBottomW * l.scale) / 2, y0 + kH * l.scale, kBottomW * l.scale, kH * l.scale};
    return l;
}

bool ScreenLayout::touch_at(float px, float py, bool clamp, uint16_t& x, uint16_t& y) const {
    if (bottom.w <= 0 || bottom.h <= 0) return false;
    if (!clamp && !bottom.contains(px, py)) return false;
    const float fx = std::clamp((px - bottom.x) / bottom.w, 0.0f, 1.0f), fy = std::clamp((py - bottom.y) / bottom.h, 0.0f, 1.0f);
    x = uint16_t(std::min<float>(std::floor(fx * ctrhle::kTouchWidth), ctrhle::kTouchWidth - 1));
    y = uint16_t(std::min<float>(std::floor(fy * ctrhle::kTouchHeight), ctrhle::kTouchHeight - 1));
    return true;
}

void ControllerState::set(Control c, bool down) { down_[int(c)] = down; }

void ControllerState::set_stick(float x, float y) {
    const float mag = std::hypot(x, y);
    if (mag < kDeadZone) {
        stick_x_ = stick_y_ = 0;
        return;
    }
    const float scaled = std::min(1.0f, (mag - kDeadZone) / (1 - kDeadZone));
    stick_x_ = x / mag * scaled, stick_y_ = y / mag * scaled;
}

void ControllerState::set_touch(bool touching, uint16_t x, uint16_t y) {
    touching_ = touching, touch_x_ = x, touch_y_ = y;
}

ctrhle::Input ControllerState::input() const {
    static const struct {
        Control c;
        const char* key;
    } kKeys[] = {{Control::A, "A"}, {Control::B, "B"}, {Control::X, "X"}, {Control::Y, "Y"}, {Control::L, "L"}, {Control::R, "R"}, {Control::ZL, "ZL"},
                 {Control::ZR, "ZR"}, {Control::Start, "START"}, {Control::Select, "SELECT"}, {Control::Up, "UP"}, {Control::Down, "DOWN"},
                 {Control::Left, "LEFT"}, {Control::Right, "RIGHT"}};
    ctrhle::Input in;
    for (const auto& k : kKeys)
        if (down_[int(k.c)]) in.buttons |= ctrhle::key_bit(k.key);
    // digital circle pad keys: full deflection, diagonals on the circle; they take over from the analog stick while held
    const float dx = float(down_[int(Control::PadRight)]) - float(down_[int(Control::PadLeft)]), dy = float(down_[int(Control::PadUp)]) - float(down_[int(Control::PadDown)]);
    float x = stick_x_, y = stick_y_;
    if (dx != 0 || dy != 0) {
        const float n = std::hypot(dx, dy);
        x = dx / n, y = dy / n;
    }
    in.circle_x = int16_t(std::lround(x * ctrhle::kCirclePadMax));
    in.circle_y = int16_t(std::lround(y * ctrhle::kCirclePadMax));
    in.touching = touching_, in.touch_x = touch_x_, in.touch_y = touch_y_;
    return in;
}

}  // namespace arm11host
