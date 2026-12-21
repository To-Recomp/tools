// SPDX-License-Identifier: GPL-3.0-or-later
// hid:USER (3dbrew "HID Services", "HID Shared Memory"): the shared memory block with the pad, touch and sensor state and the five events
// the service signals on every update. Only the pad header is maintained and every sample is neutral (no key, circle pad centred, no touch,
// no motion): there is no input source yet.
#include "internal.hpp"

namespace ctrhle {

namespace {
constexpr uint32_t kShmSize = 0x1000;
constexpr uint32_t kPadIndex = 0x10, kPadEntries = 0x28, kPadEntrySize = 0x10, kPadEntryCount = 8;
}  // namespace

void Hid::update() {
    if (!shm_) return;
    tick_ = hle_->env().ticks();
    index_ = (index_ + 1) % kPadEntryCount;
    wr64(shm_ + 0, tick_);
    wr64(shm_ + 8, tick_);
    wr32(shm_ + kPadIndex, index_);
    std::memset(shm_ + kPadEntries + index_ * kPadEntrySize, 0, kPadEntrySize);  // neutral: no keys, circle pad at 0,0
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
