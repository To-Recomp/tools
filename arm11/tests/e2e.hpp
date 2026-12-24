// SPDX-License-Identifier: GPL-3.0-or-later
// End-to-end helper: generate C++ for a synthetic image, compile it (warnings are errors) with e2e_runner.cpp and libarm11rt through a throwaway
// CMake project (e2e_util.hpp: build_exe), and talk to the resulting program over its standard input and output. Linux and Windows.
#pragma once
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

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
#include "e2e_util.hpp"

namespace e2e {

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
        for (const auto& f : gen.files)
            if (f.name != "CMakeLists.txt") write_file(dir + "/" + f.name, f.text);  // (build_exe writes the project of this test)
        const arm11::Region& text = prog.img.regions[0];
        write_file(dir + "/text.bin", std::string(text.bytes.begin(), text.bytes.end()));
        std::vector<std::string> sources;
        for (const auto& f : gen.files)
            if (f.name.size() > 4 && f.name.substr(f.name.size() - 4) == ".cpp" && f.name != "main.cpp") sources.push_back(dir + "/" + f.name);
        sources.push_back(ARM11_TEST_RUNNER);
        exe_ = build_exe(dir, sources, {ARM11_TEST_INCLUDE, dir}, {ARM11_TEST_RT_LIB}, log);
        if (exe_.empty()) return false;
        return start();
    }

    // One request, one reply line.
    std::string run(const std::string& line) {
        const std::string req = line + "\n";
        std::string reply;
#ifdef _WIN32
        DWORD n = 0;
        if (!WriteFile(to_, req.data(), DWORD(req.size()), &n, nullptr)) return "";
        char ch;
        while (ReadFile(from_, &ch, 1, &n, nullptr) && n == 1 && ch != '\n')
            if (ch != '\r') reply.push_back(ch);
#else
        if (write(to_, req.data(), req.size()) < 0) return "";
        char ch;
        while (read(from_, &ch, 1) == 1 && ch != '\n') reply.push_back(ch);
#endif
        return reply;
    }

    ~Program() {
#ifdef _WIN32
        if (to_) CloseHandle(to_);
        if (from_) CloseHandle(from_);
        if (proc_) {
            WaitForSingleObject(proc_, 10000);
            CloseHandle(proc_);
        }
#else
        if (to_ >= 0) close(to_);
        if (from_ >= 0) close(from_);
        if (pid_ > 0) waitpid(pid_, nullptr, 0);
#endif
        if (!dir.empty() && !std::getenv("ARM11_KEEP_E2E")) remove_all(dir);
    }

private:
    std::string exe_;
#ifdef _WIN32
    HANDLE to_ = nullptr, from_ = nullptr, proc_ = nullptr;

    bool start() {
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};  // inheritable ends for the child
        HANDLE in_r = nullptr, in_w = nullptr, out_r = nullptr, out_w = nullptr;
        if (!CreatePipe(&in_r, &in_w, &sa, 0) || !CreatePipe(&out_r, &out_w, &sa, 0)) return false;
        SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);  // the parent's ends stay out of the child
        SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOA si{};
        si.cb = sizeof si;
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = in_r;
        si.hStdOutput = out_w;
        si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        PROCESS_INFORMATION pi{};
        std::string cmd = "\"" + exe_ + "\" \"" + dir + "/text.bin\"";
        const BOOL ok = CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi);
        CloseHandle(in_r);
        CloseHandle(out_w);
        if (!ok) return false;
        CloseHandle(pi.hThread);
        proc_ = pi.hProcess;
        to_ = in_w;
        from_ = out_r;
        return true;
    }
#else
    int to_ = -1, from_ = -1, pid_ = -1;

    bool start() {
        int in[2], out[2];
        if (pipe(in) || pipe(out)) return false;
        pid_ = fork();
        if (pid_ == 0) {
            dup2(in[0], 0);
            dup2(out[1], 1);
            close(in[0]), close(in[1]), close(out[0]), close(out[1]);
            const std::string text = dir + "/text.bin";
            execl(exe_.c_str(), exe_.c_str(), text.c_str(), static_cast<char*>(nullptr));
            _exit(127);
        }
        close(in[0]);
        close(out[1]);
        to_ = in[1];
        from_ = out[0];
        return true;
    }
#endif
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
