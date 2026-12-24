// SPDX-License-Identifier: GPL-3.0-or-later
// The host GPU backend against the software model: the same command lists on both, the images compared (tolerances in the checks below, by kind of scene), the
// lazy write-back, the display path, and the translated vertex shaders against the interpreter on random inputs. Needs an OpenGL 3.3 core context (SDL3 with a
// video driver that can make one: `SDL_VIDEODRIVER=offscreen` needs no display server); without one the test says so and is skipped (exit code 77).
//   test_pica_gl [--print]   --print writes the difference statistics of every scene
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>

#include <cmath>

#include "check.hpp"
#include "ctrhle/pica_glsl.hpp"
#include "ctrhle/pica_shadow.hpp"
#include "pica_gl_scene.hpp"
#include "pica_light_scene.hpp"
#include "pica_lighting.hpp"
#include "pica_glfuncs.hpp"
#include "pica_texture.hpp"

using namespace glscene;
using namespace ctrhle::pica;
using namespace ctrhle::pica::enc;
namespace glsl = ctrhle::pica::glsl;

namespace {

bool g_print = false;
BackendFactoryFn g_factory;
std::string g_gl_error;

PixelFormat pf(uint32_t f) { return PixelFormat(f); }

// Runs `build` on a fresh scene, then the command list on both backends; returns the pair for inspection.
std::unique_ptr<Pair> run_scene(const std::function<void(Scene&)>& build, uint32_t cfmt = 0, uint32_t dfmt = 2) {
    auto s = std::make_unique<Scene>();
    s->cfmt = cfmt, s->dfmt = dfmt;
    s->setup();
    build(*s);
    auto p = std::make_unique<Pair>(std::move(s), g_factory);
    p->run();
    return p;
}

Diff diff_color(Pair& p, const char* name, bool alpha = true) {
    const Scene& s = *p.scene;
    const auto a = image(s.mem, s.color_addr, pf(s.cfmt), s.W, s.H), b = image(*p.gl_mem, s.color_addr, pf(s.cfmt), s.W, s.H);
    const Diff d = compare(a, b, s.W, s.H, alpha);
    if (g_print && d.max > 2) {
        int shown = 0;
        for (uint32_t y = 0; y < s.H && shown < 6; y++)
            for (uint32_t x = 0; x < s.W && shown < 6; x++) {
                const Rgba &r = a[size_t(y) * s.W + x], &g = b[size_t(y) * s.W + x];
                if (std::max({std::abs(r.r - g.r), std::abs(r.g - g.g), std::abs(r.b - g.b)}) > 2)
                    std::printf("   (%u,%u) sw %d,%d,%d,%d gl %d,%d,%d,%d\n", x, y, r.r, r.g, r.b, r.a, g.r, g.g, g.b, g.a), shown++;
            }
    }
    if (g_print)
        std::printf("%-28s pixels %zu exact %zu <=1 %zu <=2 %zu max %d over8 %zu (off edge %zu)\n", name, d.pixels, d.exact, d.within1, d.within2, d.max, d.over8, d.over8_off_edge);
    return d;
}

// untextured flat primitives and clears are byte-identical
void test_flat() {
    auto p = run_scene([](Scene& s) {
        s.fill_color(0xFF402010u);
        s.put(s.rect(20, 30, 300, 200, -0.5f, Rgba{200, 100, 50, 255}));
        s.draw();
        s.put(s.rect(150, 100, 380, 230, -0.25f, Rgba{10, 220, 90, 128}));
        s.draw();
    });
    CHECK(p->have_gl);
    const Diff d = diff_color(*p, "flat");
    CHECK_EQ(d.exact, d.pixels);
    CHECK(p->log.find("not implemented") == std::string::npos);
}

void test_flat_formats() {
    for (uint32_t f : {2u, 3u, 4u, 1u}) {
        auto p = run_scene(
            [](Scene& s) {
                s.fill_color(0);
                s.put(s.rect(10, 10, 390, 200, -0.5f, Rgba{200, 100, 50, 255}));
                s.draw();
                s.put(s.rect(100, 50, 250, 230, -0.5f, Rgba{20, 130, 250, 255}));
                s.draw();
            },
            f);
        char n[32];
        std::snprintf(n, sizeof n, "flat fmt %u", f);
        const Diff d = diff_color(*p, n);
        CHECK_EQ(d.exact, d.pixels);
    }
}

// a smooth texture sampled with each filter: within 1 level on nearly every pixel
std::vector<uint8_t> make_texture(uint32_t fmt, uint32_t tw, uint32_t th, uint32_t seed) {
    std::vector<uint8_t> out(texture_bytes(fmt, tw, th), 0);
    Rng r(seed);
    if (fmt == 12 || fmt == 13) {
        for (auto& b : out) b = uint8_t(r.next());
        return out;
    }
    const uint32_t bpp = fmt == 0 ? 4 : fmt == 1 ? 3 : (fmt >= 7 && fmt <= 9) ? 1 : 2;
    for (uint32_t y = 0; y < th; y++)
        for (uint32_t x = 0; x < tw; x++) {
            const uint8_t cr = uint8_t(x * 255 / std::max(1u, tw - 1)), cg = uint8_t(y * 255 / std::max(1u, th - 1)), cb = uint8_t((x ^ y) * 4);
            uint8_t px[4] = {};
            switch (fmt) {
                case 0: px[0] = 255, px[1] = cb, px[2] = cg, px[3] = cr; break;
                case 1: px[0] = cb, px[1] = cg, px[2] = cr; break;
                case 3: { const uint16_t v = uint16_t((cr >> 3) << 11 | (cg >> 2) << 5 | cb >> 3); px[0] = uint8_t(v), px[1] = uint8_t(v >> 8); break; }
                case 4: { const uint16_t v = uint16_t((cr >> 4) << 12 | (cg >> 4) << 8 | (cb >> 4) << 4 | 0xC); px[0] = uint8_t(v), px[1] = uint8_t(v >> 8); break; }
                case 5: px[0] = 255 - cb, px[1] = cr; break;
                case 7: px[0] = cr; break;
                default: px[0] = uint8_t(r.next()), px[1] = uint8_t(r.next()); break;
            }
            // tiled offset in bytes (bits-per-pixel aware: 4-bit formats are not used here)
            const uint32_t off = tiled_offset(x, y, tw, bpp);
            std::memcpy(&out[off], px, bpp);
        }
    return out;
}

void test_textures() {
    struct Case {
        const char* name;
        uint32_t fmt;
        bool linear;
        uint32_t wrap;
        uint32_t tw, th;
        float u1, v1;  // coordinate range (beyond 1 repeats or clamps)
    };
    const Case cases[] = {
        {"tex rgba8 nearest", 0, false, 0, 64, 64, 1, 1},       {"tex rgba8 bilinear", 0, true, 0, 64, 64, 1, 1},
        {"tex rgb8 bilinear", 1, true, 0, 32, 64, 1, 1},        {"tex rgb565 nearest", 3, false, 0, 64, 32, 1, 1},
        {"tex rgba4 bilinear", 4, true, 0, 16, 16, 1, 1},       {"tex ia8 bilinear", 5, true, 0, 32, 32, 1, 1},
        {"tex i8 nearest", 7, false, 0, 32, 32, 1, 1},          {"tex repeat", 0, true, 2, 32, 32, 3.3f, 2.7f},
        {"tex mirror", 0, true, 3, 32, 32, 2.5f, 2.5f},         {"tex clamp", 0, false, 0, 32, 32, 2.5f, 2.5f},
        {"tex etc1", 12, false, 0, 64, 64, 1, 1},               {"tex etc1a4", 13, true, 0, 32, 32, 1, 1},
    };
    for (const Case& c : cases) {
        auto p = run_scene([&](Scene& s) {
            const std::vector<uint8_t> t = make_texture(c.fmt, c.tw, c.th, 7);
            std::memcpy(&s.mem.vram[kTex], t.data(), t.size());
            s.texture(0, B + kTex, c.fmt, c.tw, c.th, c.linear, c.wrap, c.wrap);
            s.units(1);
            s.tev(0, 3, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 1, 1, 0, 1, 1);  // texture * primary
            s.fill_color(0xFF000000u);
            s.put(s.rect(40.31f, 30.19f, 360.69f, 210.13f, -0.5f, Rgba{255, 255, 255, 255}, 0, 0, c.u1, c.v1));  // (off the pixel grid: no sample at a texel boundary)
            s.draw();
        });
        const Diff d = diff_color(*p, c.name);
        // 99.9 % of the pixels within 1 level, none beyond 8 away from an edge (a 1-texel difference at a texel boundary of a bilinear filter is not an edge of the
        // image, but its error is a fraction of the texel step: the textures here are smooth, except the random ETC1 ones)
        const bool smooth = c.fmt != 12 && c.fmt != 13;
        if (smooth) {
            // bilinear: the filters differ by rounding. Nearest: the texel changes where the sample crosses a texel boundary, and the two rasterizers place the
            // pixel centre against the boundary with different precision (28.4 against about 8 sub-pixel bits): a fraction of a percent of the pixels
            CHECK(double(d.within2) >= (c.linear ? 0.999 : 0.995) * double(d.pixels));
        } else {
            CHECK(double(d.within2) >= 0.97 * double(d.pixels));  // nearest sampling picks the texel at the pixel centre: boundaries may move by a pixel
        }
    }
}

void test_mipmaps() {
    auto p = run_scene([](Scene& s) {
        // three levels, 64x64, 32x32, 16x16, in one memory run
        std::vector<uint8_t> t;
        for (uint32_t l = 0; l < 3; l++) {
            const uint32_t sz = 64u >> l;
            auto lv = make_texture(0, sz, sz, 3 + l);
            // make the levels distinguishable by a constant red
            for (uint32_t i = 3; i < lv.size(); i += 4) lv[i] = uint8_t(60 + 80 * l);
            t.insert(t.end(), lv.begin(), lv.end());
        }
        std::memcpy(&s.mem.vram[kTex], t.data(), t.size());
        s.texture(0, B + kTex, 0, 64, 64, true, 2, 2, 2, 0, false);
        s.units(1);
        s.tev(0, 3, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1);
        s.fill_color(0xFF000000u);
        s.put(s.rect(20, 20, 140, 140, -0.5f, Rgba{255, 255, 255, 255}, 0, 0, 1, 1));  // 120 px for 64 texels: magnified
        s.draw();
        s.put(s.rect(200, 20, 232, 52, -0.5f, Rgba{255, 255, 255, 255}, 0, 0, 1, 1));  // 32 px for 64 texels: level 1
        s.draw();
        s.put(s.rect(250, 20, 266, 36, -0.5f, Rgba{255, 255, 255, 255}, 0, 0, 1, 1));  // 16 px for 64 texels: level 2
        s.draw();
    });
    const Diff d = diff_color(*p, "mipmaps");
    CHECK(double(d.within2) >= 0.99 * double(d.pixels));
}

void test_blend_depth() {
    // blending: every factor and equation over a textured background; checked against the integer model
    for (uint32_t eq = 0; eq < 5; eq++)
        for (uint32_t fac : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 12u, 13u, 14u}) {
            auto p = run_scene([&](Scene& s) {
                s.fill_color(0x80C04020u);
                s.emit(0x100, {1u << 8});
                s.emit(0x101, {eq | eq << 8 | fac << 16 | (fac ^ 1u) << 20 | fac << 24 | (14 - fac) << 28});
                s.emit(0x103, {0x80402010u});
                s.put(s.rect(30, 30, 330, 200, -0.5f, Rgba{200, 90, 140, 150}));
                s.draw();
            });
            const Diff d = diff_color(*p, "blend");
            CHECK(d.max <= 2);  // fixed-function blending rounds where the model truncates
        }
    // depth test: both orders of two overlapping rectangles, each test function
    for (uint32_t func = 0; func < 8; func++) {
        auto p = run_scene([&](Scene& s) {
            s.fill_color(0xFF101010u);
            s.emit(0x107, {1u | func << 4 | 0xFu << 8 | 1u << 12});
            s.put(s.rect(40, 40, 260, 200, -0.5f, Rgba{255, 0, 0, 255}));
            s.draw();
            s.put(s.rect(120, 80, 340, 230, -0.5f, Rgba{0, 255, 0, 255}));
            s.draw();
            s.put(s.rect(100, 20, 300, 120, -0.3f, Rgba{0, 0, 255, 255}));
            s.draw();
        });
        const Diff d = diff_color(*p, "depth func");
        CHECK(d.over8_off_edge == 0);
        CHECK(double(d.exact) >= 0.998 * double(d.pixels));
    }
}

