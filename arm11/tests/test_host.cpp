// SPDX-License-Identifier: GPL-3.0-or-later
// 3ds-run end to end: a program assembled from host_programs/<name>.s is wrapped in a synthetic NCCH, arm11-gen turns it into C++,
// the host compiler builds it with the 3ds-run host library, and the resulting 3ds-run is started on the image.
// The image, the generation and the build happen when the tests are built (tests/CMakeLists.txt, target host_prog_<name>: same compiler, same
// flags, on every system); this program runs the result.
// Usage: test_host <basic|threads|syscore|mutex_exit|arbiter|hle_srv|hle_gsp|hle_errf|unimplemented_svc|spin|bad_call|timer|thread_gone|wake_order>
//        test_host --image <name> FILE      writes the synthetic image of a program (used by the build)
#include <cstring>
#include <fstream>

#include "check.hpp"
#include "e2e_util.hpp"
#include "host_programs/arbiter.inc"
#include "host_programs/bad_call.inc"
#include "host_programs/basic.inc"
#include "host_programs/hle_errf.inc"
#include "host_programs/hle_gsp.inc"
#include "host_programs/hle_srv.inc"
#include "host_programs/mutex_exit.inc"
#include "host_programs/spin.inc"
#include "host_programs/syscore.inc"
#include "host_programs/timer.inc"
#include "host_programs/thread_gone.inc"
#include "host_programs/threads.inc"
#include "host_programs/unimplemented_svc.inc"
#include "host_programs/wake_order.inc"
#include "synth.hpp"

namespace {

std::vector<uint8_t> bytes_of(const uint32_t* w, size_t n) {
    std::vector<uint8_t> v;
    for (size_t i = 0; i < n; i++)
        for (int b = 0; b < 4; b++) v.push_back(uint8_t(w[i] >> (8 * b)));
    return v;
}

void write_image(const std::string& path, const std::vector<uint8_t>& text) {
    synth::Spec s;
    s.text = text;
    s.ro.assign(0x100, 0x11);
    s.data.assign(0x100, 0x22);
    const std::vector<uint8_t> n = synth::build_ncch(s);
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(n.data()), std::streamsize(n.size()));
}

