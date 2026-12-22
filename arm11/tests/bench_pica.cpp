// SPDX-License-Identifier: GPL-3.0-or-later
// Rasterizer benchmark (not a test): full-screen textured, fogged, blended quads on a 400x240 target, synthetic data only.
//   bench_pica [draws] [scenario]   scenarios: 0 untextured, 1 ETC1 texture + modulate + blend + fog table (default), 2 as 1 with a level of detail (mag != min filter)
//   bench_pica scene [scenes] [threads]   random game-like scenes (pica_scene.hpp: many small triangles with indexed vertices, up to three texture units, up to four
//                                          combiner stages, blending, fog, depth and stencil); `threads` = worker threads (default: the renderer's)
// Prints seconds, fragments and nanoseconds per fragment (all threads together: the wall time of the run divided by the fragments).
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "ctrhle/pica.hpp"
#include "pica_scene.hpp"

using namespace ctrhle::pica;

namespace {
struct Mem : PhysicalMemory {
    std::vector<uint8_t> vram = std::vector<uint8_t>(0x400000);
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
void cl(std::vector<uint32_t>& w, uint32_t id, std::initializer_list<uint32_t> v) {
    std::vector<uint32_t> d(v);
    w.push_back(d[0]);
    w.push_back(id | 0xF0000u | uint32_t(d.size() - 1) << 20 | 1u << 31);
    for (size_t i = 1; i < d.size(); i++) w.push_back(d[i]);
    if ((d.size() - 1) & 1) w.push_back(0);
}
uint32_t mov(uint32_t d, uint32_t s) { return 0x13u << 26 | d << 21 | s << 12; }
}  // namespace

int scene_bench(int argc, char** argv) {
    const int scenes = argc > 2 ? std::atoi(argv[2]) : 20;
    pica_scene::SceneOptions o;
    o.draws = 8;
    o.triangles = 500;
    double wall = 0;
    uint64_t frags = 0, tris = 0, verts = 0, runs = 0;
    for (int seed = 1; seed <= scenes; seed++) {
        pica_scene::Mem pm;
        Gpu g(pm, [](const std::string&) {});
#ifndef PICA_NO_THREAD_API
        if (argc > 3) g.set_worker_threads(unsigned(std::atoi(argv[3])));
#endif
        const std::vector<uint32_t> w = pica_scene::build(pm, uint64_t(seed), o);
        pm.write(pica_scene::B + pica_scene::kList, w.data(), uint32_t(w.size() * 4));
        const auto t0 = std::chrono::steady_clock::now();
        g.process_command_list(pica_scene::B + pica_scene::kList, uint32_t(w.size() * 4));
        wall += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        frags += g.stats().fragments, tris += g.stats().triangles, verts += g.stats().vertices, runs += g.stats().shader_invocations;
    }
    std::printf("%d scenes (%d draws each): %.3f s, %llu fragments, %llu triangles drawn, %llu vertices (%llu shader runs): %.1f ns per fragment, %.1f ms per draw\n", scenes, o.draws, wall,
                (unsigned long long)frags, (unsigned long long)tris, (unsigned long long)verts, (unsigned long long)runs, wall * 1e9 / double(frags ? frags : 1),
                wall * 1e3 / double(scenes * o.draws));
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "scene") == 0) return scene_bench(argc, argv);
    const int draws = argc > 1 ? std::atoi(argv[1]) : 30;
    const int scenario = argc > 2 ? std::atoi(argv[2]) : 1;
    Mem m;
    Gpu g(m, [](const std::string& s) { std::fprintf(stderr, "%s\n", s.c_str()); });
    const uint32_t W = 400, H = 240, verts_at = 0x200000, tex_at = 0x210000, list_at = 0x300000;
    // position, colour, texture coordinate; two triangles, the texture repeated 1.5 times across the target
    const float k = 1.5f;
    const float q[6][10] = {{-1, -1, -0.5f, 1, 1, 0.8f, 0.6f, 0.9f, 0, 0}, {1, -1, -0.5f, 1, 1, 0.8f, 0.6f, 0.9f, k, 0}, {1, 1, -0.5f, 1, 1, 0.8f, 0.6f, 0.9f, k, k},
                            {-1, -1, -0.5f, 1, 1, 0.8f, 0.6f, 0.9f, 0, 0}, {1, 1, -0.5f, 1, 1, 0.8f, 0.6f, 0.9f, k, k}, {-1, 1, -0.5f, 1, 1, 0.8f, 0.6f, 0.9f, 0, k}};
    std::memcpy(&m.vram[verts_at], q, sizeof q);
    uint32_t seed = 12345;
    for (uint32_t i = 0; i < 256 * 256 / 2; i++) seed = seed * 1664525u + 1013904223u, std::memcpy(&m.vram[tex_at + 4 * i], &seed, 4);
    std::vector<uint32_t> w;
    cl(w, 0x2CB, {0});
    cl(w, 0x2CC, {mov(0, 0), mov(1, 1), mov(2, 2), 0x22u << 26});
    cl(w, 0x2D5, {0});
    cl(w, 0x2D6, {0xF | 0x1B << 5 | 0x1B << 14});
    cl(w, 0x2BA, {0});
    cl(w, 0x2BB, {0x210});
    cl(w, 0x2BD, {7});
    cl(w, 0x4F, {3});
    cl(w, 0x50, {0 | 1 << 8 | 2 << 16 | 3 << 24, 8 | 9 << 8 | 10 << 16 | 11 << 24, 12 | 13 << 8 | 0x1F << 16 | 0x1F << 24});
    cl(w, 0x41, {f24(float(W) / 2)});
    cl(w, 0x43, {f24(float(H) / 2)});
    cl(w, 0x4D, {f24(-1.0f), 0});
    cl(w, 0x68, {0});
    cl(w, 0x6D, {1});
    cl(w, 0x11E, {W | (H - 1) << 12});
    cl(w, 0x117, {0});
    cl(w, 0x11D, {(B >> 3)});
    cl(w, 0x113, {0xF});
    cl(w, 0x102, {3});
    cl(w, 0x107, {0xF00});
    if (scenario >= 1) {
        cl(w, 0x100, {1u << 8});  // blend
        cl(w, 0x101, {6u << 16 | 7u << 20 | 6u << 24 | 7u << 28});
        cl(w, 0x80, {1});
        const uint32_t filter = scenario == 2 ? 1u << 1 : 1u << 1 | 1u << 2;  // 2: magnification linear, minification nearest: the level of detail is worked out
        cl(w, 0x81, {0, 256u | 256u << 16, 2u << 8 | 2u << 12 | filter, 0, (B + tex_at) >> 3});
        cl(w, 0x8E, {12});
        cl(w, 0xC0, {3 | 0 << 4 | 3 << 16 | 0 << 20, 0, 1 | 1 << 16, 0, 0});  // texture x primary colour
        cl(w, 0xE0, {5});
        cl(w, 0xE1, {0x808080});
        cl(w, 0xE6, {0});
        for (int i = 0; i < 128; i += 8) {
            uint32_t e[8];
            for (int j = 0; j < 8; j++) e[j] = (uint32_t(std::lround((1.0f - float(i + j) / 160.0f) * 2047.0f)) & 0x7FF) << 13 | (uint32_t(-13) & 0x1FFF);
            cl(w, 0xE8, {e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7]});
        }
    } else {
        cl(w, 0xC0, {0, 0, 0, 0, 0});
    }
    for (uint32_t s : {0xC8u, 0xD0u, 0xD8u, 0xF0u, 0xF8u}) cl(w, s, {0x000F000F, 0, 0, 0, 0});
    cl(w, 0x200, {(B + verts_at) >> 3});
    cl(w, 0x201, {0x7FF});
    cl(w, 0x202, {0x20000000});
    cl(w, 0x203, {0, 0x210, 0x30280000});
    cl(w, 0x25E, {0});
    for (int i = 0; i < draws; i++) {
        cl(w, 0x228, {6});
        cl(w, 0x22E, {1});
    }
    w.push_back(0);
    w.push_back(0);
    if (!m.write(B + list_at, w.data(), uint32_t(w.size() * 4))) {
        std::fprintf(stderr, "list does not fit\n");
        return 1;
    }
    const auto t0 = std::chrono::steady_clock::now();
    g.process_command_list(B + list_at, uint32_t(w.size() * 4));
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const auto& st = g.stats();
    std::printf("scenario %d: %d draws, %llu fragments (%llu written) in %.3f s: %.1f ns per fragment, %.2f fps for a %ux%u screen of this kind\n", scenario, draws,
                (unsigned long long)st.fragments, (unsigned long long)st.frag_written, s, s * 1e9 / double(st.fragments ? st.fragments : 1), double(draws) / s, W, H);
    return 0;
}