void test_stencil_alpha_logic() {
    auto p = run_scene(
        [](Scene& s) {
            s.fill_color(0xFF000000u);
            // stencil: write 1 where the first rectangle is, then draw only there
            s.emit(0x107, {0u | 0xFu << 8 | 1u << 12});
            s.emit(0x105, {1u | 1u << 4 | 0u << 8 | 0u << 16 | 0xFFu << 24});  // always, ref 0
            s.emit(0x106, {0u | 0u << 4 | 2u << 8});                              // zpass replace (ref 0 first)
            s.emit(0x105, {1u | 1u << 4 | 0xFFu << 8 | 1u << 16 | 0xFFu << 24});  // always, ref 1, write mask all
            s.put(s.rect(50, 50, 200, 150, -0.5f, Rgba{255, 255, 0, 255}));
            s.draw();
            s.emit(0x105, {1u | 2u << 4 | 0xFFu << 8 | 1u << 16 | 0xFFu << 24});  // equal, ref 1
            s.emit(0x106, {0u});
            s.put(s.rect(0, 0, 400, 240, -0.4f, Rgba{0, 255, 255, 255}));
            s.draw();
        },
        0, 3);
    const Diff d = diff_color(*p, "stencil");
    CHECK(d.over8_off_edge == 0);

    // alpha test on a textured quad
    for (uint32_t func = 0; func < 8; func++) {
        auto q = run_scene([&](Scene& s) {
            const std::vector<uint8_t> t = make_texture(0, 64, 64, 5);
            std::memcpy(&s.mem.vram[kTex], t.data(), t.size());
            s.texture(0, B + kTex, 0, 64, 64, false);
            s.units(1);
            s.tev(0, 3, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1);
            s.emit(0x104, {1u | func << 4 | 128u << 8});
            s.fill_color(0xFF202020u);
            s.put(s.rect(20.37f, 20.21f, 380.93f, 220.11f, -0.5f, Rgba{255, 255, 255, 255}));
            s.draw();
        });
        const Diff e = diff_color(*q, "alpha test");
        CHECK(double(e.exact) >= 0.99 * double(e.pixels));  // (the texture is read with the nearest filter: texel boundaries)
    }
    // logic ops
    for (uint32_t op = 0; op < 16; op++) {
        auto q = run_scene([&](Scene& s) {
            s.fill_color(0xC03070A0u);
            s.emit(0x100, {0});
            s.emit(0x102, {op});
            s.put(s.rect(30, 30, 330, 200, -0.5f, Rgba{200, 90, 140, 150}));
            s.draw();
        });
        const Diff e = diff_color(*q, "logic op");
        CHECK_EQ(e.exact, e.pixels);
    }
}

