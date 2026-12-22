// SPDX-License-Identifier: GPL-3.0-or-later
// DSP model: see ctrhle/dsp_model.hpp. Layout and behaviour follow the public documentation (3dbrew, the Citra family's DSP HLE notes).
#include "ctrhle/dsp_model.hpp"

#include <algorithm>
#include <cmath>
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
void wr32(uint8_t* p, uint32_t v) { wr16(p, uint16_t(v)), wr16(p + 2, uint16_t(v >> 16)); }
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

// extra fields of a SourceConfiguration entry (3dbrew / Citra family layout)
constexpr uint32_t C_Gain = 0x04, C_Interp = 0x38, C_Flags1 = 0xB4, C_AdpcmYn = 0xB8;
constexpr uint32_t D_Format = 1u << 0, D_MonoStereo = 1u << 1, D_AdpcmCoef = 1u << 2, D_Interp = 1u << 17, D_Gain0 = 1u << 25;

}  // namespace

namespace dsp {

std::vector<int16_t> decode_pcm8(const uint8_t* data, uint32_t samples, uint32_t channels) {
    std::vector<int16_t> out(size_t(samples) * channels);
    for (size_t i = 0; i < out.size(); i++) out[i] = int16_t(int8_t(data[i]) * 256);
    return out;
}

std::vector<int16_t> decode_pcm16(const uint8_t* data, uint32_t samples, uint32_t channels) {
    std::vector<int16_t> out(size_t(samples) * channels);
    for (size_t i = 0; i < out.size(); i++) out[i] = int16_t(data[2 * i] | data[2 * i + 1] << 8);
    return out;
}

std::vector<int16_t> decode_adpcm(const uint8_t* data, uint32_t samples, const int16_t coef[16], int16_t yn[2]) {
    std::vector<int16_t> out;
    out.reserve(samples);
    int y1 = yn[0], y2 = yn[1];
    for (uint32_t frame = 0; out.size() < samples; frame++) {
        const uint8_t* p = data + size_t(frame) * 8;
        const int scale = p[0] & 15, idx = p[0] >> 4 & 7;
        const int c0 = coef[idx * 2], c1 = coef[idx * 2 + 1];
        for (uint32_t i = 0; i < 14 && out.size() < samples; i++) {
            const uint32_t nibble = i & 1 ? p[1 + i / 2] & 15 : p[1 + i / 2] >> 4;
            const int n = nibble >= 8 ? int(nibble) - 16 : int(nibble);
            int v = (n * (1 << scale) * 2048 + 0x400 + c0 * y1 + c1 * y2) >> 11;
            v = std::clamp(v, -32768, 32767);
            y2 = y1, y1 = v;
            out.push_back(int16_t(v));
        }
    }
    yn[0] = int16_t(y1), yn[1] = int16_t(y2);
    return out;
}

}  // namespace dsp

// Decodes the buffer's samples from physical memory (only when an audio sink is attached). The ADPCM history is the configuration's when it says so
// (`adpcm_dirty`), otherwise the one the previous buffer ended with.
void DspModel::decode_buffer(dsp::Source& s, dsp::Source::Buf& b, const int16_t yn_cfg[2], bool adpcm_dirty) {
    if (!on_audio || !read_physical || !b.length || b.length > (1u << 22)) return;
    const uint32_t channels = s.format == 2 ? 1 : std::max<uint32_t>(s.channels, 1);
    const uint32_t bytes = s.format == 0 ? b.length * channels : s.format == 1 ? b.length * channels * 2 : (b.length + 13) / 14 * 8;
    std::vector<uint8_t> raw(bytes);
    if (!read_physical(b.address, raw.data(), bytes)) return;
    b.channels = uint8_t(channels);
    if (s.format == 0) {
        b.pcm = std::make_shared<std::vector<int16_t>>(decode_pcm8(raw.data(), b.length, channels));
    } else if (s.format == 1) {
        b.pcm = std::make_shared<std::vector<int16_t>>(decode_pcm16(raw.data(), b.length, channels));
    } else {
        if (adpcm_dirty) s.adpcm_yn[0] = yn_cfg[0], s.adpcm_yn[1] = yn_cfg[1];
        b.pcm = std::make_shared<std::vector<int16_t>>(decode_adpcm(raw.data(), b.length, s.adpcm_coef, s.adpcm_yn));
    }
}

