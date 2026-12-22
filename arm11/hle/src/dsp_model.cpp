// SPDX-License-Identifier: GPL-3.0-or-later
// DSP model: see ctrhle/dsp_model.hpp. Layout and behaviour follow the public documentation (3dbrew, the Citra family's DSP HLE notes).
#include "ctrhle/dsp_model.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace ctrhle {

namespace dsp {
const std::array<uint32_t, kStructCount> kStructOffsets = {
    off::FrameCounter,          off::SourceConfiguration,    off::SourceStatus,         off::AdpcmCoefficients,   off::DspConfiguration,
    off::DspStatus,             off::FinalMix,               off::IntermediateMix,      off::Compressor,          off::DspDebug,
    off::SurroundSpecialFilter, off::SurroundSpeakerFir,     off::SurroundHeadphoneFir, off::SurroundSpeakerIir,  off::SurroundHeadphoneIir};
}

namespace {

using namespace dsp;

uint16_t rd16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t rd32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24; }
// 32-bit values the DSP side owns are stored with the 16-bit halves swapped ("middle endian").
uint32_t rd32_dsp(const uint8_t* p) { const uint32_t v = rd32(p); return v << 16 | v >> 16; }
void wr16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v), p[1] = uint8_t(v >> 8); }
void wr32_dsp(uint8_t* p, uint32_t v) {
    v = v << 16 | v >> 16;
    p[0] = uint8_t(v), p[1] = uint8_t(v >> 8), p[2] = uint8_t(v >> 16), p[3] = uint8_t(v >> 24);
}
float rdf(const uint8_t* p) {
    const uint32_t v = rd32(p);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}

// fields of a SourceConfiguration entry
constexpr uint32_t C_Dirty = 0x00, C_Rate = 0x34, C_BuffersDirty = 0x4A, C_Buffers = 0x4C, C_Enable = 0xA0, C_SyncCount = 0xA2, C_PlayPosition = 0xA4,
                   C_EmbAddr = 0xAC, C_EmbLen = 0xB0, C_Flags2 = 0xBC, C_EmbId = 0xBE;
constexpr uint32_t kBufSize = 20;  // address, length, ps, yn[2], adpcm_dirty, looping, id, pad
// dirty bits (3dbrew / Citra)
constexpr uint32_t D_PartialReset = 1u << 4, D_Enable = 1u << 16, D_Rate = 1u << 18, D_BufferQueue = 1u << 19, D_PlayPosition = 1u << 21, D_SyncCount = 1u << 28,
                   D_Reset = 1u << 29, D_Embedded = 1u << 30;

// The DSP plays buffers in order of their id (serial number arithmetic: ids wrap), not in order of arrival: an application hands an embedded
// buffer and slots of the queue over in separate frames and numbers them as it pleases. A buffer already being played keeps the front.
void enqueue(Source& s, const Source::Buf& b) {
    size_t at = s.front_started ? 1 : 0;
    while (at < s.queue.size() && !(int16_t(uint16_t(b.id - s.queue[at].id)) < 0)) at++;
    s.queue.insert(s.queue.begin() + at, b);
    s.queued++, s.queued_samples += b.length;
}

}  // namespace

void DspModel::reset() {
    for (auto& p : pipe_) p.clear();
    for (auto& s : sources_) s = Source{};
    pending_ = Pending::None;
    reply_frames_ = 0;
}

void DspModel::write_struct_addresses() {
    auto& p = pipe_[uint32_t(PipeId::Audio)];
    auto put = [&p](uint16_t v) { p.push_back(uint8_t(v)), p.push_back(uint8_t(v >> 8)); };
    put(kStructCount);
    for (uint32_t o : kStructOffsets) put(uint16_t(0x8000 + o / 2));
    if (on_interrupt) on_interrupt(InterruptType::Pipe, PipeId::Audio);
}

void DspModel::finish_pending() {
    if (pending_ == Pending::None) return;
    state_ = pending_ == Pending::Shutdown ? State::Off : State::Sleeping;
    if (state_ == State::Off) {
        for (auto& s : sources_) s = Source{};
    }
    pending_ = Pending::None;
}

void DspModel::pipe_write(PipeId pipe, const uint8_t* data, uint32_t n) {
    if (pipe == PipeId::Binary) return binary_request(data, n);
    if (pipe != PipeId::Audio || n != 4) return;  // the debug and DMA pipes have no behaviour here
    finish_pending();
    reply_frames_ = 0;
    switch (data[0]) {
        case 0:  // initialize: the firmware starts from a clean state and publishes where its structures are
            reset();
            write_struct_addresses();
            state_ = State::On;
            break;
        case 1: pending_ = Pending::Shutdown; break;
        case 2:  // wake up: the sources are kept as they were (the firmware restores them from the saved copy the title puts back)
            for (auto& p : pipe_) p.clear();
            write_struct_addresses();
            state_ = State::On;
            break;
        case 3: pending_ = Pending::Sleep; break;
        default: state_ = State::Off; break;  // an unknown state change stops the DSP
    }
}

