// SPDX-License-Identifier: GPL-3.0-or-later
// The image the software GPU makes must not depend on how many threads shade it: random scenes (pica_scene.hpp) are drawn with no worker threads and
// with several, and the target memory and the statistics must be identical.
//   test_pica_scenes [--print]   --print writes one line per scene (seed, hash of the target): a record to compare two builds of the renderer.
#include <cstdio>
#include <cstring>

#include "check.hpp"
#include "pica_scene.hpp"

using namespace pica_scene;
using ctrhle::pica::Gpu;

namespace {

struct Result {
    uint64_t hash = 0;
    ctrhle::pica::Stats stats;
};

Result render(uint64_t seed, const SceneOptions& o, int threads) {
    Mem m;
    Gpu g(m, [](const std::string&) {});
#ifndef PICA_NO_THREAD_API
    g.set_worker_threads(unsigned(threads));
#else
    (void)threads;
#endif
    const std::vector<uint32_t> w = build(m, seed, o);
    m.write(B + kList, w.data(), uint32_t(w.size() * 4));
    g.process_command_list(B + kList, uint32_t(w.size() * 4));
    return {hash_target(m, o), g.stats()};
}

}  // namespace

int main(int argc, char** argv) {
    const bool print = argc > 1 && std::strcmp(argv[1], "--print") == 0;
    SceneOptions o;
    int drawn_scenes = 0;
    for (uint64_t seed = 1; seed <= 40; seed++) {
        o.draws = 4;
        o.triangles = seed % 3 == 0 ? 400 : 60;  // many small triangles, and few with some large ones
        const Result a = render(seed, o, 0);
        if (print) std::printf("%llu %016llx %llu %llu\n", (unsigned long long)seed, (unsigned long long)a.hash, (unsigned long long)a.stats.fragments,
                               (unsigned long long)a.stats.frag_written);
#ifndef PICA_NO_THREAD_API
        const Result b = render(seed, o, 5);
        CHECK_EQ(a.hash, b.hash);
        CHECK_EQ(a.stats.fragments, b.stats.fragments);
        CHECK_EQ(a.stats.frag_written, b.stats.frag_written);
        CHECK_EQ(a.stats.frag_depth, b.stats.frag_depth);
        CHECK_EQ(a.stats.frag_alpha, b.stats.frag_alpha);
        CHECK_EQ(a.stats.frag_stencil, b.stats.frag_stencil);
        CHECK_EQ(a.stats.frag_written_black, b.stats.frag_written_black);
        CHECK_EQ(a.stats.tri_no_coverage, b.stats.tri_no_coverage);
        CHECK_EQ(a.stats.triangles, b.stats.triangles);
        CHECK_EQ(a.stats.shader_invocations, b.stats.shader_invocations);
        CHECK_EQ(a.stats.shader_steps, b.stats.shader_steps);
#endif
        CHECK(a.stats.shader_invocations < a.stats.vertices);  // the meshes share vertices: each distinct index is shaded once
        if (a.stats.frag_written > 0) drawn_scenes++;
    }
    CHECK(drawn_scenes >= 30);  // the scenes draw something: the comparison means something
    return check_result();
}
