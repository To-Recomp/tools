// SPDX-License-Identifier: GPL-3.0-or-later
// PICA200 GPU model: pixel codecs, GX fill/transfer/copy, ETC1, a triangle through the whole command-list path, PNG output.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <vector>

#include "check.hpp"
#include "ctrhle/pica.hpp"
#include "ctrhle/png.hpp"
#include "pica_texture.hpp"

using namespace ctrhle::pica;
using namespace ctrhle::pica::enc;

namespace {
struct Mem : PhysicalMemory {
    std::vector<uint8_t> vram = std::vector<uint8_t>(0x100000);
    bool at(uint32_t p, uint32_t n, uint8_t*& h) {
        if (p < 0x18000000 || uint64_t(p) + n > 0x18000000u + vram.size()) return false;
        h = &vram[p - 0x18000000];
        return true;
    }
    bool read(uint32_t p, void* d, uint32_t n) override { uint8_t* h; return at(p, n, h) && (std::memcpy(d, h, n), true); }
    bool write(uint32_t p, const void* s, uint32_t n) override { uint8_t* h; return at(p, n, h) && (std::memcpy(h, s, n), true); }
};
constexpr uint32_t B = 0x18000000;

uint32_t f24(float f) {
    uint32_t b;
    std::memcpy(&b, &f, 4);
    if (!(b << 1)) return 0;
    return (b >> 31) << 23 | (((b >> 23 & 0xFF) - 127 + 63) & 0x7F) << 16 | (b >> 7 & 0xFFFF);
}

void cl(std::vector<uint32_t>& w, uint32_t id, std::initializer_list<uint32_t> v) {  // consecutive-write group
    std::vector<uint32_t> d(v);
    w.push_back(d[0]);
    w.push_back(id | 0xF0000u | uint32_t(d.size() - 1) << 20 | 1u << 31);
    for (size_t i = 1; i < d.size(); i++) w.push_back(d[i]);
    if ((d.size() - 1) & 1) w.push_back(0);
}

void test_codecs() {
    uint8_t p[4];
    for (int f = 0; f < 5; f++) {
        encode_pixel(PixelFormat(f), Rgba{255, 0, 255, 255}, p);
        const Rgba c = decode_pixel(PixelFormat(f), p);
        CHECK(c.r == 255 && c.g == 0 && c.b == 255);
    }
    encode_pixel(PixelFormat::RGBA8, Rgba{1, 2, 3, 4}, p);
    CHECK(p[0] == 4 && p[1] == 3 && p[2] == 2 && p[3] == 1);
    CHECK_EQ(tiled_offset(1, 0, 16, 4), 4u);
    CHECK_EQ(tiled_offset(0, 1, 16, 4), 8u);
    CHECK_EQ(tiled_offset(8, 0, 16, 4), 256u);
    CHECK_EQ(tiled_offset(0, 8, 16, 4), 16u * 8 * 4);
}

void test_blits() {
    Mem m;
    Gpu g(m, [](const std::string&) {});
    g.memory_fill({B, B + 16, 0xAABBCCDD, false, true});
    CHECK_EQ(m.vram[0], 0xDD); CHECK_EQ(m.vram[3], 0xAA); CHECK_EQ(m.vram[12], 0xDD);
    g.memory_fill({B + 32, B + 38, 0x332211, true, false});
    CHECK_EQ(m.vram[32], 0x11); CHECK_EQ(m.vram[35], 0x11); CHECK_EQ(m.vram[34], 0x33);
    // texture copy with a gap: 16 bytes per line in, 32-byte lines out
    for (int i = 0; i < 32; i++) m.vram[0x100 + i] = uint8_t(i);
    g.texture_copy({B + 0x100, B + 0x200, 32, 1, 0, 1, 1});
    CHECK_EQ(m.vram[0x200 + 15], 15); CHECK_EQ(m.vram[0x200 + 32], 16);
    // display transfer: a tiled 8x8 RGBA8 surface to a linear RGB8 one, flipped; pixel (x, y) = (x, y, 0)
    for (uint32_t y = 0; y < 8; y++)
        for (uint32_t x = 0; x < 8; x++) encode_pixel(PixelFormat::RGBA8, Rgba{uint8_t(x), uint8_t(y), 0, 255}, &m.vram[0x1000 + tiled_offset(x, y, 8, 4)]);
    g.display_transfer({B + 0x1000, B + 0x2000, 8, 8, 8, 8, 1u | 1u << 12});
    uint8_t* o = &m.vram[0x2000 + (0 * 8 + 3) * 3];  // output row 0 = input row 7
    CHECK_EQ(o[2], 3); CHECK_EQ(o[1], 7); CHECK_EQ(o[0], 0);
}

void test_etc1() {
    uint8_t d[32] = {};
    d[7] = 0xFF;  // block 0: individual mode, both bases red 15, table 0, all indices 0: red + 2
    const Rgba c = decode_texel(12, d, 32, 8, 1, 2);
    CHECK(c.r == 255 && c.g == 2 && c.b == 2 && c.a == 255);
    const Rgba z = decode_texel(12, d, 32, 8, 5, 1);  // block 1 is all zero: black +2
    CHECK(z.r == 2 && z.g == 2);
}

// Draws a red triangle over the left part of an `n` x `n` target; `extra` appends commands (the fog setup of a test) before the draw. The depth map
// turns the vertices' z of -0.5 into `depth` (scale = -depth / 0.5 would be 2x, hence the scale is chosen for z = -0.5: depth = scale * -0.5).
void draw_triangle(Mem& m, Gpu& g, uint32_t n, float depth_scale, const std::function<void(std::vector<uint32_t>&)>& extra, const float* verts = nullptr) {
    // vertices: position + colour, covering the left half of a 16x16 target
    const float vtx[3][8] = {{-1, -1, -0.5f, 1, 1, 0, 0, 1}, {0, -1, -0.5f, 1, 1, 0, 0, 1}, {-1, 3, -0.5f, 1, 1, 0, 0, 1}};
    const uint32_t vtx_at = 0x40000, list_at = 0x50000;  // beyond the target of any size used here
    std::memcpy(&m.vram[vtx_at], verts ? verts : &vtx[0][0], sizeof vtx);
    std::vector<uint32_t> w;
    cl(w, 0x2CB, {0});  // shader: mov o0, v0; mov o1, v1; end
    cl(w, 0x2CC, {0x13u << 26 | 0u << 21 | 0 << 12, 0x13u << 26 | 1u << 21 | 1u << 12, 0x22u << 26});
    cl(w, 0x2D5, {0});
    cl(w, 0x2D6, {0xF | 0x1B << 5 | 0x1B << 14});
    cl(w, 0x2BA, {0});
    cl(w, 0x2BB, {0x10});
    cl(w, 0x2BD, {3});  // outputs o0 and o1
    cl(w, 0x4F, {2});
    cl(w, 0x50, {0 | 1 << 8 | 2 << 16 | 3 << 24, 8 | 9 << 8 | 10 << 16 | 11 << 24});
    cl(w, 0x41, {f24(float(n) / 2)});
    cl(w, 0x43, {f24(float(n) / 2)});
    cl(w, 0x4D, {f24(depth_scale), 0});
    cl(w, 0x68, {0});
    cl(w, 0x6D, {1});
    cl(w, 0x11E, {n | (n - 1) << 12});
    cl(w, 0x117, {0});
    cl(w, 0x11D, {(B >> 3)});
    cl(w, 0x113, {0xF});
    cl(w, 0x102, {3});
    cl(w, 0x107, {0xF00});
    cl(w, 0xC0, {0, 0, 0, 0, 0});  // stage 0: primary colour, replace
    for (uint32_t s : {0xC8u, 0xD0u, 0xD8u, 0xF0u, 0xF8u}) cl(w, s, {0x000F000F, 0, 0, 0, 0});
    cl(w, 0x200, {(B + vtx_at) >> 3});
    cl(w, 0x201, {0xFF});
    cl(w, 0x202, {0x10000000});
    cl(w, 0x203, {0, 0x10, 0x20200000});
    cl(w, 0x25E, {0});
    if (extra) extra(w);
    cl(w, 0x228, {3});
    cl(w, 0x22E, {1});
    w.push_back(0);
    w.push_back(0);
    CHECK(m.write(B + list_at, w.data(), uint32_t(w.size() * 4)));
    g.process_command_list(B + list_at, uint32_t(w.size() * 4));
}

// `n` x `n` target; the triangle covers the left part. From 128 on it is large enough for the rasterizer to split its rows between threads.
void test_triangle(uint32_t n) {
    Mem m;
    std::vector<std::string> logs;
    Gpu g(m, [&](const std::string& s) { logs.push_back(s); });
    draw_triangle(m, g, n, 1.0f, nullptr);
    CHECK_EQ(g.stats().draws, uint64_t(1));
    CHECK_EQ(g.stats().triangles, uint64_t(1));
    auto px = [&](uint32_t x, uint32_t y) { return decode_pixel(PixelFormat::RGBA8, &m.vram[tiled_offset(x, n - 1 - y, n, 4)]); };
    const Rgba in = px(n / 8, n / 3), out = px(n * 3 / 4, n / 3);
    CHECK(in.r == 255 && in.g == 0 && in.a == 255);
    CHECK(out.r == 0 && out.a == 0);
    // every pixel is either drawn or untouched, and the fragment count is the number of drawn pixels, whichever way the rows were shared out
    uint64_t drawn = 0;
    for (uint32_t y = 0; y < n; y++)
        for (uint32_t x = 0; x < n; x++) {
            const Rgba c = px(x, y);
            CHECK((c.r == 255 && c.a == 255) || (c.r == 0 && c.a == 0));
            drawn += c.a == 255;
        }
    CHECK_EQ(g.stats().fragments, drawn);
    // the triangle is 1 wide at the bottom edge of the screen and 0.5 wide at the top edge: 3/8 of the target, give or take the diagonal edge
    CHECK(drawn >= uint64_t(n) * n * 3 / 8 - n);
    CHECK(drawn <= uint64_t(n) * n * 3 / 8 + n);
}

// A triangle whose far vertices lie light years outside the screen (a vertex close to w = 0 does that to a floor plane): the coordinates in 28.4 fixed
// point and the edge functions made of them overflow 64 bits unless the triangle is clipped to a guard band first. Every pixel of the target is covered.
void test_huge_triangle() {
    const float vtx[3][8] = {{-3, -3, -0.5f, 1, 1, 0, 0, 1}, {3e9f, -3, -0.5f, 1, 1, 0, 0, 1}, {-3, 3e9f, -0.5f, 1, 1, 0, 0, 1}};
    for (const bool near : {false, true}) {
        float v[3][8];
        std::memcpy(v, vtx, sizeof v);
        if (near) v[1][3] = v[2][3] = 1e-4f;  // and w close to zero: x / w is 3e13
        Mem m;
        Gpu g(m, [](const std::string&) {});
        draw_triangle(m, g, 16, 1.0f, nullptr, &v[0][0]);
        CHECK_EQ(g.stats().draws, uint64_t(1));
        uint64_t drawn = 0;
        for (uint32_t y = 0; y < 16; y++)
            for (uint32_t x = 0; x < 16; x++) drawn += decode_pixel(PixelFormat::RGBA8, &m.vram[tiled_offset(x, 15 - y, 16, 4)]).a == 255;
        if (!near) CHECK_EQ(drawn, uint64_t(256));
        else CHECK(drawn > 0);  // the clipped part still reaches the screen; no crash and no stray writes are what is checked
        CHECK_EQ(g.stats().fragments, drawn);
    }
}

// ---- fog -------------------------------------------------------------------------------------------------------------------------------

// The colour of the pixel at the middle of the drawn part after a fogged draw of a red triangle whose depth map output is `depth`.
Rgba fogged_pixel(float depth, const std::function<void(std::vector<uint32_t>&)>& fog, std::vector<std::string>* logs = nullptr) {
    Mem m;
    Gpu g(m, [&](const std::string& s) {
        if (logs) logs->push_back(s);
    });
    const uint32_t n = 16;
    draw_triangle(m, g, n, -2.0f * depth, fog);  // z is -0.5: depth = scale * -0.5
    CHECK_EQ(g.stats().draws, uint64_t(1));
    return decode_pixel(PixelFormat::RGBA8, &m.vram[tiled_offset(n / 8, n - 1 - n / 3, n, 4)]);
}

uint32_t fixed11(float f) { return uint32_t(int32_t(std::lround(f * 2048.0f))) & 0xFFFF; }

void test_fog_linear() {
    // GPUREG_TEXENV_UPDATE_BUFFER (0xE0) mode 1, fog colour blue; factor = slope * depth + offset is the share of the fragment colour that stays
    auto setup = [](float slope, float offset, bool flip) {
        return [=](std::vector<uint32_t>& w) {
            cl(w, 0xE0, {1u | (flip ? 1u << 16 : 0)});
            cl(w, 0xE1, {0xFF0000});  // blue (red 0, green 0, blue 255)
            cl(w, 0xE2, {fixed11(slope), fixed11(offset)});
        };
    };
    Rgba c = fogged_pixel(0.5f, setup(-1.0f, 1.0f, false));  // factor 0.5
    CHECK(c.r >= 127 && c.r <= 129 && c.g == 0 && c.b >= 126 && c.b <= 128 && c.a == 255);
    c = fogged_pixel(0.25f, setup(-1.0f, 1.0f, false));  // factor 0.75
    CHECK(c.r >= 190 && c.r <= 192 && c.b >= 63 && c.b <= 65);
    c = fogged_pixel(0.25f, setup(-1.0f, 1.0f, true));  // flipped: depth 0.75, factor 0.25
    CHECK(c.r >= 63 && c.r <= 65 && c.b >= 190 && c.b <= 192);
    c = fogged_pixel(0.5f, setup(-4.0f, 1.0f, false));  // factor -1 is clamped: all fog colour
    CHECK(c.r == 0 && c.b == 255);
    c = fogged_pixel(0.5f, setup(4.0f, 0.0f, false));  // factor 2 is clamped: no fog
    CHECK(c.r == 255 && c.b == 0);
    // mode 0: the fog registers do nothing
    c = fogged_pixel(0.5f, [](std::vector<uint32_t>& w) { cl(w, 0xE1, {0xFF0000}); });
    CHECK(c.r == 255 && c.b == 0);
}

void test_fog_table() {
    // table entries: value 1.0 - i / 128 with difference -1/128, written through the index register and the data FIFO (8 registers, 16 writes of 8)
    auto entry = [](int i) {
        const uint32_t value = uint32_t(std::lround((1.0f - float(i) / 128.0f) * 2047.0f)) & 0x7FF;
        return (value << 13) | (uint32_t(int32_t(std::lround(-2048.0f / 128.0f))) & 0x1FFF);
    };
    auto setup = [&](bool flip) {
        return [=](std::vector<uint32_t>& w) {
            cl(w, 0xE0, {5u | (flip ? 1u << 16 : 0)});
            cl(w, 0xE1, {0xFF0000});  // blue fog colour (the triangle is red)
            cl(w, 0xE6, {0});
            for (int i = 0; i < 128; i += 8) cl(w, 0xE8, {entry(i), entry(i + 1), entry(i + 2), entry(i + 3), entry(i + 4), entry(i + 5), entry(i + 6), entry(i + 7)});
        };
    };
    auto blue = setup;
    Rgba c = fogged_pixel(0.5f, blue(false));  // index 64.0: factor 0.5
    CHECK(c.r >= 126 && c.r <= 129 && c.b >= 126 && c.b <= 129);
    c = fogged_pixel(0.0f, blue(false));  // index 0: factor 1, no fog
    CHECK(c.r == 255 && c.b == 0);
    c = fogged_pixel(1.0f, blue(false));  // index 128: the last entry plus its whole difference: factor about 0
    CHECK(c.r <= 4 && c.b >= 251);
    c = fogged_pixel(0.0f, blue(true));  // flipped: depth 0 reads as 1
    CHECK(c.r <= 4 && c.b >= 251);
    // between two entries the difference interpolates: depth 0.5 + 1/256 is index 64.5
    c = fogged_pixel(0.5f + 1.0f / 256.0f, blue(false));
    CHECK(c.r >= 124 && c.r <= 127);
    // an index write wraps and the FIFO continues from it: entry 3 and 4 rewritten as zero give full fog at depth 3.5 / 128
    c = fogged_pixel(3.5f / 128.0f, [&](std::vector<uint32_t>& w) {
        blue(false)(w);
        cl(w, 0xE6, {3});
        cl(w, 0xE8, {0, 0});
    });
    CHECK(c.r == 0 && c.b == 255);
    // fog mode 7 (gas) is reported, not applied
    std::vector<std::string> logs;
    c = fogged_pixel(0.5f, [](std::vector<uint32_t>& w) { cl(w, 0xE0, {7}); }, &logs);
    CHECK(c.r == 255);
    bool said = false;
    for (const auto& l : logs) said = said || l.find("gas") != std::string::npos;
    CHECK(said);
}

// ---- geometry shader ------------------------------------------------------------------------------------------------------------------

uint32_t fbits(float f) {
    uint32_t b;
    std::memcpy(&b, &f, 4);
    return b;
}
void clv(std::vector<uint32_t>& w, uint32_t id, const std::vector<uint32_t>& v) {
    w.push_back(v[0]);
    w.push_back(id | 0xF0000u | uint32_t(v.size() - 1) << 20 | 1u << 31);
    for (size_t i = 1; i < v.size(); i++) w.push_back(v[i]);
    if ((v.size() - 1) & 1) w.push_back(0);
}
// a shader unit's program (8 words per group, the unit's offset register auto-increments) and its identity operand descriptor
void upload(std::vector<uint32_t>& w, uint32_t unit, const std::vector<uint32_t>& prog) {
    for (size_t i = 0; i < prog.size(); i += 8) {
        std::vector<uint32_t> chunk;
        if (i == 0) chunk.push_back(0);
        for (size_t k = i; k < prog.size() && k < i + 8; k++) chunk.push_back(prog[k]);
        clv(w, unit + (i == 0 ? 0x1B : 0x1C), chunk);
    }
    cl(w, unit + 0x25, {0, desc(0xF, 0x1B, false, 0x1B)});
}
void uniform(std::vector<uint32_t>& w, uint32_t unit, uint32_t index, float x, float y, float z, float wv) {
    cl(w, unit + 0x10, {index | 1u << 31, fbits(wv), fbits(z), fbits(y), fbits(x)});
}
constexpr uint32_t xyzw = 0x1B;
constexpr uint32_t setemit(uint32_t id, bool prim, bool winding = false) { return 0x2Bu << 26 | id << 24 | uint32_t(prim) << 23 | uint32_t(winding) << 22; }
constexpr uint32_t emit_op = 0x2Au << 26, end_op = 0x22u << 26;
constexpr uint32_t mov(uint32_t dst, uint32_t src) { return fmt1(OP_MOV, dst, src, 0, 0); }
constexpr uint32_t ADDR_VERTS = B + 0x4000, ADDR_INDEX = B + 0x6000, ADDR_LIST = B + 0x8000;

struct Scene {
    Mem m;
    Gpu g{m, [](const std::string&) {}};
    std::vector<uint32_t> w;