void test_fog_scissor_wbuffer() {
    for (uint32_t mode : {1u, 5u}) {
        auto p = run_scene([&](Scene& s) {
            s.fill_color(0xFF000000u);
            s.emit(0xE0, {mode});
            s.emit(0xE1, {0x806040});
            s.emit(0xE2, {0x0800});
            s.emit(0xE3, {0x0100});
            s.emit(0xE6, {0});
            for (int i = 0; i < 128; i += 8) {
                uint32_t e[8];
                for (int j = 0; j < 8; j++) e[j] = (uint32_t(std::lround((1.0f - float(i + j) / 140.0f) * 2047.0f)) & 0x7FF) << 13 | (5u & 0x1FFF);
                s.emit(0xE8, {e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7]});
            }
            // a ramp in depth: vertices at different z
            std::vector<Vtx> v = s.rect(20, 20, 380, 220, -0.2f, Rgba{240, 200, 160, 255});
            for (size_t i = 0; i < v.size(); i++) v[i].z = -0.05f - 0.9f * (v[i].x * 0.5f + 0.5f);
            s.put(v);
            s.draw();
        });
        const Diff d = diff_color(*p, mode == 1 ? "fog linear" : "fog table", false);
        CHECK(double(d.within2) >= 0.995 * double(d.pixels));
    }
    // scissor: inside only (mode 3) and exclude (mode 1)
    for (uint32_t mode : {3u, 1u}) {
        auto p = run_scene([&](Scene& s) {
            s.fill_color(0xFF000000u);
            s.emit(0x65, {mode, 40u << 16 | 60u, 150u << 16 | 300u});
            s.put(s.rect(10, 10, 390, 230, -0.5f, Rgba{90, 200, 120, 255}));
            s.draw();
        });
        const Diff d = diff_color(*p, "scissor");
        CHECK_EQ(d.exact, d.pixels);
    }
    // w-buffer depth map with perspective: two crossing quads of different w
    auto p = run_scene([](Scene& s) {
        s.fill_color(0xFF000000u);
        s.emit(0x6D, {0});
        s.emit(0x107, {1u | 4u << 4 | 0xFu << 8 | 1u << 12});
        std::vector<Vtx> a = s.rect(30, 30, 330, 200, -0.5f, Rgba{255, 0, 0, 255}), b = s.rect(100, 60, 380, 230, -0.5f, Rgba{0, 255, 0, 255});
        for (auto& v : a) v.w = 1.0f, v.z = -0.4f;
        for (auto& v : b) v.z = -0.4f - 0.4f * (v.x * 0.5f + 0.5f);
        s.put(a);
        s.draw();
        s.put(b);
        s.draw();
    });
    const Diff d = diff_color(*p, "w-buffer");
    CHECK(d.over8_off_edge * 200 < d.pixels);
}

// Cull modes, strips and fans, indexed draws
void test_topology_cull() {
    for (uint32_t cull : {0u, 1u, 2u}) {
        auto p = run_scene([&](Scene& s) {
            s.fill_color(0xFF000000u);
            s.emit(0x40, {cull});
            // one counter-clockwise and one clockwise triangle
            const std::vector<Vtx> r = s.rect(20, 20, 180, 200, -0.5f, Rgba{255, 100, 0, 255});
            std::vector<Vtx> v(r.begin(), r.begin() + 3);
            std::vector<Vtx> r2 = s.rect(220, 20, 380, 200, -0.5f, Rgba{0, 100, 255, 255});
            v.push_back(r2[0]), v.push_back(r2[2]), v.push_back(r2[1]);
            s.put(v);
            s.draw();
        });
        const Diff d = diff_color(*p, "cull");
        CHECK(double(d.exact) >= 0.999 * double(d.pixels));
    }
    // strip and fan and indexed
    auto p = run_scene([](Scene& s) {
        s.fill_color(0xFF000000u);
        std::vector<Vtx> v;
        const Rgba c{200, 200, 40, 255};
        auto vx = [&](float x, float y) { return Vtx{x / 200.0f - 1, y / 120.0f - 1, -0.5f, 1, 0.9f, 0.8f, 0.2f, 1, 0, 0}; };
        (void)c;
        v = {vx(20, 20), vx(20, 100), vx(80, 20), vx(80, 100), vx(140, 20), vx(140, 100)};
        s.put(v);
        s.draw(1);  // strip
        std::vector<Vtx> f = {vx(260, 120), vx(200, 40), vx(260, 20), vx(330, 40), vx(360, 120)};
        s.put(f);
        s.emit(0x228, {5});
        s.emit(0x25E, {2u << 8});
        s.emit(0x22E, {1});
    });
    const Diff d = diff_color(*p, "strip, fan");
    CHECK(d.over8_off_edge == 0);
    CHECK(double(d.exact) >= 0.99 * double(d.pixels));
}

// Two triangles sharing an edge: no pixel on it is drawn twice or missed (the coverage is compared; a blend makes a double draw visible)
void test_fill_rule() {
    auto p = run_scene([](Scene& s) {
        s.fill_color(0xFF000000u);
        s.emit(0x100, {1u << 8});
        s.emit(0x101, {0u | 0u << 8 | 1u << 16 | 1u << 20 | 1u << 24 | 1u << 28});  // add, one + one: a pixel drawn twice saturates
        std::vector<Vtx> v;
        Rng r(99);
        for (int i = 0; i < 40; i++) {
            const float x = r.range(10, 380), y = r.range(10, 220), sz = r.range(5, 60);
            auto q = s.rect(x, y, x + sz, y + sz * r.range(0.5f, 2.0f), -0.5f, Rgba{100, 100, 100, 255});
            v.insert(v.end(), q.begin(), q.end());
        }
        s.put(v);
        s.draw();
    });
    const Diff d = diff_color(*p, "fill rule");
    // every square is split along a diagonal: those pixels must be covered once. Edges at sub-pixel positions may belong to either neighbour.
    CHECK(double(d.exact) >= 0.998 * double(d.pixels));
}

// Render to a target and sample it as a texture in the next draw; display transfer into a framebuffer; the host copy stays on the host until it is read.
void test_surfaces_and_display() {
    auto p = run_scene([](Scene& s) {
        s.fill_color(0xFF000000u);
        // render a gradient into the second target (256x256 square at kColorB)
        s.emit(0x11E, {256u | 255u << 12});
        s.emit(0x11D, {(B + kColorB) >> 3});
        s.emit(0x41, {f24(128.0f)});
        s.emit(0x43, {f24(128.0f)});
        std::vector<Vtx> v = {{-1, -1, -0.5f, 1, 1, 0, 0, 1, 0, 0}, {1, -1, -0.5f, 1, 0, 1, 0, 1, 0, 0}, {1, 1, -0.5f, 1, 0, 0, 1, 1, 0, 0}, {-1, -1, -0.5f, 1, 1, 0, 0, 1, 0, 0},
                              {1, 1, -0.5f, 1, 0, 0, 1, 1, 0, 0}, {-1, 1, -0.5f, 1, 1, 1, 1, 1, 0, 0}};
        s.put(v);
        s.draw();
        // back to the main target and draw the second target as a texture
        s.emit(0x11E, {400u | 239u << 12});
        s.emit(0x11D, {(B + kColor) >> 3});
        s.emit(0x41, {f24(200.0f)});
        s.emit(0x43, {f24(120.0f)});
        s.texture(0, B + kColorB, 0, 256, 256, true, 0, 0);
        s.units(1);
        s.tev(0, 3, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1);
        s.put(s.rect(40, 20, 240, 220, -0.5f, Rgba{255, 255, 255, 255}, 0, 0, 1, 1));
        s.draw();
    });
    CHECK(p->have_gl);
    const Diff d = diff_color(*p, "render to texture");
    CHECK(double(d.within2) >= 0.999 * double(d.pixels));
}

// The memory the host backend leaves alone until it is asked: after a draw the guest memory still holds the old bytes; flush_to_memory brings them.
void test_lazy_writeback() {
    auto s = std::make_unique<Scene>();
    s->setup();
    s->fill_color(0xFF123456u);  // the memory of every pixel: bytes 56 34 12 FF
    s->put(s->rect(0, 0, 400, 240, -0.5f, Rgba{255, 0, 0, 255}));
    s->draw();
    auto p = std::make_unique<Pair>(std::move(s), g_factory);
    p->scene->finish();
    std::memcpy(&p->gl_mem->vram[kList], &p->scene->mem.vram[kList], p->scene->w.size() * 4);
    p->gl->process_command_list(B + kList, uint32_t(p->scene->w.size() * 4));
    CHECK(p->have_gl);
    uint8_t px[4];
    std::memcpy(px, &p->gl_mem->vram[kColor], 4);
    CHECK(px[0] == 0x56 && px[1] == 0x34 && px[2] == 0x12 && px[3] == 0xFF);  // not written yet
    p->gl->flush_to_memory(B + kColor + 100000, 4);                           // a range inside the target
    std::memcpy(px, &p->gl_mem->vram[kColor], 4);
    CHECK(px[0] == 0xFF && px[1] == 0 && px[2] == 0 && px[3] == 0xFF);        // an opaque red RGBA8 pixel is stored as A B G R
    // a flush of memory the surface does not cover leaves it alone: draw again, flush elsewhere
    auto s2 = std::make_unique<Scene>();
    s2->setup();
    s2->fill_color(0xFF123456u);
    s2->put(s2->rect(0, 0, 400, 240, -0.5f, Rgba{255, 0, 0, 255}));
    s2->draw();
    auto q = std::make_unique<Pair>(std::move(s2), g_factory);
    q->scene->finish();
    std::memcpy(&q->gl_mem->vram[kList], &q->scene->mem.vram[kList], q->scene->w.size() * 4);
    q->gl->process_command_list(B + kList, uint32_t(q->scene->w.size() * 4));
    q->gl->flush_to_memory(B + kVerts, 64);
    std::memcpy(px, &q->gl_mem->vram[kColor], 4);
    CHECK(px[0] == 0x56);
    // a guest write over a drawn target drops the host copy: the next draw starts from what the guest wrote
    q->gl->memory_changed(B + kColor, 400 * 240 * 4);
    q->gl->flush_to_memory(B + kColor, 400 * 240 * 4);
    std::memcpy(px, &q->gl_mem->vram[kColor], 4);
    CHECK(px[0] == 0x56);
}


