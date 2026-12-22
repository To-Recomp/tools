// SPDX-License-Identifier: GPL-3.0-or-later
// PICA200: pixel formats, tiled surface addressing, GX memory fill / display transfer / texture copy, LCD framebuffer readback.
#include <algorithm>
#include <cstdio>
#include <cstring>

#include <chrono>

#include "pica_blit.hpp"

namespace ctrhle::pica {

uint32_t bytes_per_pixel(PixelFormat f) { return f == PixelFormat::RGBA8 ? 4 : f == PixelFormat::RGB8 ? 3 : 2; }

namespace {
inline uint8_t c5(uint32_t v) { return uint8_t(v << 3 | v >> 2); }
inline uint8_t c6(uint32_t v) { return uint8_t(v << 2 | v >> 4); }
inline uint8_t c4(uint32_t v) { return uint8_t(v << 4 | v); }
}  // namespace

Rgba decode_pixel(PixelFormat f, const uint8_t* p) {
    switch (f) {
        case PixelFormat::RGBA8: return {p[3], p[2], p[1], p[0]};
        case PixelFormat::RGB8: return {p[2], p[1], p[0], 255};
        case PixelFormat::RGB565: {
            const uint32_t v = p[0] | p[1] << 8;
            return {c5(v >> 11), c6(v >> 5 & 0x3F), c5(v & 0x1F), 255};
        }
        case PixelFormat::RGB5A1: {
            const uint32_t v = p[0] | p[1] << 8;
            return {c5(v >> 11), c5(v >> 6 & 0x1F), c5(v >> 1 & 0x1F), uint8_t((v & 1) ? 255 : 0)};
        }
        case PixelFormat::RGBA4: {
            const uint32_t v = p[0] | p[1] << 8;
            return {c4(v >> 12), c4(v >> 8 & 0xF), c4(v >> 4 & 0xF), c4(v & 0xF)};
        }
    }
    return {};
}

void encode_pixel(PixelFormat f, Rgba c, uint8_t* p) {
    switch (f) {
        case PixelFormat::RGBA8: p[0] = c.a, p[1] = c.b, p[2] = c.g, p[3] = c.r; break;
        case PixelFormat::RGB8: p[0] = c.b, p[1] = c.g, p[2] = c.r; break;
        case PixelFormat::RGB565: {
            const uint16_t v = uint16_t((c.r >> 3) << 11 | (c.g >> 2) << 5 | c.b >> 3);
            p[0] = uint8_t(v), p[1] = uint8_t(v >> 8);
            break;
        }
        case PixelFormat::RGB5A1: {
            const uint16_t v = uint16_t((c.r >> 3) << 11 | (c.g >> 3) << 6 | (c.b >> 3) << 1 | (c.a >> 7));
            p[0] = uint8_t(v), p[1] = uint8_t(v >> 8);
            break;
        }
        case PixelFormat::RGBA4: {
            const uint16_t v = uint16_t((c.r >> 4) << 12 | (c.g >> 4) << 8 | (c.b >> 4) << 4 | c.a >> 4);
            p[0] = uint8_t(v), p[1] = uint8_t(v >> 8);
            break;
        }
    }
}

uint32_t tiled_offset(uint32_t x, uint32_t y, uint32_t width, uint32_t bpp) {
    static const uint8_t xl[8] = {0x00, 0x01, 0x04, 0x05, 0x10, 0x11, 0x14, 0x15}, yl[8] = {0x00, 0x02, 0x08, 0x0a, 0x20, 0x22, 0x28, 0x2a};
    return ((xl[x & 7] + yl[y & 7] + (x & ~7u) * 8) + (y & ~7u) * width) * bpp;
}

Written blit_memory_fill(PhysicalMemory& mem_, const LogFn& log_, const MemoryFill& f) {
    if (f.end <= f.start) {
        log_("gpu: memory fill with an empty range ignored");
        return {};
    }
    const uint32_t n = f.end - f.start;
    std::vector<uint8_t> buf(n);
    if (f.fill24) {
        for (uint32_t i = 0; i + 3 <= n; i += 3) buf[i] = uint8_t(f.value), buf[i + 1] = uint8_t(f.value >> 8), buf[i + 2] = uint8_t(f.value >> 16);
    } else if (f.fill32) {
        for (uint32_t i = 0; i + 4 <= n; i += 4) std::memcpy(&buf[i], &f.value, 4);
    } else {
        for (uint32_t i = 0; i + 2 <= n; i += 2) buf[i] = uint8_t(f.value), buf[i + 1] = uint8_t(f.value >> 8);
    }
    if (!mem_.write(f.start, buf.data(), n)) log_("gpu: memory fill outside physical memory ignored");
    return {f.start, n};
}

Written blit_texture_copy(PhysicalMemory& mem_, const LogFn& log_, const TextureCopy& t) {
    const uint32_t size = t.size & ~15u;
    if (!size) {
        log_("gpu: texture copy of size 0 ignored (the hardware hangs)");
        return {};
    }
    const uint32_t in_gap = t.in_gap * 16, out_gap = t.out_gap * 16;
    const uint32_t in_w = in_gap == 0 ? size : t.in_width * 16, out_w = out_gap == 0 ? size : t.out_width * 16;
    if (!in_w || !out_w) {
        log_("gpu: texture copy with a zero line width ignored");
        return {};
    }
    uint32_t left = size, src = t.src, dst = t.dst, ri = in_w, ro = out_w;
    // copy in pieces bounded by the line ends of both sides
    std::vector<uint8_t> piece;
    while (left) {
        const uint32_t n = std::min({ri, ro, left});
        piece.resize(n);
        if (!mem_.read(src, piece.data(), n) || !mem_.write(dst, piece.data(), n)) {
            log_("gpu: texture copy outside physical memory stopped");
            return {};
        }
        src += n, dst += n, ri -= n, ro -= n, left -= n;
        if (!ri) ri = in_w, src += in_gap;
        if (!ro) ro = out_w, dst += out_gap;
    }
    return {t.dst, uint32_t(std::min<uint64_t>(uint64_t(dst) - t.dst, 0xFFFFFFFFu))};
}

Written display_transfer_extent(const DisplayTransfer& d) {
    const uint32_t flags = d.flags;
    const bool flip = flags & 1, linear_in = flags >> 1 & 1, crop = flags >> 2 & 1;
    const uint32_t ifmt_raw = flags >> 8 & 7, ofmt_raw = flags >> 12 & 7, scaling = flags >> 24 & 3;
    if (!d.in_width || !d.in_height || !d.out_width || !d.out_height || ifmt_raw > 4 || ofmt_raw > 4 || scaling > 2 || (linear_in && scaling)) return {};
    const uint32_t ob = bytes_per_pixel(PixelFormat(ofmt_raw));
    uint32_t dst = d.dst;
    if (flip && crop) dst += (d.in_width - d.out_width) * (d.out_height - 1) * ob;
    return {dst, (d.out_width >> (scaling ? 1 : 0)) * (d.out_height >> (scaling == 2 ? 1 : 0)) * ob};
}

Written blit_display_transfer(PhysicalMemory& mem_, const LogFn& log_, const DisplayTransfer& d) {
    const uint32_t flags = d.flags;
    const bool flip = flags & 1, linear_in = flags >> 1 & 1, crop = flags >> 2 & 1, no_swizzle = flags >> 5 & 1;
    const uint32_t ifmt_raw = flags >> 8 & 7, ofmt_raw = flags >> 12 & 7, scaling = flags >> 24 & 3;
    if (!d.in_width || !d.in_height || !d.out_width || !d.out_height || ifmt_raw > 4 || ofmt_raw > 4 || scaling > 2 || (linear_in && scaling)) {
        log_("gpu: display transfer with unsupported parameters ignored");
        return {};
    }
    const PixelFormat ifmt = PixelFormat(ifmt_raw), ofmt = PixelFormat(ofmt_raw);
    const uint32_t ib = bytes_per_pixel(ifmt), ob = bytes_per_pixel(ofmt);
    const uint32_t hs = scaling ? 1 : 0, vs = scaling == 2 ? 1 : 0;
    const uint32_t ow = d.out_width >> hs, oh = d.out_height >> vs;
    uint32_t dst = d.dst;
    if (flip && crop) dst += (d.in_width - d.out_width) * (d.out_height - 1) * ob;
    std::vector<uint8_t> in(size_t(d.in_width) * d.in_height * ib), out(size_t(ow) * oh * ob);
    if (!mem_.read(d.src, in.data(), uint32_t(in.size()))) {
        log_("gpu: display transfer source outside physical memory ignored");
        return {};
    }
    // the output is read first so that parts the transfer does not cover (a crop) keep their content
    mem_.read(dst, out.data(), uint32_t(out.size()));
    for (uint32_t y = 0; y < oh; y++) {
        for (uint32_t x = 0; x < ow; x++) {
            const uint32_t ix = x << hs, iy = y << vs, oy = flip ? oh - y - 1 : y;
            size_t so, dof;
            if (linear_in) {
                so = (size_t(ix) + size_t(iy) * d.in_width) * ib;
                dof = no_swizzle ? (size_t(x) + size_t(oy) * ow) * ob : tiled_offset(x, oy, ow, ob);
            } else {
                so = tiled_offset(ix, iy, d.in_width, ib);
                dof = no_swizzle ? tiled_offset(x, oy, ow, ob) : (size_t(x) + size_t(oy) * ow) * ob;
            }
            if (so + ib * (scaling == 2 ? 4 : scaling ? 2 : 1) > in.size() || dof + ob > out.size()) continue;
            Rgba c = decode_pixel(ifmt, &in[so]);
            if (scaling == 1) {
                const Rgba p = decode_pixel(ifmt, &in[so + ib]);
                c = {uint8_t((c.r + p.r) / 2), uint8_t((c.g + p.g) / 2), uint8_t((c.b + p.b) / 2), uint8_t((c.a + p.a) / 2)};
            } else if (scaling == 2) {
                const Rgba p1 = decode_pixel(ifmt, &in[so + ib]), p2 = decode_pixel(ifmt, &in[so + 2 * ib]), p3 = decode_pixel(ifmt, &in[so + 3 * ib]);
                c = {uint8_t((c.r + p1.r + p2.r + p3.r) / 4), uint8_t((c.g + p1.g + p2.g + p3.g) / 4), uint8_t((c.b + p1.b + p2.b + p3.b) / 4),
                     uint8_t((c.a + p1.a + p2.a + p3.a) / 4)};
            }
            encode_pixel(ofmt, c, &out[dof]);
        }
    }
    if (!mem_.write(dst, out.data(), uint32_t(out.size()))) log_("gpu: display transfer destination outside physical memory ignored");
    return {dst, uint32_t(out.size())};
}

bool read_lcd_framebuffer(PhysicalMemory& mem, uint32_t paddr, PixelFormat f, uint32_t stride, uint32_t width, uint32_t height, Image& out) {
    const uint32_t bpp = bytes_per_pixel(f);
    if (!width || !height || stride < height * bpp) return false;
    std::vector<uint8_t> raw(size_t(stride) * width);
    if (!mem.read(paddr, raw.data(), uint32_t(raw.size()))) return false;
    out.width = width, out.height = height;
    out.rgba.assign(size_t(width) * height * 4, 0);
    for (uint32_t x = 0; x < width; x++) {
        for (uint32_t y = 0; y < height; y++) {
            const Rgba c = decode_pixel(f, &raw[size_t(x) * stride + size_t(height - 1 - y) * bpp]);
            uint8_t* o = &out.rgba[(size_t(y) * width + x) * 4];
            o[0] = c.r, o[1] = c.g, o[2] = c.b, o[3] = 255;
        }
    }
    return true;
}

}  // namespace ctrhle::pica