    // 16x16 target, a vertex shader that passes position (v0 -> o0) and colour (v1 -> o1), vertex data at ADDR_VERTS (position and colour per vertex)
    explicit Scene(const std::vector<std::array<float, 8>>& verts) {
        std::memcpy(&m.vram[0x4000], verts.data(), verts.size() * 32);
        cl(w, 0x2CB, {0});
        cl(w, 0x2CC, {mov(0, 0), mov(1, 1), end_op});
        cl(w, 0x2D5, {0});
        cl(w, 0x2D6, {desc(0xF, xyzw, false, xyzw)});
        cl(w, 0x2BA, {0});
        cl(w, 0x2BB, {0x10});
        cl(w, 0x2BD, {3});
        cl(w, 0x4F, {2});
        cl(w, 0x50, {0 | 1 << 8 | 2 << 16 | 3 << 24, 8 | 9 << 8 | 10 << 16 | 11 << 24});
        cl(w, 0x41, {f24(8.0f)});
        cl(w, 0x43, {f24(8.0f)});
        cl(w, 0x4D, {f24(1.0f), 0});
        cl(w, 0x68, {0});
        cl(w, 0x6D, {1});
        cl(w, 0x11E, {16u | 15u << 12});
        cl(w, 0x117, {0});
        cl(w, 0x11D, {(B >> 3)});
        cl(w, 0x113, {0xF});
        cl(w, 0x102, {3});
        cl(w, 0x107, {0xF00});
        cl(w, 0xC0, {0, 0, 0, 0, 0});
        for (uint32_t s : {0xC8u, 0xD0u, 0xD8u, 0xF0u, 0xF8u}) cl(w, s, {0x000F000F, 0, 0, 0, 0});
        cl(w, 0x200, {ADDR_VERTS >> 3});
        cl(w, 0x201, {0xFF});
        cl(w, 0x202, {0x10000000});
        cl(w, 0x203, {0, 0x10, 0x20200000});
        cl(w, 0x25E, {0});
    }
    // geometry shader stage: `mode` 0 point, 1 variable primitive, 2 fixed primitive; the unit takes two attributes per vertex (position, colour)
    void geometry(uint32_t mode, uint32_t misc0, const std::vector<uint32_t>& prog, uint32_t inputs = 2) {
        cl(w, 0x244, {1});
        cl(w, 0x229, {2u | (mode == 1 ? 1u << 31 : 0)});
        cl(w, 0x24A, {1});
        cl(w, 0x251, {1});
        cl(w, 0x252, {misc0});
        cl(w, 0x25E, {3u << 8});
        cl(w, 0x289, {(inputs - 1) | 8u << 24});
        cl(w, 0x28A, {0});
        cl(w, 0x28B, {0x10});
        cl(w, 0x28D, {3});
        upload(w, 0x280, prog);
    }
    void draw(uint32_t count, bool indexed = false) {
        if (indexed) cl(w, 0x227, {0x2000u | 1u << 31});
        cl(w, 0x228, {count});
        cl(w, indexed ? 0x22F : 0x22E, {1});
        w.push_back(0);
        w.push_back(0);
        CHECK(m.write(ADDR_LIST, w.data(), uint32_t(w.size() * 4)));
        g.process_command_list(ADDR_LIST, uint32_t(w.size() * 4));
        w.clear();
    }
    Rgba px(uint32_t x, uint32_t y) { return decode_pixel(PixelFormat::RGBA8, &m.vram[tiled_offset(x, 15 - y, 16, 4)]); }
    int coverage() {
        int n = 0;
        for (uint32_t y = 0; y < 16; y++)
            for (uint32_t x = 0; x < 16; x++) n += px(x, y).a != 0;
        return n;
    }
};
const std::array<float, 8> red_at(float x, float y) { return {x, y, -0.5f, 1, 1, 0, 0, 1}; }

void test_gs_point_quad() {
    // one point becomes a quad of two triangles (c0..c3 are the corner offsets); the second triangle re-uses two vertices of the first
    auto program = [](bool flip) {
        return std::vector<uint32_t>{setemit(0, false), fmt1(OP_ADD, 0, 0x20, 0, 0), mov(1, 1), emit_op, setemit(1, false), fmt1(OP_ADD, 0, 0x21, 0, 0), mov(1, 1), emit_op,
                                     setemit(2, true), fmt1(OP_ADD, 0, 0x22, 0, 0), mov(1, 1), emit_op, setemit(0, true, flip), fmt1(OP_ADD, 0, 0x23, 0, 0), mov(1, 1), emit_op,
                                     end_op};
    };
    auto scene = [&](bool flip, uint32_t cull) {
        auto s = std::make_unique<Scene>(std::vector<std::array<float, 8>>{{0, 0, -0.5f, 1, 1, 0, 0, 1}});
        s->geometry(0, 0, program(flip));
        uniform(s->w, 0x280, 0, -1, -1, 0, 0);
        uniform(s->w, 0x280, 1, 1, -1, 0, 0);
        uniform(s->w, 0x280, 2, -1, 1, 0, 0);
        uniform(s->w, 0x280, 3, 1, 1, 0, 0);
        cl(s->w, 0x40, {cull});
        s->draw(1);
        return s;
    };
    auto q = scene(false, 0);
    CHECK_EQ(q->coverage(), 256);
    CHECK(q->px(1, 1).r == 255 && q->px(14, 14).r == 255 && q->px(1, 14).g == 0);
    CHECK_EQ(q->g.stats().draws, uint64_t(1));
    CHECK_EQ(q->g.stats().triangles, uint64_t(2));
    CHECK_EQ(q->g.stats().shader_invocations, uint64_t(2));  // the vertex shader once, the geometry shader once
    CHECK((q->g.geometry_shader().b >> 15 & 1) == 1);        // b15 is set after every invocation
    // The triangles of the quad have opposite orientations; FLAG_WINDING on the second makes them equal. With a face culling mode that keeps one
    // orientation, the unflipped quad is half drawn in both modes and the flipped one is all or nothing.
    const int a1 = scene(false, 1)->coverage(), a2 = scene(false, 2)->coverage();
    const int f1 = scene(true, 1)->coverage(), f2 = scene(true, 2)->coverage();
    CHECK(a1 > 100 && a1 < 156 && a2 > 100 && a2 < 156);
    CHECK((f1 == 256 && f2 == 0) || (f1 == 0 && f2 == 256));
}

void test_gs_point_narrow_input() {
    // A geometry shader that reads only the position (input of 1 attribute) behind a vertex shader that outputs position and colour (2): each vertex
    // is one run with its first attribute, the colour comes from a uniform. The draw used to be refused as "not a multiple".
    auto s = std::make_unique<Scene>(std::vector<std::array<float, 8>>{red_at(-0.5f, -0.5f), red_at(0.5f, 0.5f)});
    s->geometry(0, 0,
                {setemit(0, false), fmt1(OP_ADD, 0, 0x20, 0, 0), mov(1, 0x24), emit_op, setemit(1, false), fmt1(OP_ADD, 0, 0x21, 0, 0), mov(1, 0x24), emit_op,
                 setemit(2, true), fmt1(OP_ADD, 0, 0x22, 0, 0), mov(1, 0x24), emit_op, end_op},
                1);
    uniform(s->w, 0x280, 0, -0.25f, -0.25f, 0, 0);
    uniform(s->w, 0x280, 1, 0.25f, -0.25f, 0, 0);
    uniform(s->w, 0x280, 2, -0.25f, 0.25f, 0, 0);
    uniform(s->w, 0x280, 4, 0, 1, 0, 1);
    s->draw(2);
    CHECK_EQ(s->g.stats().geometry_runs, uint64_t(2));
    CHECK_EQ(s->g.stats().triangles, uint64_t(2));
    CHECK(s->g.stats().unsupported.empty());
    CHECK(s->px(2, 2).g == 255 && s->px(2, 2).r == 0 && s->px(10, 10).g == 255 && s->px(10, 10).r == 0);  // green from the uniform, not the vertices' red
    CHECK(s->px(5, 5).a == 0 && s->coverage() == 12);
}

void test_gs_fixed_primitive() {
    // three vertices per invocation arrive in the float uniforms from start index 0, two registers each (position, colour); the program passes
    // them on: the picture equals the plain triangle draw
    const std::vector<std::array<float, 8>> tri = {red_at(-1, -1), red_at(0, -1), red_at(-1, 3), red_at(1, -1), red_at(0, -1), red_at(1, 3)};
    Scene plain(tri);
    plain.draw(6);
    Scene gs(tri);
    gs.geometry(2, 2u | 2u << 8 | 1u << 12 | 0u << 16,
                {setemit(0, false), mov(0, 0x20), mov(1, 0x21), emit_op, setemit(1, false), mov(0, 0x22), mov(1, 0x23), emit_op, setemit(2, true), mov(0, 0x24), mov(1, 0x25), emit_op,
                 end_op});
    gs.draw(6);
    CHECK(plain.coverage() > 60);
    CHECK(std::equal(plain.m.vram.begin(), plain.m.vram.begin() + 0x400, gs.m.vram.begin()));  // the colour buffer, not the command lists
    CHECK_EQ(gs.g.stats().triangles, uint64_t(2));
    CHECK_EQ(gs.g.stats().shader_invocations, uint64_t(6 + 2));  // 6 vertex shader runs, 2 geometry shader runs
}

void test_gs_variable_primitive() {
    // the index buffer interleaves a vertex count with that many vertex indices; the first vertex (main) arrives with two registers, the others with
    // one. f0 holds the count; the program draws a triangle, and a second one when more than three vertices come.
    const std::vector<uint32_t> prog = {mov(0x10, 0x20 + 50), 0x2Eu << 26 | 4u << 24 | 4u << 21 | 0x20u << 12 | 0x10u << 7, setemit(0, false), mov(0, 0x21), mov(1, 0x22), emit_op,
                                        setemit(1, false), mov(0, 0x23), mov(1, 0x22), emit_op, setemit(2, true), mov(0, 0x24), mov(1, 0x22), emit_op,
                                        fmt2(OP_IFC, 19, 0, 2, 1, 0), setemit(1, true), mov(0, 0x25), mov(1, 0x22), emit_op, end_op};
    const std::vector<std::array<float, 8>> quad = {red_at(-1, -1), red_at(1, -1), red_at(1, 1), red_at(-1, 1)};
    auto run = [&](std::initializer_list<uint16_t> indices) {
        auto s = std::make_unique<Scene>(quad);
        std::vector<uint16_t> idx(indices);
        std::memcpy(&s->m.vram[0x6000], idx.data(), idx.size() * 2);
        s->geometry(1, 1, prog);
        uniform(s->w, 0x280, 50, 3.5f, 0, 0, 0);
        s->draw(uint32_t(idx.size()), true);
        return s;
    };
    const int half = run({3, 0, 1, 2})->coverage();
    CHECK(half > 100 && half < 156);
    CHECK_EQ(run({4, 0, 1, 2, 3})->coverage(), 256);
    auto both = run({3, 0, 1, 2, 4, 0, 1, 2, 3});
    CHECK_EQ(both->coverage(), 256);
    CHECK_EQ(both->g.stats().shader_invocations, uint64_t(4 + 2));  // seven vertices of which four distinct (the vertex shader runs once per distinct index), two batches
    CHECK_EQ(both->g.stats().triangles, uint64_t(3));
}

void test_output_mask_compaction() {
    // outputs o0 (position) and o3 (colour) are the only enabled ones: they arrive as the first and second entries of the output semantic map
    Scene s({red_at(-1, -1), red_at(3, -1), red_at(-1, 3)});
    cl(s.w, 0x2CB, {0});
    cl(s.w, 0x2CC, {mov(0, 0), mov(3, 1), end_op});
    cl(s.w, 0x2BD, {1u << 0 | 1u << 3});
    s.draw(3);
    CHECK_EQ(s.coverage(), 256);
    CHECK(s.px(8, 8).r == 255 && s.px(8, 8).g == 0);
}

void test_gs_unit_mirrors_constants() {
    // one binary for both stages: with VSH_COM_MODE bit 0 clear and the geometry stage off, the vertex unit's float, integer and boolean constants and its output
    // mask are also the geometry unit's; with the stage on (GEOSTAGE_CONFIG = 2) or the unit's own configuration (bit 0 set) they are not
    Scene s({red_at(0, 0)});
    s.w.clear();
    auto upload_consts = [&](float x, uint32_t mask, uint32_t b, uint32_t i0) {
        uniform(s.w, 0x2B0, 3, x, x + 1, x + 2, x + 3);
        cl(s.w, 0x2B0, {b});
        cl(s.w, 0x2B1, {i0});
        cl(s.w, 0x2BD, {mask});
    };
    auto run = [&] {
        s.w.push_back(0);
        s.w.push_back(0);
        s.m.write(ADDR_LIST, s.w.data(), uint32_t(s.w.size() * 4));
        s.g.process_command_list(ADDR_LIST, uint32_t(s.w.size() * 4));
        s.w.clear();
    };
    cl(s.w, 0x244, {0});
    cl(s.w, 0x229, {0});
    upload_consts(1, 0x5, 0x2A, 0x04030201);
    run();
    CHECK(s.g.geometry_shader().f[3][0] == 1.0f && s.g.geometry_shader().f[3][3] == 4.0f);
    CHECK_EQ(s.g.geometry_shader().b, uint16_t(0x2A));
    CHECK_EQ(s.g.geometry_shader().i[0][2], uint8_t(3));
    CHECK_EQ(s.g.reg(0x28D), 0x5u);
    cl(s.w, 0x229, {2});  // the geometry stage on: later vertex unit writes stay in the vertex unit
    upload_consts(10, 0x7, 0x15, 0x08070605);
    run();
    CHECK(s.g.vertex_shader().f[3][0] == 10.0f && s.g.geometry_shader().f[3][0] == 1.0f);
    CHECK(s.g.geometry_shader().b == 0x2A && s.g.geometry_shader().i[0][2] == 3 && s.g.reg(0x28D) == 0x5u);
    cl(s.w, 0x229, {0});
    cl(s.w, 0x244, {1});  // the geometry unit's own configuration
    upload_consts(20, 0x3, 0x11, 0x0C0B0A09);
    run();
    CHECK(s.g.vertex_shader().f[3][0] == 20.0f && s.g.geometry_shader().f[3][0] == 1.0f && s.g.reg(0x28D) == 0x5u);
}

void test_gs_unit_sharing() {
    // without the geometry unit's own configuration (VSH_COM_MODE bit 0) the vertex shader's code and swizzle data land in both units
    Scene s({red_at(0, 0)});
    s.w.clear();
    cl(s.w, 0x244, {0});
    cl(s.w, 0x2CB, {5});
    cl(s.w, 0x2CC, {0xABCD});
    cl(s.w, 0x2D5, {7});
    cl(s.w, 0x2D6, {0x1234});
    cl(s.w, 0x244, {1});
    cl(s.w, 0x2CB, {6});
    cl(s.w, 0x2CC, {0xBEEF});
    s.w.push_back(0);
    s.w.push_back(0);
    s.m.write(ADDR_LIST, s.w.data(), uint32_t(s.w.size() * 4));
    s.g.process_command_list(ADDR_LIST, uint32_t(s.w.size() * 4));
    CHECK_EQ(s.g.vertex_shader().program[5], 0xABCDu);
    CHECK_EQ(s.g.geometry_shader().program[5], 0xABCDu);
    CHECK_EQ(s.g.geometry_shader().swizzle[7], 0x1234u);
    CHECK_EQ(s.g.vertex_shader().program[6], 0xBEEFu);
    CHECK_EQ(s.g.geometry_shader().program[6], 0u);
}

// ---- texture filtering ----------------------------------------------------------------------------------------------------------------

// an I8 texture of w x h texels stored in 8x8 Morton tiles; `value(x, y)` with y counting from the top row
template <class F>
void put_i8(uint8_t* base, uint32_t w, uint32_t h, F value) {
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) base[tiled_offset(x, y, w, 1)] = uint8_t(value(x, y));
}