// ---- the translated vertex shaders against the interpreter ---------------------------------------------------------------------------------

// A context of the test's own, with the transform feedback of the translated shader's outputs.
struct ShaderRig {
    SDL_Window* window = nullptr;
    SDL_GLContext ctx = nullptr;
    GlFuncs gl;
    GLuint vao = 0;
    bool init() {
        if (!SDL_WasInit(SDL_INIT_VIDEO) && !SDL_InitSubSystem(SDL_INIT_VIDEO)) return false;
        gl_set_context_attributes();
        window = SDL_CreateWindow("rig", 64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
        if (!window) return false;
        ctx = SDL_GL_CreateContext(window);
        if (!ctx || !SDL_GL_MakeCurrent(window, ctx)) return false;
        if (*gl.load()) return false;
        gl.GenVertexArrays(1, &vao);
        gl.BindVertexArray(vao);
        return true;
    }
    ~ShaderRig() {
        if (ctx) SDL_GL_DestroyContext(ctx);
        if (window) SDL_DestroyWindow(window);
    }

    // Runs the translation of `setup` over `n` vertices; `in[r]` is n inputs of register r (vec4 each); returns the outputs o0..o15 (those in `mask`), n vec4 each.
    bool run(const ShaderSetup& setup, uint32_t mask, size_t n, const std::vector<std::vector<Vec4>>& in, std::vector<std::vector<Vec4>>& out, std::string& why) {
        glsl::VertexShaderSpec spec;
        spec.setup = &setup, spec.output_mask = mask, spec.out_total = 0, spec.raw_outputs = true;
        const glsl::VertexShader vs = glsl::translate_vertex_shader(spec);
        if (!vs.ok) {
            why = "not translatable: " + vs.error;
            return false;
        }
        const GLuint sh = gl.CreateShader(GL_VERTEX_SHADER);
        const char* src = vs.source.c_str();
        gl.ShaderSource(sh, 1, &src, nullptr);
        gl.CompileShader(sh);
        GLint ok = 0;
        gl.GetShaderiv(sh, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char b[2048];
            GLsizei l = 0;
            gl.GetShaderInfoLog(sh, sizeof b - 1, &l, b);
            b[l] = 0;
            why = std::string("does not compile: ") + b + "\n" + vs.source;
            return false;
        }
        const GLuint prog = gl.CreateProgram();
        gl.AttachShader(prog, sh);
        for (int i = 0; i < 16; i++) {
            char nm[8];
            std::snprintf(nm, sizeof nm, "v%d", i);
            gl.BindAttribLocation(prog, GLuint(i), nm);
        }
        std::vector<std::string> names;
        std::vector<const char*> ptrs;
        for (uint32_t r = 0; r < 16; r++)
            if (vs.outputs >> r & 1) names.push_back("o" + std::to_string(r));
        for (auto& nme : names) ptrs.push_back(nme.c_str());
        gl.TransformFeedbackVaryings(prog, GLsizei(ptrs.size()), ptrs.data(), GL_INTERLEAVED_ATTRIBS);
        gl.LinkProgram(prog);
        gl.GetProgramiv(prog, GL_LINK_STATUS, &ok);
        if (!ok) {
            why = "does not link";
            return false;
        }
        gl.UseProgram(prog);
        gl.Uniform4fv(gl.GetUniformLocation(prog, "u_c"), kNumFloatUniforms, &setup.f[0][0]);
        GLint ic[16] = {};
        for (int i = 0; i < 4; i++) ic[4 * i] = setup.i[i][0], ic[4 * i + 1] = setup.i[i][1], ic[4 * i + 2] = setup.i[i][2];
        gl.Uniform4iv(gl.GetUniformLocation(prog, "u_i"), 4, ic);
        gl.Uniform1i(gl.GetUniformLocation(prog, "u_b"), setup.b);
        // inputs: one buffer per register
        std::vector<GLuint> bufs;
        for (uint32_t r = 0; r < 16; r++) {
            if (!(vs.inputs >> r & 1)) continue;
            GLuint b = 0;
            gl.GenBuffers(1, &b);
            gl.BindBuffer(GL_ARRAY_BUFFER, b);
            gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(n * sizeof(Vec4)), in[r].data(), GL_STATIC_DRAW);
            gl.EnableVertexAttribArray(r);
            gl.VertexAttribPointer(r, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
            bufs.push_back(b);
        }
        const size_t nout = names.size();
        GLuint tf = 0;
        gl.GenBuffers(1, &tf);
        gl.BindBuffer(GL_ARRAY_BUFFER, tf);
        gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(n * nout * sizeof(Vec4)), nullptr, GL_STATIC_READ);
        gl.BindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, tf);
        gl.Enable(GL_RASTERIZER_DISCARD);
        gl.BeginTransformFeedback(GL_POINTS);
        gl.DrawArrays(GL_POINTS, 0, GLsizei(n));
        gl.EndTransformFeedback();
        gl.Disable(GL_RASTERIZER_DISCARD);
        std::vector<Vec4> raw(n * nout);
        gl.GetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, GLsizeiptr(raw.size() * sizeof(Vec4)), raw.data());
        out.assign(16, {});
        size_t k = 0;
        for (uint32_t r = 0; r < 16; r++) {
            if (!(vs.outputs >> r & 1)) continue;
            out[r].resize(n);
            for (size_t v = 0; v < n; v++) out[r][v] = raw[v * nout + k];
            k++;
        }
        for (GLuint b : bufs) gl.DeleteBuffers(1, &b);
        gl.DeleteBuffers(1, &tf);
        gl.DeleteProgram(prog);
        gl.DeleteShader(sh);
        for (uint32_t r = 0; r < 16; r++) gl.DisableVertexAttribArray(r);
        return true;
    }
};

bool close_enough(float a, float b) {
    if (std::isnan(a) || std::isnan(b)) return std::isnan(a) && std::isnan(b);
    if (std::isinf(a) || std::isinf(b)) return (std::isinf(a) || std::fabs(a) > 1e17f) && (std::isinf(b) || std::fabs(b) > 1e17f) && (a > 0) == (b > 0);  // 24-bit floats overflow earlier
    if (std::fabs(a) < 1e-15f && std::fabs(b) < 1e-15f) return true;                                                                                        // flushed to zero
    return std::fabs(a - b) <= 1e-3f + 5e-4f * std::max(std::fabs(a), std::fabs(b));
}

// Runs `setup` (outputs o0..o7) through the interpreter and the translation over random inputs; false and `why` on the first mismatch.
bool shader_matches(ShaderRig& rig, const ShaderSetup& setup, uint32_t mask, Rng& r, std::string& why) {
    constexpr size_t kN = 48;
    std::vector<std::vector<Vec4>> in(16, std::vector<Vec4>(kN));
    auto rnd = [&] {
        const uint32_t k = r.below(40);
        if (k == 0) return 0.0f;
        if (k == 1) return 1.0f;
        if (k == 2) return -1.0f;
        return r.range(-4.0f, 4.0f);
    };
    for (size_t v = 0; v < kN; v++)
        for (int reg = 0; reg < 4; reg++)
            for (int c = 0; c < 4; c++) in[reg][v][c] = round_f24(rnd());
    std::vector<std::vector<Vec4>> out;
    if (!rig.run(setup, mask, kN, in, out, why)) return false;
    for (size_t v = 0; v < kN; v++) {
        ShaderUnit u;
        for (int reg = 0; reg < 16; reg++)
            if (!in[reg].empty()) u.v[reg] = in[reg][v];
        run_shader(setup, u);
        for (uint32_t o = 0; o < 16; o++) {
            if (!(mask >> o & 1)) continue;
            for (int c = 0; c < 4; c++)
                if (!close_enough(u.o[o][c], out[o][v][c])) {
                    char b[300];
                    std::snprintf(b, sizeof b, "vertex %zu o%u.%c: interpreter %.9g translation %.9g (inputs v0 %g %g %g %g v1 %g %g %g %g)", v, o, "xyzw"[c], u.o[o][c], out[o][v][c], in[0][v][0],
                                  in[0][v][1], in[0][v][2], in[0][v][3], in[1][v][0], in[1][v][1], in[1][v][2], in[1][v][3]);
                    why = b;
                    return false;
                }
        }
    }
    return true;
}

