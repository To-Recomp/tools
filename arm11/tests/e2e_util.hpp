// SPDX-License-Identifier: GPL-3.0-or-later
// Shell helpers of the tests that run other programs (arm11-gen, cmake, the generated 3ds-run): portable (Linux, Windows).
#pragma once
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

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

inline void remove_all(const std::string& dir) {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

inline void write_file(const std::string& path, const std::string& text) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f << text;
}

}  // namespace e2e
