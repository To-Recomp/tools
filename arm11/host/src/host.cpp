// SPDX-License-Identifier: GPL-3.0-or-later
#include "arm11host/host.hpp"

#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <chrono>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "arm11/container.hpp"
#include "kernel.hpp"

namespace arm11host {
namespace {

void usage() {
    std::fputs(
        "usage: 3ds-run <image> [--partition N] [--trace] [--lenient] [--timeout SECONDS] [--save-dir DIR] [--screenshot N FILE]\n"
        "  <image>      decrypted NCSD (.3ds, .cci) or NCCH (.cxi): the executable the code was generated from\n"
        "  --trace      log every SVC and every function entered (stderr)\n"
        "  --trace-ipc NAME  log every request and reply of the services whose name starts with NAME (e.g. fs:USER, APT)\n"
        "  --watch ADDR log every entry of the function at ADDR with r0-r3, sp and lr (repeatable; slows the run down)\n"
        "  --dump ADDR LEN FILE  at the end of the run write LEN guest bytes from ADDR to FILE (repeatable; debugging aid)\n"
        "  --lenient    log an unimplemented SVC and answer it with an error instead of stopping (discovery: see how far the title gets)\n"
        "  --timeout S  stop the process after S seconds (exit status 124)\n"
        "  --screenshot N FILE  N seconds after the start write both LCD framebuffers as FILE-top.png and FILE-bottom.png (repeatable)\n"
        "  --press KEY AT DURATION  hold a key (A B X Y L R ZL ZR START SELECT UP DOWN LEFT RIGHT) from AT seconds for DURATION seconds (repeatable)\n"
        "  --peek ADDR N        with every screenshot (and at the end) log N guest words from ADDR (debugging aid; repeatable)\n"
        "  --parallel   run guest threads truly in parallel (default: one at a time on the one application core, switching when a thread blocks or is preempted)\n"
        "  --save-dir D host directory of the title's save-data archive (created on demand; without it the archive does not exist)\n"
        "exit status: svcExitProcess code; 124 timeout; 70 guest fault; 71 err:f ThrowFatalError; 2 usage or load error\n",
        stderr);
}

}  // namespace

int run(int argc, char** argv, const arm11rt::Program& program) {
    std::string image;
    int partition = -1;
    bool trace = false, lenient = false, parallel = false;
    std::string save_dir, trace_ipc;
    std::vector<uint32_t> watch;
    struct Dump {
        uint32_t addr, len;
        std::string file;
    };
    std::vector<Dump> dumps;
    double timeout = 0;
    std::vector<std::pair<double, std::string>> shots;
    std::vector<std::pair<uint32_t, uint32_t>> peeks;
    struct Press {
        double at, duration;
        uint32_t bit;
    };
    std::vector<Press> presses;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--trace") trace = true;
        else if (a == "--lenient") lenient = true;
        else if (a == "--parallel") parallel = true;
        else if (a == "--save-dir" && i + 1 < argc) save_dir = argv[++i];
        else if (a == "--trace-ipc" && i + 1 < argc) trace_ipc = argv[++i];
        else if (a == "--watch" && i + 1 < argc) watch.push_back(uint32_t(std::strtoul(argv[++i], nullptr, 0)));
        else if (a == "--partition" && i + 1 < argc) partition = std::atoi(argv[++i]);
        else if (a == "--dump" && i + 3 < argc) {
            dumps.push_back({uint32_t(std::strtoul(argv[i + 1], nullptr, 0)), uint32_t(std::strtoul(argv[i + 2], nullptr, 0)), argv[i + 3]});
            i += 3;
        } else if (a == "--peek" && i + 2 < argc) {
            peeks.emplace_back(uint32_t(std::strtoul(argv[i + 1], nullptr, 0)), uint32_t(std::atoi(argv[i + 2])));
            i += 2;
        } else if (a == "--press" && i + 3 < argc) {
            const uint32_t bit = ctrhle::key_bit(argv[i + 1]);
            if (!bit) {
                std::fprintf(stderr, "3ds-run: unknown key %s\n", argv[i + 1]);
                return 2;
            }
            presses.push_back(Press{std::atof(argv[i + 2]), std::atof(argv[i + 3]), bit});
            i += 3;
        } else if (a == "--screenshot" && i + 2 < argc) {
            shots.emplace_back(std::atof(argv[i + 1]), argv[i + 2]);
            i += 2;
        } else if (a == "--timeout" && i + 1 < argc) timeout = std::atof(argv[++i]);
        else if (!a.empty() && a[0] != '-' && image.empty()) image = a;
        else {
            usage();
            return 2;
        }
    }
    if (image.empty()) {
        usage();
        return 2;
    }

