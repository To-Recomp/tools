// SPDX-License-Identifier: GPL-3.0-or-later
// arm11-gen: turns the functions found in a decrypted 3DS executable into C++ (see docs/adr/0002-generated-code-model.md).
#include <sys/stat.h>

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

#include "arm11/analysis.hpp"
#include "arm11/container.hpp"
#include "arm11/gen.hpp"

using namespace arm11;

namespace {

void usage() {
    std::fputs(
        "usage: arm11-gen <image> <out-dir> [--namespace NAME] [--partition N] [--insns-per-file N] [--track-pc] [--no-comments]\n"
        "  <image>    decrypted NCSD (.3ds, .cci) or NCCH (.cxi)\n"
        "  <out-dir>  receives arm11_decls.hpp, arm11_gen_NNNN.cpp, arm11_program.cpp, main.cpp and a CMakeLists.txt that builds 3ds-run\n"
        "The output is a translation of the executable: keep it out of version control and do not distribute it.\n",
        stderr);
}

bool make_dir(const std::string& path) {
    struct stat st;
    if (stat(path.c_str(), &st) == 0) return S_ISDIR(st.st_mode);
    return mkdir(path.c_str(), 0777) == 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        usage();
        return 2;
    }
    const std::string image = argv[1], out = argv[2];
    GenOptions opt;
    int partition = -1;
    for (int i = 3; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--namespace" && i + 1 < argc) opt.ns = argv[++i];
        else if (a == "--partition" && i + 1 < argc) partition = std::atoi(argv[++i]);
        else if (a == "--insns-per-file" && i + 1 < argc) opt.insns_per_file = uint32_t(std::strtoul(argv[++i], nullptr, 0));
        else if (a == "--track-pc") opt.track_pc = true;
        else if (a == "--no-comments") opt.comments = false;
        else {
            usage();
            return 2;
        }
    }
    try {
        FileSource src(image);
        Executable x = load_executable(src, partition);
        opt.program_name = x.exheader.title;
        Analysis an = analyze(x.image);
        GenResult r = generate(x.image, an, opt, &x.code_sha256);
        if (!make_dir(out)) {
            std::fprintf(stderr, "arm11-gen: cannot create %s\n", out.c_str());
            return 1;
        }
        for (const GenFile& f : r.files) {
            std::ofstream o(out + "/" + f.name, std::ios::binary | std::ios::trunc);
            o << f.text;
            if (!o) {
                std::fprintf(stderr, "arm11-gen: cannot write %s/%s\n", out.c_str(), f.name.c_str());
                return 1;
            }
        }
        std::printf("functions: %" PRIu64 ", instructions: %" PRIu64 ", files: %" PRIu64 "\n", r.stats.functions, r.stats.instructions, r.stats.files);
        std::printf("jump tables as switch: %" PRIu64 ", calls through mov lr,pc: %" PRIu64 ", function-to-function transfers: %" PRIu64 ", untranslatable addresses: %" PRIu64 "\n",
                    r.stats.switches, r.stats.lr_calls, r.stats.tail_nodes, r.stats.stubs);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "arm11-gen: %s\n", e.what());
        return 1;
    }
    return 0;
}
