// SPDX-License-Identifier: GPL-3.0-or-later
// ctrhle DSP model: what an application expects of the DSP firmware, as documented publicly (3dbrew "DSP Services" and "Application
// Interface", and the structure layout the Citra family of emulators describes). It is NOT the DSP firmware and runs no DSP code: it
// answers the audio pipe, keeps the two double-buffered shared-memory regions the way the firmware does and does the bookkeeping of the
// sources (dirty flags, sync counts, buffer queues, play positions) frame by frame. When an audio sink is attached (`on_audio`, with
// `read_physical` for the buffers), the sources are also decoded (PCM8, PCM16, DSP-ADPCM), resampled (linear) and mixed into stereo: see
// "audio" below for what is and is not modelled. No firmware, no audio data and no part of any title is in here.
//
// DSP memory as the process sees it: 0x80000 bytes mapped at 0x1FF00000 (program memory in the first 0x40000, data memory from
// 0x1FF40000, DSP word address w = process address (0x1FF40000 + 2 * w)). The application-accessible data lives in two regions of 0x8000
// bytes at +0x50000 and +0x70000. The application writes configuration into one region and increments that region's frame counter (the last
// u16); each audio frame (160 samples at 32 728.5 Hz, 4.889 ms) the DSP reads the region with the higher counter and writes status and
// samples to the other.
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "ctrhle/aac.hpp"