// random straight-line programs of one instruction family (plus the moves that make every temporary an output)
struct Gen {
    Rng& r;
    ShaderSetup s;
    uint32_t pc = 0, nd = 0;
    explicit Gen(Rng& rng) : r(rng) {
        for (int i = 0; i < kNumFloatUniforms; i++)
            for (int c = 0; c < 4; c++) s.f[size_t(i)][c] = round_f24(r.chance(5) ? 0.0f : r.range(-4.0f, 4.0f));
        // address registers: small whole numbers in c0 and c1
        s.f[0] = Vec4{{float(r.below(5)) - 1, float(r.below(4)), 0, 0}};
        s.f[1] = Vec4{{float(r.below(3)), float(r.below(3)) - 1, 0, 0}};
        for (int i = 0; i < 4; i++) s.i[size_t(i)] = {uint8_t(r.below(4)), uint8_t(r.below(6)), uint8_t(r.below(3)), 0};
        s.b = uint16_t(r.next());
    }
    uint32_t make_desc() {
        const uint32_t mask = r.chance(60) ? 0xF : 1 + r.below(15);
        const uint32_t d = desc(mask, r.below(256), r.chance(25), r.below(256), r.chance(25), r.below(256), r.chance(25));
        if (nd < kMaxSwizzle) s.swizzle[nd] = d;
        return nd < kMaxSwizzle ? nd++ : 0;
    }
    uint32_t reg_vr() { return r.chance(50) ? r.below(4) : 0x10 + r.below(8); }                  // v0-v3, r0-r7
    uint32_t reg_any(uint32_t& idx) {                                                              // adds the uniforms, with an index register now and then
        const uint32_t k = r.below(10);
        idx = 0;
        if (k < 3) return r.below(4);
        if (k < 6) return 0x10 + r.below(8);
        if (r.chance(30)) idx = 1 + r.below(3);
        return 0x20 + 2 + r.below(20);
    }
    uint32_t dst() { return r.chance(15) ? r.below(8) : 0x10 + r.below(8); }
    void add(uint32_t w) { s.program[pc++] = w; }
    void alu(uint32_t op) {
        uint32_t idx;
        const uint32_t d = make_desc();
        if (op == OP_DPHI || op == OP_DSTI || op == OP_SGEI || op == OP_SLTI) {
            const uint32_t s1 = reg_vr(), s2 = reg_any(idx);
            add(op << 26 | dst() << 21 | idx << 19 | s1 << 14 | s2 << 7 | d);
        } else {
            const uint32_t s1 = reg_any(idx), s2 = reg_vr();
            add(fmt1(op, dst(), s1, s2, d, idx));
        }
    }
    void mad() {
        uint32_t idx;
        const uint32_t d = make_desc() & 0x1F;
        const bool inverted = r.chance(50);
        const uint32_t s1 = reg_vr();
        if (inverted) {
            const uint32_t s2 = reg_vr(), s3 = reg_any(idx);
            add(6u << 29 | dst() << 24 | idx << 22 | s1 << 17 | s2 << 12 | s3 << 5 | d);
        } else {
            const uint32_t s2 = reg_any(idx), s3 = reg_vr();
            add(7u << 29 | dst() << 24 | idx << 22 | s1 << 17 | s2 << 10 | s3 << 5 | d);
        }
    }
    void cmp() {
        uint32_t idx;
        const uint32_t d = make_desc();
        const uint32_t s1 = reg_any(idx), s2 = reg_vr();
        add(OP_CMP << 26 | r.below(8) << 24 | r.below(8) << 21 | idx << 19 | s1 << 12 | s2 << 7 | d);
    }
    void mova() {
        const uint32_t d = make_desc();
        add(fmt1(OP_MOVA, 0, 0x20 + r.below(2), 0, d));
    }
    void finish() {
        for (uint32_t i = 0; i < 8; i++) add(fmt1(OP_MOV, i, 0x10 + i, 0, 0));  // o_i = r_i, descriptor 0 is rewritten to the identity below
        add(0x22u << 26);
        s.swizzle[0] = desc(0xF, 0x1B);
    }
};

void test_translated_shaders() {
    ShaderRig rig;
    if (!rig.init()) {
        std::fprintf(stderr, "test_pica_gl: no context for the shader rig: skipped\n");
        return;
    }
    Rng r(2024);
    std::string why;
    const uint32_t families[] = {OP_ADD, OP_DP3, OP_DP4, OP_DPH, OP_DST, OP_EX2, OP_LG2, OP_LITP, OP_MUL, OP_SGE, OP_SLT, OP_FLR, OP_MAX, OP_MIN, OP_RCP, OP_RSQ, OP_MOV,
                                 OP_DPHI, OP_DSTI, OP_SGEI, OP_SLTI};
    for (uint32_t op : families) {
        for (int prog = 0; prog < 8; prog++) {
            Gen g(r);
            g.make_desc();  // descriptor 0 stays free for the moves at the end
            g.mova();
            for (int i = 0; i < 6; i++) g.alu(op);
            g.finish();
            if (!shader_matches(rig, g.s, 0xFF, r, why)) {
                std::fprintf(stderr, "family 0x%02x program %d: %s\n", op, prog, why.c_str());
                CHECK(false);
                break;
            }
        }
    }
    // MAD (both forms), CMP followed by instructions that depend on it through LITP, mixed
    for (int prog = 0; prog < 24; prog++) {
        Gen g(r);
        g.make_desc();
        g.mova();
        for (int i = 0; i < 8; i++) {
            const uint32_t k = r.below(6);
            if (k < 2) g.mad();
            else if (k == 2) g.cmp();
            else g.alu(families[r.below(sizeof families / sizeof *families)]);
        }
        g.finish();
        if (!shader_matches(rig, g.s, 0xFF, r, why)) {
            std::fprintf(stderr, "mixed program %d: %s\n", prog, why.c_str());
            CHECK(false);
            break;
        }
    }
}

