// SPDX-License-Identifier: GPL-3.0-or-later
// Builders for synthetic 3DS images (NCSD / NCCH / ExHeader / ExeFS) from caller-chosen bytes. No game data.
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "arm11/container.hpp"
#include "arm11/sha256.hpp"
#include "lz_ref.hpp"

namespace synth {

inline void put32(std::vector<uint8_t>& v, size_t off, uint32_t x) {
    for (int i = 0; i < 4; i++) v[off + i] = uint8_t(x >> (8 * i));
}
inline void put64(std::vector<uint8_t>& v, size_t off, uint64_t x) {
    put32(v, off, uint32_t(x));
    put32(v, off + 4, uint32_t(x >> 32));
}
inline size_t round_up(size_t v, size_t a) { return (v + a - 1) / a * a; }

struct Spec {
    std::vector<uint8_t> text, ro, data;  // segment contents (any size)
    uint32_t text_addr = 0x100000, ro_addr = 0, data_addr = 0;  // 0: placed right after the previous segment
    uint32_t bss = 0x2345;
    bool compress = true;
    bool no_crypto = true;
    bool executable = true;
    bool pad_data = true;                  // .code carries the data segment padded to its pages (as real executables do)
    uint32_t tamper_text_pages = 0;        // nonzero: wrong page count in the ExHeader
    std::string title = "SYNTH";
    std::string product = "CTR-P-TEST";
    uint64_t program_id = 0x0004000000012300ull;
    uint64_t save_data_size = 0x80000;     // SCI save data size (ExHeader +0x1C0)
    bool corrupt_code_hash = false;
};

// The .code file the Spec describes: segments padded to their pages.
inline std::vector<uint8_t> code_of(const Spec& s) {
    std::vector<uint8_t> c(s.text);
    c.resize(round_up(s.text.size(), 0x1000));
    c.insert(c.end(), s.ro.begin(), s.ro.end());
    c.resize(round_up(c.size(), 0x1000));
    c.insert(c.end(), s.data.begin(), s.data.end());
    if (s.pad_data) c.resize(round_up(c.size(), 0x1000));
    return c;
}

inline std::vector<uint8_t> build_ncch(const Spec& s) {
    std::vector<uint8_t> code = code_of(s);
    std::vector<uint8_t> stored = s.compress ? lzref::compress(code) : code;
    if (stored.empty()) stored = code;  // did not shrink: store it and clear the flag below

    const bool compressed = s.compress && stored != code;
    const uint32_t text_pages = uint32_t(round_up(s.text.size(), 0x1000) / 0x1000);
    const uint32_t ro_pages = uint32_t(round_up(s.ro.size(), 0x1000) / 0x1000);
    const uint32_t data_pages = uint32_t(round_up(s.data.size(), 0x1000) / 0x1000);
    const uint32_t ro_addr = s.ro_addr ? s.ro_addr : s.text_addr + text_pages * 0x1000;
    const uint32_t data_addr = s.data_addr ? s.data_addr : ro_addr + ro_pages * 0x1000;

    // ExeFS: header + .code + a small "icon" file
    std::vector<uint8_t> icon(100, 0x77);
    std::vector<uint8_t> exefs(0x200);
    auto add_file = [&](int idx, const char* name, size_t off, const std::vector<uint8_t>& bytes) {
        std::memcpy(&exefs[16 * idx], name, std::strlen(name));
        put32(exefs, 16 * idx + 8, uint32_t(off));
        put32(exefs, 16 * idx + 12, uint32_t(bytes.size()));
        arm11::Sha256Digest d = arm11::sha256(bytes.data(), bytes.size());
        if (idx == 0 && s.corrupt_code_hash) d[0] ^= 1;
        std::memcpy(&exefs[0x1E0 - 32 * idx], d.data(), 32);
    };
    add_file(0, ".code", 0, stored);
    const size_t icon_off = round_up(stored.size(), 0x200);
    add_file(1, "icon", icon_off, icon);
    exefs.insert(exefs.end(), stored.begin(), stored.end());
    exefs.resize(0x200 + icon_off);
    exefs.insert(exefs.end(), icon.begin(), icon.end());
    exefs.resize(round_up(exefs.size(), 0x200));

    const size_t exheader_at = 0x200, exefs_at = 0x1000;
    std::vector<uint8_t> n(exefs_at + exefs.size());
    // ExHeader (SCI + ACI = 0x400 bytes)
    std::memcpy(&n[exheader_at], s.title.c_str(), s.title.size());
    n[exheader_at + 0x0D] = compressed ? 1 : 0;
    put32(n, exheader_at + 0x10, s.text_addr);
    put32(n, exheader_at + 0x14, s.tamper_text_pages ? s.tamper_text_pages : text_pages);
    put32(n, exheader_at + 0x18, uint32_t(s.text.size()));
    put32(n, exheader_at + 0x1C, 0x4000);
    put32(n, exheader_at + 0x20, ro_addr);
    put32(n, exheader_at + 0x24, ro_pages);
    put32(n, exheader_at + 0x28, uint32_t(s.ro.size()));
    put32(n, exheader_at + 0x30, data_addr);
    put32(n, exheader_at + 0x34, data_pages);
    put32(n, exheader_at + 0x38, uint32_t(s.data.size()));
    put32(n, exheader_at + 0x3C, s.bss);
    put64(n, exheader_at + 0x1C0, s.save_data_size);
    put64(n, exheader_at + 0x200, s.program_id);
    // NCCH header
    std::memcpy(&n[0x100], "NCCH", 4);
    put32(n, 0x104, uint32_t(n.size() / 0x200));
    put64(n, 0x108, s.program_id);
    put64(n, 0x118, s.program_id);
    std::memcpy(&n[0x150], s.product.c_str(), s.product.size());
    put32(n, 0x180, 0x400);
    n[0x188 + 5] = s.executable ? 2 : 1;
    n[0x188 + 7] = s.no_crypto ? 4 : 1;
    put32(n, 0x1A0, uint32_t(exefs_at / 0x200));
    put32(n, 0x1A4, uint32_t(exefs.size() / 0x200));
    std::memcpy(&n[exefs_at], exefs.data(), exefs.size());
    return n;
}

// NCSD with the given NCCH partitions (partition i at 0x4000 + sum of the previous ones, 0x200-byte units).
inline std::vector<uint8_t> build_ncsd(const std::vector<std::vector<uint8_t>>& parts) {
    std::vector<uint8_t> img(0x4000);
    std::memcpy(&img[0x100], "NCSD", 4);
    size_t at = 0x4000;
    for (size_t i = 0; i < parts.size(); i++) {
        put32(img, 0x120 + 8 * i, uint32_t(at / 0x200));
        put32(img, 0x124 + 8 * i, uint32_t(parts[i].size() / 0x200));
        img.resize(at);
        img.insert(img.end(), parts[i].begin(), parts[i].end());
        at += parts[i].size();
    }
    put32(img, 0x104, uint32_t(img.size() / 0x200));
    return img;
}

}  // namespace synth
