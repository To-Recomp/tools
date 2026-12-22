// SPDX-License-Identifier: GPL-3.0-or-later
// What the console's input hardware reports (3dbrew "HID Shared Memory"): keys, circle pad, touch screen, accelerometer, gyroscope. `Input` is
// one sample; `InputMixer` merges the samples of several sources (a script, a window, a gamepad) into the one the title sees. Project-agnostic.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>

namespace ctrhle {

// HID key bits (3dbrew "HID Shared Memory", PAD state): A 0, B 1, Select 2, Start 3, Right 4, Left 5, Up 6, Down 7, R 8, L 9, X 10, Y 11, ZL 14, ZR 15.
// 28-31 (circle pad right, left, up, down) are derived from the circle pad position by the HID module, not set by a source.
constexpr uint32_t kKeyMask = 0xCFFF;  // the keys a source can hold: the 12 buttons of every model and ZL/ZR (New 3DS)
constexpr uint32_t kKeyCpadRight = 1u << 28, kKeyCpadLeft = 1u << 29, kKeyCpadUp = 1u << 30, kKeyCpadDown = 1u << 31;

constexpr int kCirclePadMax = 156;        // full deflection, about 0x9C (3dbrew: the range is approximately -0x9C to 0x9C)
constexpr int kCirclePadThreshold = 41;   // the key bits 28-31 are set from |x| or |y| >= 41
constexpr uint32_t kTouchWidth = 320, kTouchHeight = 240;  // the bottom screen: touch coordinates are its pixels

// The HID key bit of a button name (A B X Y L R ZL ZR START SELECT UP DOWN LEFT RIGHT, any case); 0 for an unknown name.
uint32_t key_bit(const std::string& name);

struct Input {
    uint32_t buttons = 0;                    // keys held (kKeyMask bits)
    int16_t circle_x = 0, circle_y = 0;      // -156..156, x right, y up
    bool touching = false;
    uint16_t touch_x = 0, touch_y = 0;       // pixels of the bottom screen, 0..319 and 0..239
    int16_t accel[3] = {0, 0, 0};            // raw accelerometer output (x, y, z)
    int16_t gyro[3] = {0, 0, 0};             // raw gyroscope output (x, y, z)
    bool operator==(const Input& o) const;
    bool operator!=(const Input& o) const { return !(*this == o); }
};

// The key bits 28-31 for a circle pad position.
uint32_t circle_pad_keys(int x, int y);

// Several sources hold one `Input` each; the sink gets the merge whenever one changes: keys OR-ed, circle pad of the source that deflects it
// furthest, touch of the source with the highest id that touches, motion summed. Thread safe; the sink is called with the mixer's lock held.
class InputMixer {
public:
    using Sink = std::function<void(const Input&)>;
    explicit InputMixer(Sink sink) : sink_(std::move(sink)) {}
    void set(int source, const Input& in);
    static Input merge(const std::map<int, Input>& sources);

private:
    std::mutex mu_;
    std::map<int, Input> sources_;
    Input last_;
    Sink sink_;
};

}  // namespace ctrhle