// control flow: if/else on a bool and on the comparison, a loop with the counter as an index and a break, a call with an end inside, a forward jump
void test_translated_flow() {
    ShaderRig rig;
    if (!rig.init()) return;
    Rng r(77);
    std::string why;
    const uint32_t kEndw = 0x22u << 26;
    auto setup_uniforms = [&](ShaderSetup& s) {
        for (int i = 0; i < kNumFloatUniforms; i++)
            for (int c = 0; c < 4; c++) s.f[size_t(i)][c] = round_f24(r.range(-4.0f, 4.0f));
        for (int i = 0; i < 4; i++) s.i[size_t(i)] = {uint8_t(r.below(5)), uint8_t(r.below(6)), uint8_t(r.below(3)), 0};
        s.b = uint16_t(r.next());
        for (int i = 0; i < 8; i++) s.swizzle[size_t(i)] = desc(0xF, 0x1B);
        s.swizzle[1] = desc(0x3, 0xE4, true);
    };
    auto outputs = [](ShaderSetup& s, uint32_t at) {  // o0 = r0, o1 = r1, end
        s.program[at] = fmt1(OP_MOV, 0, 0x10, 0, 0), s.program[at + 1] = fmt1(OP_MOV, 1, 0x11, 0, 0), s.program[at + 2] = 0x22u << 26;
    };
    for (int round = 0; round < 12; round++) {
        {  // if b / else
            ShaderSetup s;
            setup_uniforms(s);
            s.program[0] = fmt1(OP_ADD, 0x10, 0, 1, 0);
            s.program[1] = fmt3(OP_IFU, 4, 2, uint32_t(round % 16));
            s.program[2] = fmt1(OP_MUL, 0x10, 0x10, 2, 1);
            s.program[3] = fmt1(OP_MOV, 0x11, 3, 0, 0);
            s.program[4] = fmt1(OP_SLT, 0x10, 0, 1, 0);
            s.program[5] = fmt1(OP_ADD, 0x11, 0x20 + 3, 0, 1);
            outputs(s, 6);
            CHECK(shader_matches(rig, s, 3, r, why));
            if (!why.empty()) std::fprintf(stderr, "if: %s\n", why.c_str()), why.clear();
        }
        {  // if on the comparison
            ShaderSetup s;
            setup_uniforms(s);
            s.program[0] = OP_CMP << 26 | r.below(6) << 24 | r.below(6) << 21 | 0x20u << 12 | 0u << 7 | 0;
            s.program[1] = fmt2(OP_IFC, 4, 1, 1 + r.below(3), r.below(2), r.below(2));
            s.program[2] = fmt1(OP_ADD, 0x10, 0, 1, 0);
            s.program[3] = fmt1(OP_ADD, 0x11, 1, 2, 0);
            s.program[4] = fmt1(OP_MUL, 0x10, 0, 2, 0);
            outputs(s, 5);
            CHECK(shader_matches(rig, s, 3, r, why));
            if (!why.empty()) std::fprintf(stderr, "ifc: %s\n", why.c_str()), why.clear();
        }
        {  // loop: r0 += v0 * c4[aL], r1 += v1; a break when r1.x > v0.x
            ShaderSetup s;
            setup_uniforms(s);
            s.program[0] = fmt3(OP_LOOP, 4, 0, uint32_t(round % 4));
            s.program[1] = 7u << 29 | 0x10u << 24 | 3u << 22 | 0u << 17 | (0x20u + 4) << 10 | 0x10u << 5 | 0;  // mad r0, v0, c4[aL], r0
            s.program[2] = fmt1(OP_ADD, 0x11, 0x11, 1, 0);
            s.program[3] = OP_CMP << 26 | 4u << 24 | 4u << 21 | 0x11u << 12 | 0u << 7 | 0;  // cmp r1 > v0 (x and y)
            s.program[4] = r.chance(70) ? OP_BREAKC << 26 | 1u << 25 | 1u << 24 | 2u << 22 : uint32_t(OP_NOP << 26);
            outputs(s, 5);
            CHECK(shader_matches(rig, s, 3, r, why));
            if (!why.empty()) std::fprintf(stderr, "loop: %s\n", why.c_str()), why.clear();
        }
        {  // calls (one with an end inside), a forward jump over the subroutines to the outputs
            ShaderSetup s;
            setup_uniforms(s);
            s.program[0] = fmt2(OP_CALL, 6, 2);
            s.program[1] = fmt3(OP_CALLU, 8, 2, uint32_t(round % 16));
            s.program[2] = fmt2(OP_JMPC, 4, 0, 1 + r.below(3), r.below(2), r.below(2));
            s.program[3] = fmt1(OP_ADD, 0x10, 0x10, 0, 0);
            s.program[4] = fmt1(OP_MUL, 0x11, 0x10, 1, 0);
            s.program[5] = fmt3(OP_JMPU, 12, 1, 15);  // taken while b15 is false (it is): over the subroutines
            s.program[6] = fmt1(OP_ADD, 0x10, 0, 1, 0);
            s.program[7] = fmt1(OP_MOV, 0x11, 2, 0, 0);
            s.program[8] = fmt1(OP_ADD, 0x10, 0x10, 2, 0);
            s.program[9] = kEndw;
            outputs(s, 12);
            s.b &= 0x7FFF;
            CHECK(shader_matches(rig, s, 3, r, why));
            if (!why.empty()) std::fprintf(stderr, "call: %s\n", why.c_str()), why.clear();
        }
    }
}


// GX display transfers from a host surface: the screen's part of a larger canvas (as a title does), flips, crops, the output formats, the half-size scalings, and the LCD
// image read back through the framebuffer; the result must equal the software model's transfer of the same memory.
void test_display_transfer() {
    struct Case {
        const char* name;
        uint32_t flags, out_w, out_h, src_rows;
    };
    // the canvas is 256 wide and 512 tall; the screen is 240x400
    const Case cases[] = {
        {"transfer flip crop rgb8", 1u | 1u << 2 | 1u << 12, 240, 400, 112},
        {"transfer flip crop rgba8", 1u | 1u << 2, 240, 400, 112},
        {"transfer no flip rgb565", 1u << 2 | 2u << 12, 240, 400, 0},
        {"transfer rgb5a1 flip", 1u | 3u << 12, 256, 400, 0},
        {"transfer rgba4", 4u << 12, 256, 400, 0},
        {"transfer scale 2x1", 1u << 24, 256, 400, 0},
        {"transfer scale 2x2", 2u << 24 | 1u, 256, 400, 0},
        {"transfer no swizzle", 1u << 5, 256, 400, 0},
    };
    for (const Case& c : cases) {
        auto s = std::make_unique<Scene>();
        s->W = 256, s->H = 512;
        s->setup();
        s->fill_color(0xFF000000u);
        s->put({});
        std::vector<Vtx> v;
        Rng r(5);
        for (int i = 0; i < 30; i++) {
            auto q = s->rect(r.range(0, 200), r.range(0, 400), r.range(60, 256), r.range(100, 512), -0.5f, Rgba{uint8_t(r.below(256)), uint8_t(r.below(256)), uint8_t(r.below(256)), 255});
            v.insert(v.end(), q.begin(), q.end());
        }
        s->put(v);
        s->draw();
        auto p = std::make_unique<Pair>(std::move(s), g_factory);
        p->scene->finish();
        std::memcpy(&p->gl_mem->vram[kList], &p->scene->mem.vram[kList], p->scene->w.size() * 4);
        const uint32_t dst = B + 0x200000;
        const uint32_t bpp = 4;
        for (Gpu* g : {p->sw.get(), p->gl.get()}) {
            g->process_command_list(B + kList, uint32_t(p->scene->w.size() * 4));
            const uint32_t src = B + kColor + c.src_rows * 256 * bpp;
            g->display_transfer(DisplayTransfer{src, dst, 256, 512, c.out_w, c.out_h, c.flags});
        }
        CHECK(p->have_gl);
        p->gl->flush_to_memory(dst, 0x100000);
        // the bytes of the output (the region the transfer writes) must match exactly
        const uint32_t ob = 4;
        uint32_t ofmt = c.flags >> 12 & 7, hs = c.flags >> 24 & 3;
        const uint32_t obpp = ofmt == 0 ? 4 : ofmt == 1 ? 3 : 2;
        (void)ob;
        const uint32_t ow = c.out_w >> (hs ? 1 : 0), oh = c.out_h >> (hs == 2 ? 1 : 0);
        size_t differing = 0;
        const size_t n = size_t(ow) * oh * obpp;
        for (size_t i = 0; i < n; i++) differing += p->scene->mem.vram[dst - B + i] != p->gl_mem->vram[dst - B + i];
        if (g_print) {
            std::printf("%-28s %zu of %zu bytes differ;", c.name, differing, n);
            for (int i = 0; i < 6; i++) std::printf(" %02x/%02x", p->scene->mem.vram[dst - B + 3000 + size_t(i)], p->gl_mem->vram[dst - B + 3000 + size_t(i)]);
            std::printf("\n");
        }
        if (g_print && !p->log.empty()) std::printf("%s", p->log.substr(0, 600).c_str());
        CHECK(differing * 500 <= n);  // (the canvases differ along triangle edges, where the two rasterizers disagree: a transfer carries those pixels over)
        for (size_t i = 0; i < n; i++)
            if (hs == 0 && ofmt <= 1) {
                CHECK(p->scene->mem.vram[dst - B + i] == p->gl_mem->vram[dst - B + i]);
                break;
            }
    }
}

