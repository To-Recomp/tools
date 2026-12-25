// SPDX-License-Identifier: GPL-3.0-or-later
// Where the DSP model's final mix goes: a WAV file (always available, for measuring) and an SDL3 audio stream (when built with SDL3).
// Both take what `ctrhle::Hle::set_audio_sink` delivers: 160 interleaved stereo s16 pairs per audio frame at 32 728 Hz.
#pragma once
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>

namespace arm11host {

constexpr uint32_t kAudioRate = 32728;  // the DSP's 32 728.5 Hz, whole

// A 16-bit stereo PCM WAV file written as the frames arrive; the header sizes are kept current (at least once per second of audio) so a file of a
// run that is killed is still valid.
class WavWriter {
public:
    static std::unique_ptr<WavWriter> create(const std::string& path, std::string& err);
    ~WavWriter();
    void push(const int16_t* stereo, uint32_t frames);
    uint64_t frames() const { return frames_; }
    void finish();  // patches the header and closes the file (also done by the destructor)

private:
    WavWriter() = default;
    void patch();
    std::FILE* f_ = nullptr;
    uint64_t frames_ = 0, patched_ = 0;
};

#ifdef ARM11_HAVE_SDL
// Plays the frames through the default audio device. At most `max_queued_ms` of audio wait in the stream: when the player falls behind, the oldest
// is not kept (a stall of the emulation is not turned into a delay of everything after it).
class SdlAudio {
public:
    static std::unique_ptr<SdlAudio> create(std::string& err, uint32_t max_queued_ms = 250);
    ~SdlAudio();
    void push(const int16_t* stereo, uint32_t frames);
    uint32_t queued_bytes() const;
    uint64_t dropped_frames() const { return dropped_; }
    // What the device took: frames pushed, dropped (the stream was full), still queued, and so consumed by the device in the wall time since the first
    // push ("audio: pushed .. consumed .. of .. s"). A device that takes sound at rate consumes about as many seconds as have passed.
    std::string stats() const;
    uint64_t pushed_frames() const { return pushed_; }
    uint64_t consumed_frames() const;
    // "<SDL audio driver>, <device name>, <rate> Hz": what the sound goes to (printed at start, so a log says whether a device was really opened)
    std::string describe() const;

private:
    SdlAudio() = default;
    struct Impl;
    std::unique_ptr<Impl> impl_;
    uint32_t max_queued_ms_ = 250;
    uint64_t dropped_ = 0, pushed_ = 0;
    std::chrono::steady_clock::time_point first_push_{};
};
#endif

}  // namespace arm11host
