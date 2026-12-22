// SPDX-License-Identifier: GPL-3.0-or-later
#include "pica_texture.hpp"

#include <algorithm>
#include <cmath>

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

DecodedTexture::DecodedTexture(uint32_t fmt, uint32_t w, uint32_t h, uint32_t levels, const uint8_t* data, uint32_t size) : fmt_(fmt), data_(data), size_(size) {
    levels_.resize(levels);
    uint32_t offset = 0;
    for (uint32_t l = 0; l < levels; l++) {
        Level& L = levels_[l];
        L.w = std::max(w >> l, 1u), L.h = std::max(h >> l, 1u), L.offset = offset;
        L.tiles_x = (L.w + 7) / 8;
        const uint32_t tiles = L.tiles_x * ((L.h + 7) / 8);
        L.px.assign(size_t(L.w) * L.h, Rgba{});
        L.done.reset(new std::atomic<uint8_t>[tiles]());
        offset += texture_bytes(fmt, L.w, L.h);
    }
}

void DecodedTexture::decode_tile(Level& l, uint32_t level, uint32_t tile) {
    std::lock_guard<std::mutex> g(mu_);
    if (l.done[tile].load(std::memory_order_relaxed)) return;
    const uint32_t x0 = tile % l.tiles_x * 8, y0 = tile / l.tiles_x * 8;
    for (uint32_t y = y0; y < y0 + 8 && y < l.h; y++)
        for (uint32_t x = x0; x < x0 + 8 && x < l.w; x++)
            l.px[size_t(y) * l.w + x] = l.offset >= size_ ? Rgba{0, 0, 0, 255} : decode_texel(fmt_, data_ + l.offset, size_ - l.offset, l.w, x, y);
    (void)level;
    l.done[tile].store(1, std::memory_order_release);
}