// One frame of the source, before the playback position moves: the 160 output samples read the input at frac0 + k * rate (the input samples the
// model's own bookkeeping consumes this frame), following the queue and the loops; where nothing is left the input is silence.
void DspModel::render_source(dsp::Source& s, double frac0, float* mix) {
    const double rate = s.rate;
    const size_t need = size_t(std::ceil(frac0 + rate * kSamplesPerFrame)) + 2;
    std::vector<int16_t> in(need * 2, 0);  // stereo frames; a mono source is duplicated
    size_t got = 0, qi = 0;
    uint32_t pos = s.queue.empty() ? 0 : s.front_started ? s.position : s.queue[0].start;
    while (got < need && qi < s.queue.size()) {
        const Source::Buf& b = s.queue[qi];
        if (!b.pcm || !b.length || pos >= b.length) {
            if (b.looping && b.pcm && b.length && pos >= b.length) {
                pos = 0;
                continue;
            }
            qi++;
            if (qi < s.queue.size()) pos = s.queue[qi].start;
            continue;
        }
        const size_t take = std::min<size_t>(need - got, b.length - pos);
        const int16_t* src = b.pcm->data() + size_t(pos) * b.channels;
        for (size_t i = 0; i < take; i++) {
            const int16_t l = src[i * b.channels], r = b.channels == 2 ? src[i * b.channels + 1] : l;
            in[(got + i) * 2] = l, in[(got + i) * 2 + 1] = r;
        }
        got += take, pos += uint32_t(take);
        if (pos >= b.length) {
            if (b.looping) {
                pos = 0;
            } else {
                qi++;
                if (qi < s.queue.size()) pos = s.queue[qi].start;
            }
        }
    }
    for (uint32_t k = 0; k < kSamplesPerFrame; k++) {
        const double t = frac0 + double(k) * rate;
        const size_t i = size_t(t);
        const float f = s.interpolation == 2 ? 0.0f : float(t - double(i));
        for (int c = 0; c < 2; c++) {
            const float a = in[i * 2 + c], d = in[(i + 1) * 2 + c];
            mix[k * 2 + c] += (a + (d - a) * f) * s.gain[c];
        }
    }
}

