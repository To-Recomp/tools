// SPDX-License-Identifier: GPL-3.0-or-later
// AAC-LC decoder for the DSP model's AAC service (see docs/adr/0005-aac-decoder.md). Written from ISO/IEC 14496-3 (subpart 4) only; no dependency.
//
// Input: ADTS frames. Decoded: raw_data_block with single channel, channel pair and LFE elements, long, start, eight-short and stop windows,
// sine and Kaiser-Bessel-derived window shapes, section data, scalefactors, Huffman spectra with escapes, pulse data, M/S stereo, intensity stereo,
// perceptual noise substitution and TNS. Data stream, program config and fill elements are skipped (an SBR extension in a fill element is ignored: the
// output has the core's sampling rate). Not decoded, answered with an error: coupling channels, main-profile prediction, long-term prediction,
// gain control (SSR), frames with several raw data blocks, more than two channels.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace ctrhle::aac {

struct Frame {
    uint32_t sample_rate = 0;  // Hz
    uint32_t channels = 0;
    uint32_t samples = 0;      // per channel (1024)
    uint32_t consumed = 0;     // bytes of the ADTS frame
    std::vector<int16_t> pcm;  // channel-interleaved, clipped to 16 bits
};

class Decoder {
public:
    Decoder();
    ~Decoder();
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    // Forgets the overlap of the previous frame and the noise generator state.
    void reset();
    // Decodes the ADTS frame that starts at `data` (at most `size` bytes available). On failure returns false and error() says why; the frame
    // is then not usable.
    bool decode(const uint8_t* data, size_t size, Frame& out);
    const char* error() const;

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

// The inverse MDCT of the standard (4.6.11.3.1) without the window: `m` coefficients (1024 or 128) to `2 * m` samples,
// x[n] = (1 / m) * sum_k X[k] * cos(pi / m * (n + (m / 2 + 1 / 2)) * (k + 1 / 2)), by a complex FFT of m / 2 points.
void imdct(const float* spec, uint32_t m, float* out);

}  // namespace ctrhle::aac