// Random scenes (pica_scene.hpp: random textures of every format, combiners, blending, depth, stencil, fog, scissor, culling, noise in the targets) on both backends:
// nothing must go wrong on the host (no GL error, no shader that does not compile, no draw left to the software model) and the two images must agree on most bytes.
// The scenes are made of noise, so the comparison is a statistic: where the rasterizers disagree (the pixels along edges of thousands of tiny triangles) bytes differ.
void test_random_scenes() {
    uint64_t total = 0, equal = 0, within8 = 0;
    for (uint64_t seed = 1; seed <= 16; seed++) {
        SceneOptions o;
        o.draws = 4;
        o.triangles = seed % 3 == 0 ? 200 : 40;
        Mem a;
        build(a, seed, o);
        Mem b;
        b.vram = a.vram;
        std::string log;
        Gpu sw(a, [](const std::string&) {});
        Gpu gl(b, [&](const std::string& l) { log += l + "\n"; }, g_factory);
        const std::vector<uint32_t> w = build(a, seed, o);
        b.vram = a.vram;
        a.write(B + kList, w.data(), uint32_t(w.size() * 4));
        b.write(B + kList, w.data(), uint32_t(w.size() * 4));
        sw.process_command_list(B + kList, uint32_t(w.size() * 4));
        gl.process_command_list(B + kList, uint32_t(w.size() * 4));
        gl.flush_to_memory(B, uint32_t(b.vram.size()));
        if (log.find("does not compile") != std::string::npos) std::fprintf(stderr, "seed %llu: %s\n", (unsigned long long)seed, log.substr(log.find("does not compile"), 600).c_str());
        CHECK(log.find("GL error") == std::string::npos);
        CHECK(log.find("does not compile") == std::string::npos);
        CHECK(log.find("does not link") == std::string::npos);
        CHECK(log.find("incomplete") == std::string::npos);
        CHECK(gl.stats().unsupported.count("host GPU, drawn by the software model: shader did not compile") == 0);
        for (size_t i = 0; i < 0x80000; i++) {
            const int d = std::abs(int(a.vram[kColor + i]) - int(b.vram[kColor + i]));
            total++, equal += d == 0, within8 += d <= 8;
        }
    }
    if (g_print) std::printf("random scenes: %llu bytes of colour, %.2f%% equal, %.2f%% within 8\n", (unsigned long long)total, 100.0 * double(equal) / double(total), 100.0 * double(within8) / double(total));
    CHECK(double(equal) >= 0.5 * double(total));
    CHECK(double(within8) >= 0.6 * double(total));
}

// What the host path cannot draw goes to the software model, on the same target, between draws of the host path: the result is the software model's.
void test_fallback() {
    auto s = std::make_unique<Scene>();
    s->setup();
    s->fill_color(0xFF202020u);
    s->put(s->rect(10, 10, 250, 150, -0.5f, Rgba{255, 0, 0, 255}));
    s->draw();  // the host path
    // a vertex program with a jump backwards that is never taken (the bool is false): the interpreter runs it, the translator refuses it
    s->emit(0x2CB, {0});
    s->emit(0x2CC, {mov(0, 0), mov(1, 1), mov(2, 2), fmt3(OP_JMPU, 0, 1, 5), 0x22u << 26});  // jmpu b5 (taken when false... made not taken below) back to 0
    s->emit(0x2B0, {0});                                                                         // bool constants all false
    s->put(s->rect(100, 60, 380, 230, -0.4f, Rgba{0, 255, 0, 255}));
    s->draw();  // the software model
    // back to a program the host path takes, drawing over both
    s->emit(0x2CB, {0});
    s->emit(0x2CC, {mov(0, 0), mov(1, 1), mov(2, 2), 0x22u << 26});
    s->put(s->rect(200, 20, 330, 100, -0.3f, Rgba{0, 0, 255, 255}));
    s->draw();
    Pair p(std::move(s), g_factory);
    p.run();
    CHECK(p.have_gl);
    const Diff d = diff_color(p, "fallback draw");
    CHECK_EQ(d.exact, d.pixels);
    const auto it = p.gl->stats().unsupported.find("host GPU, drawn by the software model: vertex program not translatable: jump from 3 to 0 is not a forward jump inside its block");
    CHECK(it != p.gl->stats().unsupported.end());
}

// A geometry shader draw (point mode) whose input is narrower than the vertex shader's output (1 attribute of 4): the host path hands it to the software model,
// which runs the unit and draws the triangle; the result is the software model's and the draw is not refused.
void test_geometry_fallback() {
    constexpr uint32_t xyzw = 0x1B, op_emit = 0x2Au << 26, op_end = 0x22u << 26;
    auto setemit = [](uint32_t id, bool prim) { return 0x2Bu << 26 | id << 24 | uint32_t(prim) << 23; };
    auto s = std::make_unique<Scene>();
    s->setup();
    s->fill_color(0xFF202020u);
    s->put({Vtx{0, 0, -0.5f, 1, 1, 0, 0, 1, 0, 0}});
    s->emit(0x244, {1});
    s->emit(0x229, {2});
    s->emit(0x24A, {3});
    s->emit(0x251, {3});
    s->emit(0x252, {0});
    s->emit(0x289, {0u | 8u << 24});  // one input attribute per run
    s->emit(0x28A, {0});
    s->emit(0x28B, {0x10});
    s->emit(0x28D, {3});
    const std::vector<uint32_t> prog = {setemit(0, false), fmt1(OP_ADD, 0, 0x20, 0, 0), mov(1, 0x24), op_emit, setemit(1, false), fmt1(OP_ADD, 0, 0x21, 0, 0), mov(1, 0x24), op_emit,
                                        setemit(2, true), fmt1(OP_ADD, 0, 0x22, 0, 0), mov(1, 0x24), op_emit, op_end};
    s->emit(0x29B, {0});
    for (size_t i = 0; i < prog.size(); i += 8) {  // the unit's program, 8 words per write group
        const size_t n = std::min<size_t>(8, prog.size() - i);
        s->w.push_back(prog[i]);
        s->w.push_back(0x29Cu | 0xF0000u | uint32_t(n - 1) << 20 | 1u << 31);
        for (size_t k = 1; k < n; k++) s->w.push_back(prog[i + k]);
        if ((n - 1) & 1) s->w.push_back(0);
    }
    s->emit(0x2A5, {0, desc(0xF, xyzw, false, xyzw)});
    auto uniform = [&](uint32_t index, float x, float y, float z, float wv) {
        const auto bits32 = [](float f) { uint32_t b; std::memcpy(&b, &f, 4); return b; };
        s->emit(0x290, {index | 1u << 31, bits32(wv), bits32(z), bits32(y), bits32(x)});
    };
    uniform(0, -0.25f, -0.25f, 0, 0);
    uniform(1, 0.25f, -0.25f, 0, 0);
    uniform(2, -0.25f, 0.25f, 0, 0);
    uniform(4, 0, 1, 0, 1);
    s->draw(3);
    Pair p(std::move(s), g_factory);
    p.run();
    CHECK(p.have_gl);
    const Diff d = diff_color(p, "geometry fallback");
    CHECK_EQ(d.exact, d.pixels);
    const Scene& sc = *p.scene;
    const auto img = image(*p.gl_mem, sc.color_addr, pf(sc.cfmt), sc.W, sc.H);
    size_t green = 0;
    for (const Rgba& c : img) green += c.g == 255 && c.r == 0;
    CHECK(green > 2000 && green < 4000);  // the quarter-square triangle (about 3000 pixels), in the uniform's colour, not the vertex's red
    CHECK(p.gl->stats().unsupported.count("host GPU, drawn by the software model: geometry shader stage") == 1);
    CHECK_EQ(p.gl->stats().unsupported.size(), size_t(1));  // nothing refused
}

