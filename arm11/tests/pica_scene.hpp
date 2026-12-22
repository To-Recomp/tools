// SPDX-License-Identifier: GPL-3.0-or-later
// Random but reproducible scenes for the software GPU: a command list of several draws, each with its own texture units, combiner stages, blending,
// depth, stencil, fog and scissor state, over meshes of small and large triangles with shared (indexed) vertices. Synthetic data only. Used by
// test_pica_scenes (the image must not depend on the number of threads) and by bench_pica (game-like load).
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "ctrhle/pica.hpp"

namespace pica_scene {

constexpr uint32_t B = 0x18000000;

struct Mem : ctrhle::pica::PhysicalMemory {
    std::vector<uint8_t> vram = std::vector<uint8_t>(0x400000);
    bool at(uint32_t p, uint32_t n, uint8_t*& h) {
        if (p < B || uint64_t(p) + n > uint64_t(B) + vram.size()) return false;
        h = &vram[p - B];
        return true;
    }
    bool read(uint32_t p, void* d, uint32_t n) override { uint8_t* h; return at(p, n, h) && (std::memcpy(d, h, n), true); }
    bool write(uint32_t p, const void* s, uint32_t n) override { uint8_t* h; return at(p, n, h) && (std::memcpy(h, s, n), true); }
};

struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 1) {}
    uint32_t next() {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        return uint32_t(s >> 16);
    }
    uint32_t below(uint32_t n) { return next() % n; }
    float unit() { return float(next() & 0xFFFFFF) / float(0x1000000); }
    float range(float a, float b) { return a + (b - a) * unit(); }
    bool chance(uint32_t percent) { return below(100) < percent; }
};

inline uint32_t f24(float f) {
    uint32_t b;
    std::memcpy(&b, &f, 4);
    if (!(b << 1)) return 0;
    return (b >> 31) << 23 | (((b >> 23 & 0xFF) - 127 + 63) & 0x7F) << 16 | (b >> 7 & 0xFFFF);
}
inline void cl(std::vector<uint32_t>& w, uint32_t id, std::initializer_list<uint32_t> v) {  // consecutive-write group
    std::vector<uint32_t> d(v);
    w.push_back(d[0]);
    w.push_back(id | 0xF0000u | uint32_t(d.size() - 1) << 20 | 1u << 31);
    for (size_t i = 1; i < d.size(); i++) w.push_back(d[i]);
    if ((d.size() - 1) & 1) w.push_back(0);
}
inline uint32_t mov(uint32_t d, uint32_t s) { return 0x13u << 26 | d << 21 | s << 12; }

constexpr uint32_t kColor = 0x0, kDepth = 0x80000, kVerts = 0x100000, kIndices = 0x140000, kTex = 0x200000, kColorB = 0x300000, kList = 0x3F0000;

struct SceneOptions {
    uint32_t width = 400, height = 240;
    int draws = 6;
    int triangles = 60;  // per draw
    bool big = true;     // some large triangles among the small ones
};

