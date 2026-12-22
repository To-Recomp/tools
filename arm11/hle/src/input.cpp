// SPDX-License-Identifier: GPL-3.0-or-later
#include "ctrhle/input.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace ctrhle {

uint32_t key_bit(const std::string& name) {
    static const struct {
        const char* name;
        uint32_t bit;
    } kKeys[] = {
        {"A", 0}, {"B", 1}, {"SELECT", 2}, {"START", 3}, {"RIGHT", 4}, {"LEFT", 5}, {"UP", 6}, {"DOWN", 7},
        {"R", 8}, {"L", 9}, {"X", 10}, {"Y", 11}, {"ZL", 14}, {"ZR", 15},
    };
    std::string up;
    for (char ch : name) up += char(ch >= 'a' && ch <= 'z' ? ch - 32 : ch);
    for (const auto& k : kKeys)
        if (up == k.name) return 1u << k.bit;
    return 0;
}

bool Input::operator==(const Input& o) const {
    return buttons == o.buttons && circle_x == o.circle_x && circle_y == o.circle_y && touching == o.touching && touch_x == o.touch_x && touch_y == o.touch_y &&
           std::memcmp(accel, o.accel, sizeof accel) == 0 && std::memcmp(gyro, o.gyro, sizeof gyro) == 0;
}

uint32_t circle_pad_keys(int x, int y) {
    uint32_t k = 0;
    if (x >= kCirclePadThreshold) k |= kKeyCpadRight;
    if (x <= -kCirclePadThreshold) k |= kKeyCpadLeft;
    if (y >= kCirclePadThreshold) k |= kKeyCpadUp;
    if (y <= -kCirclePadThreshold) k |= kKeyCpadDown;
    return k;
}

Input InputMixer::merge(const std::map<int, Input>& sources) {
    Input m;
    int best = -1;
    int touch_from = -1;
    for (const auto& [id, in] : sources) {
        m.buttons |= in.buttons & kKeyMask;
        const int mag = std::abs(int(in.circle_x)) + std::abs(int(in.circle_y));
        if (mag > best) best = mag, m.circle_x = in.circle_x, m.circle_y = in.circle_y;
        if (in.touching && id > touch_from) touch_from = id, m.touching = true, m.touch_x = in.touch_x, m.touch_y = in.touch_y;
        for (int k = 0; k < 3; k++) {
            m.accel[k] = int16_t(std::clamp(int(m.accel[k]) + in.accel[k], -32768, 32767));
            m.gyro[k] = int16_t(std::clamp(int(m.gyro[k]) + in.gyro[k], -32768, 32767));
        }
    }
    return m;
}

void InputMixer::set(int source, const Input& in) {
    std::lock_guard<std::mutex> g(mu_);
    sources_[source] = in;
    const Input m = merge(sources_);
    if (m == last_) return;
    last_ = m;
    sink_(m);
}

}  // namespace ctrhle
