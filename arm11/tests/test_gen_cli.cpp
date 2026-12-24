// SPDX-License-Identifier: GPL-3.0-or-later
// arm11-gen command line: outputs, namespace option, refusals; the generated CMake project builds 3ds-run.
// argv[1] = arm11-gen, argv[2] = tools/arm11 source directory, argv[3] = cmake, argv[4] = scratch directory prefix
#include <fstream>
#include <sstream>

#include "check.hpp"
#include "e2e_util.hpp"
#include "synth.hpp"

namespace {
bool has(const std::string& s, const char* t) { return s.find(t) != std::string::npos; }
std::string slurp(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}
void write_ncch(const std::string& path, bool no_crypto) {
    synth::Spec s;
    s.text.assign(0x1000, 0);
    const uint32_t words[] = {0xE3A00007, 0xEF000003};  // mov r0, #7; svc 3
    for (int i = 0; i < 2; i++)
        for (int b = 0; b < 4; b++) s.text[4 * i + b] = uint8_t(words[i] >> (8 * b));
    for (size_t o = 8; o < 0x1000; o += 4) s.text[o] = 0xF0, s.text[o + 1] = 0x00, s.text[o + 2] = 0xF0, s.text[o + 3] = 0xE7;
    s.ro.assign(0x100, 0);
    s.data.assign(0x100, 0);
    s.no_crypto = no_crypto;
    const std::vector<uint8_t> n = synth::build_ncch(s);
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(n.data()), std::streamsize(n.size()));
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 5) return 2;
    // programs and folders with a space in their names (C:/Program Files/CMake/bin/cmake.exe) are quoted for the shell
    const auto quoted = [](const char* p) { return "\"" + std::string(p) + "\""; };
    const std::string gen = quoted(argv[1]), root = quoted(argv[2]), cmake = quoted(argv[3]);
    const std::string dir = e2e::make_temp_dir();
    CHECK(!dir.empty());
    write_ncch(dir + "/ok.cxi", true);
    write_ncch(dir + "/enc.cxi", false);

    std::string out;
    CHECK_EQ(e2e::sh(gen, &out), 2);
    CHECK(has(out, "usage: arm11-gen"));
    CHECK_EQ(e2e::sh(gen + " " + dir + "/ok.cxi " + dir + "/o --bogus", &out), 2);
    out.clear();
    CHECK_EQ(e2e::sh(gen + " " + dir + "/missing.cxi " + dir + "/o", &out), 1);
    CHECK(has(out, "cannot open"));
    out.clear();
    CHECK_EQ(e2e::sh(gen + " " + dir + "/enc.cxi " + dir + "/o", &out), 1);
    CHECK(has(out, "encrypted") && has(out, "third-party"));

    out.clear();
    CHECK_EQ(e2e::sh(gen + " " + dir + "/ok.cxi " + dir + "/g --namespace mygame --insns-per-file 1000", &out), 0);
    CHECK(has(out, "functions: 1, instructions: 2"));
    CHECK(has(out, "untranslatable addresses: 0"));
    for (const char* f : {"arm11_decls.hpp", "arm11_gen_0000.cpp", "arm11_program.cpp", "main.cpp", "CMakeLists.txt"}) CHECK(!slurp(dir + "/g/" + f).empty());
    CHECK(has(slurp(dir + "/g/main.cpp"), "arm11host::run(argc, argv, mygame::program)"));
    CHECK(has(slurp(dir + "/g/arm11_decls.hpp"), "namespace mygame {") && has(slurp(dir + "/g/arm11_decls.hpp"), "void fa_00100000(arm11rt::Cpu& c);"));
    const std::string prog = slurp(dir + "/g/arm11_program.cpp");
    CHECK(has(prog, "{0x00100000u, fa_00100000},"));
    CHECK(has(prog, "true, {0x"));  // the SHA-256 of the .code the code was generated from
    CHECK(has(prog, "\"SYNTH\""));
    CHECK(has(slurp(dir + "/g/arm11_gen_0000.cpp"), "svc(c, 3);"));

    // a second run with fewer units removes the units the first run wrote
    std::ofstream(dir + "/g/arm11_gen_0007.cpp") << "// stale\n";
    std::ofstream(dir + "/g/notes.txt") << "kept\n";
    out.clear();
    CHECK_EQ(e2e::sh(gen + " " + dir + "/ok.cxi " + dir + "/g --namespace mygame", &out), 0);
    CHECK(slurp(dir + "/g/arm11_gen_0007.cpp").empty());
    CHECK(!slurp(dir + "/g/arm11_gen_0000.cpp").empty());
    CHECK(!slurp(dir + "/g/notes.txt").empty());

    // the generated CMake project builds 3ds-run (the arm11 libraries come from -DARM11_ROOT)
    out.clear();
    int rc = e2e::sh(cmake + " -S " + dir + "/g -B " + dir + "/b" + e2e::generator_args() + " -DARM11_ROOT=" + root + " -DCMAKE_BUILD_TYPE=" + ARM11_TEST_CONFIG, &out);
    if (rc != 0) std::fprintf(stderr, "%s\n", out.c_str());
    CHECK_EQ(rc, 0);
    out.clear();
    rc = e2e::sh(cmake + " --build " + dir + "/b --config " + ARM11_TEST_CONFIG + " -j2 --target 3ds-run", &out);
    if (rc != 0) std::fprintf(stderr, "%s\n", out.c_str());
    CHECK_EQ(rc, 0);
    out.clear();
    std::string exe;  // single-configuration generators write it in b/, Visual Studio in b/Release/
    for (const char* cand : {"/b/3ds-run", "/b/3ds-run.exe", "/b/Release/3ds-run.exe"})
        if (std::ifstream(dir + cand).good()) exe = dir + cand;
    CHECK(!exe.empty());
    rc = e2e::sh("\"" + exe + "\" " + dir + "/ok.cxi", &out);
    CHECK_EQ(rc, 7);  // mov r0, #7; svc 3: ExitProcess(7)
    if (!std::getenv("ARM11_KEEP_E2E")) e2e::remove_all(dir);
    return check_result();
}
