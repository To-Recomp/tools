// SPDX-License-Identifier: GPL-3.0-or-later
#include "arm11/container.hpp"

#include <algorithm>
#include <cstring>

#include "arm11/lzback.hpp"

namespace arm11 {
namespace {

uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24; }
uint64_t le64(const uint8_t* p) { return le32(p) | uint64_t(le32(p + 4)) << 32; }
uint32_t page_up(uint32_t v) { return (v + kPageSize - 1) & ~(kPageSize - 1); }

std::string cstr(const uint8_t* p, size_t n) {
    size_t len = 0;
    while (len < n && p[len]) len++;
    return std::string(reinterpret_cast<const char*>(p), len);
}

CodeSet code_set(const uint8_t* p) { return CodeSet{le32(p), le32(p + 4), le32(p + 8)}; }

}  // namespace

const Region* Image::find(uint32_t addr) const {
    for (const Region& r : regions)
        if (addr >= r.base && addr - r.base < r.bytes.size()) return &r;
    return nullptr;
}

bool Image::read32(uint32_t addr, uint32_t& out) const {
    const Region* r = find(addr);
    if (!r || r->bytes.size() - (addr - r->base) < 4) return false;
    out = le32(&r->bytes[addr - r->base]);
    return true;
}

bool Image::read16(uint32_t addr, uint16_t& out) const {
    const Region* r = find(addr);
    if (!r || r->bytes.size() - (addr - r->base) < 2) return false;
    const uint8_t* p = &r->bytes[addr - r->base];
    out = uint16_t(p[0] | p[1] << 8);
    return true;
}

bool Image::executable(uint32_t addr) const {
    const Region* r = find(addr);
    return r && r->exec;
}

ExHeader parse_exheader(const uint8_t* p, size_t n) {
    if (n < 0x400) throw Error("ExHeader is shorter than 0x400 bytes");
    ExHeader e;
    e.title = cstr(p, 8);
    e.compress_code = p[0x0D] & 1;
    e.sd_application = p[0x0D] & 2;
    e.remaster = uint16_t(p[0x0E] | p[0x0F] << 8);
    e.text = code_set(p + 0x10);
    e.stack_size = le32(p + 0x1C);
    e.ro = code_set(p + 0x20);
    e.data = code_set(p + 0x30);
    e.bss_size = le32(p + 0x3C);
    e.save_data_size = le64(p + 0x1C0);
    e.program_id = le64(p + 0x200);  // ACI: ARM11 local system capabilities, program id
    return e;
}

NcchInfo parse_ncch(const Source& src, uint64_t offset) {
    uint8_t h[0x200];
    src.read(offset, h, sizeof h);
    if (std::memcmp(h + 0x100, "NCCH", 4) != 0) throw Error("no NCCH magic at the executable partition");
    NcchInfo n;
    n.offset = offset;
    std::memcpy(n.flags, h + 0x188, 8);
    const uint64_t unit = 0x200ull << n.flags[6];
    n.content_size = uint64_t(le32(h + 0x104)) * unit;
    n.partition_id = le64(h + 0x108);
    n.program_id = le64(h + 0x118);
    n.product_code = cstr(h + 0x150, 16);
    n.no_crypto = n.flags[7] & 4;
    n.executable = n.flags[5] & 2;
    n.exheader_size = le32(h + 0x180);
    n.exefs_offset = uint64_t(le32(h + 0x1A0)) * unit;
    n.exefs_size = uint64_t(le32(h + 0x1A4)) * unit;
    n.romfs_offset = uint64_t(le32(h + 0x1B0)) * unit;
    n.romfs_size = uint64_t(le32(h + 0x1B4)) * unit;
    return n;
}

Image build_image(const ExHeader& exh, const std::vector<uint8_t>& code) {
    // `.code` holds text, ro and data one after the other; text and ro are padded to their page counts.
    const uint64_t text_len = uint64_t(exh.text.pages) * kPageSize, ro_len = uint64_t(exh.ro.pages) * kPageSize;
    const uint64_t data_pages_len = uint64_t(exh.data.pages) * kPageSize;
    if (exh.text.size > text_len || exh.ro.size > ro_len || exh.data.size > data_pages_len)
        throw Error("ExHeader segment size exceeds its page count");
    // `.code` is text, ro and data each padded to its pages; an exact data size without the padding is tolerated.
    uint64_t data_len = data_pages_len;
    if (code.size() == text_len + ro_len + exh.data.size) data_len = exh.data.size;
    if (code.size() != text_len + ro_len + data_len)
        throw Error("decompressed .code is " + std::to_string(code.size()) + " bytes, the ExHeader segments need " +
                    std::to_string(text_len + ro_len + data_len));
    if (exh.text.address == 0 || exh.text.address & (kPageSize - 1) || exh.ro.address & (kPageSize - 1) || exh.data.address & (kPageSize - 1))
        throw Error("ExHeader segment address is zero or not page aligned");
    if (exh.ro.address < exh.text.address + text_len || exh.data.address < exh.ro.address + ro_len)
        throw Error("ExHeader segments overlap or are out of order");

    Image img;
    img.entry = exh.text.address;
    auto add = [&](const char* name, uint32_t base, const uint8_t* p, size_t n, size_t total, bool x, bool w) {
        Region r;
        r.name = name;
        r.base = base;
        r.bytes.assign(p, p + n);
        r.bytes.resize(total, 0);
        r.exec = x;
        r.write = w;
        img.regions.push_back(std::move(r));
    };
    const uint8_t* c = code.data();
    add("text", exh.text.address, c, text_len, text_len, true, false);
    add("ro", exh.ro.address, c + text_len, ro_len, ro_len, false, false);
    // data pages, then the bss (page-rounded) which the kernel zero-fills
    add("data", exh.data.address, c + text_len + ro_len, data_len, data_pages_len + page_up(exh.bss_size), false, true);
    return img;
}