void DspModel::reset() {
    for (auto& p : pipe_) p.clear();
    for (auto& s : sources_) s = Source{};
    pending_ = Pending::None;
    reply_frames_ = 0;
    app_counter_known_ = false;
    aac_.reset();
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

// The binary pipe carries 32-byte codec messages (3dbrew "DSP AAC Decoder"): codec u16 (1 decode AAC, 2 encode AAC), command u16 (0 init, 1 decode or
// encode, 2 shutdown, 3 load state, 4 save state), result u32 (0 success, 1 error), 24 bytes of parameters. The DSP answers with a message of the same
// layout on the same pipe and raises the pipe interrupt. Init, shutdown and the state commands are answered with the request echoed and result 0 (what
// the firmware does for a valid request); init also forgets the decoder's history. A decode request is
//   +8 u32 physical address of the ADTS data, +12 u32 its size, +16 u32 physical address for the PCM16 of channel 0 (left), +20 u32 for channel 1
// and its response carries at +8 the sampling rate as an enum (0 48000, 1 44100, 2 32000, 3 24000, 4 22050, 5 16000, 6 12000, 7 11025, 8 8000),
// +12 the channel count, +16 the request's size, +28 the samples decoded per channel. All ADTS frames in the data are decoded in order, the decoder
// keeps its overlap between requests. AAC encoding is not implemented: those requests are answered with result 1 and counted.
void DspModel::binary_request(const uint8_t* data, uint32_t n) {
    if (n != 32) return;
    std::vector<uint8_t> r(data, data + n);
    const uint16_t codec = rd16(data), cmd = rd16(data + 2);
    uint32_t result = 0;
    if (codec != 1 && codec != 2) result = 1;
    else if (cmd > 4) result = 1;
    else if (cmd == 1) {
        if (codec == 2) result = 1, codec_requests_++;
        else if (!aac_decode(data, r.data())) result = 1;
    } else if (cmd == 0 && codec == 1) {
        aac_.reset();
    }
    r[4] = uint8_t(result), r[5] = r[6] = r[7] = 0;
    auto& p = pipe_[uint32_t(PipeId::Binary)];
    p.insert(p.end(), r.begin(), r.end());
    if (on_interrupt) on_interrupt(InterruptType::Pipe, PipeId::Binary);
}

bool DspModel::aac_decode(const uint8_t* req, uint8_t* resp) {
    static const uint32_t kRates[9] = {48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000};
    auto fail = [this, resp](const std::string& why) {
        std::memset(resp + 8, 0, 24);
        aac_errors_++, codec_requests_++;
        aac_last_error_ = why;
        return false;
    };
    const uint32_t src = rd32(req + 8), size = rd32(req + 12), dst[2] = {rd32(req + 16), rd32(req + 20)};
    if (!read_physical || !write_physical) return fail("no physical memory access");
    if (size == 0 || size > (1u << 20)) return fail("bad request size");
    std::vector<uint8_t> in(size);
    if (!read_physical(src, in.data(), size)) return fail("source address outside memory");
    if (on_aac_request) on_aac_request(in.data(), size);
    std::vector<int16_t> pcm[2];
    uint32_t rate = 0, channels = 0, samples = 0;
    for (size_t pos = 0; pos + 7 <= in.size();) {
        aac::Frame f;
        if (!aac_.decode(in.data() + pos, in.size() - pos, f)) {
            if (samples == 0) return fail(aac_.error());
            aac_last_error_ = aac_.error();  // later frames of the request fail: the request keeps what was decoded
            aac_errors_++;
            break;
        }
        if (channels && f.channels != channels) return fail("channel count changed inside a request");
        rate = f.sample_rate, channels = f.channels, pos += f.consumed, samples += f.samples, aac_frames_++;
        for (uint32_t c = 0; c < channels; c++)
            for (uint32_t i = 0; i < f.samples; i++) pcm[c].push_back(f.pcm[i * channels + c]);
    }
    uint32_t rate_enum = 9;
    for (uint32_t i = 0; i < 9; i++)
        if (kRates[i] == rate) rate_enum = i;
    if (rate_enum == 9) return fail("sampling rate the DSP does not have");
    for (uint32_t c = 0; c < channels; c++)
        if (!write_physical(dst[c], pcm[c].data(), uint32_t(pcm[c].size() * 2))) return fail("destination address outside memory");
    std::memset(resp + 8, 0, 24);
    wr32(resp + 8, rate_enum), wr32(resp + 12, channels), wr32(resp + 16, size), wr32(resp + 28, samples);
    return true;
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
    const bool audio = on_audio && read_physical;
    float mix[kSamplesPerFrame * 2] = {};
    // The status the DSP writes is read by the application between two of its own frames. The firmware runs in step with a title that keeps up with
    // it (4.9 ms per frame); a host that does not (a loaded machine, an audio thread that was not scheduled, frames made up in a burst after a stall)
    // would overwrite the one-frame "current buffer id changed" notification before the application read it, and the title, which frees the
    // buffer it handed over only when that notification comes, would later hand the same buffer to the DSP twice. So a notification stays in the
    // status until the application has finished a frame of its own (its frame counter moved) since the one that published it.
    uint8_t counter_bytes[2];
    const uint16_t counter = mem_.read(kRegionOffset[rd] + off::FrameCounter, counter_bytes, 2) ? rd16(counter_bytes) : 0;
    const bool flipped = !app_counter_known_ || counter != app_counter_;
    app_counter_ = counter;
    app_counter_known_ = true;
    flips_ += flipped;
    for (uint32_t i = 0; i < kNumSources; i++) {
        uint8_t* c = &cfg[i * off::ConfigSize];
        Source& s = sources_[i];
        const uint32_t dirty = rd32(c + C_Dirty);
        const uint16_t qmask = rd16(c + C_BuffersDirty);
        if (flipped) s.current_id_dirty = false;
        else if (s.current_id_dirty) held_++;
        if (dirty & D_Reset) s = Source{};
        // partial reset: the queue is dropped, the buffer being played carries on
        if (dirty & D_PartialReset) {
            if (!s.queue.empty()) s.queue.erase(s.queue.begin() + (s.front_started ? 1 : 0), s.queue.end());
        }
        if (dirty & D_Enable) s.enabled = c[C_Enable] != 0;
        if (audio) {
            const uint16_t flags1 = rd16(c + C_Flags1);
            if (dirty & (D_Format | D_Embedded)) s.format = uint8_t(std::min<uint32_t>(flags1 >> 2 & 3, 2));
            if (dirty & (D_MonoStereo | D_Embedded)) s.channels = (flags1 & 3) == 2 ? 2 : 1;
            if (dirty & D_AdpcmCoef) {
                uint8_t raw[32];
                if (mem_.read(kRegionOffset[rd] + off::AdpcmCoefficients + i * 32, raw, 32))
                    for (int k = 0; k < 16; k++) s.adpcm_coef[k] = int16_t(rd16(raw + 2 * k));
            }
            if (dirty & D_Interp) s.interpolation = c[C_Interp];
            if (dirty & D_Gain0)
                for (int k = 0; k < 4; k++) s.gain[k] = rdf(c + C_Gain + 4 * k);
        }
        if (dirty & D_SyncCount) s.sync_count = rd16(c + C_SyncCount);
        if (dirty & D_Rate) {
            const float r = rdf(c + C_Rate);
            s.rate = r > 0.0f ? r : 1.0f;
        }
        // The play position belongs to the embedded buffer it comes with (where that buffer starts). Alone it moves the buffer being played.
        const uint32_t play_position = rd32_dsp(c + C_PlayPosition);
        if (dirty & D_Embedded) {
            const uint16_t flags2 = rd16(c + C_Flags2);
            Source::Buf b{rd32_dsp(c + C_EmbAddr), rd32_dsp(c + C_EmbLen), rd16(c + C_EmbId), bool(flags2 & 2), false, 0, nullptr, 1};
            if (dirty & D_PlayPosition) b.start = std::min(play_position, b.length);
            if (audio) {
                const int16_t yn[2] = {int16_t(rd16(c + C_AdpcmYn)), int16_t(rd16(c + C_AdpcmYn + 2))};
                decode_buffer(s, b, yn, flags2 & 1);
            }
            enqueue(s, b);
        } else if ((dirty & D_PlayPosition) && !s.queue.empty()) {
            s.position = std::min(play_position, s.queue.front().length);
        }
        if (dirty & D_BufferQueue) {
            for (uint32_t b = 0; b < 4; b++) {
                if (!(qmask >> b & 1)) continue;
                const uint8_t* q = c + C_Buffers + b * kBufSize;
                Source::Buf nb{rd32_dsp(q), rd32_dsp(q + 4), rd16(q + 0x10), q[0xF] != 0, true, 0, nullptr, 1};
                if (audio) {
                    const int16_t yn[2] = {int16_t(rd16(q + 0xA)), int16_t(rd16(q + 0xC))};
                    decode_buffer(s, nb, yn, q[0xE] != 0);
                }
                enqueue(s, nb);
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
            if (audio) render_source(s, s.fraction, mix);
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
    }
    // the acknowledgements into the region the application wrote, the status into the other one
    for (uint32_t i = 0; i < kNumSources; i++) {
        const uint8_t* c = &cfg[i * off::ConfigSize];
        const uint32_t base = kRegionOffset[rd] + off::SourceConfiguration + i * off::ConfigSize;
        mem_.write(base + C_Dirty, c + C_Dirty, 4);
        mem_.write(base + C_BuffersDirty, c + C_BuffersDirty, 2);
    }
    mem_.write(kRegionOffset[wr] + off::SourceStatus, status, sizeof status);
    if (audio) {
        int16_t out[kSamplesPerFrame * 2];
        for (uint32_t k = 0; k < kSamplesPerFrame * 2; k++) out[k] = int16_t(std::clamp(std::lround(mix[k]), -32768L, 32767L));
        on_audio(out, kSamplesPerFrame);
    }
}

std::string DspModel::describe() const {
    char b[448];
    std::snprintf(b, sizeof b, "dsp: %s, %llu frames (the application finished a frame after %llu, %llu notifications kept for it)", state_ == dsp::State::On ? "on" : state_ == dsp::State::Sleeping ? "asleep" : "off",
                  static_cast<unsigned long long>(frames_), static_cast<unsigned long long>(flips_), static_cast<unsigned long long>(held_));
    std::string out = b;
    if (aac_frames_ || aac_errors_) {
        std::snprintf(b, sizeof b, "; AAC: %llu frames decoded, %llu requests failed%s%s", static_cast<unsigned long long>(aac_frames_), static_cast<unsigned long long>(aac_errors_),
                      aac_errors_ ? ", last: " : "", aac_errors_ ? aac_last_error_.c_str() : "");
        out += b;
    }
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
