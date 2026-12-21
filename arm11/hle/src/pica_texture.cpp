// SPDX-License-Identifier: GPL-3.0-or-later
#include "pica_texture.hpp"

#include <algorithm>

namespace ctrhle::pica {

namespace {
uint32_t bits_per_pixel(uint32_t fmt) {
    switch (fmt) {
        case 0: return 32;
        case 1: return 24;
        case 2: case 3: case 4: case 5: case 6: return 16;
        case 7: case 8: case 9: return 8;
        case 10: case 11: return 4;
        case 12: return 4;
        default: return 8;  // ETC1A4
    }
}
inline uint8_t e5(uint32_t v) { return uint8_t(v << 3 | v >> 2); }
inline uint8_t e6(uint32_t v) { return uint8_t(v << 2 | v >> 4); }
inline uint8_t e4(uint32_t v) { return uint8_t(v << 4 | v); }
inline int clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

Rgba etc1_pixel(uint64_t b, uint32_t x, uint32_t y) {
    static const int table[8][2] = {{2, 8}, {5, 17}, {9, 29}, {13, 42}, {18, 60}, {24, 80}, {33, 106}, {47, 183}};
    const bool flip = b >> 32 & 1, diff = b >> 33 & 1;
    int base[2][3];
    if (diff) {
        auto sx = [](uint32_t v) { return int(v & 4 ? v | ~7u : v); };
        const int r = int(b >> 59 & 31), g = int(b >> 51 & 31), bl = int(b >> 43 & 31);
        const int r2 = r + sx(uint32_t(b >> 56 & 7)), g2 = g + sx(uint32_t(b >> 48 & 7)), b2 = bl + sx(uint32_t(b >> 40 & 7));
        base[0][0] = e5(uint32_t(r)), base[0][1] = e5(uint32_t(g)), base[0][2] = e5(uint32_t(bl));
        base[1][0] = e5(uint32_t(r2 & 31)), base[1][1] = e5(uint32_t(g2 & 31)), base[1][2] = e5(uint32_t(b2 & 31));
    } else {
        base[0][0] = e4(uint32_t(b >> 60 & 15)), base[0][1] = e4(uint32_t(b >> 52 & 15)), base[0][2] = e4(uint32_t(b >> 44 & 15));
        base[1][0] = e4(uint32_t(b >> 56 & 15)), base[1][1] = e4(uint32_t(b >> 48 & 15)), base[1][2] = e4(uint32_t(b >> 40 & 15));
    }
    const int sub = flip ? (y >= 2) : (x >= 2);
    const int* mod = table[sub ? (b >> 34 & 7) : (b >> 37 & 7)];
    const uint32_t k = x * 4 + y;  // pixels are numbered column by column
    const uint32_t idx = (b >> (16 + k) & 1) << 1 | (b >> k & 1);
    const int m = idx == 0 ? mod[0] : idx == 1 ? mod[1] : idx == 2 ? -mod[0] : -mod[1];
    return {uint8_t(clamp8(base[sub][0] + m)), uint8_t(clamp8(base[sub][1] + m)), uint8_t(clamp8(base[sub][2] + m)), 255};
}
}  // namespace

uint32_t texture_bytes(uint32_t fmt, uint32_t w, uint32_t h) {
    uint64_t n = uint64_t(w) * h * bits_per_pixel(fmt) / 8;
    if (fmt >= 12) n = uint64_t((w + 7) / 8 * 8) * ((h + 7) / 8 * 8) * bits_per_pixel(fmt) / 8;
    return uint32_t(std::min<uint64_t>(n, 0x4000000));
}

int32_t wrap_coord(uint32_t mode, int32_t c, int32_t size) {
    auto repeat = [size](int32_t v) { return ((v % size) + size) % size; };
    switch (mode) {
        case 0: case 1: return std::clamp(c, 0, size - 1);
        case 3: {
            const int32_t m = ((c % (2 * size)) + 2 * size) % (2 * size);
            return m >= size ? 2 * size - 1 - m : m;
        }
        case 4: case 5: return c < 0 ? repeat(c) : std::clamp(c, 0, size - 1);
        default: return repeat(c);
    }
}

Rgba decode_texel(uint32_t fmt, const uint8_t* d, uint32_t size, uint32_t w, uint32_t x, uint32_t y) {
    if (fmt >= 12) {
        const uint32_t tiles_per_row = (w + 7) / 8;
        const uint32_t tile = (y >> 3) * tiles_per_row + (x >> 3);
        const uint32_t block = (y >> 2 & 1) * 2 + (x >> 2 & 1);
        const uint32_t block_bytes = fmt == 12 ? 8 : 16;
        const uint64_t off = (uint64_t(tile) * 4 + block) * block_bytes;
        if (off + block_bytes > size) return {0, 0, 0, 255};
        const uint8_t* p = d + off;
        uint8_t alpha = 255;
        if (fmt == 13) {
            // the alpha block: 4 bits per pixel, column by column (pixel k = x * 4 + y), two pixels per byte
            const uint32_t k = (x & 3) * 4 + (y & 3);
            alpha = e4(p[k / 2] >> (4 * (k & 1)) & 15);
            p += 8;
        }
        uint64_t b = 0;
        for (int i = 7; i >= 0; i--) b = b << 8 | p[i];
        Rgba c = etc1_pixel(b, x & 3, y & 3);
        c.a = alpha;
        return c;
    }
    const uint32_t bpp = bits_per_pixel(fmt);
    const uint32_t tx = x & 7, ty = y & 7;
    static const uint8_t xl[8] = {0x00, 0x01, 0x04, 0x05, 0x10, 0x11, 0x14, 0x15}, yl[8] = {0x00, 0x02, 0x08, 0x0a, 0x20, 0x22, 0x28, 0x2a};
    const uint64_t pix = uint64_t(xl[tx] + yl[ty]) + uint64_t(x & ~7u) * 8 + uint64_t(y & ~7u) * w;
    if (bpp == 4) {
        if (pix / 2 >= size) return {0, 0, 0, 255};
        const uint32_t v = d[pix / 2] >> (4 * (pix & 1)) & 15;
        if (fmt == 10) return {e4(v), e4(v), e4(v), 255};
        return {0, 0, 0, e4(v)};  // A4
    }
    const uint64_t off = pix * bpp / 8;
    if (off + bpp / 8 > size) return {0, 0, 0, 255};
    const uint8_t* p = d + off;
    const uint32_t v16 = bpp == 16 ? p[0] | p[1] << 8 : 0;
    switch (fmt) {
        case 0: return {p[3], p[2], p[1], p[0]};
        case 1: return {p[2], p[1], p[0], 255};
        case 2: return {e5(v16 >> 11), e5(v16 >> 6 & 31), e5(v16 >> 1 & 31), uint8_t(v16 & 1 ? 255 : 0)};
        case 3: return {e5(v16 >> 11), e6(v16 >> 5 & 63), e5(v16 & 31), 255};
        case 4: return {e4(v16 >> 12), e4(v16 >> 8 & 15), e4(v16 >> 4 & 15), e4(v16 & 15)};
        case 5: return {p[1], p[1], p[1], p[0]};
        case 6: return {p[1], p[0], 0, 255};
        case 7: return {p[0], p[0], p[0], 255};
        case 8: return {0, 0, 0, p[0]};
        case 9: return {e4(p[0] >> 4), e4(p[0] >> 4), e4(p[0] >> 4), e4(p[0] & 15)};
        default: return {0, 0, 0, 255};
    }
}

}  // namespace ctrhle::pica