// The binary pipe carries 32-byte codec messages: codec u16 (1 decode AAC, 2 encode AAC), command u16 (0 init, 1 decode/encode, 2 shutdown, 3 load
// state, 4 save state), result u32 (0 success, 1 error), 24 bytes of parameters. The DSP answers with a message of the same layout on the same pipe
// and raises the pipe interrupt. Init, shutdown and the state commands are answered with the request echoed and result 0 (what the firmware does
// for a valid request). Decoding or encoding AAC is not implemented: those requests are answered with result 1 (error) and counted.
void DspModel::binary_request(const uint8_t* data, uint32_t n) {
    if (n != 32) return;
    std::vector<uint8_t> r(data, data + n);
    const uint16_t codec = rd16(data), cmd = rd16(data + 2);
    uint32_t result = 0;
    if (codec != 1 && codec != 2) result = 1;
    else if (cmd == 1) result = 1, codec_requests_++;
    else if (cmd > 4) result = 1;
    r[4] = uint8_t(result), r[5] = r[6] = r[7] = 0;
    auto& p = pipe_[uint32_t(PipeId::Binary)];
    p.insert(p.end(), r.begin(), r.end());
    if (on_interrupt) on_interrupt(InterruptType::Pipe, PipeId::Binary);
}

std::vector<uint8_t> DspModel::pipe_read(uint32_t pipe, uint32_t n) {
    if (pipe >= 4) return {};
    auto& d = pipe_[pipe];
    n = std::min<uint32_t>(n, uint32_t(d.size()));
    std::vector<uint8_t> r(d.begin(), d.begin() + n);
    d.erase(d.begin(), d.begin() + n);
    return r;
}

uint16_t DspModel::recv_data() const {
    if (pending_ != Pending::None || reply_frames_ > 0) return 1;
    return state_ == State::On ? 0 : 1;
}

uint32_t DspModel::read_region() const {
    // The region with the higher frame counter is the one the application finished; a counter that wrapped (0xFFFF) is the lower one.
    uint8_t b[2];
    uint16_t c[2] = {0, 0};
    for (int i = 0; i < 2; i++)
        if (mem_.read(kRegionOffset[i] + off::FrameCounter, b, 2)) c[i] = rd16(b);
    if (c[0] == 0xFFFF && c[1] != 0xFFFE) return 1;
    if (c[1] == 0xFFFF && c[0] != 0xFFFE) return 0;
    return c[0] > c[1] ? 0 : 1;
}