    arm11::Executable exe;
    std::shared_ptr<const arm11::Source> source;
    try {
        source = std::make_shared<arm11::FileSource>(image);
        exe = arm11::load_executable(*source, partition);
    } catch (const arm11::Error& e) {
        std::fprintf(stderr, "3ds-run: %s\n", e.what());
        return 2;
    }
    if (program.has_hash && std::memcmp(program.code_sha256, exe.code_sha256.data(), 32) != 0) {
        std::fprintf(stderr, "3ds-run: this build was generated from another executable (.code SHA-256 %s, expected %s); run arm11-gen on this image\n",
                     arm11::to_hex(exe.code_sha256).c_str(), [&] {
                         arm11::Sha256Digest d;
                         std::memcpy(d.data(), program.code_sha256, 32);
                         return arm11::to_hex(d);
                     }().c_str());
        return 2;
    }
    if (exe.image.entry != program.entry) {
        std::fprintf(stderr, "3ds-run: entry point 0x%08x differs from the generated one 0x%08x\n", exe.image.entry, program.entry);
        return 2;
    }

    static arm11rt::System sys;  // never destroyed: the process ends with _Exit
    sys.trace = trace;
    sys.watch = watch;
    sys.load_program(program);
    Options opt;
    opt.lenient = lenient;
    opt.parallel = parallel;
    opt.save_dir = save_dir;
    opt.trace_ipc = trace_ipc;
    static Kernel kernel(sys, exe, program, source, opt);
    std::string err;
    if (!kernel.setup_process(err)) {
        std::fprintf(stderr, "3ds-run: %s\n", err.c_str());
        return 2;
    }
    kernel.start_main();
    if (!presses.empty()) {
        // key events in time order: the held mask after each one
        std::thread([&presses] {
            std::vector<std::pair<double, std::pair<uint32_t, bool>>> ev;
            for (const Press& p : presses) {
                ev.push_back({p.at, {p.bit, true}});
                ev.push_back({p.at + p.duration, {p.bit, false}});
            }
            std::stable_sort(ev.begin(), ev.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            const auto t0 = std::chrono::steady_clock::now();
            uint32_t held = 0;
            for (const auto& e : ev) {
                std::this_thread::sleep_until(t0 + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(e.first)));
                held = e.second.second ? held | e.second.first : held & ~e.second.first;
                kernel.set_buttons(held);
            }
        }).detach();
    }
    std::thread shooter;
    if (!shots.empty() || !peeks.empty()) {
        if (shots.empty()) shots.emplace_back(5.0, "");
        std::sort(shots.begin(), shots.end());
        shooter = std::thread([&shots, &peeks] {
            const auto t0 = std::chrono::steady_clock::now();
            for (const auto& s : shots) {
                std::this_thread::sleep_until(t0 + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(s.first)));
                if (!s.second.empty()) kernel.screenshot(s.second);
                for (const auto& p : peeks) kernel.peek(p.first, p.second);
            }
        });
        shooter.detach();
    }
    const int code = kernel.wait(timeout);
    for (const Dump& d : dumps) kernel.dump(d.addr, d.len, d.file);
    kernel.log_service_summary();
    std::fflush(stdout);
    std::fflush(stderr);
    _exit(code);  // other guest threads may be blocked in host waits: do not join them
}

}  // namespace arm11host