// Writes the scene's memory (target, textures, vertices) and returns its command list; run it with process_command_list(B + kList, bytes).
inline std::vector<uint32_t> build(Mem& m, uint64_t seed, const SceneOptions& o) {
    Rng r(seed);
    for (size_t i = 0; i < 0x100000; i++) m.vram[kColor + i] = uint8_t(r.next());  // the target and its depth start as noise
    for (size_t i = 0; i < 0x80000; i++) m.vram[kTex + i] = uint8_t(r.next() >> 3);
    for (size_t i = 0; i < 0x60000; i++) m.vram[kColorB + i] = uint8_t(r.next());  // a second target, which later draws may sample as a texture
    std::vector<uint32_t> w;
    const uint32_t cfmt = r.chance(70) ? 0 : r.chance(50) ? 2 : 3;      // RGBA8, RGB565 or RGB5A1 (numbering of the register)
    const uint32_t dfmt = r.chance(60) ? 2 : r.chance(50) ? 0 : 3;      // D24, D16, D24S8
    // shader: four outputs passed through
    cl(w, 0x2CB, {0});
    cl(w, 0x2CC, {mov(0, 0), mov(1, 1), mov(2, 2), mov(3, 3), 0x22u << 26});
    cl(w, 0x2D5, {0});
    cl(w, 0x2D6, {0xF | 0x1B << 5 | 0x1B << 14});
    cl(w, 0x2BA, {0});
    cl(w, 0x2BB, {0x3210});
    cl(w, 0x2BD, {0xF});
    cl(w, 0x4F, {4});
    cl(w, 0x50, {0 | 1 << 8 | 2 << 16 | 3 << 24, 8 | 9 << 8 | 10 << 16 | 11 << 24, 12 | 13 << 8 | 14 << 16 | 15 << 24, 22 | 23 << 8 | 0x1F << 16 | 0x1F << 24});
    cl(w, 0x41, {f24(float(o.width) / 2)});
    cl(w, 0x43, {f24(float(o.height) / 2)});
    cl(w, 0x4D, {f24(-1.0f), 0});
    cl(w, 0x68, {0});
    cl(w, 0x11E, {o.width | (o.height - 1) << 12});
    cl(w, 0x117, {cfmt << 16});
    cl(w, 0x116, {dfmt});
    cl(w, 0x11C, {(B + kDepth) >> 3});
    cl(w, 0x113, {0xF});
    cl(w, 0x115, {3});
    // vertex input: position, colour, two texture coordinate pairs, a third pair
    cl(w, 0x200, {(B + kVerts) >> 3});
    cl(w, 0x201, {0x7FFF});
    cl(w, 0x202, {3u << 28});
    cl(w, 0x203, {0, 0x3210, 0x4u << 28 | 56u << 16});
    cl(w, 0x25E, {0});
    for (int d = 0; d < o.draws; d++) {
        // mesh: clusters of eight vertices; triangles pick three of a cluster
        const int clusters = std::max(1, o.triangles / 6);
        std::vector<float> verts;
        std::vector<uint16_t> idx;
        for (int c = 0; c < clusters; c++) {
            const float cx = r.range(-1.1f, 1.1f), cy = r.range(-1.1f, 1.1f);
            const float rad = o.big && r.chance(8) ? r.range(0.6f, 2.5f) : r.range(0.02f, 0.25f);
            const float cw = r.range(0.6f, 3.0f), cz = r.range(-0.95f, -0.05f);
            for (int k = 0; k < 8; k++) {
                const float wv = cw * r.range(0.9f, 1.1f);
                const float vx = cx + rad * r.range(-1, 1), vy = cy + rad * r.range(-1, 1);
                const float v[14] = {vx * wv, vy * wv, (cz + r.range(-0.03f, 0.03f)) * wv, wv, r.unit(), r.unit(), r.unit(), r.chance(80) ? 1.0f : r.unit(),
                                     r.range(-0.5f, 1.5f), r.range(-0.5f, 1.5f), r.range(-0.5f, 1.5f), r.range(-0.5f, 1.5f), r.range(-0.5f, 1.5f), r.range(-0.5f, 1.5f)};
                verts.insert(verts.end(), v, v + 14);
            }
            for (int k = 0; k < 6; k++)
                for (int j = 0; j < 3; j++) idx.push_back(uint16_t(c * 8 + r.below(8)));
        }
        std::memcpy(&m.vram[kVerts], verts.data(), verts.size() * 4);
        std::vector<uint8_t> ib(idx.size() * 2);
        std::memcpy(ib.data(), idx.data(), ib.size());
        std::memcpy(&m.vram[kIndices], ib.data(), ib.size());
        cl(w, 0x227, {(kIndices - kVerts) | 1u << 31});

        cl(w, 0x11D, {(B + (r.chance(30) ? kColorB : kColor)) >> 3});  // some draws go to the second target: the first is stored, the second loaded
        cl(w, 0x6D, {r.chance(85) ? 1u : 0u});  // z-buffer or w-buffer depth map
        cl(w, 0x40, {r.chance(50) ? 0u : r.chance(50) ? 1u : 2u});  // culling
        // scissor
        if (r.chance(30)) {
            const uint32_t x1 = r.below(o.width / 2), y1 = r.below(o.height / 2), x2 = x1 + r.below(o.width / 2), y2 = y1 + r.below(o.height / 2);
            cl(w, 0x65, {r.chance(50) ? 3u : 1u, y1 << 16 | x1, y2 << 16 | x2});
        } else {
            cl(w, 0x65, {0, 0, 0});
        }
        // texture units
        uint32_t main_reg = 0;
        const uint32_t unit_regs[3] = {0x81, 0x91, 0x99}, fmt_regs[3] = {0x8E, 0x96, 0x9E};
        for (uint32_t u = 0; u < 3; u++) {
            if (!r.chance(u == 0 ? 80 : 40)) continue;
            main_reg |= 1u << u;
            const uint32_t fmt = r.chance(25) ? 12 : r.below(12), tw = 8u << r.below(4), th = 8u << r.below(4);
            const uint32_t levels = r.chance(40) ? 1 + r.below(3) : 0;  // extra mip levels
            const uint32_t params = (r.below(2) << 1) | (r.below(2) << 2) | (r.below(6) << 8) | (r.below(6) << 12) | (r.below(2) << 24);
            const uint32_t lod = (r.chance(30) ? r.below(0x300) : 0) | levels << 16 | (r.chance(20) ? r.below(2) << 24 : 0);
            const bool from_target = r.chance(20);  // sample the second render target
            cl(w, unit_regs[u], {r.next() & 0x00FFFFFF | 0xFF000000u, tw << 16 | th, params, lod, (B + (from_target ? kColorB : kTex + u * 0x20000 + r.below(4) * 0x1000)) >> 3});
            cl(w, fmt_regs[u], {from_target ? 0u : fmt});
        }
        cl(w, 0x80, {main_reg | (r.chance(30) ? 1u << 13 : 0u)});
        // combiner stages
        const uint32_t stage_reg[6] = {0xC0, 0xC8, 0xD0, 0xD8, 0xF0, 0xF8};
        const uint32_t nstage = 1 + r.below(4);
        for (uint32_t s = 0; s < 6; s++) {
            if (s >= nstage) {
                cl(w, stage_reg[s], {0x000F000F, 0, 0, 0, 0});
                continue;
            }
            const uint32_t srcs[8] = {0, 3, 4, 5, 13, 14, 15, 0};
            auto src3 = [&]() { return srcs[r.below(8)] | srcs[r.below(8)] << 4 | srcs[r.below(8)] << 8; };
            const uint32_t csrc = src3(), asrc = src3();
            const uint32_t cmod = r.chance(60) ? 0u : r.below(14), amod = r.chance(60) ? 0u : r.below(8);
            const uint32_t ops[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
            const uint32_t cop = ops[r.below(10)], aop = ops[r.below(10)];
            const uint32_t modreg = (cmod & 15) | (cmod & 15) << 4 | (r.below(14) & 15) << 8 | (amod & 7) << 12 | (amod & 7) << 16 | (r.below(8) & 7) << 20;
            cl(w, stage_reg[s], {csrc | asrc << 16, modreg, cop | aop << 16, r.next(), r.below(3) | r.below(3) << 16});
        }
        cl(w, 0xFD, {r.next()});
        cl(w, 0xE0, {(r.chance(70) ? 0u : r.chance(50) ? 1u : 5u) | (r.chance(30) ? 1u << 16 : 0u) | r.below(256) << 8});
        cl(w, 0xE1, {r.next() & 0xFFFFFF});
        cl(w, 0xE2, {r.below(0x4000)});
        cl(w, 0xE3, {r.below(0x4000)});
        cl(w, 0xE6, {0});
        for (int i = 0; i < 128; i += 8) {
            uint32_t e[8];
            for (int j = 0; j < 8; j++) e[j] = (uint32_t(std::lround((1.0f - float(i + j) / 160.0f) * 2047.0f)) & 0x7FF) << 13 | (r.below(64) & 0x1FFF);
            cl(w, 0xE8, {e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7]});
        }
        // output merger
        const bool blend = r.chance(60);
        cl(w, 0x100, {blend ? 1u << 8 : 0u});
        cl(w, 0x101, {r.below(5) | r.below(5) << 8 | r.below(15) << 16 | r.below(15) << 20 | r.below(15) << 24 | r.below(15) << 28});
        cl(w, 0x102, {r.below(16)});
        cl(w, 0x103, {r.next()});
        cl(w, 0x104, {r.chance(25) ? (1u | r.below(8) << 4 | r.below(256) << 8) : 0u});
        const bool stencil = dfmt == 3 && r.chance(50);
        cl(w, 0x105, {stencil ? (1u | r.below(8) << 4 | r.below(256) << 8 | r.below(256) << 16 | r.below(256) << 24) : 0u});
        cl(w, 0x106, {r.below(8) | r.below(8) << 4 | r.below(8) << 8});
        cl(w, 0x107, {(r.chance(90) ? 1u : 0u) | (r.chance(70) ? 1u + r.below(7) : 1u) << 4 | (r.chance(85) ? 0xFu : r.below(16)) << 8 | (r.chance(85) ? 1u : 0u) << 12});
        cl(w, 0x113, {r.chance(90) ? 0xFu : 0u});
        cl(w, 0x228, {uint32_t(idx.size())});
        cl(w, 0x22F, {1});
    }
    w.push_back(0);
    w.push_back(0);
    return w;
}

// FNV-1a of the target's colour and depth memory.
inline uint64_t hash_target(const Mem& m, const SceneOptions& o) {
    (void)o;
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < 0x100000; i++) h = (h ^ m.vram[kColor + i]) * 1099511628211ull;
    for (size_t i = 0; i < 0x60000; i++) h = (h ^ m.vram[kColorB + i]) * 1099511628211ull;
    return h;
}

}  // namespace pica_scene