namespace ctrhle {

// Access to the DSP memory by byte offset from 0x1FF00000.
class DspMemory {
public:
    virtual ~DspMemory() = default;
    virtual bool read(uint32_t off, void* dst, uint32_t n) = 0;
    virtual bool write(uint32_t off, const void* src, uint32_t n) = 0;
};

namespace dsp {

constexpr uint32_t kMemorySize = 0x80000;
constexpr uint32_t kDataMemoryOffset = 0x40000;  // DSP word 0 as a byte offset
constexpr uint32_t kRegionOffset[2] = {0x50000, 0x70000};
constexpr uint32_t kRegionSize = 0x8000;
constexpr uint32_t kNumSources = 24;
constexpr uint32_t kSamplesPerFrame = 160;
constexpr uint32_t kStructCount = 15;
constexpr uint64_t kFrameTicks = 160ull * 4096 * 2;  // ARM11 ticks (268 111 856 Hz) per audio frame

// Byte offsets inside one region.
namespace off {
constexpr uint32_t DspStatus = 0x0800;
constexpr uint32_t DspDebug = 0x0820;
constexpr uint32_t FinalMix = 0x0A80;
constexpr uint32_t SourceStatus = 0x0D00;
constexpr uint32_t Compressor = 0x0E20;
constexpr uint32_t DspConfiguration = 0x2860;
constexpr uint32_t IntermediateMix = 0x2924;
constexpr uint32_t SourceConfiguration = 0x3D24;
constexpr uint32_t AdpcmCoefficients = 0x4F24;
constexpr uint32_t SurroundSpecialFilter = 0x5224;
constexpr uint32_t SurroundSpeakerFir = 0x5424;
constexpr uint32_t SurroundHeadphoneFir = 0x55A4;
constexpr uint32_t SurroundSpeakerIir = 0x58A4;
constexpr uint32_t SurroundHeadphoneIir = 0x58B8;
constexpr uint32_t FrameCounter = 0x7FFE;
// inside a SourceConfiguration entry (192 bytes) and a SourceStatus entry (12 bytes)
constexpr uint32_t ConfigSize = 192, StatusSize = 12;
}  // namespace off

// The 15 structures in the order of the pipe table: frame counter, source configuration, source status, ADPCM coefficients, DSP
// configuration, DSP status, final mix, intermediate mix, compressor, debug, surround special filter, speaker FIR, headphone FIR, speaker
// IIR, headphone IIR. Offsets inside a region; the DSP word address is 0x8000 + offset / 2 for region 0 (| 0x10000 for region 1).
extern const std::array<uint32_t, kStructCount> kStructOffsets;

enum class PipeId : uint8_t { Debug = 0, Dma = 1, Audio = 2, Binary = 3 };
enum class InterruptType : uint8_t { Zero = 0, One = 1, Pipe = 2 };
enum class State : uint8_t { Off, On, Sleeping };

// Playback bookkeeping of one source.
struct Source {
    bool enabled = false;
    uint16_t sync_count = 0;
    struct Buf {
        uint32_t address = 0, length = 0;
        uint16_t id = 0;
        bool looping = false;
        bool from_queue = true;  // handed over through the four-slot queue; the embedded buffer is not announced by "current buffer id changed"
        uint32_t start = 0;      // first sample to play (the play position that came with an embedded buffer)
        std::shared_ptr<const std::vector<int16_t>> pcm;  // the decoded samples, `channels` interleaved (only with an audio sink)
        uint8_t channels = 1;
    };
    std::vector<Buf> queue;     // buffers waiting, the one playing first
    uint32_t position = 0;      // samples played of queue.front()
    double fraction = 0;        // sub-sample remainder of the resampler
    bool front_started = false; // queue.front() has been announced as the current buffer
    float rate = 1.0f;
    uint16_t current_id = 0, last_id = 0;
    bool current_id_dirty = false;  // "current buffer id changed": stays set until the application has gone through a frame (see DspModel::process_sources)
    uint64_t queued = 0, finished = 0;  // buffers the application handed over, buffers played to their end
    uint64_t queued_samples = 0;        // their length in samples
    uint64_t consumed = 0, active_frames = 0;  // input samples played, audio frames that had something to play
    // sample format state of the source (set by the configuration's format, mono/stereo, ADPCM and gain fields)
    uint8_t format = 0;         // 0 PCM8, 1 PCM16, 2 ADPCM
    uint8_t channels = 1;       // 1 mono, 2 stereo
    uint8_t interpolation = 0;  // 0 polyphase, 1 linear, 2 none (polyphase is played as linear)
    int16_t adpcm_coef[16] = {};
    int16_t adpcm_yn[2] = {};   // the filter history at the end of the last decoded ADPCM buffer
    float gain[4] = {1, 1, 0, 0};  // mix 0: front left, front right, rear left, rear right
};

// Decoding (the formats of the 3DS DSP, 3dbrew "DSP Services" / the Citra family's notes). `samples` counts frames (one value per channel each).
// PCM8: signed bytes, scaled to 16 bits; PCM16: little endian; ADPCM: frames of 8 bytes (header: scale in the low nibble, coefficient pair index
// in bits 4-6; 7 bytes of nibbles, high nibble first) giving 14 samples each: y = (nibble * 2^scale * 2048 + 1024 + c0 * y1 + c1 * y2) >> 11, clamped to 16 bits.
// `yn` is the filter history before the first sample and holds it after the last one.
std::vector<int16_t> decode_pcm8(const uint8_t* data, uint32_t samples, uint32_t channels);
std::vector<int16_t> decode_pcm16(const uint8_t* data, uint32_t samples, uint32_t channels);
std::vector<int16_t> decode_adpcm(const uint8_t* data, uint32_t samples, const int16_t coef[16], int16_t yn[2]);

}  // namespace dsp

class DspModel {
public:
    explicit DspModel(DspMemory& mem) : mem_(mem) {}
    // audio: the final mix of every frame (160 stereo sample pairs, interleaved, 32 728.5 Hz) goes to `on_audio` while the DSP runs; needs
    // `read_physical` (physical memory of the buffers, FCRAM from 0x20000000). Modelled: PCM8/PCM16/ADPCM decoding, linear resampling by the rate
    // multiplier, mono and stereo sources, mix 0 front gains, buffer loops. Not modelled: the simple and biquad filters, the polyphase table, mixes 1
    // and 2 (reverb and delay), the rear channels, the master volume, the compressor and the surround filters.
    std::function<void(const int16_t* stereo, uint32_t frames)> on_audio;
    std::function<bool(uint32_t paddr, void* dst, uint32_t n)> read_physical;
    // Physical memory the AAC decoder writes its PCM to (the binary pipe's decode request, see "binary pipe" in dsp_model.cpp). With `read_physical`
    // and this, AAC decode requests are served whether or not an audio sink is attached.
    std::function<bool(uint32_t paddr, const void* src, uint32_t n)> write_physical;
    // Called from within the model when the DSP raises an interrupt (a pipe has data, a frame was produced, a stop was answered).
    std::function<void(dsp::InterruptType, dsp::PipeId)> on_interrupt;