Executable load_executable(const Source& src, int partition) {
    Executable ex;
    uint64_t ncch_off = 0;
    uint8_t magic[4];
    if (src.size() < 0x200) throw Error("input is too small to be a 3DS image");
    src.read(0x100, magic, 4);
    if (std::memcmp(magic, "NCSD", 4) == 0) {
        uint8_t h[0x200];
        src.read(0, h, sizeof h);
        const uint64_t unit = 0x200ull << h[0x188 + 6];  // NCSD flags[6]
        for (int i = 0; i < 8; i++) {
            NcsdPartition p;
            p.offset = uint64_t(le32(h + 0x120 + 8 * i)) * unit;
            p.size = uint64_t(le32(h + 0x124 + 8 * i)) * unit;
            p.fs_type = h[0x110 + i];
            p.crypt_type = h[0x118 + i];
            ex.partitions.push_back(p);
        }
        int chosen = partition;
        if (chosen < 0) {
            for (int i = 0; i < 8 && chosen < 0; i++) {
                const NcsdPartition& p = ex.partitions[i];
                if (!p.size || p.offset + 0x200 > src.size()) continue;
                uint8_t m[4];
                src.read(p.offset + 0x100, m, 4);
                if (std::memcmp(m, "NCCH", 4) != 0) continue;
                if (parse_ncch(src, p.offset).executable) chosen = i;
            }
            if (chosen < 0) throw Error("no executable NCCH partition in the NCSD");
        }
        if (chosen > 7 || !ex.partitions[chosen].size) throw Error("NCSD partition " + std::to_string(chosen) + " is empty");
        ex.partition = chosen;
        ncch_off = ex.partitions[chosen].offset;
    } else if (std::memcmp(magic, "NCCH", 4) == 0) {
        ncch_off = 0;
    } else {
        throw Error("not an NCSD or NCCH image (decrypted .3ds/.cci/.cxi expected)");
    }

    ex.ncch = parse_ncch(src, ncch_off);
    const NcchInfo& n = ex.ncch;
    if (!n.no_crypto)
        throw Error("this NCCH is encrypted (NoCrypto flag not set); supply decrypted content produced by third-party tools");
    if (!n.executable) throw Error("this NCCH holds no executable (data-only content)");
    if (n.exheader_size < 0x400 || !n.exefs_size) throw Error("NCCH has no ExHeader or no ExeFS");

    // ExHeader sits at +0x200; only its first 0x400 bytes (SCI + ACI) are read.
    auto exh = src.read_vec(ncch_off + 0x200, 0x400);
    ex.exheader = parse_exheader(exh.data(), exh.size());

    // ExeFS: 10 file headers, hashes stored in reverse order from 0x1E0.
    const uint64_t efs = ncch_off + n.exefs_offset;
    uint8_t eh[0x200];
    src.read(efs, eh, sizeof eh);
    const ExeFsFile* code_file = nullptr;
    for (int i = 0; i < 10; i++) {
        const uint8_t* e = eh + 16 * i;
        if (!e[0]) continue;
        ExeFsFile f;
        f.name = cstr(e, 8);
        f.offset = le32(e + 8);
        f.size = le32(e + 12);
        if (uint64_t(f.offset) + f.size + 0x200 > n.exefs_size) throw Error("ExeFS file '" + f.name + "' lies outside the ExeFS");
        auto bytes = src.read_vec(efs + 0x200 + f.offset, f.size);
        Sha256Digest d = sha256(bytes.data(), bytes.size());
        f.hash_ok = std::memcmp(d.data(), eh + 0x1E0 - 32 * i, 32) == 0;
        if (f.name == ".code") {
            ex.stored_sha256 = d;
            ex.code_stored = std::move(bytes);
        }
        ex.exefs.push_back(std::move(f));
    }
    for (const ExeFsFile& f : ex.exefs)
        if (f.name == ".code") code_file = &f;
    if (!code_file) throw Error("ExeFS has no .code file");

    ex.code = ex.exheader.compress_code ? lz_back_decompress(ex.code_stored.data(), ex.code_stored.size()) : ex.code_stored;
    ex.code_sha256 = sha256(ex.code.data(), ex.code.size());
    ex.image = build_image(ex.exheader, ex.code);
    return ex;
}

}  // namespace arm11
