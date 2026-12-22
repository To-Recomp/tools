// SPDX-License-Identifier: GPL-3.0-or-later
// Hand-built PICA200 scenes for comparing the software model with the host GPU backend: a pass-through vertex shader, a target of the usual size, meshes of
// triangles with a colour and a texture coordinate per vertex, and helpers for the fragment state (combiners, blending, depth, stencil, fog, scissor).
// Synthetic data only.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "ctrhle/gpu_backend.hpp"
#include "ctrhle/pica.hpp"
#include "pica_scene.hpp"

#ifdef CTRHLE_HAVE_GL
#include "ctrhle/pica_gl.hpp"
#endif

namespace glscene {

using namespace pica_scene;
using ctrhle::pica::PixelFormat;
using ctrhle::pica::Rgba;

struct Vtx {
    float x, y, z, w;  // clip space
    float r, g, b, a;
    float u, v;
};

// Everything draws into 0x18000000 + kColor (400x240, row 0 at the bottom): a command list builder with the state the scenes share.
struct Scene {
    Mem mem;
    std::vector<uint32_t> w;
    uint32_t W = 400, H = 240, cfmt = 0, dfmt = 2;
    uint32_t color_addr = B + kColor, depth_addr = B + kDepth;
    uint32_t verts = 0;  // vertices written so far

    Scene() { std::memset(mem.vram.data(), 0, mem.vram.size()); }

    void emit(uint32_t id, std::initializer_list<uint32_t> v) { cl(w, id, v); }

    // the shader, the vertex input, the viewport and the target
    void setup() {
        emit(0x2CB, {0});
        emit(0x2CC, {mov(0, 0), mov(1, 1), mov(2, 2), 0x22u << 26});
        emit(0x2D5, {0});
        emit(0x2D6, {0xF | 0x1B << 5 | 0x1B << 14});
        emit(0x2BA, {0});
        emit(0x2BB, {0x210});
        emit(0x2BD, {0x7});
        emit(0x4F, {3});
        emit(0x50, {0 | 1 << 8 | 2 << 16 | 3 << 24, 8 | 9 << 8 | 10 << 16 | 11 << 24, 12 | 13 << 8 | 0x1F << 16 | 0x1F << 24, 0x1F1F1F1F});
        emit(0x41, {f24(float(W) / 2)});
        emit(0x43, {f24(float(H) / 2)});
        emit(0x4D, {f24(-1.0f), 0});
        emit(0x68, {0});
        emit(0x6D, {1});  // z-buffer
        emit(0x11E, {W | (H - 1) << 12});
        emit(0x117, {cfmt << 16});
        emit(0x116, {dfmt});
        emit(0x11C, {depth_addr >> 3});
        emit(0x11D, {color_addr >> 3});
        emit(0x113, {0xF});
        emit(0x115, {3});
        emit(0x200, {(B + kVerts) >> 3});
        emit(0x201, {0x7FF});
        emit(0x202, {2u << 28});
        emit(0x203, {0, 0x210, 3u << 28 | 40u << 16});
        emit(0x25E, {0});
        emit(0x40, {0});
        emit(0x65, {0, 0, 0});
        emit(0x80, {0});
        default_tev();
        emit(0xFD, {0});
        emit(0xE0, {0});
        emit(0x100, {0});
        emit(0x101, {0});
        emit(0x102, {3});
        emit(0x104, {0});
        emit(0x105, {0});
        emit(0x107, {0xF00 | 1u << 12});
    }

    // one combiner stage replaces the previous output with the primary colour; the rest pass
    void default_tev() {
        tev(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1);
        for (int s = 1; s < 6; s++) pass(s);
    }
    static uint32_t stage_reg(int s) {
        static const uint32_t r[6] = {0xC0, 0xC8, 0xD0, 0xD8, 0xF0, 0xF8};
        return r[s];
    }
    void pass(int s) { emit(stage_reg(s), {0x000F000F, 0, 0, 0, 0}); }
    // colour sources c0 c1 c2 and modifiers m0 m1 m2, alpha sources a0 a1 a2 and modifiers n0 n1 n2, operations, constant, scales
    void tev(int s, uint32_t c0, uint32_t c1, uint32_t c2, uint32_t m0, uint32_t m1, uint32_t m2, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t n0, uint32_t n1, uint32_t n2,
             uint32_t cop, uint32_t aop, uint32_t constant, uint32_t cscale, uint32_t ascale) {
        const auto sc = [](uint32_t v) { return v == 4 ? 2u : v == 2 ? 1u : 0u; };
        emit(stage_reg(s), {c0 | c1 << 4 | c2 << 8 | a0 << 16 | a1 << 20 | a2 << 24, m0 | m1 << 4 | m2 << 8 | n0 << 12 | n1 << 16 | n2 << 20, cop | aop << 16, constant,
                            sc(cscale) | sc(ascale) << 16});
    }

    // a texture unit: `fmt` and size at `addr` (physical), nearest or bilinear, wrap modes (0 clamp, 1 border, 2 repeat, 3 mirror)
    void texture(int unit, uint32_t addr, uint32_t fmt, uint32_t tw, uint32_t th, bool linear, uint32_t wrap_s = 0, uint32_t wrap_t = 0, uint32_t levels = 0, uint32_t border = 0,
                 bool mip_linear = false) {
        static const uint32_t cfg[3] = {0x81, 0x91, 0x99}, fmtr[3] = {0x8E, 0x96, 0x9E};
        const uint32_t params = (linear ? 6u : 0u) | wrap_t << 8 | wrap_s << 12 | (mip_linear ? 1u << 24 : 0u);
        emit(cfg[unit], {border, tw << 16 | th, params, levels << 16, addr >> 3});
        emit(fmtr[unit], {fmt});
    }
    void units(uint32_t mask) { emit(0x80, {mask}); }

