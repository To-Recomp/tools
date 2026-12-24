// SPDX-License-Identifier: GPL-3.0-or-later
// Shell helpers of the tests that run other programs (arm11-gen, cmake, the generated 3ds-run): portable (Linux, Windows).
#pragma once
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#ifdef _WIN32
#define E2E_POPEN _popen
#define E2E_PCLOSE _pclose
#else
#include <sys/wait.h>
#define E2E_POPEN popen
#define E2E_PCLOSE pclose
#endif

namespace e2e {

// A new, empty directory under $TMPDIR (the system's temporary directory when unset). "" when it cannot be made.
inline std::string make_temp_dir() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const char* base = std::getenv("TMPDIR");
    const fs::path root = base && *base ? fs::path(base) : fs::temp_directory_path(ec);
    std::random_device rd;
    for (int attempt = 0; attempt < 100; attempt++) {
        const fs::path d = root / ("arm11-e2e-" + std::to_string(rd()));
        if (fs::create_directory(d, ec)) return d.generic_string();
    }
    return "";
}

// Runs a command line through the shell (stderr joined to stdout); returns its exit status, -1 when it could not run or was killed.
inline int sh(const std::string& cmd, std::string* out = nullptr) {
#ifdef _WIN32
    // cmd.exe strips the outer quotes of a command line that starts with one
    FILE* p = E2E_POPEN(("\"" + cmd + " 2>&1\"").c_str(), "r");
#else
    FILE* p = E2E_POPEN((cmd + " 2>&1").c_str(), "r");
#endif
    if (!p) return -1;
    char b[512];
    while (size_t n = std::fread(b, 1, sizeof b, p))
        if (out) out->append(b, n);
    const int rc = E2E_PCLOSE(p);
#ifdef _WIN32
    return rc;
#else
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
#endif
}

inline void write_file(const std::string& path, const std::string& text) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f << text;
}

// Compares two directory trees: same files, same bytes.
inline bool same_tree(const std::string& a, const std::string& b) {
    namespace fs = std::filesystem;
    std::error_code ec;
    size_t na = 0, nb = 0;
    for (const auto& e : fs::recursive_directory_iterator(a, ec)) {
        if (!e.is_regular_file()) continue;
        na++;
        const fs::path other = fs::path(b) / fs::relative(e.path(), a);
        std::ifstream x(e.path(), std::ios::binary), y(other, std::ios::binary);
        if (!y) return false;
        const std::string sx((std::istreambuf_iterator<char>(x)), {}), sy((std::istreambuf_iterator<char>(y)), {});
        if (sx != sy) return false;
    }
    for (const auto& e : fs::recursive_directory_iterator(b, ec))
        if (e.is_regular_file()) nb++;
    return na == nb;
}

// "NAME=VALUE" in front of a command line, for the shell of this system (sh -c / cmd.exe).
inline std::string with_env(const std::string& name, const std::string& value, const std::string& cmd) {
#ifdef _WIN32
    return "set \"" + name + "=" + value + "\" && " + cmd;
#else
    return name + "=" + value + " " + cmd;
#endif
}

#ifdef ARM11_TEST_CMAKE
// The generator and compiler this build was configured with, for the CMake projects the tests configure themselves: a bare `cmake -S` would
// pick the system's default (NMake on Windows, which needs a developer prompt; MinGW or Clang with Ninja would not be found).
inline std::string generator_args() {
    std::string gen = std::string(" -G \"") + ARM11_TEST_GENERATOR + "\"";
    if (std::string(ARM11_TEST_PLATFORM).size()) gen += std::string(" -A \"") + ARM11_TEST_PLATFORM + "\"";
    if (std::string(ARM11_TEST_GENERATOR).rfind("Visual Studio", 0) != 0)
        gen += std::string(" -DCMAKE_CXX_COMPILER=\"") + ARM11_TEST_CXX + "\" -DCMAKE_MAKE_PROGRAM=\"" + ARM11_TEST_MAKE + "\"";
    return gen;
}

// Builds an executable from C++ sources with a throwaway CMake project in `dir` (the compiler of this build, so the same code compiles with
// GCC, Clang and MSVC alike: Visual Studio's compiler needs its environment, which CMake sets up and a bare command line does not).
// `libs` are static libraries by path, in link order. Warnings are errors: the generated code must compile clean. Returns the path of the
// executable, "" with the tool output in `log` on failure.
inline std::string build_exe(const std::string& dir, const std::vector<std::string>& sources, const std::vector<std::string>& includes, const std::vector<std::string>& libs,
                             std::string& log) {
    const auto list = [](const std::vector<std::string>& v) {
        std::string r;
        for (const auto& x : v) r += " \"" + x + "\"";
        return r;
    };
    std::string cm =
        "cmake_minimum_required(VERSION 3.20)\nproject(e2e_prog CXX)\nset(CMAKE_CXX_STANDARD 17)\nset(CMAKE_CXX_STANDARD_REQUIRED ON)\nset(CMAKE_CXX_EXTENSIONS OFF)\n"
        "find_package(Threads REQUIRED)\nadd_executable(prog" + list(sources) + ")\n";
    if (!includes.empty()) cm += "target_include_directories(prog PRIVATE" + list(includes) + ")\n";
    cm += "target_link_libraries(prog PRIVATE" + list(libs) + " Threads::Threads)\n"
          "if(MSVC)\n  target_compile_options(prog PRIVATE /W3 /WX /utf-8 /bigobj /fp:precise /Od)\n  target_compile_definitions(prog PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)\n"
          "else()\n  target_compile_options(prog PRIVATE -O0 -UNDEBUG -Wall -Wextra -Werror -ffp-contract=off)\nendif()\n"
          "if(WIN32 AND NOT MSVC)\n  target_link_options(prog PRIVATE -static)\nendif()\n";
    write_file(dir + "/CMakeLists.txt", cm);
    const std::string cmake = "\"" ARM11_TEST_CMAKE "\"", config = ARM11_TEST_CONFIG;
    const std::string gen = generator_args();
    std::string out;
    int rc = sh(cmake + " -S \"" + dir + "\" -B \"" + dir + "/b\"" + gen + " -DCMAKE_BUILD_TYPE=" + config, &out);
    if (rc == 0) rc = sh(cmake + " --build \"" + dir + "/b\" --config " + config + " --target prog -j2", &out);
    log += out;
    if (rc != 0) return "";
    for (const char* cand : {"/b/prog", "/b/prog.exe", "/b/Release/prog.exe", "/b/Debug/prog.exe", "/b/RelWithDebInfo/prog.exe", "/b/MinSizeRel/prog.exe"})
        if (std::ifstream(dir + cand).good()) return dir + cand;
    log += "executable not found\n";
    return "";
}
#endif

inline void remove_all(const std::string& dir) {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

}  // namespace e2e
