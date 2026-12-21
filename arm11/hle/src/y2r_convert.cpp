// SPDX-License-Identifier: GPL-3.0-or-later
#include "ctrhle/y2r.hpp"

#include <algorithm>

namespace ctrhle::y2r {

const std::array<Coefficients, 4> kStandardCoefficients = {{
    {{0x100, 0x166, 0xB6, 0x58, 0x1C5, -0x166F, 0x10EE, -0x1C5B}},
    {{0x100, 0x193, 0x77, 0x2F, 0x1DB, -0x1933, 0xA7C, -0x1D51}},
    {{0x12A, 0x198, 0xD0, 0x64, 0x204, -0x1BDE, 0x10F2, -0x229B}},
    {{0x12A, 0x1CA, 0x88, 0x36, 0x21C, -0x1F04, 0x99C, -0x2421}},
}};

uint32_t pixel_bytes(OutputFormat f) { return f == Rgb32 ? 4 : f == Rgb24 ? 3 : 2; }

namespace {

// position of tile pixel i (row-major 8x8) in the output: identity for lines, Morton order for 8x8 blocks
const uint8_t kMorton[64] = {0,  1,  4,  5,  16, 17, 20, 21, 2,  3,  6,  7,  18, 19, 22, 23, 8,  9,  12, 13, 24, 25, 28, 29, 10, 11, 14, 15, 26, 27, 30, 31,
                             32, 33, 36, 37, 48, 49, 52, 53, 34, 35, 38, 39, 50, 51, 54, 55, 40, 41, 44, 45, 56, 57, 60, 61, 42, 43, 46, 47, 58, 59, 62, 63};

struct Rgb {
    uint8_t r, g, b;
};
using Tile = std::array<Rgb, 64>;

uint8_t at(const std::vector<uint8_t>& d, size_t i) { return i < d.size() ? d[i] : 0; }

}  // namespace

std::vector<uint8_t> convert(const Params& p, const std::vector<uint8_t>& y, const std::vector<uint8_t>& u, const std::vector<uint8_t>& v) {
    const uint32_t w = p.line_width, nt = w / 8;
    const uint32_t step = (p.input == Yuv422Indiv16 || p.input == Yuv420Indiv16) ? 2 : 1;
    const auto& c = p.coefficients;
    std::vector<Rgb> strip(size_t(w) * 8);
    std::vector<Tile> tiles(nt);
    std::vector<uint8_t> out;
    const uint32_t bpp = pixel_bytes(p.output);
    out.reserve(size_t(w) * p.lines * bpp);

    for (uint32_t y0 = 0; y0 < p.lines; y0 += 8) {
        const uint32_t rh = std::min<uint32_t>(p.lines - y0, 8);
        for (uint32_t yy = 0; yy < rh; yy++) {
            for (uint32_t x = 0; x < w; x++) {
                int32_t Y, U, V;
                const size_t i = size_t(yy) * w + x;
                switch (p.input) {
                    case Yuv422Indiv8:
                    case Yuv422Indiv16:
                        Y = at(y, (size_t(y0) * w + i) * step);
                        U = at(u, (size_t(y0) * w / 2 + i / 2) * step);
                        V = at(v, (size_t(y0) * w / 2 + i / 2) * step);
                        break;
                    case Yuv420Indiv8:
                    case Yuv420Indiv16:
                        Y = at(y, (size_t(y0) * w + i) * step);
                        U = at(u, (size_t(y0) * w / 4 + (size_t(yy / 2) * w + x) / 2) * step);
                        V = at(v, (size_t(y0) * w / 4 + (size_t(yy / 2) * w + x) / 2) * step);
                        break;
                    default: {  // YUYV
                        const size_t b = size_t(y0) * w * 2;
                        Y = at(y, b + i * 2);
                        U = at(y, b + (size_t(yy) * w + (x / 2) * 2) * 2 + 1);
                        V = at(y, b + (size_t(yy) * w + (x / 2) * 2) * 2 + 3);
                    }
                }
                const int32_t cy = c[0] * Y;
                int32_t r = cy + c[1] * V, g = cy - c[2] * V - c[3] * U, b = cy + c[4] * U;
                r = ((r >> 3) + c[5] + 0x18) >> 5;
                g = ((g >> 3) + c[6] + 0x18) >> 5;
                b = ((b >> 3) + c[7] + 0x18) >> 5;
                tiles[x / 8][yy * 8 + x % 8] = Rgb{uint8_t(std::clamp(r, 0, 255)), uint8_t(std::clamp(g, 0, 255)), uint8_t(std::clamp(b, 0, 255))};
            }
        }
        // rotate each tile on its own, then lay the tiles out
        std::vector<Rgb> pix;  // the strip's pixels in output order
        pix.reserve(size_t(w) * rh);
        std::vector<Tile> placed(nt);
        for (uint32_t t = 0; t < nt; t++) {
            Tile o{};
            const Tile& s = p.rotation == Rot180 || p.rotation == Rot270 ? tiles[nt - 1 - t] : tiles[t];
            uint32_t n = 0;
            switch (p.rotation) {
                case Rot0:
                    for (uint32_t i = 0; i < rh * 8; i++) o[n++] = s[i];
                    break;
                case Rot90:
                    for (uint32_t x = 0; x < 8; x++)
                        for (int yy = int(rh) - 1; yy >= 0; yy--) o[n++] = s[yy * 8 + x];
                    break;
                case Rot180:
                    for (int i = int(rh) * 8 - 1; i >= 0; i--) o[n++] = s[i];
                    break;
                case Rot270:
                    for (int x = 7; x >= 0; x--)
                        for (uint32_t yy = 0; yy < rh; yy++) o[n++] = s[yy * 8 + x];
                    break;
            }
            // n pixels, row-major in an 8-wide tile (rotation by 90 makes the tile rh wide: handled by the line stride below)
            placed[t] = o;
            (void)n;
        }
        const bool turned = p.rotation == Rot90 || p.rotation == Rot270;
        if (p.alignment == Block8x8) {
            for (uint32_t t = 0; t < nt; t++) {
                Tile o{};
                for (uint32_t i = 0; i < 64; i++) o[kMorton[i]] = placed[t][i];
                for (const Rgb& px : o) pix.push_back(px);
            }
        } else {
            // lines: an unturned strip is w wide and rh tall; a turned strip is 8 wide, each tile adds 8 * rh pixels
            if (!turned) {
                pix.assign(size_t(w) * rh, Rgb{});
                for (uint32_t t = 0; t < nt; t++)
                    for (uint32_t yy = 0; yy < rh; yy++)
                        for (uint32_t x = 0; x < 8; x++) pix[size_t(yy) * w + t * 8 + x] = placed[t][yy * 8 + x];
            } else {
                for (uint32_t t = 0; t < nt; t++)
                    for (uint32_t i = 0; i < 8 * rh; i++) pix.push_back(placed[t][i]);
            }
        }
        for (const Rgb& px : pix) {
            switch (p.output) {
                case Rgb32: out.push_back(p.alpha), out.push_back(px.b), out.push_back(px.g), out.push_back(px.r); break;
                case Rgb24: out.push_back(px.b), out.push_back(px.g), out.push_back(px.r); break;
                case Rgb555: {
                    const uint16_t q = uint16_t((px.r >> 3) << 11 | (px.g >> 3) << 6 | (px.b >> 3) << 1 | (p.alpha >= 0x80 ? 1 : 0));
                    out.push_back(uint8_t(q)), out.push_back(uint8_t(q >> 8));
                    break;
                }
                case Rgb565: {
                    const uint16_t q = uint16_t((px.r >> 3) << 11 | (px.g >> 2) << 5 | (px.b >> 3));
                    out.push_back(uint8_t(q)), out.push_back(uint8_t(q >> 8));
                    break;
                }
            }
        }
    }
    return out;
}

}  // namespace ctrhle::y2r