TextureSampler i8_sampler(const std::vector<uint8_t>& data, uint32_t w, uint32_t h) {
    TextureSampler s;
    s.fmt = 7, s.w = w, s.h = h;
    s.data = data.data(), s.size = uint32_t(data.size());
    return s;
}

void test_texture_filter() {
    // 8x8, texel (x, top row y) = 10 * x + y; the sampler's v counts up from the bottom row
    std::vector<uint8_t> t(64);
    put_i8(t.data(), 8, 8, [](uint32_t x, uint32_t y) { return 10 * x + y; });
    TextureSampler s = i8_sampler(t, 8, 8);
    // nearest: the centre of texel (3, top row 2)
    CHECK_EQ(sample_texture(s, 3.5f / 8, 5.5f / 8, nullptr).r, 32);
    // bilinear: halfway between texel columns 2 and 3 (and rows 2 and 3 from the top): the mean of 22, 23, 32, 33
    s.mag_linear = true;
    CHECK_EQ(sample_texture(s, 3.0f / 8, 5.0f / 8, nullptr).r, 28);
    CHECK_EQ(sample_texture(s, 3.5f / 8, 5.5f / 8, nullptr).r, 32);  // on a texel centre it is that texel
    // at the left edge: clamp repeats texel 0, repeat wraps to the last column, border mixes the border colour in
    CHECK_EQ(sample_texture(s, 0.0f, 7.5f / 8, nullptr).r, 0);
    s.wrap_s = 2;
    CHECK_EQ(sample_texture(s, 0.0f, 7.5f / 8, nullptr).r, 35);  // (70 + 0) / 2
    s.wrap_s = 1;
    s.border = Rgba{200, 0, 0, 255};
    CHECK_EQ(sample_texture(s, 0.0f, 7.5f / 8, nullptr).r, 100);  // (200 + 0) / 2
    // the magnification filter applies at a level of detail <= 0, the minification one above it
    TextureSampler f = i8_sampler(t, 8, 8);
    f.min_linear = true;                   // mag nearest, min linear
    const float one_texel[4] = {1.0f / 8, 0, 0, 1.0f / 8}, two_texels[4] = {2.0f / 8, 0, 0, 2.0f / 8};
    CHECK_EQ(sample_texture(f, 3.0f / 8, 5.0f / 8, one_texel).r, 32);  // lod 0: nearest
    CHECK_EQ(sample_texture(f, 3.0f / 8, 5.0f / 8, two_texels).r, 28);  // lod 1, no mip levels: linear on the base level
}

