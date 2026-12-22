// SPDX-License-Identifier: GPL-3.0-or-later
#include "arm11host/audio.hpp"

#include <cstring>
#include <vector>

namespace arm11host {

namespace {
void put32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v), p[1] = uint8_t(v >> 8), p[2] = uint8_t(v >> 16), p[3] = uint8_t(v >> 24);
}
}  // namespace

std::unique_ptr<WavWriter> WavWriter::create(const std::string& path, std::string& err) {
    std::unique_ptr<WavWriter> w(new WavWriter);
    w->f_ = std::fopen(path.c_str(), "wb");
    if (!w->f_) {
        err = "cannot write " + path;
        return nullptr;
    }
    uint8_t h[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 2, 0};
    put32(h + 24, kAudioRate);
    put32(h + 28, kAudioRate * 4);  // bytes per second
    h[32] = 4, h[33] = 0, h[34] = 16, h[35] = 0;
    std::memcpy(h + 36, "data", 4);
    std::fwrite(h, 1, sizeof h, w->f_);
    return w;
}

void WavWriter::patch() {
    if (!f_) return;
    uint8_t b[4];
    const uint32_t data = uint32_t(frames_ * 4);
    std::fseek(f_, 4, SEEK_SET);
    put32(b, 36 + data);
    std::fwrite(b, 1, 4, f_);
    std::fseek(f_, 40, SEEK_SET);
    put32(b, data);
    std::fwrite(b, 1, 4, f_);
    std::fseek(f_, 0, SEEK_END);
    std::fflush(f_);
    patched_ = frames_;
}

void WavWriter::push(const int16_t* stereo, uint32_t frames) {
    if (!f_) return;
    std::vector<uint8_t> bytes(size_t(frames) * 4);
    for (size_t i = 0; i < size_t(frames) * 2; i++) bytes[2 * i] = uint8_t(stereo[i]), bytes[2 * i + 1] = uint8_t(uint16_t(stereo[i]) >> 8);
    std::fwrite(bytes.data(), 1, bytes.size(), f_);
    frames_ += frames;
    if (frames_ - patched_ >= kAudioRate) patch();
}

void WavWriter::finish() {
    if (!f_) return;
    patch();
    std::fclose(f_);
    f_ = nullptr;
}

WavWriter::~WavWriter() { finish(); }

}  // namespace arm11host
