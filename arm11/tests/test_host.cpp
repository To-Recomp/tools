// SPDX-License-Identifier: GPL-3.0-or-later
// 3ds-run end to end: a program assembled from host_programs/<name>.s is wrapped in a synthetic NCCH, arm11-gen turns it into C++,
// the host compiler builds it with the 3ds-run host library, and the resulting 3ds-run is started on the image.
// Usage: test_host <basic|threads|arbiter|service_discovery|services|unimplemented_svc|spin|bad_call>
#include <cstring>
#include <fstream>

#include "check.hpp"
#include "e2e.hpp"
#include "host_programs/arbiter.inc"
#include "host_programs/bad_call.inc"
#include "host_programs/basic.inc"
#include "host_programs/service_discovery.inc"
#include "host_programs/services.inc"
#include "host_programs/spin.inc"
#include "host_programs/threads.inc"
#include "host_programs/unimplemented_svc.inc"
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
    const std::string name = argv[1];
    std::vector<uint8_t> text;
    if (name == "basic") text = bytes_of(kHostBasicWords, sizeof kHostBasicWords / 4);
    else if (name == "threads") text = bytes_of(kHostThreadsWords, sizeof kHostThreadsWords / 4);
    else if (name == "service_discovery") text = bytes_of(kHostServiceDiscoveryWords, sizeof kHostServiceDiscoveryWords / 4);
    else if (name == "services") text = bytes_of(kHostServicesWords, sizeof kHostServicesWords / 4);
    else if (name == "unimplemented_svc") text = bytes_of(kHostUnimplementedSvcWords, sizeof kHostUnimplementedSvcWords / 4);
    else if (name == "spin") text = bytes_of(kHostSpinWords, sizeof kHostSpinWords / 4);
    else if (name == "arbiter") text = bytes_of(kHostArbiterWords, sizeof kHostArbiterWords / 4);
    else if (name == "bad_call") text = bytes_of(kHostBadCallWords, sizeof kHostBadCallWords / 4);
    else return 2;

    const std::string dir = e2e::make_temp_dir();
    CHECK(!dir.empty());
    const std::string image = dir + "/prog.cxi", gen = dir + "/gen";
    write_image(image, text);

    std::string out;
    int rc = e2e::sh(std::string(ARM11_TEST_GEN) + " " + image + " " + gen, &out);
    CHECK_EQ(rc, 0);
    CHECK(has(out, "functions:"));
    // the generated sources are deterministic: a second run gives identical files
    const std::string gen2 = dir + "/gen2";
    CHECK_EQ(e2e::sh(std::string(ARM11_TEST_GEN) + " " + image + " " + gen2), 0);
    CHECK_EQ(e2e::sh("diff -r " + gen + " " + gen2), 0);

    out.clear();
    const std::string exe = dir + "/3ds-run";
    rc = e2e::sh(std::string(ARM11_TEST_CXX) + " -std=c++17 -O0 -Wall -Wextra -Werror -ffp-contract=off -I" + ARM11_TEST_INCLUDE + " -I" + ARM11_TEST_HOST_INCLUDE + " -I" + gen +
                     " " + gen + "/*.cpp " + ARM11_TEST_HOST_LIBS + " -pthread -o " + exe,
                 &out);
    if (rc != 0) std::fprintf(stderr, "build failed:\n%s\n", out.c_str());
    CHECK_EQ(rc, 0);
    if (rc == 0) {
        auto run = [&](const std::string& args, std::string& output) { output.clear(); return e2e::sh(exe + " " + image + " " + args, &output); };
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
            rc = e2e::sh(exe + " " + other, &out);
            CHECK_EQ(rc, 2);
            CHECK(has(out, "generated from another executable"));
            rc = e2e::sh(exe + " " + dir + "/missing.cxi", &out);
            CHECK_EQ(rc, 2);
            rc = e2e::sh(exe, &out);
            CHECK_EQ(rc, 2);
            CHECK(has(out, "usage:"));
        } else if (name == "threads") {
            rc = run("--timeout 60", out);
            if (rc != 0) std::fprintf(stderr, "%s\n", out.c_str());
            CHECK_EQ(rc, 0);
        } else if (name == "services") {
            rc = run("--timeout 20", out);
            if (rc != 0) std::fprintf(stderr, "%s\n", out.c_str());
            CHECK_EQ(rc, 0);
            CHECK(has(out, "service not implemented: srv: GetServiceHandle \"fs:USER\" (svcSendSyncRequest) command header 00050100"));
            CHECK(has(out, "553a7366 00524553"));
            CHECK(has(out, "service not implemented: ac:u (svcConnectToPort)"));
        } else if (name == "service_discovery") {
            rc = run("--timeout 20", out);
            CHECK_EQ(rc, 0);  // refused
            CHECK(has(out, "service not implemented: srv: GetServiceHandle \"APT:U\""));
            rc = run("--timeout 20 --lenient", out);
            CHECK_EQ(rc, 3);  // session obtained, its command refused
            CHECK(has(out, "srv: GetServiceHandle \"APT:U\" answered with a session that refuses every command"));
            CHECK(has(out, "service not implemented: APT:U (svcSendSyncRequest) command header 00430040"));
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
        } else if (name == "spin") {
            rc = run("--timeout 1", out);
            CHECK_EQ(rc, 124);
            CHECK(has(out, "timeout after 1 s"));
        } else if (name == "bad_call") {
            rc = run("--timeout 20", out);
            CHECK_EQ(rc, 70);
            CHECK(has(out, "indirect call to 0x00100200 (ARM state) is not the start of a recompiled function"));
        }
    }
    if (!std::getenv("ARM11_KEEP_E2E")) e2e::sh("rm -rf " + dir);
    return check_result();
}