void test_texture_mipmaps() {
    // 8x8 of 200, 4x4 of 100, 2x2 of 50, 1x1 of 10 behind each other
    std::vector<uint8_t> t(64 + 16 + 4 + 1);
    put_i8(t.data(), 8, 8, [](uint32_t, uint32_t) { return 200; });
    put_i8(t.data() + 64, 4, 4, [](uint32_t, uint32_t) { return 100; });
    put_i8(t.data() + 80, 2, 2, [](uint32_t, uint32_t) { return 50; });
    t[84] = 10;
    CHECK_EQ(texture_chain_bytes(7, 8, 8, 4), 85u);
    TextureSampler s = i8_sampler(t, 8, 8);
    s.max_level = 3;
    auto at = [&](float texel_gradient) {
        const float g[4] = {texel_gradient / 8, 0, 0, texel_gradient / 8};
        return int(sample_texture(s, 0.5f, 0.5f, g).r);
    };
    CHECK_EQ(at(1.0f), 200);   // lod 0
    CHECK_EQ(at(2.0f), 100);   // lod 1
    CHECK_EQ(at(2.9f), 50);    // lod 1.54: the nearest level is 2
    CHECK_EQ(at(8.0f), 10);    // lod 3
    CHECK_EQ(at(64.0f), 10);   // beyond the last level
    s.max_level = 1;
    CHECK_EQ(at(8.0f), 100);   // limited to level 1
    s.max_level = 3, s.min_level = 2;
    CHECK_EQ(at(1.0f), 50);    // never finer than level 2
    s.min_level = 0, s.mip_linear = true;
    CHECK_EQ(at(2.0f), 100);
    CHECK_EQ(at(2.0f * 1.41421356f), 75);  // lod 1.5: halfway between levels 1 and 2
    s.lod_bias = 1.0f;
    CHECK_EQ(at(1.0f), 100);   // the bias moves lod 0 to level 1
}

