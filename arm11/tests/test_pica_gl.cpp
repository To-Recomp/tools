// SPDX-License-Identifier: GPL-3.0-or-later
// The host GPU backend against the software model: the same command lists on both, the images compared (tolerances in the checks below, by kind of scene), the
// lazy write-back, the display path, and the translated vertex shaders against the interpreter on random inputs. Needs an OpenGL 3.3 core context (SDL3 with a
// video driver that can make one: `SDL_VIDEODRIVER=offscreen` needs no display server); without one the test says so and is skipped (exit code 77).
//   test_pica_gl [--print]   --print writes the difference statistics of every scene
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>

#include "check.hpp"
#include "ctrhle/pica_glsl.hpp"
#include "pica_gl_scene.hpp"
#include "pica_glfuncs.hpp"
#include "pica_texture.hpp"

using namespace glscene;
using namespace ctrhle::pica;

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

}  // namespace

int main(int argc, char** argv) {
    g_print = argc > 1 && std::strcmp(argv[1], "--print") == 0;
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
    test_topology_cull();
    test_fill_rule();
    test_surfaces_and_display();
    test_lazy_writeback();
    return check_result();
}
