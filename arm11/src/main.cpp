// SPDX-License-Identifier: GPL-3.0-or-later
// arm11-analyze: info | disasm | functions on a decrypted Nintendo 3DS image (.3ds/.cci NCSD or .cxi NCCH).
#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "arm11/analysis.hpp"
#include "arm11/container.hpp"

using namespace arm11;

namespace {

void usage() {
    std::fputs(
        "usage:\n"
        "  arm11-analyze info      <image> [--partition N]\n"
        "  arm11-analyze disasm    <image> [--partition N] [--from ADDR] [--count N] [--thumb]\n"
        "  arm11-analyze functions <image> [--partition N] [--list] [--stops] [--unresolved] [--tables] [--gaps] [--rejected] [--svc]\n"
        "                                  [--no-pool] [--no-data] [--no-scan]\n"
        "<image> is a decrypted NCSD (.3ds, .cci) or NCCH (.cxi). Encrypted images are refused.\n",
        stderr);
}

struct Args {
    std::string cmd, image;
    int partition = -1;
    uint32_t from = 0;
    bool has_from = false, thumb = false, list = false, stops = false, unresolved = false, tables = false, gaps = false, rejected = false, svc = false;
    uint32_t count = 32;
    Options opt;
};

bool parse(int argc, char** argv, Args& a) {
    if (argc < 3) return false;
    a.cmd = argv[1];
    a.image = argv[2];
    for (int k = 3; k < argc; k++) {
        std::string s = argv[k];
        auto num = [&](uint64_t& v) {
            if (k + 1 >= argc) return false;
            char* end = nullptr;
            v = std::strtoull(argv[++k], &end, 0);
            return end && !*end;
        };
        uint64_t v = 0;
        if (s == "--partition" && num(v)) a.partition = int(v);
        else if (s == "--from" && num(v)) a.from = uint32_t(v), a.has_from = true;
        else if (s == "--count" && num(v)) a.count = uint32_t(v);
        else if (s == "--thumb") a.thumb = true;
        else if (s == "--list") a.list = true;
        else if (s == "--stops") a.stops = true;
        else if (s == "--unresolved") a.unresolved = true;
        else if (s == "--tables") a.tables = true;
        else if (s == "--gaps") a.gaps = true;
        else if (s == "--rejected") a.rejected = true;
        else if (s == "--svc") a.svc = true;
        else if (s == "--no-pool") a.opt.pool_pointers = false;
        else if (s == "--no-data") a.opt.data_pointers = false;
        else if (s == "--no-scan") a.opt.prologue_scan = false;
        else return false;
    }
    return true;
}

void cmd_info(const Executable& x) {
    const NcchInfo& n = x.ncch;
    std::printf("container: %s", x.partition >= 0 ? "NCSD" : "NCCH");
    if (x.partition >= 0) std::printf(", partition %d at 0x%" PRIx64 ", 0x%" PRIx64 " bytes", x.partition, x.partitions[x.partition].offset, x.partitions[x.partition].size);
    std::printf("\nproduct code: %s\nprogram id: %016" PRIx64 "\npartition id: %016" PRIx64 "\n", n.product_code.c_str(), n.program_id, n.partition_id);
    std::printf("ncch flags: %02x %02x %02x %02x %02x %02x %02x %02x  (no-crypto %d, executable %d)\n", n.flags[0], n.flags[1], n.flags[2], n.flags[3], n.flags[4],
                n.flags[5], n.flags[6], n.flags[7], n.no_crypto, n.executable);
    std::printf("exefs: offset 0x%" PRIx64 ", size 0x%" PRIx64 "; romfs: offset 0x%" PRIx64 ", size 0x%" PRIx64 "\n", n.exefs_offset, n.exefs_size, n.romfs_offset, n.romfs_size);
    const ExHeader& e = x.exheader;
    std::printf("exheader: title '%s', code %s, stack 0x%x, bss 0x%x\n", e.title.c_str(), e.compress_code ? "compressed" : "stored", e.stack_size, e.bss_size);
    auto seg = [](const char* name, const CodeSet& c) { std::printf("  %-5s address 0x%08x, %u pages, size 0x%x\n", name, c.address, c.pages, c.size); };
    seg("text", e.text);
    seg("ro", e.ro);
    seg("data", e.data);
    for (const ExeFsFile& f : x.exefs) std::printf("exefs file %-8s offset 0x%08x size %u hash %s\n", f.name.c_str(), f.offset, f.size, f.hash_ok ? "ok" : "MISMATCH");
    std::printf(".code stored: %zu bytes, sha256 %s\n", x.code_stored.size(), to_hex(x.stored_sha256).c_str());
    std::printf(".code decompressed: %zu bytes, sha256 %s\n", x.code.size(), to_hex(x.code_sha256).c_str());
    for (const Region& r : x.image.regions)
        std::printf("image %-5s 0x%08x-0x%08x %c%c\n", r.name.c_str(), r.base, r.end(), r.exec ? 'x' : '-', r.write ? 'w' : '-');
    std::printf("entry: 0x%08x\n", x.image.entry);
}

int cmd_disasm(const Executable& x, const Args& a) {
    uint32_t addr = a.has_from ? a.from : x.image.entry;
    bool thumb = a.thumb || (addr & 1);
    addr &= ~1u;
    for (uint32_t k = 0; k < a.count; k++) {
        Insn i;
        if (thumb) {
            uint16_t h1, h2 = 0;
            if (!x.image.read16(addr, h1)) break;
            x.image.read16(addr + 2, h2);
            i = decode_thumb(h1, h2, addr);
        } else {
            uint32_t w;
            if (!x.image.read32(addr, w)) break;
            i = decode_arm(w, addr);
        }
        if (i.size == 2) std::printf("%08x: %04x      %s\n", addr, i.raw & 0xFFFF, format(i).c_str());
        else if (thumb) std::printf("%08x: %04x %04x %s\n", addr, i.raw & 0xFFFF, i.raw >> 16, format(i).c_str());
        else std::printf("%08x: %08x  %s\n", addr, i.raw, format(i).c_str());
        addr += i.size;
    }
    return 0;
}

int cmd_functions(const Executable& x, const Args& a) {
    Analysis r = analyze(x.image, a.opt);
    uint64_t by_origin[unsigned(Origin::Count)] = {}, thumb_funcs = 0;
    for (const auto& kv : r.functions) {
        by_origin[unsigned(kv.second.origin)]++;
        thumb_funcs += kv.second.thumb;
    }
    std::printf("functions: %zu (ARM %zu, Thumb %" PRIu64 ")\n", r.functions.size(), r.functions.size() - thumb_funcs, thumb_funcs);
    for (unsigned o = 0; o < unsigned(Origin::Count); o++)
        std::printf("  %-14s %" PRIu64 "  (guesses refused: %" PRIu64 ")\n", origin_name(Origin(o)), by_origin[o], r.rejected[o]);
    std::printf("instructions reached: %" PRIu64 " (ARM %" PRIu64 ", Thumb %" PRIu64 ")\n", r.insns_arm + r.insns_thumb, r.insns_arm, r.insns_thumb);
    std::printf("executable segment: 0x%08x, %" PRIu64 " bytes, %.1f%% reached as instructions, %" PRIu64 " pool/table words\n", r.text_base, r.text_bytes,
                r.text_bytes ? 100.0 * double(r.code_bytes) / double(r.text_bytes) : 0.0, r.pool_words);
    uint64_t tab_entries = 0;
    for (const JumpTable& t : r.tables) tab_entries += t.entries;
    std::printf("jump tables resolved: %zu (%" PRIu64 " entries)\n", r.tables.size(), tab_entries);
    std::printf("unresolved indirect jumps: %zu (plus %zu through a loaded pointer: tail calls, threaded dispatch)\n", r.unresolved.size(), r.indirect_tail.size());
    std::printf("indirect calls (BLX Rm): %" PRIu64 "; calls outside the segment: %" PRIu64 "\n", r.indirect_calls, r.calls_outside);
    uint64_t kinds[4] = {}, after_call[4] = {};
    for (const Stop& s : r.stops) {
        kinds[unsigned(s.kind)]++;
        after_call[unsigned(s.kind)] += s.after_call;
    }
    std::printf("path ends without a valid continuation: %zu\n", r.stops.size());
    for (unsigned k = 0; k < 4; k++)
        std::printf("  %-13s %" PRIu64 " (after a call: %" PRIu64 ")\n", stop_name(StopKind(k)), kinds[k], after_call[k]);
    std::printf("invalid words reached (undecodable): %" PRIu64 "\n", kinds[unsigned(StopKind::Undecodable)]);

    if (a.list)
        for (const auto& kv : r.functions) std::printf("%08x %c %s\n", kv.first, kv.second.thumb ? 'T' : 'A', origin_name(kv.second.origin));
    if (a.stops)
        for (const Stop& s : r.stops) std::printf("stop %08x %c %-13s from %08x%s\n", s.addr, s.thumb ? 'T' : 'A', stop_name(s.kind), s.from, s.after_call ? " after-call" : "");
    if (a.unresolved)
    {
        for (uint32_t u : r.unresolved) std::printf("unresolved %08x\n", u);
        for (uint32_t u : r.indirect_tail) std::printf("unresolved-tail %08x\n", u);
    }
    if (a.gaps) {  // unreached ranges of the executable segment (neither instruction nor pool word)
        uint64_t total = 0;
        uint32_t start = 0;
        bool open = false;
        for (uint32_t o = 0; o <= r.text_bytes; o += 2) {
            const bool unseen = o < r.text_bytes && r.state[o / 2] == Analysis::Unseen;
            if (unseen && !open) start = o, open = true;
            if (!unseen && open) {
                std::printf("gap %08x %u\n", r.text_base + start, o - start);
                total += o - start;
                open = false;
            }
        }
        std::printf("unreached bytes: %" PRIu64 "\n", total);
    }
    std::printf("svc sites: %" PRIu64 ", distinct numbers: %zu; coprocessor transfer forms: %zu\n",
                [&] { uint64_t n = 0; for (const auto& kv : r.svc) n += kv.second; return n; }(), r.svc.size(), r.cp_ops.size());
    if (a.svc) {
        for (const auto& kv : r.svc) std::printf("svc 0x%02x %" PRIu64 "\n", kv.first, kv.second);
        for (const auto& kv : r.cp_ops) std::printf("cp %s %" PRIu64 "\n", kv.first.c_str(), kv.second);
    }
    if (a.rejected)
        for (const Rejected& j : r.rejects)
            std::printf("rejected %08x %-13s %s at %08x from %08x\n", j.addr, origin_name(j.origin), stop_name(j.why.kind), j.why.addr, j.why.from);
    if (a.tables)
        for (const JumpTable& t : r.tables) std::printf("table site %08x base %08x entries %u kind %u%s\n", t.site, t.base, t.entries, unsigned(t.kind), t.bounded ? "" : " unbounded");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    Args a;
    if (!parse(argc, argv, a) || (a.cmd != "info" && a.cmd != "disasm" && a.cmd != "functions")) {
        usage();
        return 2;
    }
    try {
        FileSource src(a.image);
        Executable x = load_executable(src, a.partition);
        if (a.cmd == "info") cmd_info(x);
        else if (a.cmd == "disasm") return cmd_disasm(x, a);
        else return cmd_functions(x, a);
    } catch (const Error& e) {
        std::fprintf(stderr, "arm11-analyze: %s\n", e.what());
        return 1;
    }
    return 0;
}
