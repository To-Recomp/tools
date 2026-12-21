// SPDX-License-Identifier: GPL-3.0-or-later
// Y2R conversion: the fixed-point formula, plane layouts, output formats, rotation and 8x8 block order.
#include "check.hpp"
#include "ctrhle/y2r.hpp"

using namespace ctrhle::y2r;

namespace {

// With U = V = 128 the Rec 601 formula gives R = Y exactly and B = Y (G is one off: 129 at Y = 128): a good probe of the order of pixels.
Params probe(uint16_t w, uint16_t h) {
    Params p;
    p.input = Yuv422Indiv8, p.output = Rgb24, p.line_width = w, p.lines = h;
    return p;
}

struct Planes {
    std::vector<uint8_t> y, u, v;
};

Planes ramp(uint32_t w, uint32_t h, uint32_t chroma_div = 2) {
    Planes p;
    for (uint32_t i = 0; i < w * h; i++) p.y.push_back(uint8_t(i));
    p.u.assign(w * h / chroma_div, 128);
    p.v.assign(w * h / chroma_div, 128);
    return p;
}

void test_formula() {
    Params p = probe(8, 8);
    Planes pl = ramp(8, 8);
    auto out = convert(p, pl.y, pl.u, pl.v);
    CHECK_EQ(out.size(), size_t(8 * 8 * 3));
    for (uint32_t i = 0; i < 64; i++) {
        CHECK_EQ(out[i * 3 + 2], uint8_t(i));  // R is the last byte of a BGR triple
        CHECK_EQ(out[i * 3 + 0], uint8_t(i));  // B
    }
    CHECK_EQ(out[1], 1);  // G of Y = 0: 1 (rounding of the hardware formula)
    // saturation: full-scale Y with V at 255 clamps R, and U at 0 pulls B down
    Params q = probe(8, 8);
    Planes sat;
    sat.y.assign(64, 255), sat.u.assign(32, 0), sat.v.assign(32, 255);
    auto o2 = convert(q, sat.y, sat.u, sat.v);
    CHECK_EQ(o2[2], 255);
    CHECK(o2[0] < 40);
    // a scaling (limited range) set maps Y = 16 near black and Y = 235 near white
    Params lim = probe(8, 8);
    lim.coefficients = kStandardCoefficients[2];
    Planes l;
    l.y.assign(64, 16), l.u.assign(32, 128), l.v.assign(32, 128);
    CHECK(convert(lim, l.y, l.u, l.v)[2] <= 1);
    l.y.assign(64, 235);
    CHECK(convert(lim, l.y, l.u, l.v)[2] >= 254);
}

void test_chroma_layouts() {
    // 4:2:0: one chroma sample per 2x2 block. Left half U = 0, right half U = 255, B follows U.
    Params p = probe(8, 8);
    p.input = Yuv420Indiv8;
    Planes pl;
    pl.y.assign(64, 128);
    for (uint32_t y = 0; y < 4; y++)
        for (uint32_t x = 0; x < 4; x++) pl.u.push_back(x < 2 ? 0 : 255);
    pl.v.assign(16, 128);
    auto out = convert(p, pl.y, pl.u, pl.v);
    CHECK(out[0 * 3] < 20);     // pixel (0, 0) B small
    CHECK(out[7 * 3] > 235);    // pixel (7, 0) B large
    CHECK(out[(7 * 8 + 1) * 3] < 20);  // row 7, x = 1: still the left half
    // interleaved YUYV: the pair shares U and V
    Params q = probe(8, 8);
    q.input = Yuyv422Batch;
    std::vector<uint8_t> yuyv;
    for (uint32_t i = 0; i < 32; i++) yuyv.insert(yuyv.end(), {uint8_t(100 + i), uint8_t(i < 16 ? 0 : 255), uint8_t(101 + i), 128});
    auto o3 = convert(q, yuyv, {}, {});
    CHECK(o3[0] < 20);
    CHECK(o3[3] < 20);  // second pixel of the pair uses the same U
    // 16-bit input: only the low byte of each element counts
    Params r = probe(8, 8);
    r.input = Yuv422Indiv16;
    Planes wide;
    for (uint32_t i = 0; i < 64; i++) wide.y.insert(wide.y.end(), {uint8_t(i), 0xEE});
    for (uint32_t i = 0; i < 32; i++) wide.u.insert(wide.u.end(), {128, 0xEE}), wide.v.insert(wide.v.end(), {128, 0xEE});
    auto o4 = convert(r, wide.y, wide.u, wide.v);
    for (uint32_t i = 0; i < 64; i++) CHECK_EQ(o4[i * 3 + 2], uint8_t(i));
}

void test_output_formats() {
    Params p = probe(8, 8);
    Planes pl = ramp(8, 8);
    for (auto& v : pl.y) v = 200;
    p.alpha = 0x80;
    p.output = Rgb32;
    auto o = convert(p, pl.y, pl.u, pl.v);
    CHECK_EQ(o.size(), size_t(8 * 8 * 4));
    CHECK_EQ(o[0], 0x80);  // alpha first, then B, G, R
    CHECK_EQ(o[3], 200);
    p.output = Rgb565;
    o = convert(p, pl.y, pl.u, pl.v);
    CHECK_EQ(o.size(), size_t(8 * 8 * 2));
    CHECK_EQ(uint32_t(o[0] | o[1] << 8) >> 11, 200u >> 3);
    p.output = Rgb555;
    o = convert(p, pl.y, pl.u, pl.v);
    CHECK_EQ((o[0] | o[1] << 8) & 1, 1);  // alpha bit from 0x80
    CHECK_EQ(pixel_bytes(Rgb24), 3u);
}

void test_order() {
    // 16x8 linear: row-major pixels
    Params p = probe(16, 8);
    Planes pl = ramp(16, 8);
    auto lin = convert(p, pl.y, pl.u, pl.v);
    for (uint32_t i = 0; i < 128; i++) CHECK_EQ(lin[i * 3 + 2], uint8_t(i));
    // 180 degrees: the strip comes out reversed
    p.rotation = Rot180;
    auto rev = convert(p, pl.y, pl.u, pl.v);
    for (uint32_t i = 0; i < 128; i++) CHECK_EQ(rev[i * 3 + 2], uint8_t(127 - i));
    // 8x8 blocks: tiles in order, pixels in Morton order inside a tile
    Params b = probe(16, 8);
    b.alignment = Block8x8;
    auto blk = convert(b, pl.y, pl.u, pl.v);
    CHECK_EQ(blk.size(), lin.size());
    CHECK_EQ(blk[0 * 3 + 2], 0);                    // tile 0, pixel (0,0)
    CHECK_EQ(blk[1 * 3 + 2], 1);                    // Morton: (1,0) next
    CHECK_EQ(blk[2 * 3 + 2], 16);                   // then (0,1): index 16 in the 16-wide ramp
    CHECK_EQ(blk[3 * 3 + 2], 17);
    CHECK_EQ(blk[64 * 3 + 2], 8);                   // tile 1 starts at x = 8
    // 90 degrees turns each 8-pixel-wide strip on its own: the first output pixel is the bottom-left one
    Params r = probe(8, 8);
    r.rotation = Rot90;
    Planes q = ramp(8, 8);
    auto o90 = convert(r, q.y, q.u, q.v);
    CHECK_EQ(o90[2], 56);  // (x = 0, y = 7)
    CHECK_EQ(o90[3 + 2], 48);
    r.rotation = Rot270;
    auto o270 = convert(r, q.y, q.u, q.v);
    CHECK_EQ(o270[2], 7);  // (x = 7, y = 0)
    CHECK_EQ(o270[3 + 2], 15);
}

}  // namespace

int main() {
    test_formula();
    test_chroma_layouts();
    test_output_formats();
    test_order();
    return check_result();
}
