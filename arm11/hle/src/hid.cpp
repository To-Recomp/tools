// SPDX-License-Identifier: GPL-3.0-or-later
// hid:USER (3dbrew "HID Services", "HID Shared Memory"): the shared memory block with the pad, touch screen, accelerometer and gyroscope state and
// the five events the service signals on every update. One update per display frame writes the next entry of each ring (pad 8 entries, touch 8,
// accelerometer 8, gyroscope 32) from the last `Input` the front end handed over (Hle::set_input).
#include "internal.hpp"

namespace ctrhle {

namespace {
constexpr uint32_t kShmSize = 0x1000;
// Regions (3dbrew "HID Shared Memory"). Each starts with: u64 tick of the latest update, u64 tick of the one before, u32 index of the newest entry.
constexpr uint32_t kPad = 0x00, kTouch = 0xA8, kAccel = 0x108, kGyro = 0x158;
constexpr uint32_t kPadSlider = 0x18, kPadState = 0x1C, kPadRaw = 0x20, kPadEntries = 0x28, kPadEntrySize = 0x10, kPadEntryCount = 8;
constexpr uint32_t kTouchRaw = 0x18, kTouchEntries = 0x20, kTouchEntrySize = 8, kTouchEntryCount = 8;
constexpr uint32_t kMotionCurrent = 0x18, kMotionEntries = 0x20, kMotionEntrySize = 6, kAccelEntryCount = 8, kGyroEntryCount = 32;
constexpr float kGyroRawToDps = 14.375f;  // hid:USER 0x15 GetGyroscopeLowRawToDpsCoefficient: the sensor's LSB per degree per second
}  // namespace

void Hid::advance(uint32_t region, uint32_t count, uint32_t& index, uint64_t tick) {
    uint8_t* r = shm_ + region;
    std::memcpy(r + 8, r, 8);
    wr64(r, tick);
    index = (index + 1) % count;
    wr32(r + 0x10, index);
}

void Hid::update() {
    if (!shm_) return;
    const uint64_t tick = hle_->env().ticks();
    const Input& in = input_;

    // pad: keys held, newly pressed, newly released, circle pad (low s16 x, high s16 y); bits 28-31 come from the circle pad position
    const uint32_t held = (in.buttons & kKeyMask) | circle_pad_keys(in.circle_x, in.circle_y);
    const uint32_t circle = uint32_t(uint16_t(in.circle_x)) | uint32_t(uint16_t(in.circle_y)) << 16;
    advance(kPad, kPadEntryCount, pad_index_, tick);
    uint8_t* e = shm_ + kPad + kPadEntries + pad_index_ * kPadEntrySize;
    wr32(e + 0, held);
    wr32(e + 4, held & ~previous_);
    wr32(e + 8, previous_ & ~held);
    wr32(e + 12, circle);
    previous_ = held;
    wr32(shm_ + kPad + kPadState, held & 0xFFFF);  // the PAD register itself has no circle pad bits
    wr32(shm_ + kPad + kPadRaw, circle);
    (void)kPadSlider;  // the 3D slider (f32 at +0x18) stays 0.0: the model draws one image

    // touch screen: pixel entries (x, y, valid flag), all zero when not touched; the raw entry is the 12-bit coordinate before conversion
    advance(kTouch, kTouchEntryCount, touch_index_, tick);
    uint8_t* t = shm_ + kTouch + kTouchEntries + touch_index_ * kTouchEntrySize;
    uint8_t* raw = shm_ + kTouch + kTouchRaw;
    std::memset(t, 0, kTouchEntrySize);
    std::memset(raw, 0, 8);
    if (in.touching) {
        const uint16_t x = std::min<uint16_t>(in.touch_x, kTouchWidth - 1), y = std::min<uint16_t>(in.touch_y, kTouchHeight - 1);
        wr16(t, x), wr16(t + 2, y), t[4] = 1;
        wr16(raw, uint16_t(x * 4095u / (kTouchWidth - 1))), wr16(raw + 2, uint16_t(y * 4095u / (kTouchHeight - 1))), raw[4] = 1;
    }
    hle_->env().signal_event(events_[0]);
    hle_->env().signal_event(events_[1]);

    if (accel_enabled_) {
        advance(kAccel, kAccelEntryCount, accel_index_, tick);
        for (int k = 0; k < 3; k++) wr16(shm_ + kAccel + kMotionCurrent + 2 * k, uint16_t(in.accel[k]));
        std::memcpy(shm_ + kAccel + kMotionEntries + accel_index_ * kMotionEntrySize, shm_ + kAccel + kMotionCurrent, 6);
        hle_->env().signal_event(events_[2]);
    }
    if (gyro_enabled_) {
        advance(kGyro, kGyroEntryCount, gyro_index_, tick);
        for (int k = 0; k < 3; k++) wr16(shm_ + kGyro + kMotionCurrent + 2 * k, uint16_t(in.gyro[k]));
        // the array entries hold x, z, y (3dbrew: "Z/yaw" at +2 and "Y/pitch" at +4), the current entry x, y, z
        uint8_t* g = shm_ + kGyro + kMotionEntries + gyro_index_ * kMotionEntrySize;
        wr16(g, uint16_t(in.gyro[0])), wr16(g + 2, uint16_t(in.gyro[2])), wr16(g + 4, uint16_t(in.gyro[1]));
        hle_->env().signal_event(events_[3]);
    }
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
    cmd(0x0011, "EnableAccelerometer", [this](Call& c) {
        accel_enabled_ = true;
        c.done();
    });
    cmd(0x0012, "DisableAccelerometer", [this](Call& c) {
        accel_enabled_ = false;
        c.done();
    });
    cmd(0x0013, "EnableGyroscopeLow", [this](Call& c) {
        gyro_enabled_ = true;
        c.done();
    });
    cmd(0x0014, "DisableGyroscopeLow", [this](Call& c) {
        gyro_enabled_ = false;
        c.done();
    });
    cmd(0x0015, "GetGyroscopeLowRawToDpsCoefficient", [](Call& c) {  // reply: result, f32
        c.reply(2, 0);
        std::memcpy(&c.out.w[2], &kGyroRawToDps, 4);
    });
    cmd(0x0016, "GetGyroscopeLowCalibrateParam", [](Call& c) {  // reply: result, 20 bytes: per axis the zero point, the positive and the negative full scale (s16)
        c.reply(6, 0);
        const int16_t axis[3] = {0, 6700, -6700};  // [INFERENCE] neutral calibration (the values the Citra family reports); not read from a console
        uint8_t* p = reinterpret_cast<uint8_t*>(&c.out.w[2]);
        std::memset(p, 0, 20);
        for (int a = 0; a < 3; a++) std::memcpy(p + a * 6, axis, 6);
    });
    cmd(0x0017, "GetSoundVolume", [](Call& c) {  // 0 to 63
        c.reply(2, 0);
        c.out.w[2] = 0x3F;
    });
}

}  // namespace ctrhle
