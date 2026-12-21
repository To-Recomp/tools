// SPDX-License-Identifier: GPL-3.0-or-later
// Y2R colour conversion (3dbrew "Y2R Services", "Y2R Registers"): the conversion itself, independent of IPC and guest memory.
// Fixed-point formula and coefficient sets as the public emulator documentation gives them: r = ((c0*Y + c1*V) >> 3) + c5 + 0x18) >> 5 and
// likewise for g, b, clamped to 0..255; the hardware converts strips of 8 lines, rotates each strip on its own and writes either lines or
// 8x8 tiles in the PICA swizzle order.
#pragma once
#include <array>
#include <cstdint>
#include <vector>

namespace ctrhle::y2r {

enum InputFormat : uint8_t { Yuv422Indiv8 = 0, Yuv420Indiv8 = 1, Yuv422Indiv16 = 2, Yuv420Indiv16 = 3, Yuyv422Batch = 4 };
enum OutputFormat : uint8_t { Rgb32 = 0, Rgb24 = 1, Rgb555 = 2, Rgb565 = 3 };
enum Rotation : uint8_t { Rot0 = 0, Rot90 = 1, Rot180 = 2, Rot270 = 3 };
enum Alignment : uint8_t { Linear = 0, Block8x8 = 1 };

using Coefficients = std::array<int16_t, 8>;  // Y gain, V->R, V->G, U->G, U->B, R/G/B offsets
extern const std::array<Coefficients, 4> kStandardCoefficients;  // ITU Rec 601, Rec 709, Rec 601 scaling, Rec 709 scaling

struct Params {
    InputFormat input = Yuv422Indiv8;
    OutputFormat output = Rgb32;
    Rotation rotation = Rot0;
    Alignment alignment = Linear;
    uint16_t line_width = 1024, lines = 1024;  // line width a multiple of 8, at most 1024
    Coefficients coefficients = kStandardCoefficients[0];
    uint8_t alpha = 0;
};

// Bytes per output pixel
uint32_t pixel_bytes(OutputFormat f);
// `y`, `u`, `v` are the received plane streams (for the interleaved format `y` holds YUYV and u, v are unused). Returns the output stream in the
// order the hardware writes it. Input shorter than the image is read as zero.
std::vector<uint8_t> convert(const Params& p, const std::vector<uint8_t>& y, const std::vector<uint8_t>& u, const std::vector<uint8_t>& v);

}  // namespace ctrhle::y2r
