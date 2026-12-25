// SPDX-License-Identifier: GPL-3.0-or-later
// The audio outputs: the WAV writer (header, data, a file that is cut short stays valid) and, with SDL3, the audio stream on the dummy driver.
#include <chrono>
#include <thread>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#ifdef ARM11_HAVE_SDL
#include <SDL3/SDL.h>
#endif

#include "arm11host/audio.hpp"
#include "check.hpp"

using namespace arm11host;

namespace {

std::vector<uint8_t> slurp(const std::string& path) {
    std::vector<uint8_t> v;
    if (std::FILE* f = std::fopen(path.c_str(), "rb")) {
        uint8_t b[4096];
        for (size_t n; (n = std::fread(b, 1, sizeof b, f)) > 0;) v.insert(v.end(), b, b + n);
        std::fclose(f);
    }
    return v;
}
uint32_t le32(const std::vector<uint8_t>& v, size_t o) { return v[o] | v[o + 1] << 8 | v[o + 2] << 16 | uint32_t(v[o + 3]) << 24; }

void test_wav(const std::string& path) {
    std::string err;
    {
        auto w = WavWriter::create(path, err);
        CHECK(w != nullptr);
        std::vector<int16_t> a(320);
        for (int i = 0; i < 160; i++) a[2 * i] = int16_t(i), a[2 * i + 1] = int16_t(-i);
        w->push(a.data(), 160);
        // before the file is finished the header already holds the size written at the last patch: push a second of audio to force one
        std::vector<int16_t> sec(size_t(kAudioRate) * 2, 7);
        w->push(sec.data(), kAudioRate);
        const auto cut = slurp(path);  // as a run that is killed here would leave it
        CHECK(cut.size() >= 44);
        CHECK_EQ(le32(cut, 40), (160u + kAudioRate) * 4);
        w->push(a.data(), 160);
        CHECK_EQ(w->frames(), uint64_t(160 + kAudioRate + 160));
    }  // destructor finishes
    const auto v = slurp(path);
    CHECK_EQ(v.size(), size_t(44 + (160 + kAudioRate + 160) * 4));
    CHECK(std::memcmp(v.data(), "RIFF", 4) == 0 && std::memcmp(&v[8], "WAVEfmt ", 8) == 0 && std::memcmp(&v[36], "data", 4) == 0);
    CHECK_EQ(le32(v, 4), uint32_t(v.size() - 8));
    CHECK_EQ(le32(v, 16), 16u);
    CHECK(v[20] == 1 && v[22] == 2);              // PCM, two channels
    CHECK_EQ(le32(v, 24), kAudioRate);
    CHECK_EQ(le32(v, 28), kAudioRate * 4);
    CHECK(v[32] == 4 && v[34] == 16);             // block align, bits
    CHECK_EQ(le32(v, 40), uint32_t((160 + kAudioRate + 160) * 4));
    // frame 5: left 5, right -5 (little endian)
    CHECK(v[44 + 20] == 5 && v[44 + 21] == 0 && v[44 + 22] == 0xFB && v[44 + 23] == 0xFF);
    std::remove(path.c_str());
    CHECK(WavWriter::create("/nonexistent-dir/x.wav", err) == nullptr && !err.empty());
}

#ifdef ARM11_HAVE_SDL
void test_sdl() {
    std::string err;
    auto a = SdlAudio::create(err, 100);
    if (!a) {
        std::fprintf(stderr, "sdl audio: %s\n", err.c_str());
        CHECK(false);
        return;
    }
    std::vector<int16_t> frame(320, 1000);
    // 100 ms of 32728 Hz stereo s16 is 13091 bytes: 160 frames are 640 bytes. The dummy driver may or may not consume; what stays queued never exceeds the limit
    for (int i = 0; i < 100; i++) a->push(frame.data(), 160);
    CHECK(a->queued_bytes() <= 13091 + 640);
    CHECK(a->queued_bytes() > 0);
    CHECK(a->dropped_frames() > 0 || a->queued_bytes() >= 100 * 640 - 640 * 2);
    CHECK_EQ(a->pushed_frames(), 100u * 160);

    // a device that takes the sound at rate: 0.6 s pushed in real time is mostly consumed 0.7 s after the start (the dummy driver paces itself like a device)
    auto b = SdlAudio::create(err, 1000);
    CHECK(b != nullptr);
    if (!b) return;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 120; i++) {
        b->push(frame.data(), 160);
        std::this_thread::sleep_until(t0 + std::chrono::microseconds(int64_t(i + 1) * 160 * 1000000 / kAudioRate));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const double consumed_s = double(b->consumed_frames()) / kAudioRate;
    CHECK(consumed_s > 0.3 && consumed_s <= 0.6 + 1e-9);
    CHECK(b->stats().find("consumed by the device") != std::string::npos);
}
#endif

}  // namespace

int main(int, char** argv) {
    test_wav(std::string(argv[0]) + ".test.wav");
#ifdef ARM11_HAVE_SDL
    test_sdl();
#endif
    return check_result();
}