// A quad over the 16x16 target textured with an 8x8 I8 ramp (texel value 32 * x): the texture is magnified 2x, so nearest repeats each texel in a pixel
// pair and linear interpolates between texel centres. Texture coordinates are a third vertex attribute.
std::unique_ptr<Scene> textured_quad(uint32_t param, float scale = 1.0f) {
    auto s = std::make_unique<Scene>(std::vector<std::array<float, 8>>{});
    s->w.clear();
    const float k = scale;
    const float quad[6][10] = {{-1, -1, -0.5f, 1, 1, 1, 1, 1, 0, 0}, {1, -1, -0.5f, 1, 1, 1, 1, 1, k, 0}, {1, 1, -0.5f, 1, 1, 1, 1, 1, k, k},
                               {-1, -1, -0.5f, 1, 1, 1, 1, 1, 0, 0}, {1, 1, -0.5f, 1, 1, 1, 1, 1, k, k}, {-1, 1, -0.5f, 1, 1, 1, 1, 1, 0, k}};
    std::memcpy(&s->m.vram[0x4000], quad, sizeof quad);
    put_i8(&s->m.vram[0x5000], 8, 8, [](uint32_t x, uint32_t) { return 32 * x; });
    auto& w = s->w;
    cl(w, 0x2CB, {0});
    cl(w, 0x2CC, {mov(0, 0), mov(1, 1), mov(2, 2), end_op});
    cl(w, 0x2D5, {0});
    cl(w, 0x2D6, {desc(0xF, xyzw, false, xyzw)});
    cl(w, 0x2BA, {0});
    cl(w, 0x2BB, {0x210});
    cl(w, 0x2BD, {7});
    cl(w, 0x4F, {3});
    cl(w, 0x50, {0 | 1 << 8 | 2 << 16 | 3 << 24, 8 | 9 << 8 | 10 << 16 | 11 << 24, 12 | 13 << 8 | 0x1F << 16 | 0x1F << 24});
    cl(w, 0x41, {f24(8.0f)});
    cl(w, 0x43, {f24(8.0f)});
    cl(w, 0x4D, {f24(1.0f), 0});
    cl(w, 0x68, {0});
    cl(w, 0x6D, {1});
    cl(w, 0x11E, {16u | 15u << 12});
    cl(w, 0x117, {0});
    cl(w, 0x11D, {(B >> 3)});
    cl(w, 0x113, {0xF});
    cl(w, 0x102, {3});
    cl(w, 0x107, {0xF00});
    cl(w, 0x80, {1});                 // texture unit 0 on
    cl(w, 0x81, {0, 8u | 8u << 16, param, 0, (B + 0x5000) >> 3});
    cl(w, 0x8E, {7});                 // I8
    cl(w, 0xC0, {3 | 3 << 16, 0, 0, 0, 0});  // stage 0: texture 0, replace
    for (uint32_t st : {0xC8u, 0xD0u, 0xD8u, 0xF0u, 0xF8u}) cl(w, st, {0x000F000F, 0, 0, 0, 0});
    cl(w, 0x200, {ADDR_VERTS >> 3});
    cl(w, 0x201, {0x7FF});
    cl(w, 0x202, {0x20000000});
    cl(w, 0x203, {0, 0x210, 0x30280000});
    cl(w, 0x25E, {0});
    s->draw(6);
    return s;
}

