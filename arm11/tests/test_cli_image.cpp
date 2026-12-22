// SPDX-License-Identifier: GPL-3.0-or-later
// End to end: write a synthetic NCSD, run arm11-analyze info / disasm / functions on it and check the output.
// argv[1] = path of arm11-analyze, argv[2] = path where the synthetic image is written.
#include <cstdio>
#include <fstream>
#include <string>

#include "asm.hpp"
#include "check.hpp"
#include "synth.hpp"

static std::string run(const std::string& cmd, int& status) {
    std::string out;
    #ifdef _WIN32
    FILE* p = _popen(("\"" + cmd + " 2>&1\"").c_str(), "r");  // cmd.exe strips the outer quotes
#else
    FILE* p = popen((cmd + " 2>&1").c_str(), "r");
#endif
    if (!p) return out;
    char buf[512];
    while (size_t n = std::fread(buf, 1, sizeof buf, p)) out.append(buf, n);
    #ifdef _WIN32
    int rc = _pclose(p);
#else
    int rc = pclose(p);
#endif
#ifdef _WIN32
    status = rc;
#else
    status = (rc >> 8) & 0xFF;
#endif
    return out;
}

static bool has(const std::string& s, const char* t) { return s.find(t) != std::string::npos; }

static void write(const std::string& path, const std::vector<uint8_t>& v) {
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(v.data()), std::streamsize(v.size()));
}

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    const std::string tool = argv[1], image = argv[2];
    using namespace tasm;

    // text: entry calls a function; the function pushes lr, loads a literal and returns
    synth::Spec s;
    s.text.assign(0x1000, 0);
    auto put = [&](uint32_t off, uint32_t w) {
        for (int i = 0; i < 4; i++) s.text[off + i] = uint8_t(w >> (8 * i));
    };
    for (uint32_t o = 0; o < 0x1000; o += 4) put(o, kUndef);
    put(0, bl(kBase, kBase + 0x10));
    put(4, kBxLr);
    put(0x10, kPushLr);
    put(0x14, ldr_lit(0, kBase + 0x14, kBase + 0x20));
    put(0x18, kPopPc);
    put(0x20, 0x11223344);
    s.ro.assign(0x100, 0x5A);
    s.data.assign(0x80, 0xA5);
    write(image, synth::build_ncsd({synth::build_ncch(s)}));

    int st = 0;
    std::string out = run(tool + " info " + image, st);
    CHECK_EQ(st, 0);
    CHECK(has(out, "container: NCSD, partition 0"));
    CHECK(has(out, "product code: CTR-P-TEST"));
    CHECK(has(out, "title 'SYNTH', code compressed"));
    CHECK(has(out, "text  address 0x00100000, 1 pages, size 0x1000"));
    CHECK(has(out, "exefs file .code"));
    CHECK(has(out, "hash ok"));
    CHECK(!has(out, "MISMATCH"));
    CHECK(has(out, "entry: 0x00100000"));
    const std::vector<uint8_t> code = synth::code_of(s);
    CHECK(has(out, (".code decompressed: " + std::to_string(code.size()) + " bytes, sha256 " + arm11::to_hex(arm11::sha256(code.data(), code.size()))).c_str()));

    out = run(tool + " disasm " + image + " --count 3", st);
    CHECK_EQ(st, 0);
    CHECK(has(out, "00100000: eb000002  bl 0x00100010"));
    CHECK(has(out, "00100004: e12fff1e  bx lr"));
    out = run(tool + " disasm " + image + " --from 0x100010 --count 3", st);
    CHECK(has(out, "push {r4, lr}") && has(out, "ldr r0, [pc, #4] ; 0x00100020") && has(out, "pop {r4, pc}"));
    out = run(tool + " disasm " + image + " --from 0x100011 --count 2", st);  // low bit selects Thumb
    CHECK(has(out, "00100010: 4010"));

    out = run(tool + " functions " + image + " --list --stops", st);
    CHECK_EQ(st, 0);
    CHECK(has(out, "functions: 2 (ARM 2, Thumb 0)"));
    CHECK(has(out, "00100000 A entry"));
    CHECK(has(out, "00100010 A call"));
    CHECK(has(out, "instructions reached: 5 (ARM 5, Thumb 0)"));
    CHECK(has(out, "invalid words reached (undecodable): 0"));
    CHECK(has(out, "unresolved indirect jumps: 0"));

    // refusals and usage
    synth::Spec enc = s;
    enc.no_crypto = false;
    write(image + ".enc", synth::build_ncsd({synth::build_ncch(enc)}));
    out = run(tool + " info " + image + ".enc", st);
    CHECK_EQ(st, 1);
    CHECK(has(out, "encrypted") && has(out, "third-party"));
    out = run(tool + " info " + image + ".missing", st);
    CHECK_EQ(st, 1);
    CHECK(has(out, "cannot open"));
    out = run(tool + " frobnicate x", st);
    CHECK_EQ(st, 2);
    CHECK(has(out, "usage:"));
    std::remove((image + ".enc").c_str());
    std::remove(image.c_str());
    return check_result();
}
