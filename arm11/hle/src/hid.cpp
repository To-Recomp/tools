// SPDX-License-Identifier: GPL-3.0-or-later
// hid:USER (3dbrew "HID Services", "HID Shared Memory"): the shared memory block with the pad, touch and sensor state and the five events
// the service signals on every update. The pad header and the key words are maintained (Hle::set_buttons is the input source); the circle pad is
// always centred, there is no touch and no motion.
#include "internal.hpp"

namespace ctrhle {

namespace {
constexpr uint32_t kShmSize = 0x1000;
constexpr uint32_t kPadIndex = 0x10, kPadEntries = 0x28, kPadEntrySize = 0x10, kPadEntryCount = 8;
}  // namespace

uint32_t key_bit(const std::string& name) {
    static const struct { const char* name; uint32_t bit; } kKeys[] = {
        {"A", 0}, {"B", 1}, {"SELECT", 2}, {"START", 3}, {"RIGHT", 4}, {"LEFT", 5}, {"UP", 6}, {"DOWN", 7},
        {"R", 8}, {"L", 9}, {"X", 10}, {"Y", 11}, {"ZL", 14}, {"ZR", 15},
    };
    std::string up;
    for (char ch : name) up += char(ch >= 'a' && ch <= 'z' ? ch - 32 : ch);
    for (const auto& k : kKeys)
        if (up == k.name) return 1u << k.bit;
    return 0;
}

void Hid::update() {
    if (!shm_) return;
    tick_ = hle_->env().ticks();
    index_ = (index_ + 1) % kPadEntryCount;
    wr64(shm_ + 0, tick_);
    wr64(shm_ + 8, tick_);
    wr32(shm_ + kPadIndex, index_);
    // entry (3dbrew "HID Shared Memory"): keys held, keys newly pressed, keys newly released, circle pad x and y (centred)
    uint8_t* entry = shm_ + kPadEntries + index_ * kPadEntrySize;
    std::memset(entry, 0, kPadEntrySize);
    wr32(entry + 0, buttons_);
    wr32(entry + 4, buttons_ & ~previous_);
    wr32(entry + 8, previous_ & ~buttons_);
    previous_ = buttons_;
    hle_->env().signal_event(events_[0]);
}

Hid::Hid(Hle& h) {
    hle_ = &h;
    cmd(0x000A, "GetIPCHandles", [this](Call& c) {  // reply: result, translate descriptor, shared memory, pad 0, pad 1, accelerometer, gyroscope, debug pad
        if (!shm_handle_) {
            shm_handle_ = c.env.create_shared_memory(kShmSize, "hid shared memory");
            shm_ = c.env.shared_memory(shm_handle_, nullptr);
            const char* names[5] = {"hid pad 0", "hid pad 1", "hid accelerometer", "hid gyroscope", "hid debug pad"};
            for (int i = 0; i < 5; i++) events_[i] = c.env.create_event(false, names[i]);
        }
        c.reply(1, 7);
        c.out.w[2] = desc_copy_handles(6);
        c.out.w[3] = shm_handle_;
        for (int i = 0; i < 5; i++) c.out.w[4 + i] = events_[i];
    });
    cmd(0x0011, "EnableAccelerometer", [](Call& c) { c.done(); });
    cmd(0x0012, "DisableAccelerometer", [](Call& c) { c.done(); });
    cmd(0x0013, "EnableGyroscopeLow", [](Call& c) { c.done(); });
    cmd(0x0014, "DisableGyroscopeLow", [](Call& c) { c.done(); });
    cmd(0x0017, "GetSoundVolume", [](Call& c) {  // 0 to 63
        c.reply(2, 0);
        c.out.w[2] = 0x3F;
    });
}

}  // namespace ctrhle