Rgba DecodedTexture::texel(uint32_t level, uint32_t x, uint32_t y) {
    Level& l = levels_[level];
    const uint32_t tile = (y >> 3) * l.tiles_x + (x >> 3);
    if (!l.done[tile].load(std::memory_order_acquire)) decode_tile(l, level, tile);
    return l.px[size_t(y) * l.w + x];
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

uint32_t texture_chain_bytes(uint32_t fmt, uint32_t w, uint32_t h, uint32_t levels) {
    uint64_t n = 0;
    for (uint32_t l = 0; l < levels; l++) n += texture_bytes(fmt, std::max(w >> l, 1u), std::max(h >> l, 1u));
    return uint32_t(std::min<uint64_t>(n, 0x4000000));
}

namespace {
int32_t to_int(float f) {  // floor, saturating; NaN reads as 0 (no libm call: the build targets plain x86-64, where floorf is one)
    if (!(f == f)) return 0;
    if (f >= 2e9f) return 2000000000;
    if (f <= -2e9f) return -2000000000;
    int32_t i = int32_t(f);  // truncates toward zero
    return i - (float(i) > f);
}

struct Texel {
    float c[4];
};

// the texel of `level` (lw x lh texels) at integer position (x, y), y counting up from the bottom row; wrap modes decide what lies outside
Texel fetch(const TextureSampler& s, uint32_t level, uint32_t offset, int32_t lw, int32_t lh, int32_t x, int32_t y) {
    if (uint32_t(x) < uint32_t(lw) && uint32_t(y) < uint32_t(lh)) {  // inside: every wrap mode leaves the coordinate alone
        const Rgba c = s.cache ? s.cache->texel(level, uint32_t(x), uint32_t(lh - 1 - y)) : decode_texel(s.fmt, s.data + offset, s.size - offset, uint32_t(lw), uint32_t(x), uint32_t(lh - 1 - y));
        return {{float(c.r), float(c.g), float(c.b), float(c.a)}};
    }
    if ((s.wrap_s == 1 && (x < 0 || x >= lw)) || (s.wrap_s == 5 && x >= lw) || (s.wrap_t == 1 && (y < 0 || y >= lh)) || (s.wrap_t == 5 && y >= lh))
        return {{float(s.border.r), float(s.border.g), float(s.border.b), float(s.border.a)}};
    x = wrap_coord(s.wrap_s, x, lw);
    y = lh - 1 - wrap_coord(s.wrap_t, y, lh);
    const Rgba c = s.cache ? s.cache->texel(level, uint32_t(x), uint32_t(y)) : decode_texel(s.fmt, s.data + offset, s.size - offset, uint32_t(lw), uint32_t(x), uint32_t(y));
    return {{float(c.r), float(c.g), float(c.b), float(c.a)}};
}

Texel filtered(const TextureSampler& s, uint32_t level, bool linear, float u, float v) {
    uint32_t offset = 0;
    if (s.cache) {
        offset = s.cache->level_offset(level);
    } else {
        for (uint32_t l = 0; l < level; l++) offset += texture_bytes(s.fmt, std::max(s.w >> l, 1u), std::max(s.h >> l, 1u));
    }
    if (offset >= s.size) return {{0, 0, 0, 255}};
    const int32_t lw = int32_t(std::max(s.w >> level, 1u)), lh = int32_t(std::max(s.h >> level, 1u));
    const float fw = float(lw), fh = float(lh);
    if (!linear) return fetch(s, level, offset, lw, lh, to_int(u * fw), to_int(v * fh));
    // bilinear: the texel centres lie half a texel in from the edges
    const float sx = u * fw - 0.5f, sy = v * fh - 0.5f;
    const int32_t x0 = to_int(sx), y0 = to_int(sy);
    const float fx = sx - float(x0), fy = sy - float(y0);
    const Texel t00 = fetch(s, level, offset, lw, lh, x0, y0), t10 = fetch(s, level, offset, lw, lh, x0 + 1, y0), t01 = fetch(s, level, offset, lw, lh, x0, y0 + 1),
                t11 = fetch(s, level, offset, lw, lh, x0 + 1, y0 + 1);
    Texel r;
    for (int k = 0; k < 4; k++)
        r.c[k] = (t00.c[k] * (1 - fx) + t10.c[k] * fx) * (1 - fy) + (t01.c[k] * (1 - fx) + t11.c[k] * fx) * fy;
    return r;
}
}  // namespace

Rgba sample_texture(const TextureSampler& s, float u, float v, const float* grad) {
    float lod = s.lod_bias;
    if (grad) {
        const float fw = float(s.w), fh = float(s.h);
        const float rho2 = std::max(grad[0] * fw * (grad[0] * fw) + grad[1] * fh * (grad[1] * fh), grad[2] * fw * (grad[2] * fw) + grad[3] * fh * (grad[3] * fh));
        lod += rho2 > 0 ? 0.5f * std::log2(rho2) : -64.0f;
    }
    const bool magnify = !grad || lod <= 0;
    const bool linear = magnify ? s.mag_linear : s.min_linear;
    Texel t;
    if (s.max_level == 0 || !grad) {
        t = filtered(s, 0, linear, u, v);
    } else {
        const float l = std::clamp(lod, float(s.min_level), float(s.max_level));
        if (s.mip_linear) {
            const uint32_t l0 = uint32_t(l), l1 = std::min(l0 + 1, s.max_level);
            const float f = l - float(l0);
            const Texel a = filtered(s, l0, linear, u, v);
            if (f == 0 || l1 == l0) {
                t = a;
            } else {
                const Texel b = filtered(s, l1, linear, u, v);
                for (int k = 0; k < 4; k++) t.c[k] = a.c[k] * (1 - f) + b.c[k] * f;
            }
        } else {
            t = filtered(s, std::min(uint32_t(l + 0.5f), s.max_level), linear, u, v);
        }
    }
    // round half away from zero and clamp to a byte (what lround and clamp make of it; NaN and negatives are 0)
    auto q = [](float x) {
        if (!(x > 0)) return uint8_t(0);
        if (x >= 255.5f) return uint8_t(255);
        const int i = int(x);
        return uint8_t(i + (x - float(i) >= 0.5f));
    };
    return Rgba{q(t.c[0]), q(t.c[1]), q(t.c[2]), q(t.c[3])};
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