bool has(const std::string& s, const char* t) { return s.find(t) != std::string::npos; }

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const bool emit = std::string(argv[1]) == "--image";
    if (emit && argc < 4) return 2;
    const std::string name = emit ? argv[2] : argv[1];
    std::vector<uint8_t> text;
    if (name == "basic") text = bytes_of(kHostBasicWords, sizeof kHostBasicWords / 4);
    else if (name == "threads") text = bytes_of(kHostThreadsWords, sizeof kHostThreadsWords / 4);
    else if (name == "mutex_exit") text = bytes_of(kHostMutexExitWords, sizeof kHostMutexExitWords / 4);
    else if (name == "hle_srv") text = bytes_of(kHostHleSrvWords, sizeof kHostHleSrvWords / 4);
    else if (name == "hle_gsp") text = bytes_of(kHostHleGspWords, sizeof kHostHleGspWords / 4);
    else if (name == "hle_errf") text = bytes_of(kHostHleErrfWords, sizeof kHostHleErrfWords / 4);
    else if (name == "unimplemented_svc") text = bytes_of(kHostUnimplementedSvcWords, sizeof kHostUnimplementedSvcWords / 4);
    else if (name == "syscore") text = bytes_of(kHostSyscoreWords, sizeof kHostSyscoreWords / 4);
    else if (name == "spin") text = bytes_of(kHostSpinWords, sizeof kHostSpinWords / 4);
    else if (name == "timer") text = bytes_of(kHostTimerWords, sizeof kHostTimerWords / 4);
    else if (name == "thread_gone") text = bytes_of(kHostThreadGoneWords, sizeof kHostThreadGoneWords / 4);
    else if (name == "arbiter") text = bytes_of(kHostArbiterWords, sizeof kHostArbiterWords / 4);
    else if (name == "wake_order") text = bytes_of(kHostWakeOrderWords, sizeof kHostWakeOrderWords / 4);
    else if (name == "bad_call") text = bytes_of(kHostBadCallWords, sizeof kHostBadCallWords / 4);
    else return 2;

    if (emit) {
        write_image(argv[3], text);
        return 0;
    }
    const std::string dir = e2e::make_temp_dir();
    CHECK(!dir.empty());
    const std::string image = ARM11_TEST_IMAGE, gen = dir + "/gen";

    std::string out;
    int rc = e2e::sh("\"" + std::string(ARM11_TEST_GEN) + "\" \"" + image + "\" \"" + gen + "\"", &out);
    CHECK_EQ(rc, 0);
    CHECK(has(out, "functions:"));
    // the generated sources are deterministic: a second run gives identical files
    const std::string gen2 = dir + "/gen2";
    CHECK_EQ(e2e::sh("\"" + std::string(ARM11_TEST_GEN) + "\" \"" + image + "\" \"" + gen2 + "\""), 0);
    CHECK(e2e::same_tree(gen, gen2));
    // ... and the build used the same sources (the program under test is built from them)
    out.clear();
    const std::string exe = std::string("\"") + ARM11_TEST_PROG + "\"";
    if (true) {
        auto run = [&](const std::string& args, std::string& output) { output.clear(); return e2e::sh(exe + " \"" + image + "\" " + args, &output); };
        if (name == "basic") {
            rc = run("--timeout 20", out);
            CHECK_EQ(rc, 7);
            CHECK(has(out, "hello"));
            rc = run("--timeout 20 --trace", out);
            CHECK_EQ(rc, 7);
            CHECK(has(out, "svc 0x3d OutputDebugString") && has(out, "[t0] 00100000 depth=") && has(out, "svc 0x24 WaitSynchronization1"));
            // an image of another executable is refused
            const std::string other = dir + "/other.cxi";
            write_image(other, bytes_of(kHostSpinWords, sizeof kHostSpinWords / 4));
            out.clear();
            rc = e2e::sh(exe + " \"" + other + "\"", &out);
            CHECK_EQ(rc, 2);
            CHECK(has(out, "generated from another executable"));
            rc = e2e::sh(exe + " \"" + dir + "/missing.cxi\"", &out);
            CHECK_EQ(rc, 2);
            rc = e2e::sh(exe, &out);
            CHECK_EQ(rc, 2);
            CHECK(has(out, "usage:"));
            // --script: a good file runs, a bad line is refused with its number, a missing file is refused
            std::ofstream(dir + "/good.txt") << "# input\npress A 1 0.1 every 1 until 3\nstick 10 20 1f 5f\n";
            rc = run("--timeout 20 --script \"" + dir + "/good.txt\"", out);
            CHECK_EQ(rc, 7);
            std::ofstream(dir + "/bad.txt") << "press A 1 0.1\nhold A 2 1\n";
            rc = run("--script \"" + dir + "/bad.txt\"", out);
            CHECK_EQ(rc, 2);
            CHECK(has(out, "line 2: unknown command 'hold'"));
            rc = run("--script \"" + dir + "/none.txt\"", out);
            CHECK_EQ(rc, 2);
            CHECK(has(out, "cannot read the script"));
        } else if (name == "threads") {
            rc = run("--timeout 60", out);
            if (rc != 0) std::fprintf(stderr, "%s\n", out.c_str());
            CHECK_EQ(rc, 0);
        } else if (name == "syscore") {
            rc = run("--timeout 20", out);  // a thread for the system core spins at a higher priority than the main thread and still lets it run
            if (rc != 7) std::fprintf(stderr, "%s\n", out.c_str());
            CHECK_EQ(rc, 7);
        } else if (name == "mutex_exit") {
            rc = run("--timeout 20", out);
            if (rc != 0) std::fprintf(stderr, "%s\n", out.c_str());
            CHECK_EQ(rc, 0);
        } else if (name == "hle_srv") {
            rc = run("--timeout 20", out);
            if (rc != 0) std::fprintf(stderr, "%s\n", out.c_str());
            CHECK_EQ(rc, 0);
            CHECK(has(out, "hle: first request srv: 0x0001 RegisterClient"));
            CHECK(has(out, "hle: first request srv: 0x0005 GetServiceHandle"));
            CHECK(has(out, "hle: first request fs:USER 0x0801 Initialize") == false);  // never sent: the program asks GetMediaType only
            CHECK(has(out, "hle: first request fs:USER 0x0868 GetMediaType"));
            CHECK(has(out, "hle: service unavailable: soc:U"));
            CHECK(has(out, "service not implemented: ac:u (svcConnectToPort)"));
        } else if (name == "hle_gsp") {
            rc = run("--timeout 20", out);
            if (rc != 0) std::fprintf(stderr, "%s\n", out.c_str());
            CHECK_EQ(rc, 0);
            CHECK(has(out, "hle: gx DisplayTransfer src 0x14000000 dst 0x1f000000 in dim 0x01e00190 out dim 0x01e00190 flags 0x00001000"));
            CHECK(has(out, "hle: first request gsp::Gpu 0x0013 RegisterInterruptRelayQueue"));
            CHECK(has(out, "hle: gpu: "));
            CHECK(!has(out, "hle: gl: "));  // without a window the default (auto) is the software model: no backend line
            CHECK(has(out, "--gpu auto: using the software renderer: "));
            CHECK(has(out, "no window") || has(out, "no OpenGL backend"));
            // --gpu auto with a window: the OpenGL backend where a context can be had (the test environment offers an offscreen one), else the software
            // renderer with the reason, in a window made for it; never an error. The dummy video driver has no OpenGL: always the fallback.
            rc = run("--timeout 20 --window --gpu auto", out);
            if (!has(out, "this build has no window")) {  // a build with SDL3
                CHECK_EQ(rc, 0);
                CHECK(has(out, "--gpu auto: using the OpenGL backend") || has(out, "--gpu auto: using the software renderer: no OpenGL"));
                rc = e2e::sh(e2e::with_env("SDL_VIDEODRIVER", "dummy", exe + " \"" + image + "\" --timeout 20 --window"), &out);
                CHECK_EQ(rc, 0);
                CHECK(has(out, "--gpu auto: using the software renderer: no OpenGL"));
                CHECK(has(out, "hle: gx DisplayTransfer src 0x14000000 dst 0x1f000000"));
                rc = e2e::sh(e2e::with_env("SDL_VIDEODRIVER", "dummy", exe + " \"" + image + "\" --timeout 20 --window --gpu gl"), &out);
                CHECK_EQ(rc, 2);  // explicit gl without a context stays an error
            }
            // --gpu: the software model by name, the OpenGL backend where a context can be had (else it says so and the run is refused), nothing else
            rc = run("--timeout 20 --gpu software", out);
            CHECK_EQ(rc, 0);
            rc = run("--gpu bogus", out);
            CHECK_EQ(rc, 2);
            CHECK(has(out, "usage:"));
            rc = run("--timeout 20 --gpu gl", out);
            if (rc == 2 && (has(out, "no OpenGL 3.3 core context") || has(out, "no OpenGL backend"))) {
                std::fprintf(stderr, "test_host hle_gsp: --gpu gl not available here: skipped\n");
            } else {
                CHECK_EQ(rc, 0);
                CHECK(has(out, "hle: gx DisplayTransfer src 0x14000000 dst 0x1f000000"));
                CHECK(has(out, "hle: gl: "));
            }
        } else if (name == "hle_errf") {
            rc = run("--timeout 20", out);
            CHECK_EQ(rc, 71);
            CHECK(has(out, "hle: err:f ThrowFatalError: type 4 (Result failure) result 0xc8804464"));
            CHECK(has(out, "hle: err:f message: boom"));
        } else if (name == "unimplemented_svc") {
            rc = run("--timeout 20", out);
            CHECK_EQ(rc, 70);
            CHECK(has(out, "svc 0x11 (GetCurrentProcessorNumber) is not implemented"));
            rc = run("--timeout 20 --lenient", out);  // answered with an error, the program goes on and exits 0
            CHECK_EQ(rc, 0);
            CHECK(has(out, "svc 0x11 (GetCurrentProcessorNumber) is not implemented (answered with an error)"));
        } else if (name == "arbiter") {
            rc = run("--timeout 30", out);
            if (rc != 0) std::fprintf(stderr, "%s\n", out.c_str());
            CHECK_EQ(rc, 0);
        } else if (name == "wake_order") {
            rc = run("--timeout 30", out);
            if (rc != 0) std::fprintf(stderr, "exit %d\n%s\n", rc, out.c_str());
            CHECK_EQ(rc, 0);
        } else if (name == "timer") {
            rc = run("--timeout 20", out);
            if (rc != 0) std::fprintf(stderr, "%s\n", out.c_str());
            CHECK_EQ(rc, 0);
        } else if (name == "spin") {
            rc = run("--timeout 1", out);
            CHECK_EQ(rc, 124);
            CHECK(has(out, "timeout after 1 s"));
        } else if (name == "thread_gone") {
            rc = run("--timeout 2", out);
            CHECK_EQ(rc, 124);
            CHECK(has(out, "thread 0: "));
            CHECK(!has(out, "thread 1: "));  // it has ended: its Cpu was freed, the dump must not read it
        } else if (name == "bad_call") {
            rc = run("--timeout 20", out);
            CHECK_EQ(rc, 70);
            CHECK(has(out, "indirect call to 0x00100200 (ARM state) is not the start of a recompiled function"));
        }
    }
    if (!std::getenv("ARM11_KEEP_E2E")) e2e::remove_all(dir);
    return check_result();
}