void test_texture_through_gpu() {
    const uint32_t wrap = 2u << 8 | 2u << 12;  // repeat both ways
    auto nearest = textured_quad(wrap);
    auto linear = textured_quad(wrap | 1u << 1);  // magnification filter linear
    CHECK_EQ(nearest->px(2, 8).r, 32);
    CHECK_EQ(nearest->px(3, 8).r, 32);
    CHECK_EQ(nearest->px(4, 8).r, 64);
    CHECK_EQ(linear->px(2, 8).r, 24);  // 0.25 texel left of the centre of texel 1: 32 - 8
    CHECK_EQ(linear->px(3, 8).r, 40);
    // only the minification filter linear: this draw magnifies (lod -1), so it stays nearest
    CHECK_EQ(textured_quad(wrap | 1u << 2)->px(2, 8).r, 32);
    // the texture repeated four times over the target: two texels per pixel, lod 1. Pixel 0 reads texel position 1.0: nearest gives texel 1, linear the
    // mean of texels 0 and 1
    CHECK_EQ(textured_quad(wrap, 4.0f)->px(0, 8).r, 32);
    CHECK_EQ(textured_quad(wrap | 1u << 2, 4.0f)->px(0, 8).r, 16);
    CHECK_EQ(textured_quad(wrap | 1u << 1, 4.0f)->px(0, 8).r, 32);  // magnification filter only: not used at lod 1
}

