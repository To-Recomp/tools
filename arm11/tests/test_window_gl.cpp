// SPDX-License-Identifier: GPL-3.0-or-later
// The window of the OpenGL backend: an SDL window made for OpenGL (`Window::create(..., true)`), a GPU on it, a scene drawn and transferred to an LCD framebuffer, and
// the pixels the window shows (captured before they are swapped in) against the same LCD image read from memory by the software model, at the window's layout.
// Needs an OpenGL 3.3 core context (`SDL_VIDEODRIVER=offscreen` makes one without a display server); without one: skipped (exit code 77).
#include <cstdlib>
#include <cstring>

#include "arm11host/window.hpp"
#include "check.hpp"
#include "ctrhle/pica_gl.hpp"
#include "ctrhle/png.hpp"
#include "pica_gl_scene.hpp"

using namespace glscene;
using namespace ctrhle::pica;

int main() {
    std::string err;
    auto win = arm11host::Window::create(1, "test", err, true);
    if (!win) {
        std::fprintf(stderr, "test_window_gl: no window (%s): skipped\n", err.c_str());
        return 77;
    }
    CHECK(win->uses_opengl());
    CHECK(win->pump());
    std::string gl_error, gl_log;
    GlBackendConfig cfg;
    cfg.sdl_window = win->native_window();
    const auto factory = gl_backend_factory(cfg, [&](const std::string& e) { gl_error = e; });

    // the scene: rectangles on a 256x512 canvas; the screen is its 240x400 part from tile row 14 on, transferred flipped and cropped to RGB8
    auto s = std::make_unique<Scene>();
    s->W = 256, s->H = 512;
    s->setup();
    s->fill_color(0xFF000000u);
    std::vector<Vtx> v;
    Rng r(3);
    for (int i = 0; i < 12; i++) {
        auto q = s->rect(r.range(0, 200), r.range(0, 400), r.range(60, 256), r.range(100, 400), -0.5f, Rgba{uint8_t(r.below(256)), uint8_t(r.below(256)), uint8_t(r.below(256)), 255});
        v.insert(v.end(), q.begin(), q.end());
    }
    s->put(v);
    s->draw();
    s->finish();
    Mem& m = s->mem;
    Mem sw_mem;
    sw_mem.vram = m.vram;
    Gpu sw(sw_mem, [](const std::string&) {});
    Gpu gl(m, [&](const std::string& l) { if (std::getenv("TEST_WINDOW_GL_DUMP")) std::printf("%s\n", l.c_str()); }, factory);
    if (std::string(gl.backend_name()) != "gl") {
        std::fprintf(stderr, "test_window_gl: no OpenGL 3.3 core context (%s): skipped\n", gl_error.c_str());
        return 77;
    }
    const uint32_t lcd = B + 0x200000;
    const DisplayTransfer t{B + kColor + 112 * 256 * 4, lcd - (256 - 240) * 399 * 3, 256, 512, 240, 400, 1u | 1u << 2 | 1u << 12};  // (a flipped crop writes from the last row up: the image starts at `lcd`)
    for (Gpu* g : {&sw, &gl}) {
        g->process_command_list(B + kList, uint32_t(s->w.size() * 4));
        g->display_transfer(t);
    }
    Image expect;
    CHECK(read_lcd_framebuffer(sw_mem, lcd, PixelFormat::RGB8, 720, 400, 240, expect));

    // top screen from the display transfer's surface, bottom screen from memory the transfer did not write (a pattern the test puts there)
    const uint32_t bottom = B + 0x300000;
    std::vector<uint8_t> pat(320 * 240 * 3);
    for (size_t i = 0; i < pat.size(); i++) pat[i] = uint8_t(i * 7 + i / 719);
    m.write(bottom, pat.data(), uint32_t(pat.size()));
    sw_mem.write(bottom, pat.data(), uint32_t(pat.size()));
    gl.memory_changed(bottom, uint32_t(pat.size()));
    Image expect_bottom;
    CHECK(read_lcd_framebuffer(sw_mem, bottom, PixelFormat::RGB8, 720, 320, 240, expect_bottom));

    ScreenRef refs[2];
    refs[0] = ScreenRef{true, lcd, 720, 400, 240, PixelFormat::RGB8};
    refs[1] = ScreenRef{true, bottom, 720, 320, 240, PixelFormat::RGB8};
    float ww, wh;
    win->size(ww, wh);
    const arm11host::ScreenLayout l = win->layout();
    const PresentRect rects[2] = {{l.top.x, l.top.y, l.top.w, l.top.h}, {l.bottom.x, l.bottom.y, l.bottom.w, l.bottom.h}};
    Image shown;
    {
        ScreenRef none[2];
        CHECK(gl.present(none, rects, uint32_t(ww), uint32_t(wh), &shown));
        size_t nonblack = 0;
        for (size_t i = 0; i < shown.rgba.size(); i += 4) nonblack += shown.rgba[i] | shown.rgba[i + 1] | shown.rgba[i + 2];
        CHECK_EQ(nonblack, size_t(0));  // nothing to show: black
    }
    CHECK(gl.present(refs, rects, uint32_t(ww), uint32_t(wh), &shown));
    CHECK_EQ(shown.width, uint32_t(ww));
    CHECK_EQ(shown.height, uint32_t(wh));
    CHECK_EQ(l.scale, 1.0f);
    // the layout at scale 1: the screens one above the other
    auto region_equal = [&](const Image& ref, const arm11host::ScreenLayout::Rect& r) {
        size_t bad = 0;
        for (uint32_t y = 0; y < ref.height; y++)
            for (uint32_t x = 0; x < ref.width; x++) {
                const uint8_t* a = &ref.rgba[(size_t(y) * ref.width + x) * 4];
                const uint8_t* b = &shown.rgba[((size_t(y) + size_t(r.y)) * shown.width + x + size_t(r.x)) * 4];
                bad += a[0] != b[0] || a[1] != b[1] || a[2] != b[2];
            }
        return bad;
    };
    if (std::getenv("TEST_WINDOW_GL_DUMP")) {
        ctrhle::write_png("/var/tmp/hostgpu-run/wgl-shown.png", shown.width, shown.height, shown.rgba.data());
        ctrhle::write_png("/var/tmp/hostgpu-run/wgl-expect.png", expect.width, expect.height, expect.rgba.data());
        std::printf("window %ux%u layout top %.0f,%.0f %.0fx%.0f bottom %.0f,%.0f %.0fx%.0f\n", shown.width, shown.height, l.top.x, l.top.y, l.top.w, l.top.h, l.bottom.x, l.bottom.y, l.bottom.w, l.bottom.h);
    }
    // the top screen was drawn by two rasterizers (the model's and the host's): pixels along the edges of the rectangles may differ
    const size_t bad_top = region_equal(expect, l.top);
    CHECK(bad_top * 500 < size_t(400) * 240);
    CHECK(expect.rgba.size() == 400 * 240 * 4);
    CHECK_EQ(region_equal(expect_bottom, l.bottom), size_t(0));
    // outside the screens the window is black: the strip left of the bottom screen
    CHECK(shown.rgba[(size_t(l.bottom.y) * shown.width + 2) * 4] == 0);
    // a screen the title has not set up stays black
    refs[1].valid = false;
    CHECK(gl.present(refs, rects, uint32_t(ww), uint32_t(wh), &shown));
    CHECK(shown.rgba[(size_t(l.bottom.y + 100) * shown.width + 160) * 4] == 0);
    return check_result();
}
