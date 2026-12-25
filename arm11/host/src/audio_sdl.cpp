// SPDX-License-Identifier: GPL-3.0-or-later
#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>

#include "arm11host/audio.hpp"

namespace arm11host {

struct SdlAudio::Impl {
    SDL_AudioStream* stream = nullptr;
};

std::unique_ptr<SdlAudio> SdlAudio::create(std::string& err, uint32_t max_queued_ms) {
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        err = std::string("SDL audio: ") + SDL_GetError();
        return nullptr;
    }
    std::unique_ptr<SdlAudio> a(new SdlAudio);
    a->impl_.reset(new Impl);
    a->max_queued_ms_ = max_queued_ms;
    SDL_AudioSpec spec;
    SDL_zero(spec);
    spec.format = SDL_AUDIO_S16;
    spec.channels = 2;
    spec.freq = int(kAudioRate);
    a->impl_->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!a->impl_->stream) {
        err = std::string("SDL audio: ") + SDL_GetError();
        return nullptr;
    }
    SDL_ResumeAudioStreamDevice(a->impl_->stream);
    return a;
}

SdlAudio::~SdlAudio() {
    if (impl_ && impl_->stream) SDL_DestroyAudioStream(impl_->stream);
}

std::string SdlAudio::describe() const {
    const SDL_AudioDeviceID dev = SDL_GetAudioStreamDevice(impl_->stream);
    const char* name = SDL_GetAudioDeviceName(dev);
    const char* drv = SDL_GetCurrentAudioDriver();
    return std::string(drv ? drv : "?") + ", " + (name ? name : "?") + ", " + std::to_string(kAudioRate) + " Hz";
}

uint32_t SdlAudio::queued_bytes() const { return uint32_t(std::max(0, SDL_GetAudioStreamQueued(impl_->stream))); }

uint64_t SdlAudio::consumed_frames() const {
    const uint64_t accepted = pushed_ - dropped_;
    return accepted - std::min<uint64_t>(queued_bytes() / 4, accepted);
}

std::string SdlAudio::stats() const {
    const double wall = pushed_ ? std::chrono::duration<double>(std::chrono::steady_clock::now() - first_push_).count() : 0.0;
    const uint64_t queued = queued_bytes() / 4;
    const uint64_t consumed = consumed_frames();
    char buf[200];
    std::snprintf(buf, sizeof buf, "audio: pushed %.1f s, dropped %.1f s, queued %.0f ms, consumed by the device %.1f s in %.1f s of run time",
                  double(pushed_) / kAudioRate, double(dropped_) / kAudioRate, 1000.0 * double(queued) / kAudioRate, double(consumed) / kAudioRate, wall);
    return buf;
}

void SdlAudio::push(const int16_t* stereo, uint32_t frames) {
    if (!pushed_) first_push_ = std::chrono::steady_clock::now();
    pushed_ += frames;
    const uint32_t limit = kAudioRate * 4 / 1000 * max_queued_ms_;
    if (queued_bytes() > limit) {
        dropped_ += frames;
        return;
    }
    SDL_PutAudioStreamData(impl_->stream, stereo, int(frames * 4));
}

}  // namespace arm11host