    // Debugging aid: every AAC decode request's ADTS data, as the application sent it, before it is decoded.
    std::function<void(const uint8_t* data, uint32_t size)> on_aac_request;

    dsp::State state() const { return state_; }
    uint64_t frames() const { return frames_; }  // audio frames the DSP produced
    uint64_t flips() const { return flips_; }    // frames after which the application had finished a region of its own (its frame counter moved)
    uint64_t held() const { return held_; }      // source notifications kept for a frame because the application had not flipped yet
    uint64_t codec_requests() const { return codec_requests_; }      // requests the model cannot serve (AAC encoding) or failed
    uint64_t aac_frames() const { return aac_frames_; }              // ADTS frames decoded
    uint64_t aac_errors() const { return aac_errors_; }              // decode requests that produced nothing
    const std::string& aac_last_error() const { return aac_last_error_; }
    // One line: state, frames, and for every source that ever got a buffer: enabled, buffers waiting, handed over, finished.
    std::string describe() const;  // state, frames, sources, AAC decode counters
    const dsp::Source& source(uint32_t i) const { return sources_[i]; }

    // The pipes (3dbrew "DSP Services"). The audio pipe takes 4-byte state changes: 0 initialize, 1 shutdown, 2 wake up, 3 sleep.
    void pipe_write(dsp::PipeId pipe, const uint8_t* data, uint32_t n);
    uint32_t pipe_readable(uint32_t pipe) const { return pipe < 4 ? uint32_t(pipe_[pipe].size()) : 0; }
    std::vector<uint8_t> pipe_read(uint32_t pipe, uint32_t n);

    // Register 0 of the DSP to ARM data registers: 0 while the DSP runs, 1 when it is off, asleep or about to be.
    uint16_t recv_data() const;
    bool recv_data_ready() const { return pending_ == Pending::None && reply_frames_ == 0; }

    // One audio frame elapsed. Does nothing while the DSP is not running.
    void tick();

private:
    enum class Pending : uint8_t { None, Shutdown, Sleep };
    DspMemory& mem_;
    dsp::State state_ = dsp::State::Off;
    Pending pending_ = Pending::None;
    uint32_t reply_frames_ = 0;
    uint64_t frames_ = 0, codec_requests_ = 0, flips_ = 0, held_ = 0, aac_frames_ = 0, aac_errors_ = 0;
    std::string aac_last_error_;
    aac::Decoder aac_;
    uint16_t app_counter_ = 0;  // the application's frame counter at the last frame
    bool app_counter_known_ = false;
    std::vector<uint8_t> pipe_[4];
    dsp::Source sources_[dsp::kNumSources];

    void write_struct_addresses();
    void binary_request(const uint8_t* data, uint32_t n);
    bool aac_decode(const uint8_t* req, uint8_t* resp);  // fills the response body; false: nothing decoded (result 1)
    void finish_pending();
    void reset();
    uint32_t read_region() const;  // index of the region the DSP reads now
    void process_sources(uint32_t rd, uint32_t wr);
    void decode_buffer(dsp::Source& s, dsp::Source::Buf& b, const int16_t yn_cfg[2], bool adpcm_dirty);
    void render_source(dsp::Source& s, double frac0, float* mix);  // adds one frame of the source to the stereo mix (before it advances)
};

}  // namespace ctrhle