void DspModel::process_sources(uint32_t rd, uint32_t wr) {
    std::vector<uint8_t> cfg(kNumSources * off::ConfigSize);
    if (!mem_.read(kRegionOffset[rd] + off::SourceConfiguration, cfg.data(), uint32_t(cfg.size()))) return;
    uint8_t status[kNumSources * off::StatusSize] = {};
    for (uint32_t i = 0; i < kNumSources; i++) {
        uint8_t* c = &cfg[i * off::ConfigSize];
        Source& s = sources_[i];
        const uint32_t dirty = rd32(c + C_Dirty);
        const uint16_t qmask = rd16(c + C_BuffersDirty);
        if (dirty & D_Reset) s = Source{};
        // partial reset: the queue is dropped, the buffer being played carries on
        if (dirty & D_PartialReset) {
            if (!s.queue.empty()) s.queue.erase(s.queue.begin() + (s.front_started ? 1 : 0), s.queue.end());
        }
        if (dirty & D_Enable) s.enabled = c[C_Enable] != 0;
        if (dirty & D_SyncCount) s.sync_count = rd16(c + C_SyncCount);
        if (dirty & D_Rate) {
            const float r = rdf(c + C_Rate);
            s.rate = r > 0.0f ? r : 1.0f;
        }
        // The play position belongs to the embedded buffer it comes with (where that buffer starts). Alone it moves the buffer being played.
        const uint32_t play_position = rd32_dsp(c + C_PlayPosition);
        if (dirty & D_Embedded) {
            const uint16_t flags2 = rd16(c + C_Flags2);
            Source::Buf b{rd32_dsp(c + C_EmbAddr), rd32_dsp(c + C_EmbLen), rd16(c + C_EmbId), bool(flags2 & 2), false, 0};
            if (dirty & D_PlayPosition) b.start = std::min(play_position, b.length);
            enqueue(s, b);
        } else if ((dirty & D_PlayPosition) && !s.queue.empty()) {
            s.position = std::min(play_position, s.queue.front().length);
        }
        if (dirty & D_BufferQueue) {
            for (uint32_t b = 0; b < 4; b++) {
                if (!(qmask >> b & 1)) continue;
                const uint8_t* q = c + C_Buffers + b * kBufSize;
                enqueue(s, {rd32_dsp(q), rd32_dsp(q + 4), rd16(q + 0x10), q[0xF] != 0, true, 0});
            }
        }
        // the DSP acknowledges what it consumed
        if (dirty || qmask) {
            std::memset(c + C_Dirty, 0, 4);
            wr16(c + C_BuffersDirty, 0);
        }

        // One frame of playback: 160 output samples consume rate * 160 input samples, whatever the sample format (the lengths are in samples).
        // A source that has nothing left to play is switched off and reports buffer id 0, the buffer it finished last in "last buffer id".
        if (s.enabled) {
            s.fraction += double(s.rate) * kSamplesPerFrame;
            uint32_t n = uint32_t(s.fraction);
            s.fraction -= n;
            bool played = false;
            for (int guard = 0; n > 0 && guard < 256; guard++) {
                if (s.queue.empty()) {
                    s.last_id = s.current_id;
                    s.current_id = 0;
                    s.current_id_dirty = true;
                    s.enabled = false;
                    s.position = 0;
                    s.fraction = 0;
                    break;
                }
                Source::Buf& f = s.queue.front();
                if (!s.front_started) {
                    s.front_started = true;
                    s.position = f.start;
                    s.current_id = f.id;
                    if (f.from_queue) s.current_id_dirty = true;
                }
                played = true;
                const uint32_t left = f.length > s.position ? f.length - s.position : 0;
                const uint32_t step = std::min(n, left);
                s.position += step;
                s.consumed += step;
                n -= step;
                if (s.position >= f.length) {
                    s.position = 0;
                    s.front_started = false;
                    if (f.looping && f.length != 0) {
                        f.start = 0, f.from_queue = false;  // a loop starts over without being announced again
                    } else {
                        s.queue.erase(s.queue.begin());
                        s.finished++;
                    }
                }
            }
            s.active_frames += played;
        }
        uint8_t* st = status + i * off::StatusSize;
        st[0] = s.enabled;
        st[1] = s.current_id_dirty;
        wr16(st + 2, s.sync_count);
        wr32_dsp(st + 4, s.position);
        wr16(st + 8, s.current_id);
        wr16(st + 10, s.last_id);
        s.current_id_dirty = false;
    }
    // the acknowledgements into the region the application wrote, the status into the other one
    for (uint32_t i = 0; i < kNumSources; i++) {
        const uint8_t* c = &cfg[i * off::ConfigSize];
        const uint32_t base = kRegionOffset[rd] + off::SourceConfiguration + i * off::ConfigSize;
        mem_.write(base + C_Dirty, c + C_Dirty, 4);
        mem_.write(base + C_BuffersDirty, c + C_BuffersDirty, 2);
    }
    mem_.write(kRegionOffset[wr] + off::SourceStatus, status, sizeof status);
}

std::string DspModel::describe() const {
    char b[320];
    std::snprintf(b, sizeof b, "dsp: %s, %llu frames", state_ == dsp::State::On ? "on" : state_ == dsp::State::Sleeping ? "asleep" : "off", static_cast<unsigned long long>(frames_));
    std::string out = b;
    for (uint32_t i = 0; i < dsp::kNumSources; i++) {
        const dsp::Source& s = sources_[i];
        if (!s.queued) continue;
        std::snprintf(b, sizeof b, "; source %u %s rate %.3f waiting %zu handed over %llu (%llu samples) finished %llu, %llu samples played in %llu frames with data", i, s.enabled ? "enabled" : "disabled", double(s.rate),
                      s.queue.size(), static_cast<unsigned long long>(s.queued), static_cast<unsigned long long>(s.queued_samples), static_cast<unsigned long long>(s.finished),
                      static_cast<unsigned long long>(s.consumed), static_cast<unsigned long long>(s.active_frames));
        out += b;
    }
    return out;
}

void DspModel::tick() {
    if (reply_frames_ > 0 && --reply_frames_ == 0 && on_interrupt) on_interrupt(InterruptType::Zero, PipeId::Debug);
    if (state_ == State::On) {
        const uint32_t rd = read_region();
        process_sources(rd, rd ^ 1);
        frames_++;
        if (on_interrupt) on_interrupt(InterruptType::Pipe, PipeId::Audio);
    }
    if (pending_ != Pending::None) {
        reply_frames_ = pending_ == Pending::Shutdown ? 2 : 3;
        finish_pending();
    }
}

}  // namespace ctrhle