void test_png() {
    const uint8_t img[2 * 2 * 4] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    const auto p = ctrhle::encode_png(2, 2, img);
    CHECK(p.size() > 50 && p[1] == 'P' && p[2] == 'N' && p[3] == 'G');
    // IDAT: zlib header, one stored block with the filtered rows
    size_t i = 8 + 12 + 13 + 8;
    CHECK(p[i - 4] == 'I' && p[i - 3] == 'D');
    CHECK(p[i + 2] == 1);  // final stored block
    CHECK_EQ(p[i + 7], 0);  // filter byte of row 0
    CHECK(std::memcmp(&p[i + 8], img, 8) == 0);
}

// ---- where draws, triangles and fragments go (the exit summary's `gpu fate`) -------------------------------------------------------------

// One draw of the triangle (a, b, c) on the 16x16 target of `Scene`, after `setup` wrote more registers; returns the statistics.
template <class F>
Stats fate_of(const std::array<float, 8>& a, const std::array<float, 8>& b, const std::array<float, 8>& c, F setup) {
    Scene s({a, b, c});
    setup(s.w);
    s.draw(3);
    return s.g.stats();
}
void none(std::vector<uint32_t>&) {}
void check_partition(const Stats& st) {  // (no triangle here is split by clipping, which would count one triangle in as several)
    CHECK_EQ(st.triangles_in, st.tri_nonfinite + st.tri_clip_dropped + st.tri_degenerate + st.tri_culled + st.triangles);
    CHECK_EQ(st.fragments, st.frag_scissor + st.frag_alpha + st.frag_stencil + st.frag_depth + st.frag_no_color_write + st.frag_written);
}

