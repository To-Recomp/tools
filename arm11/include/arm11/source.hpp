// SPDX-License-Identifier: GPL-3.0-or-later
// Random-access byte sources: a 2 GiB cartridge image is never read whole, only the NCCH parts the loader needs.
#pragma once
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "arm11/error.hpp"

namespace arm11 {

class Source {
public:
    virtual ~Source() = default;
    virtual uint64_t size() const = 0;
    // Throws Error when [off, off+n) is not inside the source.
    virtual void read(uint64_t off, void* dst, size_t n) const = 0;

    std::vector<uint8_t> read_vec(uint64_t off, size_t n) const {
        std::vector<uint8_t> v(n);
        if (n) read(off, v.data(), n);
        return v;
    }
    uint32_t u32(uint64_t off) const {
        uint8_t b[4];
        read(off, b, 4);
        return b[0] | b[1] << 8 | b[2] << 16 | uint32_t(b[3]) << 24;
    }
};

class MemorySource final : public Source {
public:
    explicit MemorySource(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {}
    uint64_t size() const override { return bytes_.size(); }
    void read(uint64_t off, void* dst, size_t n) const override;
    const std::vector<uint8_t>& bytes() const { return bytes_; }

private:
    std::vector<uint8_t> bytes_;
};

class FileSource final : public Source {
public:
    explicit FileSource(const std::string& path);
    ~FileSource() override;
    FileSource(const FileSource&) = delete;
    FileSource& operator=(const FileSource&) = delete;
    uint64_t size() const override { return size_; }
    void read(uint64_t off, void* dst, size_t n) const override;

private:
    std::FILE* f_ = nullptr;
    uint64_t size_ = 0;
    std::string path_;
};

}  // namespace arm11
