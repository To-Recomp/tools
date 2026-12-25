// SPDX-License-Identifier: GPL-3.0-or-later
#include "arm11host/frontend.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <vector>

namespace arm11host {

ctrhle::Input InputScript::at(double seconds, uint64_t frames) const {
    ctrhle::Input in;
    double stick_at = -1, touch_at = -1;
    for (const Event& e : events_) {
        const double t = e.frames ? double(frames) : seconds;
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

bool parse_word_ref(const std::string& text, WordRef& ref) {
    const bool deref = !text.empty() && text[0] == '*';
    const char* s = text.c_str() + (deref ? 1 : 0);
    char* end = nullptr;
    const unsigned long long a = std::strtoull(s, &end, 0);
    if (end == s || a > 0xffffffffull) return false;
    unsigned long long off = 0;
    if (deref && *end == '+') {
        const char* o = end + 1;
        off = std::strtoull(o, &end, 0);
        if (end == o || off > 0xffffffffull) return false;
    }
    if (*end) return false;
    ref = WordRef{uint32_t(a), uint32_t(off), deref};
    return true;
}

bool read_word_ref(const WordRef& ref, const std::function<bool(uint32_t, uint32_t&)>& read, uint32_t& value) {
    uint32_t addr = ref.addr;
    if (ref.deref) {
        uint32_t p = 0;
        if (!read(addr, p)) return false;
        addr = p + ref.offset;
    }
    return read(addr, value);
}

bool wait_for_word(const WordRef& ref, uint32_t value, double timeout, const std::function<bool(uint32_t, uint32_t&)>& read, const std::function<double()>& elapsed,
                   const std::function<void()>& poll) {
    for (;;) {
        uint32_t v = 0;
        if (read_word_ref(ref, read, v) && v == value) return true;
        if (elapsed() >= timeout) return false;
        poll();
    }
}

bool parse_when(const std::string& w, double& value, bool& frames) {
    frames = !w.empty() && w.back() == 'f';
    const std::string digits = frames ? w.substr(0, w.size() - 1) : w;
    char* end = nullptr;
    value = std::strtod(digits.c_str(), &end);
    return !digits.empty() && end == digits.c_str() + digits.size() && std::isfinite(value);
}

bool InputScript::parse(const std::string& text, std::string& error) {
    const size_t keep = events_.size();
    std::istringstream in(text);
    std::string line;
    int no = 0;
    auto fail = [&](const std::string& why) {
        events_.resize(keep);
        error = "line " + std::to_string(no) + ": " + why;
        return false;
    };
    auto number = [](const std::string& w, double& v) {
        bool frames;
        return parse_when(w, v, frames) && !frames;
    };
    auto time = parse_when;
    while (std::getline(in, line)) {
        no++;
        if (const size_t hash = line.find('#'); hash != std::string::npos) line.resize(hash);
        std::istringstream ls(line);
        std::vector<std::string> w;
        for (std::string t; ls >> t;) w.push_back(t);
        if (w.empty()) continue;
        const std::string& cmd = w[0];
        size_t nargs;  // words after the command that belong to the event itself
        if (cmd == "press") nargs = 3;
        else if (cmd == "stick" || cmd == "touch") nargs = 4;
        else return fail("unknown command '" + cmd + "'");
        if (w.size() != 1 + nargs && w.size() != 1 + nargs + 4) return fail(cmd + " takes " + std::to_string(nargs) + " values, optionally followed by 'every PERIOD until END'");
        double v[4] = {0, 0, 0, 0};
        uint32_t bit = 0;
        size_t first = 1;
        if (cmd == "press") {
            bit = ctrhle::key_bit(w[1]);
            if (!bit) return fail("unknown key '" + w[1] + "'");
            first = 2;
        }
        const size_t nums = nargs - (cmd == "press" ? 1 : 0), values = nums - 2;  // the numbers before AT and DURATION
        for (size_t k = 0; k < values; k++)
            if (!number(w[first + k], v[k])) return fail("'" + w[first + k] + "' is not a number");
        double at = 0, dur = 0;
        bool frames = false, dur_frames = false;
        if (!time(w[first + values], at, frames) || !time(w[first + values + 1], dur, dur_frames)) return fail("the times must be numbers of seconds or frames (12f)");
        if (frames != dur_frames) return fail("AT and DURATION must both be seconds or both frames");
        if (at < 0 || dur < 0) return fail("negative time");
        double period = 0, until = at;
        if (w.size() > 1 + nargs) {
            bool pf = false, uf = false;
            if (w[1 + nargs] != "every" || w[3 + nargs] != "until") return fail("expected 'every PERIOD until END'");
            if (!time(w[2 + nargs], period, pf) || !time(w[4 + nargs], until, uf)) return fail("'every PERIOD until END' needs numbers");
            if (pf != frames || uf != frames) return fail("every and until must use the unit of AT");
            if (period <= 0) return fail("the period must be positive");
        }
        for (double t = at; t <= until; t += period) {
            if (cmd == "press") add_key(bit, t, dur, frames);
            else if (cmd == "stick") add_stick(int(v[0]), int(v[1]), t, dur, frames);
            else add_touch(int(v[0]), int(v[1]), t, dur, frames);
            if (period == 0) break;
        }
    }
    return true;
}

double InputScript::end() const {
    double end = 0;
    for (const Event& e : events_)
        if (!e.frames) end = std::max(end, e.at + e.duration);
    return end;
}

uint64_t InputScript::end_frames() const {
    double end = 0;
    for (const Event& e : events_)
        if (e.frames) end = std::max(end, e.at + e.duration);
    return uint64_t(std::ceil(end));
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

bool parse_control_line(const std::string& line_in, double now, uint64_t now_frames, ControlCommand& cmd, std::string& error) {
    cmd = ControlCommand{};
    std::string line = line_in.substr(0, line_in.find('#'));
    std::istringstream in(line);
    std::string verb;
    if (!(in >> verb)) return true;  // blank or comment
    constexpr double kLead = 0.05;   // seconds: the line is read, then the input starts
    constexpr uint64_t kLeadFrames = 3;
    // the start is in the unit of the duration: seconds, or frames when the duration ends in f (the run replays the same in every machine)
    auto start = [&](const std::string& duration) {
        char at[32];
        if (!duration.empty() && duration.back() == 'f') std::snprintf(at, sizeof at, "%lluf", (unsigned long long)(now_frames + kLeadFrames));
        else std::snprintf(at, sizeof at, "%.3f", now + kLead);
        return std::string(at);
    };
    std::string a, b, c, extra;
    if (verb == "shot") {
        if (!(in >> a) || (in >> extra)) {
            error = "shot FILE";
            return false;
        }
        cmd.kind = ControlCommand::Kind::Shot;
        cmd.file = a;
        return true;
    }
    if (verb == "play") {
        if (!(in >> a) || (in >> extra)) {
            error = "play FILE";
            return false;
        }
        cmd.kind = ControlCommand::Kind::Play;
        cmd.file = a;
        return true;
    }
    auto number = [](const std::string& t, uint32_t& v) {
        char* end = nullptr;
        const unsigned long long n = std::strtoull(t.c_str(), &end, 0);
        if (t.empty() || *end || n > 0xffffffffull) return false;
        v = uint32_t(n);
        return true;
    };
    if (verb == "wait") {
        if (!(in >> a) || (in >> extra) || !parse_when(a, cmd.timeout, cmd.timeout_frames) || cmd.timeout < 0) {
            error = "wait DURATION (seconds, or frames: 600f)";
            return false;
        }
        cmd.kind = ControlCommand::Kind::Wait;
        return true;
    }
    if (verb == "waitmem") {
        const char* usage = "waitmem ADDR|*ADDR+OFF VALUE TIMEOUT [quit]";
        if (!(in >> a >> b >> c) || !parse_word_ref(a, cmd.ref) || !number(b, cmd.value) || !parse_when(c, cmd.timeout, cmd.timeout_frames) || cmd.timeout < 0) {
            error = usage;
            return false;
        }
        if (in >> extra) {
            if (extra != "quit" || (in >> extra)) {
                error = usage;
                return false;
            }
            cmd.quit_on_timeout = true;
        }
        cmd.kind = ControlCommand::Kind::WaitMem;
        return true;
    }
    if (verb == "speed") {
        if (!(in >> a) || (in >> extra) || !parse_when(a, cmd.speed, cmd.timeout_frames) || cmd.timeout_frames || !(cmd.speed > 0 && cmd.speed <= 16)) {
            error = "speed FACTOR (above 0, up to 16)";
            return false;
        }
        cmd.kind = ControlCommand::Kind::Speed;
        return true;
    }
    if (verb == "watch") {
        if (!(in >> a) || (in >> extra) || !parse_word_ref(a, cmd.ref)) {
            error = "watch ADDR|*ADDR+OFF";
            return false;
        }
        cmd.kind = ControlCommand::Kind::Watch;
        return true;
    }
    if (verb == "peek") {
        if (!(in >> a >> b) || (in >> extra) || !parse_word_ref(a, cmd.ref) || !number(b, cmd.count)) {
            error = "peek ADDR|*ADDR+OFF WORDS";
            return false;
        }
        cmd.kind = ControlCommand::Kind::Peek;
        return true;
    }
    if (verb == "poke" || verb == "dump") {
        const char* usage = verb == "poke" ? "poke ADDR VALUE" : "dump ADDR BYTES FILE";
        if (!(in >> a >> b) || !number(a, cmd.addr)) {
            error = usage;
            return false;
        }
        if (verb == "dump") {
            if (!(in >> c) || (in >> extra) || !number(b, cmd.count)) {
                error = usage;
                return false;
            }
            cmd.file = c;
            cmd.kind = ControlCommand::Kind::Dump;
            return true;
        }
        if ((in >> extra) || !number(b, cmd.value)) {
            error = usage;
            return false;
        }
        cmd.kind = ControlCommand::Kind::Poke;
        return true;
    }
    if (verb == "stats" || verb == "quit" || verb == "clear") {
        if (in >> a) {
            error = verb;
            return false;
        }
        cmd.kind = verb == "stats" ? ControlCommand::Kind::Stats : verb == "clear" ? ControlCommand::Kind::Clear : ControlCommand::Kind::Quit;
        return true;
    }
    if (verb == "press") {
        if (!(in >> a >> b) || (in >> extra)) {
            error = "press KEY DURATION";
            return false;
        }
        cmd.script_text = "press " + a + " " + start(b) + " " + b;
    } else if (verb == "stick" || verb == "touch") {
        if (!(in >> a >> b >> c) || (in >> extra)) {
            error = verb + " X Y DURATION";
            return false;
        }
        cmd.script_text = verb + " " + a + " " + b + " " + start(c) + " " + c;
    } else {
        error = "unknown command '" + verb + "' (press, stick, touch, shot, play, clear, speed, wait, waitmem, watch, peek, poke, dump, stats, quit)";
        return false;
    }
    // the same checks as a script line: key names, numbers
    InputScript probe;
    if (!probe.parse(cmd.script_text, error)) return false;
    cmd.kind = ControlCommand::Kind::Input;
    return true;
}

bool shift_script_frames(const std::string& text, uint64_t base_frames, std::string& shifted, std::string& error) {
    std::istringstream in(text);
    std::string line;
    shifted.clear();
    int no = 0;
    while (std::getline(in, line)) {
        no++;
        if (const size_t hash = line.find('#'); hash != std::string::npos) line.resize(hash);
        std::istringstream ls(line);
        std::vector<std::string> w;
        for (std::string t; ls >> t;) w.push_back(t);
        if (w.empty()) continue;
        const size_t at = w[0] == "press" ? 2 : (w[0] == "stick" || w[0] == "touch") ? 3 : 0;
        if (!at || w.size() <= at + 1) {
            error = "line " + std::to_string(no) + ": not a script line";
            return false;
        }
        auto move = [&](std::string& t) {
            double v;
            bool frames;
            if (!parse_when(t, v, frames) || !frames) return false;
            t = std::to_string(uint64_t(v) + base_frames) + "f";
            return true;
        };
        if (!move(w[at])) {
            error = "line " + std::to_string(no) + ": play takes times in frames (12f)";
            return false;
        }
        if (w.size() > at + 2 && w.size() >= at + 6 && !move(w[at + 5])) {
            error = "line " + std::to_string(no) + ": play takes times in frames (12f)";
            return false;
        }
        for (const std::string& t : w) shifted += t + " ";
        shifted += "\n";
    }
    return true;
}

bool parse_gpu_mode(const std::string& text, GpuMode& mode) {
    if (text == "auto") mode = GpuMode::Auto;
    else if (text == "software") mode = GpuMode::Software;
    else if (text == "gl") mode = GpuMode::Gl;
    else return false;
    return true;
}

GpuPlan plan_gpu(GpuMode mode, bool window, bool sdl) {
    GpuPlan p;
    if (mode == GpuMode::Software) return p;
    if (mode == GpuMode::Gl) {
        p.try_gl = true;
        return p;
    }
    if (!sdl) p.software_reason = "this build has no OpenGL backend (SDL3 was not found when it was configured)";
    else if (!window) p.software_reason = "no window (--window)";
    else p.try_gl = true;
    return p;
}

}  // namespace arm11host