void test_fate_counters() {
    const auto a = red_at(-1, -1), b = red_at(1, -1), c = red_at(-1, 1);  // the lower-left half of the target
    // drawn: every covered pixel is written, none black or transparent
    Stats st = fate_of(a, b, c, none);
    CHECK_EQ(st.draws_assembled, uint64_t(1));
    CHECK_EQ(st.triangles_in, uint64_t(1));
    CHECK(st.fragments > 100);
    CHECK_EQ(st.frag_written, st.fragments);
    CHECK_EQ(st.frag_written_black, uint64_t(0));
    check_partition(st);
    // the same triangle wound the other way: with one cull mode it is drawn, with the other it is culled (and the other way round for the swapped one)
    const uint64_t kept1 = fate_of(a, b, c, [](auto& w) { cl(w, 0x40, {1}); }).triangles, kept2 = fate_of(a, b, c, [](auto& w) { cl(w, 0x40, {2}); }).triangles;
    CHECK_EQ(kept1 + kept2, uint64_t(1));
    const Stats culled = fate_of(a, b, c, [&](auto& w) { cl(w, 0x40, {kept1 ? 2u : 1u}); });
    CHECK_EQ(culled.tri_culled, uint64_t(1));
    CHECK_EQ(culled.fragments, uint64_t(0));
    check_partition(culled);
    // a NaN coordinate
    const float nan = std::numeric_limits<float>::quiet_NaN();
    st = fate_of(a, b, {nan, 1, -0.5f, 1, 1, 0, 0, 1}, none);
    CHECK_EQ(st.tri_nonfinite, uint64_t(1));
    CHECK_EQ(st.fragments, uint64_t(0));
    // three points on a line
    st = fate_of(red_at(-1, -1), red_at(0, 0), red_at(1, 1), none);
    CHECK_EQ(st.tri_degenerate, uint64_t(1));
    // wholly outside the screen (x beyond +1)
    st = fate_of(red_at(2, -1), red_at(3, -1), red_at(2, 1), none);
    CHECK_EQ(st.tri_outside, uint64_t(1));
    // wholly behind the near plane (z + w < 0)
    st = fate_of({-1, -1, -3, 1, 1, 0, 0, 1}, {1, -1, -3, 1, 1, 0, 0, 1}, {-1, 1, -3, 1, 1, 0, 0, 1}, none);
    CHECK_EQ(st.tri_clip_dropped, uint64_t(1));
    CHECK_EQ(st.triangles_clipped, uint64_t(1));
    // inside a point-sized sliver between pixel centres: covers no pixel
    st = fate_of(red_at(-1, -1), red_at(-1 + 1.0f / 64, -1), red_at(-1, -1 + 1.0f / 64), none);
    CHECK_EQ(st.tri_no_coverage, uint64_t(1));
    check_partition(st);
    // alpha test that never passes (func 0 = never)
    st = fate_of(a, b, c, [](auto& w) { cl(w, 0x104, {1}); });
    CHECK(st.frag_alpha > 100);
    CHECK_EQ(st.frag_alpha, st.fragments);
    CHECK_EQ(st.frag_written, uint64_t(0));
    // colour writes masked off
    st = fate_of(a, b, c, [](auto& w) { cl(w, 0x113, {0}); });
    CHECK_EQ(st.frag_no_color_write, st.fragments);
    CHECK(st.fragments > 100);
    // scissor excluding the whole target
    st = fate_of(a, b, c, [](auto& w) { cl(w, 0x65, {1}); cl(w, 0x66, {0}); cl(w, 0x67, {15u | 15u << 16}); });
    CHECK_EQ(st.frag_scissor, st.fragments);
    CHECK(st.fragments > 100);
    check_partition(st);
    // output written black (a colour of 0 blended in): counted as written and as black
    st = fate_of(red_at(-1, -1), red_at(1, -1), red_at(-1, 1), none);
    CHECK_EQ(st.frag_written_black, uint64_t(0));
    st = fate_of({-1, -1, -0.5f, 1, 0, 0, 0, 1}, {1, -1, -0.5f, 1, 0, 0, 0, 1}, {-1, 1, -0.5f, 1, 0, 0, 0, 1}, none);
    CHECK_EQ(st.frag_written_black, st.frag_written);
    CHECK(st.frag_written > 100);
}

// A GX memory fill that clears the buffers a draw has just used: the model must not paint its cached copy of them back (the title clears its depth
// buffer with a fill between two draws of the same scene; the second draw showed only where it was nearer than the first)
void test_fill_between_draws() {
    static constexpr uint32_t depth_at = B + 0x10000;  // static: MSVC wants constexpr locals captured by the lambdas below
    auto setup = [](std::vector<uint32_t>& w) {
        cl(w, 0x116, {3});                   // D24S8
        cl(w, 0x11C, {depth_at >> 3});
        cl(w, 0x115, {3});                   // depth writes allowed
        cl(w, 0x107, {1 | 5 << 4 | 1 << 12 | 0xF << 8});  // depth test on, LEQUAL, write, colour channels
    };
    const auto tri = [](float z, float r, float g) {
        return std::vector<std::array<float, 8>>{{-1, -1, z, 1, r, g, 0, 1}, {1, -1, z, 1, r, g, 0, 1}, {-1, 1, z, 1, r, g, 0, 1}};
    };
    Scene s(tri(0.2f, 1, 0));
    s.g.memory_fill({depth_at, depth_at + 1024, 0x00FFFFFF, false, true});
    setup(s.w);
    s.draw(3);
    CHECK(s.px(2, 2).r == 255 && s.px(2, 2).g == 0);  // the first draw: red
    s.g.memory_fill({B, B + 1024, 0, false, true});
    s.g.memory_fill({depth_at, depth_at + 1024, 0x00FFFFFF, false, true});
    CHECK_EQ(s.px(2, 2).a, 0);                          // memory is clear now
    const auto green = tri(0.8f, 0, 1);                  // farther than the first draw: only visible when the depth buffer was cleared
    std::memcpy(&s.m.vram[0x4000], green.data(), green.size() * 32);
    s.draw(3);
    CHECK(s.px(2, 2).r == 0 && s.px(2, 2).g == 255 && s.px(2, 2).a == 255);
    // a display transfer into the colour buffer is picked up too
    for (uint32_t i = 0; i < 16 * 16; i++) encode_pixel(PixelFormat::RGBA8, Rgba{0, 0, 255, 255}, &s.m.vram[0x20000 + i * 4]);
    s.g.display_transfer({B + 0x20000, B, 16, 16, 16, 16, 1u << 1 | 1u << 5});  // linear in, no swizzle: a plain copy
    const auto red = tri(0.9f, 1, 0);
    std::memcpy(&s.m.vram[0x4000], red.data(), red.size() * 32);
    s.g.memory_fill({depth_at, depth_at + 1024, 0x00FFFFFF, false, true});
    s.draw(3);
    CHECK(s.px(2, 2).r == 255 && s.px(2, 2).g == 0);
    CHECK(s.px(14, 2).b == 255);  // outside the triangle the blue the transfer wrote is still there
}
}  // namespace

int main() {
    test_codecs();
    test_blits();
    test_etc1();
    test_triangle(16);
    test_huge_triangle();
    test_fog_linear();
    test_fog_table();
    test_triangle(128);
    test_gs_point_quad();
    test_gs_point_narrow_input();
    test_gs_fixed_primitive();
    test_gs_variable_primitive();
    test_gs_unit_sharing();
    test_gs_unit_mirrors_constants();
    test_output_mask_compaction();
    test_texture_filter();
    test_texture_mipmaps();
    test_texture_through_gpu();
    test_png();
    test_fate_counters();
    test_fill_between_draws();
    return check_result();
}
