// SPDX-License-Identifier: GPL-3.0-or-later
// Nintendo 3DS containers, plain (decrypted) content only: NCSD -> NCCH -> ExHeader + ExeFS -> `.code`.
// Field offsets follow 3dbrew.org (NCSD, NCCH, NCCH/Extended Header, ExeFS). There is no decryption here and never will be:
// an NCCH without the NoCrypto flag is refused.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "arm11/sha256.hpp"
#include "arm11/source.hpp"

namespace arm11 {

constexpr uint32_t kPageSize = 0x1000;

struct CodeSet {  // ExHeader "code set info"
    uint32_t address = 0;
    uint32_t pages = 0;  // physical region size in pages
    uint32_t size = 0;   // bytes
};

struct ExHeader {
    std::string title;  // application title (8 bytes)
    bool compress_code = false;
    bool sd_application = false;
    uint16_t remaster = 0;
    CodeSet text, ro, data;
    uint32_t stack_size = 0;
    uint32_t bss_size = 0;
    uint64_t program_id = 0;
    uint64_t save_data_size = 0;  // SCI "save data size" (+0x1C0): the size of the title's save archive
};

struct ExeFsFile {
    std::string name;
    uint32_t offset = 0;  // from the end of the 0x200-byte ExeFS header
    uint32_t size = 0;
    bool hash_ok = false;  // the SHA-256 in the ExeFS header matches the stored (compressed) bytes
};

struct NcsdPartition {
    uint64_t offset = 0;  // bytes from the start of the image
    uint64_t size = 0;
    uint8_t fs_type = 0, crypt_type = 0;
};

struct NcchInfo {
    uint64_t offset = 0;  // of the NCCH inside the source
    uint64_t content_size = 0;
    uint64_t partition_id = 0, program_id = 0;
    std::string product_code;
    uint8_t flags[8] = {};
    bool no_crypto = false;
    bool executable = false;
    uint64_t exheader_size = 0;
    uint64_t exefs_offset = 0, exefs_size = 0;      // bytes from the start of the NCCH
    uint64_t romfs_offset = 0, romfs_size = 0;
};

// A mapped piece of the process image.
struct Region {
    std::string name;  // "text", "ro", "data" (data includes the zero-filled bss)
    uint32_t base = 0;
    std::vector<uint8_t> bytes;
    bool exec = false, write = false;
    uint32_t end() const { return base + uint32_t(bytes.size()); }
};

// The loader image: the three segments at the ExHeader addresses.
struct Image {
    std::vector<Region> regions;
    uint32_t entry = 0;  // first instruction of the process (start of text), ARM state

    const Region* find(uint32_t addr) const;
    bool read32(uint32_t addr, uint32_t& out) const;
    bool read16(uint32_t addr, uint16_t& out) const;
    bool executable(uint32_t addr) const;
};

struct Executable {
    std::vector<NcsdPartition> partitions;  // empty when the input was a bare NCCH
    int partition = -1;                     // index used, -1 for a bare NCCH
    NcchInfo ncch;
    ExHeader exheader;
    std::vector<ExeFsFile> exefs;
    std::vector<uint8_t> code_stored;  // `.code` as in the ExeFS
    std::vector<uint8_t> code;         // decompressed
    Sha256Digest stored_sha256{}, code_sha256{};
    Image image;
};

// Accepts an NCSD (.3ds, .cci) or a bare NCCH (.cxi). `partition` < 0 selects the first executable NCCH of an NCSD.
Executable load_executable(const Source& src, int partition = -1);

// Layout of the decompressed `.code` and of the process image from the ExHeader. Throws Error when the sizes disagree.
Image build_image(const ExHeader& exh, const std::vector<uint8_t>& code);

// Pieces, exposed for tests.
ExHeader parse_exheader(const uint8_t* p, size_t n);
NcchInfo parse_ncch(const Source& src, uint64_t offset);

}  // namespace arm11
