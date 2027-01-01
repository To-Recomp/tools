// SPDX-License-Identifier: GPL-3.0-or-later
// The parts of a front end that need no window system: scripted input over time, the two-screen layout with the touch mapping, and the
// controller model that turns keys and sticks into one `ctrhle::Input`. A window (SDL) only translates its events into calls on these.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "ctrhle/input.hpp"

namespace arm11host {

// Input given on the command line or in a script file: keys, circle pad and touch held for a time span from a time on. Times are seconds since the
// start of the run, or (`frames` set) frames of the title: the number of GX display transfers it has issued so far, which does not depend on how fast
// the model runs, so a script in frames plays the same game on every machine.
// A time on the command line or in a script: seconds ("12.5") or frames with a trailing f ("300f"). False when it is neither (empty, junk, not finite).
bool parse_when(const std::string& word, double& value, bool& frames);

// The line `--log-speed` prints once per wall second, the same words as the PS2 runner's `--speed` line (tools/ps2_soak.py and tools/arm11_soak.py read both):
// `[speed] guest S s: F fps, X x real time, P pictures shown`. `vblanks` and `transfers` are the totals so far, `d_vblanks` and `d_transfers` those of the last
// `wall` seconds: guest seconds are vblanks / 60 (the console's clock, scaled by `--speed`), F the GX display transfers per guest second, X the guest seconds per
// wall second, P the display transfers per wall second (0 when the title drew nothing: the signal of a hang).
std::string speed_line(uint64_t vblanks, uint64_t d_vblanks, uint64_t d_transfers, double wall);

class InputScript {
public:
    void add_key(uint32_t bit, double at, double duration, bool frames = false) { events_.push_back({Kind::Key, at, duration, bit, 0, 0, frames}); }
    void add_stick(int x, int y, double at, double duration, bool frames = false) { events_.push_back({Kind::Stick, at, duration, 0, x, y, frames}); }
    void add_touch(int x, int y, double at, double duration, bool frames = false) { events_.push_back({Kind::Touch, at, duration, 0, x, y, frames}); }
    bool empty() const { return events_.empty(); }
    // Drops every event, started or not: the keys and the stick are released at once (control `clear`).
    void clear() { events_.clear(); }
    // Adds the lines of a script (the text of a `--script` file). One event per line, the same words as the command line options:
    //   press KEY AT DURATION            stick X Y AT DURATION            touch X Y AT DURATION
    // each optionally followed by `every PERIOD until END`: the event repeats at AT, AT + PERIOD, ... while the start is not after END.
    // A time is seconds ("12.5") or frames ("300f"); AT, DURATION, PERIOD and END of one line use the same unit. `#` starts a comment; blank lines
    // are ignored. On a malformed line nothing of the text is kept and `error` says which ("line N: ...").
    bool parse(const std::string& text, std::string& error);
    // The input held at time `t`: an event holds from `at` up to, not including, `at + duration`. Overlapping keys are OR-ed; of overlapping
    // sticks (or touches) the one that started last wins.
    ctrhle::Input at(double seconds, uint64_t frames = 0) const;
    // When the last event timed in seconds / in frames ends (0 when there is none).
    double end() const;
    uint64_t end_frames() const;

private:
    enum class Kind { Key, Stick, Touch };
    struct Event {
        Kind kind;
        double at, duration;
        uint32_t bit;
        int x, y;
        bool frames;
    };
    std::vector<Event> events_;
};

// Where the two screens are in a window of `w` x `h` pixels: the top screen (400x240) above the bottom one (320x240, centred below it), the whole
// scaled by the largest factor that fits and centred. Window coordinates are floats (as SDL delivers them).
struct ScreenLayout {
    struct Rect {
        float x = 0, y = 0, w = 0, h = 0;
        bool contains(float px, float py) const { return px >= x && py >= y && px < x + w && py < y + h; }
    };
    Rect top, bottom;
    float scale = 1;
    static ScreenLayout fit(float w, float h);
    // The bottom screen pixel under a window position, clamped to the screen when `clamp` (a drag that leaves the screen keeps touching its edge);
    // false (nothing touched) when outside and not clamped.
    bool touch_at(float px, float py, bool clamp, uint16_t& x, uint16_t& y) const;
};

// What a pad, a keyboard and a mouse hold; `input()` is the merged `ctrhle::Input`. Pad directions are console style: the D-pad and the circle
// pad act on the game's own selection, nothing here moves a pointer.
enum class Control { A, B, X, Y, L, R, ZL, ZR, Start, Select, Up, Down, Left, Right, PadUp, PadDown, PadLeft, PadRight, Count };
class ControllerState {
public:
    void set(Control c, bool down);
    // An analog stick, each axis -1..1, y up. A radial dead zone is applied and the rest is rescaled to the circle pad's range.
    void set_stick(float x, float y);
    void set_touch(bool touching, uint16_t x, uint16_t y);
    ctrhle::Input input() const;
    static constexpr float kDeadZone = 0.15f;

private:
    bool down_[int(Control::Count)] = {};
    float stick_x_ = 0, stick_y_ = 0;
    bool touching_ = false;
    uint16_t touch_x_ = 0, touch_y_ = 0;
};

// A guest word named in a control line: `ADDR` is the word at ADDR, `*ADDR+OFF` the word at (the word stored at ADDR) + OFF (a global holding a pointer
// to an object, then a field of it). Each further `*` follows one more pointer, with its own `+OFF`: `**ADDR+A+B` is the word at (the word at (the word
// at ADDR) + A) + B. Numbers are decimal or 0x hex, a trailing `+OFF` may be left out (0).
struct WordRef {
    static constexpr int kMaxDepth = 4;
    uint32_t addr = 0, depth = 0;
    uint32_t offset[kMaxDepth] = {};
};
bool parse_word_ref(const std::string& text, WordRef& ref);
// The address `ref` names: its pointers followed through `read(address, word)` (false when one of them is in an unmapped address).
bool resolve_word_ref(const WordRef& ref, const std::function<bool(uint32_t, uint32_t&)>& read, uint32_t& addr);
// `ref` as it is written in a control line.
std::string word_ref_name(const WordRef& ref);
// Reads the word `ref` names through `read(address, word)` (false when an address is unmapped).
bool read_word_ref(const WordRef& ref, const std::function<bool(uint32_t, uint32_t&)>& read, uint32_t& value);
// Waits until the word `ref` names equals `value`, calling `poll()` between reads (it sleeps a little); `elapsed()` is the time spent, in the unit of
// `timeout` (frames or seconds). True when the word matched, false when `timeout` passed first (an unreadable word counts as not matching).
bool wait_for_word(const WordRef& ref, uint32_t value, double timeout, const std::function<bool(uint32_t, uint32_t&)>& read, const std::function<double()>& elapsed,
                   const std::function<void()>& poll);

// One condition of a `gate`: the guest word `ref` against a number. `Lt`/`Gt` compare it as an unsigned integer, `FLt`/`FGt` as an IEEE float
// (a position of the field) against `fvalue`.
struct GateCond {
    enum class Op { Eq, Ne, Lt, Gt, FLt, FGt } op = Op::Eq;
    WordRef ref;
    uint32_t value = 0;
    float fvalue = 0;
};

// True when every condition holds (an unreadable word counts as not holding).
bool gate_open(const std::vector<GateCond>& conds, const std::function<bool(uint32_t, uint32_t&)>& read);
// A script on a clock that runs only while its gate is open: `step(frames, open)` is called with the frame count now; while `open` the script's own
// frame clock (from 0) advances by the frames since the last call, otherwise it stands still and nothing is held.
class GatedScript {
public:
    GatedScript(InputScript script, uint64_t now_frames) : script_(std::move(script)), last_(now_frames) {}
    ctrhle::Input step(uint64_t frames, bool open) {
        if (open) local_ += frames - last_;
        last_ = frames;
        return open ? script_.at(0, local_) : ctrhle::Input();
    }

private:
    InputScript script_;
    uint64_t local_ = 0, last_;
};

// The circle pad (x right, y up, -156..156) that walks from (`x`, `z`) toward (`tx`, `tz`): the direction there, turned by the matrix `m` (row major: pad
// right = m0 dx + m1 dz, pad up = m2 dx + m3 dz), at full deflection.
void steer_pad(float x, float z, float tx, float tz, const float m[4], int& pad_x, int& pad_y);

// The walker held by a bush or a wall: after 90 frames with less than 15 units of progress it walks 60 frames aside (the world direction toward the point turned
// 70 degrees, the other way each time), then on toward the point. `update` once per frame with the frame count and the position, `aim` gives the point to steer to.
struct Sidestep {
    float anchor_x = 0, anchor_z = 0, side = 1;
    uint64_t anchor_at = 0, side_until = 0;
    void update(uint64_t at, float x, float z);
    void aim(uint64_t at, float x, float z, float tx, float tz, float& out_x, float& out_z) const;
};

// One line of `--control FILE`, the live input of a run: a file the run reads as it grows (`echo "press A 0.3" >> FILE`), so a person or a script can
// drive the title and look at the result before choosing the next step. Lines: `press KEY DURATION`, `stick X Y DURATION`, `touch X Y DURATION` (held
// from now, plus a short lead so that the run sees the key go down; DURATION may be frames, `27f`) and `shot FILE` (a window screenshot of the next frame, with `--window`).
// `#` comments and blank lines are ignored.
struct ControlCommand {
    // Stats: log the GPU and service summaries now; Quit: end the run as the window's close button does; Play: a script file; Peek: log `count` guest words from
    // the word `ref`; Poke: write the word `value` at `addr`; Dump: write `count` guest bytes from `addr` to `file`;
    // Wait: hold the control file for `timeout` (frames when `timeout_frames`), inputs already started go on; WaitMem: hold it until the word `ref` equals
    // `value`, for at most `timeout` (a timeout is logged, and with `quit_on_timeout` ends the run with exit status 4);
    // Speed: the display and DSP clocks run `speed` times the console's from now on (`--speed` sets the start value; 1 to measure a frame rate);
    // Clear: drop every scripted input still to come or being held, gates included (a battle loop that ended with the battle);
    // Watch: from now on log every change of the word `ref` with the frame it happened at (a milestone log: the map index of a title);
    // Gate: a script (`file`, in frames) whose clock runs only while every condition of `gate` holds and stands still otherwise, its inputs released
    // (a walk that waits out a battle, a battle loop, the keys that close a menu); `clear` removes the gates with the other scripted input
    // Steer: hold the control file and push the circle pad toward the point (`tx`, `tz`) until the position (`ref`, `ref2`: two float words) is within
    // `radius` of it, for at most `timeout` (a timeout is logged, with `quit_on_timeout` it ends the run as in WaitMem); `pad` is the matrix that turns
    // a direction in the world (x, z) into the pad's (right, up) as the camera sees it: a title whose pad down walks toward +z has 1 0 0 -1; after the matrix `quit`, then `WORD==VALUE` conditions under which the line is passed at once when one fails (the waypoints of a place after the place has changed), then `while` and conditions that pause it (a fight, a menu)
    enum class Kind { None, Input, Shot, Stats, Quit, Play, Peek, Poke, Dump, Wait, WaitMem, Watch, Clear, Speed, Gate, Steer } kind = Kind::None;
    std::vector<GateCond> gate, hold;  // Steer: `gate` skips the line, `hold` pauses it (pad released, timeout stands still) while a condition fails
    WordRef ref2;
    float tx = 0, tz = 0, radius = 0, pad[4] = {1, 0, 0, 1};
    uint32_t addr = 0, value = 0, count = 0;
    double speed = 1;
    WordRef ref;
    double timeout = 0;
    bool timeout_frames = false, quit_on_timeout = false;
    std::string script_text;  // Input: the line as an `InputScript::parse` line with its start time
    std::string file;         // Shot: where to write the PNG; Play: the script to start now
};
// `now` is the seconds and `now_frames` the frames (GX display transfers) of the run so far. A duration in frames (`press A 27f`) starts the input at
// `now_frames` plus a few frames, so a hand-driven session is a script in frames that replays the same on any machine (the run prints each
// accepted line as a script line); a duration in seconds starts at `now` plus a short lead.
bool parse_control_line(const std::string& line, double now, uint64_t now_frames, ControlCommand& cmd, std::string& error);
// `play FILE` starts a script written in frames from the moment it is read: every frame time of `text` (AT and the end of `every .. until ..`) is moved
// to start `base_frames` frames later (lines in seconds are refused). Returns the shifted text; false and `error` when a line is not a script line.
bool shift_script_frames(const std::string& text, uint64_t base_frames, std::string& shifted, std::string& error);

// `--gpu auto|software|gl`: which GPU backend a run uses. `auto` (the default) takes the OpenGL backend when the run has a window (`--window`) and
// a context can be had, the software model otherwise.
enum class GpuMode { Auto, Software, Gl };
bool parse_gpu_mode(const std::string& text, GpuMode& mode);
struct GpuPlan {
    bool try_gl = false;          // create the OpenGL backend (for `Gl` an unavailable context is then an error, for `Auto` it is a fallback)
    std::string software_reason;  // `Auto` without OpenGL: why (logged once by the host); empty otherwise
};
// `window`: the run has `--window`; `sdl`: the build has SDL3 (the OpenGL backend and the window need it).
GpuPlan plan_gpu(GpuMode mode, bool window, bool sdl);

}  // namespace arm11host