    // vertices to memory (the next draw reads them from the start), returns the count
    uint32_t put(const std::vector<Vtx>& v) {
        std::memcpy(&mem.vram[kVerts], v.data(), v.size() * sizeof(Vtx));
        verts = uint32_t(v.size());
        return verts;
    }
    void draw(uint32_t topology = 0) {
        emit(0x25E, {topology << 8});
        emit(0x228, {verts});
        emit(0x22E, {1});
    }
    void draw_indexed(const std::vector<uint16_t>& idx) {
        std::memcpy(&mem.vram[kIndices], idx.data(), idx.size() * 2);
        emit(0x227, {(kIndices - kVerts) | 1u << 31});
        emit(0x228, {uint32_t(idx.size())});
        emit(0x22F, {1});
    }
    // a screen-space rectangle (pixels) as a triangle list of two triangles at depth `z` (the depth range maps z = -w..0 to 1..0): w = 1
    std::vector<Vtx> rect(float x0, float y0, float x1, float y1, float z, Rgba c, float u0 = 0, float v0 = 0, float u1 = 1, float v1 = 1) const {
        auto ndc = [&](float px, float py, float u, float v) {
            return Vtx{px / float(W) * 2 - 1, py / float(H) * 2 - 1, z, 1, c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f, u, v};
        };
        const Vtx a = ndc(x0, y0, u0, v0), b = ndc(x1, y0, u1, v0), cc = ndc(x1, y1, u1, v1), d = ndc(x0, y1, u0, v1);
        return {a, b, cc, a, cc, d};
    }
    void fill_color(uint32_t value) {  // a GX memory fill of the colour buffer is the caller's job; this writes the memory directly
        for (uint32_t i = 0; i < W * H; i++) std::memcpy(&mem.vram[kColor + i * 4], &value, 4);
    }
    void finish() {
        w.push_back(0);
        w.push_back(0);
        std::memcpy(&mem.vram[kList], w.data(), w.size() * 4);
    }
};

// The target as a raster image (row 0 is the memory row h - 1), RGBA.
inline std::vector<Rgba> image(const Mem& m, uint32_t addr, PixelFormat f, uint32_t w, uint32_t h) {
    std::vector<Rgba> out(size_t(w) * h);
    const uint32_t bpp = ctrhle::pica::bytes_per_pixel(f);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) out[size_t(y) * w + x] = ctrhle::pica::decode_pixel(f, &m.vram[addr - B + ctrhle::pica::tiled_offset(x, h - 1 - y, w, bpp)]);
    return out;
}

struct Diff {
    size_t pixels = 0, exact = 0, within1 = 0, within2 = 0, over8 = 0, over8_off_edge = 0;
    int max = 0;
};
// Compares two images channel by channel. A pixel is "on an edge" when its neighbourhood in `ref` is not constant: the differences allowed there are the
// rasterizers' (fill rule, sub-pixel snapping), not the pipeline's.
inline Diff compare(const std::vector<Rgba>& ref, const std::vector<Rgba>& got, uint32_t w, uint32_t h, bool alpha = true) {
    Diff d;
    d.pixels = ref.size();
    auto same = [](const Rgba& a, const Rgba& b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; };
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            const Rgba &a = ref[size_t(y) * w + x], &b = got[size_t(y) * w + x];
            int m = std::max({std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)});
            if (alpha) m = std::max(m, std::abs(a.a - b.a));
            d.max = std::max(d.max, m);
            d.exact += m == 0, d.within1 += m <= 1, d.within2 += m <= 2;
            if (m > 8) {
                d.over8++;
                bool edge = false;
                for (int dy = -1; dy <= 1 && !edge; dy++)
                    for (int dx = -1; dx <= 1 && !edge; dx++) {
                        const int nx = int(x) + dx, ny = int(y) + dy;
                        if (nx < 0 || ny < 0 || nx >= int(w) || ny >= int(h)) continue;
                        edge = !same(ref[size_t(ny) * w + size_t(nx)], a);
                    }
                d.over8_off_edge += !edge;
            }
        }
    return d;
}

// Two GPUs on two memories running one command list: the software model and the host backend.
struct Pair {
    std::unique_ptr<Scene> scene;
    std::unique_ptr<Mem> gl_mem;
    std::unique_ptr<ctrhle::pica::Gpu> sw, gl;
    std::string log;
    bool have_gl = false;

    explicit Pair(std::unique_ptr<Scene> s, const std::function<std::unique_ptr<ctrhle::pica::GpuBackend>(const ctrhle::pica::GpuContext&, std::unique_ptr<ctrhle::pica::GpuBackend>&)>& factory)
        : scene(std::move(s)) {
        gl_mem = std::make_unique<Mem>();
        gl_mem->vram = scene->mem.vram;
        sw = std::make_unique<ctrhle::pica::Gpu>(scene->mem, [this](const std::string& l) { log += "sw: " + l + "\n"; });
        gl = std::make_unique<ctrhle::pica::Gpu>(*gl_mem, [this](const std::string& l) { log += "gl: " + l + "\n"; }, factory);
        have_gl = std::string(gl->backend_name()) == "gl";
    }
    // Runs the list on both and writes the host backend's surfaces back.
    void run() {
        scene->finish();
        const std::vector<uint8_t> list(scene->mem.vram.begin() + kList, scene->mem.vram.begin() + kList + scene->w.size() * 4);
        std::memcpy(&gl_mem->vram[kList], list.data(), list.size());
        sw->process_command_list(B + kList, uint32_t(list.size()));
        gl->process_command_list(B + kList, uint32_t(list.size()));
        gl->flush_to_memory(B, uint32_t(gl_mem->vram.size()));
    }
};

}  // namespace glscene