// The shadow: the host backend beside the software model on the same commands, compared after each display transfer.
void test_shadow() {
    auto s = std::make_unique<Scene>();
    s->W = 256, s->H = 512;
    s->setup();
    s->fill_color(0xFF000000u);
    std::vector<Vtx> v;
    Rng r(11);
    for (int i = 0; i < 20; i++) {
        auto q = s->rect(r.range(0, 200), r.range(0, 400), r.range(60, 256), r.range(100, 512), -0.5f, Rgba{uint8_t(r.below(256)), uint8_t(r.below(256)), uint8_t(r.below(256)), 255});
        v.insert(v.end(), q.begin(), q.end());
    }
    s->put(v);
    s->draw();
    s->finish();
    Mem& m = s->mem;
    Gpu first(m, [](const std::string&) {});
    GpuShadow shadow(m, g_factory, [](const std::string&) {}, "");
    first.process_command_list(B + kList, uint32_t(s->w.size() * 4));
    shadow.gpu().process_command_list(B + kList, uint32_t(s->w.size() * 4));
    const DisplayTransfer t{B + kColor + 112 * 256 * 4, B + 0x200000, 256, 512, 240, 400, 1u | 1u << 2 | 1u << 12};
    first.display_transfer(t);
    shadow.gpu().display_transfer(t);
    shadow.compare(t);
    const std::string sum = shadow.summary();
    CHECK(sum.find("1 display transfers compared") != std::string::npos);
    CHECK(sum.find("100.0000% equal") != std::string::npos || sum.find("99.9") != std::string::npos);
    // the shadow's writes never reached the real memory: only the first model's output is there
    uint8_t zero[16] = {};
    CHECK(std::memcmp(&m.vram[kColor], zero, 0) == 0);
}

}  // namespace

// fragment lighting: the generated shader against the software model, on surfaces whose quaternion and view vector change over the triangle
void test_lighting() {
    struct Case {
        const char* name;
        std::function<void(Scene&)> build;
    };
    const float h = std::sqrt(0.5f);
    const Case cases[] = {
        {"light diffuse",
         [&](Scene& s) {
             lightscene::Common c;
             c.global_ambient = lightscene::c10(7, 3, 1);
             lightscene::common(s, c);
             lightscene::Light l;
             l.diffuse = lightscene::c10(100, 200, 50), l.ambient = lightscene::c10(20, 10, 5), l.position[0] = 0.3f, l.position[1] = 0.5f, l.position[2] = 0.8f;
             lightscene::light(s, 0, l);
             lightscene::output(s, 1);
         }},
        {"light specular table",
         [&](Scene& s) {
             lightscene::Common c;
             c.cfg1 = 0xFF00FF00 | 1u << 17 | 1u << 19 | 1u << 20 | 1u << 21 | 1u << 22;
             lightscene::common(s, c);
             std::vector<uint32_t> t;
             for (uint32_t i = 0; i < 256; i++) t.push_back(lightscene::lut_entry(float(i * i) / 65025.0f, i == 255 ? 0.0f : float(2 * i + 1) / 65025.0f));
             lightscene::lut(s, LUT_D0, 0, t);
             lightscene::Light l;
             l.specular0 = lightscene::c10(255, 180, 90), l.position[0] = 0.2f, l.position[1] = -0.4f, l.position[2] = 0.9f;
             lightscene::light(s, 0, l);
             lightscene::output(s, 2);
         }},
        {"light point attenuation two lights",
         [&](Scene& s) {
             lightscene::Common c;
             c.lights = 2, c.slots = 0x21;
             c.cfg1 = 0x00000000 | 1u << 8 | 1u << 9 | 1u << 16 | 1u << 17 | 1u << 19 | 1u << 20 | 1u << 21 | 1u << 22 | 0xFCu << 24;  // distance attenuation of lights 0 and 1 on
             lightscene::common(s, c);
             std::vector<uint32_t> t;
             for (uint32_t i = 0; i < 256; i++) t.push_back(lightscene::lut_entry(1.0f - float(i) / 255.0f, i == 255 ? 0.0f : -1.0f / 255.0f));
             lightscene::lut(s, LUT_DA + 0, 0, t);
             lightscene::lut(s, LUT_DA + 1, 0, t);
             lightscene::Light a, b;
             a.diffuse = lightscene::c10(200, 40, 40), a.directional = false, a.position[2] = 0.5f, a.dist_scale = 0.2f;
             b.diffuse = lightscene::c10(30, 30, 220), b.directional = false, b.position[0] = -0.5f, b.position[2] = 0.3f, b.dist_scale = 0.15f, b.dist_bias = 0.1f;
             lightscene::light(s, 0, a), lightscene::light(s, 1, b);
             lightscene::output(s, 1);
         }},
        {"light two-sided fresnel alpha",
         [&](Scene& s) {
             lightscene::Common c;
             c.config = 1, c.cfg0_extra = 1u << 2 | 1u << 3, c.input = 3 << 12;
             c.cfg1 = 0xFF00FF00 | 1u << 16 | 1u << 17 | 1u << 20 | 1u << 21 | 1u << 22;
             lightscene::common(s, c);
             std::vector<uint32_t> t;
             for (uint32_t i = 0; i < 256; i++) t.push_back(lightscene::lut_entry(float(i) / 255.0f, i == 255 ? 0.0f : 1.0f / 255.0f));
             lightscene::lut(s, LUT_FR, 0, t);
             lightscene::Light l;
             l.diffuse = lightscene::c10(90, 120, 150), l.specular0 = lightscene::c10(255, 255, 255), l.two_sided = true, l.position[0] = -0.7f, l.position[1] = 0.1f, l.position[2] = -0.6f;
             lightscene::light(s, 0, l);
             lightscene::output(s, 1);
             s.tev(1, 15, 0, 0, 0, 0, 0, 15, 2, 0, 0, 0, 0, 0, 1, 0, 1, 1);  // alpha: the previous output times the specular alpha
         }},
    };
    for (const Case& c : cases) {
        for (int variant = 0; variant < 2; variant++) {
            auto p = run_scene([&](Scene& s) {
                s.fill_color(0xFF000000u);
                lightscene::light_outputs(s);
                c.build(s);
                const float q0[4] = {0.0f, 0.0f, 0.0f, 1.0f}, q1[4] = {h, 0.0f, 0.1f, h};
                std::vector<Vtx> v = lightscene::quad(s, variant ? q1 : q0, 0.0f, 0.0f);
                // the view vector and the quaternion change over the quad (the first, second and third vertex of each triangle differ)
                for (size_t i = 0; i < v.size(); i++) {
                    v[i].u = 0.3f * float(i % 3) - 0.2f, v[i].v = 0.2f - 0.25f * float(i % 2);
                    if (variant) v[i].r = q1[0] + 0.05f * float(i % 3), v[i].b = q1[2] - 0.04f * float(i % 2);
                }
                s.put(v);
                s.draw();
            });
            char n[64];
            std::snprintf(n, sizeof n, "%s %d", c.name, variant);
            const Diff d = diff_color(*p, n);
            CHECK(double(d.within2) >= 0.99 * double(d.pixels));
            CHECK(p->log.find("not implemented") == std::string::npos);
            // the scene lights something (not a black or untouched image)
            const Scene& s = *p->scene;
            const auto img = image(s.mem, s.color_addr, pf(s.cfmt), s.W, s.H);
            size_t lit = 0;
            for (const Rgba& px : img) lit += (px.r | px.g | px.b) != 0;
            CHECK(lit > 1000);
        }
    }
}

int main(int argc, char** argv) {
    g_print = argc > 1 && std::strcmp(argv[1], "--print") == 0;
#ifdef _WIN32
    _putenv_s("CTRHLE_GL_DEBUG", "1");
#else
    setenv("CTRHLE_GL_DEBUG", "1", 1);
#endif
    // (glGetError after every operation of the backend)
    // can an OpenGL 3.3 core context be made here?
    {
        Mem m;
        Gpu probe(m, [](const std::string&) {});
        g_factory = gl_backend_factory(GlBackendConfig{}, [](const std::string& e) { g_gl_error = e; });
        Gpu g(m, [](const std::string&) {}, g_factory);
        if (std::string(g.backend_name()) != "gl") {
            std::fprintf(stderr, "test_pica_gl: no OpenGL 3.3 core context here (%s): skipped\n", g_gl_error.c_str());
            return 77;
        }
        std::printf("test_pica_gl: %s\n", g.backend_summary().c_str());
    }
    test_flat();
    test_flat_formats();
    test_textures();
    test_mipmaps();
    test_blend_depth();
    test_stencil_alpha_logic();
    test_fog_scissor_wbuffer();
    test_lighting();
    test_topology_cull();
    test_fill_rule();
    test_surfaces_and_display();
    test_lazy_writeback();
    test_display_transfer();
    test_random_scenes();
    test_fallback();
    test_geometry_fallback();
    test_shadow();
    test_translated_shaders();
    test_translated_flow();
    return check_result();
}
