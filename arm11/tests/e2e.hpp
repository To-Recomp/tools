// SPDX-License-Identifier: GPL-3.0-or-later
// End-to-end helper: generate C++ for a synthetic image, compile it with the host compiler (-Wall -Wextra -Werror) together with
// e2e_runner.cpp and libarm11rt, and talk to the resulting program over a pipe. The compiler and paths come from CMake definitions.
#pragma once
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "arm11/analysis.hpp"
#include "arm11/gen.hpp"
#include "asm.hpp"
#include "check.hpp"

namespace e2e {

inline std::string make_temp_dir() {
    const char* base = std::getenv("TMPDIR");
    std::string t = std::string(base && *base ? base : "/tmp") + "/arm11-e2e-XXXXXX";
    std::vector<char> buf(t.begin(), t.end());
    buf.push_back(0);
    if (!mkdtemp(buf.data())) return "";
    return buf.data();
}

inline int sh(const std::string& cmd, std::string* out = nullptr) {
    FILE* p = popen((cmd + " 2>&1").c_str(), "r");
    if (!p) return -1;
    char b[512];
    while (size_t n = std::fread(b, 1, sizeof b, p))
        if (out) out->append(b, n);
    int rc = pclose(p);
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
}

inline void write_file(const std::string& path, const std::string& text) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f << text;
}

class Program {
public:
    std::string dir;
    arm11::GenResult gen;
    arm11::Analysis an;

    // Generates from `prog` (analysis with default options), compiles and starts the runner. Returns false (with the compiler output
    // in `log`) when the generated code does not compile cleanly.
    bool build(const tasm::Prog& prog, const arm11::GenOptions& opt, std::string& log) {
        dir = make_temp_dir();
        if (dir.empty()) return false;
        an = arm11::analyze(prog.img);
        gen = arm11::generate(prog.img, an, opt, nullptr);
        std::string srcs;
        for (const auto& f : gen.files) {
            write_file(dir + "/" + f.name, f.text);
            if (f.name.size() > 4 && f.name.substr(f.name.size() - 4) == ".cpp" && f.name != "main.cpp") srcs += " " + dir + "/" + f.name;
        }
        const arm11::Region& text = prog.img.regions[0];
        write_file(dir + "/text.bin", std::string(text.bytes.begin(), text.bytes.end()));
        const std::string cmd = std::string(ARM11_TEST_CXX) + " -std=c++17 -O0 -Wall -Wextra -Werror -ffp-contract=off -I" + ARM11_TEST_INCLUDE + " -I" + dir + srcs + " " +
                                ARM11_TEST_RUNNER + " " + ARM11_TEST_RT_LIB + " -pthread -o " + dir + "/runner";
        const int rc = sh(cmd, &log);
        if (rc != 0) return false;
        return start();
    }

    // One request, one reply line.
    std::string run(const std::string& line) {
        const std::string req = line + "\n";
        if (write(to_, req.data(), req.size()) < 0) return "";
        std::string reply;
        char ch;
        while (read(from_, &ch, 1) == 1 && ch != '\n') reply.push_back(ch);
        return reply;
    }

    ~Program() {
        if (to_ >= 0) close(to_);
        if (from_ >= 0) close(from_);
        if (pid_ > 0) waitpid(pid_, nullptr, 0);
        if (!dir.empty() && !std::getenv("ARM11_KEEP_E2E")) sh("rm -rf " + dir);
    }

private:
    int to_ = -1, from_ = -1, pid_ = -1;

    bool start() {
        int in[2], out[2];
        if (pipe(in) || pipe(out)) return false;
        pid_ = fork();
        if (pid_ == 0) {
            dup2(in[0], 0);
            dup2(out[1], 1);
            close(in[0]), close(in[1]), close(out[0]), close(out[1]);
            const std::string runner = dir + "/runner", text = dir + "/text.bin";
            execl(runner.c_str(), runner.c_str(), text.c_str(), static_cast<char*>(nullptr));
            _exit(127);
        }
        close(in[0]);
        close(out[1]);
        to_ = in[1];
        from_ = out[0];
        return true;
    }
};

// Parses "ok r0=.. ..." into a register/value lookup.
inline bool field(const std::string& reply, const std::string& name, uint32_t& v) {
    const std::string key = " " + name + "=";
    const size_t p = reply.find(key);
    if (p == std::string::npos) return false;
    v = uint32_t(std::strtoull(reply.c_str() + p + key.size(), nullptr, 16));
    return true;
}

}  // namespace e2e
