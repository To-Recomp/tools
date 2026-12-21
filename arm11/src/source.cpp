// SPDX-License-Identifier: GPL-3.0-or-later
#include "arm11/source.hpp"

#include <cstring>

namespace arm11 {

void MemorySource::read(uint64_t off, void* dst, size_t n) const {
    if (off > bytes_.size() || n > bytes_.size() - off) throw Error("read past the end of the data");
    if (n) std::memcpy(dst, bytes_.data() + off, n);
}

FileSource::FileSource(const std::string& path) : path_(path) {
    f_ = std::fopen(path.c_str(), "rb");
    if (!f_) throw Error("cannot open " + path);
    if (fseeko(f_, 0, SEEK_END) != 0) throw Error("cannot seek in " + path);
    off_t end = ftello(f_);
    if (end < 0) throw Error("cannot size " + path);
    size_ = uint64_t(end);
}

FileSource::~FileSource() {
    if (f_) std::fclose(f_);
}

void FileSource::read(uint64_t off, void* dst, size_t n) const {
    if (off > size_ || n > size_ - off) throw Error("read past the end of " + path_);
    if (n == 0) return;
    if (fseeko(f_, off_t(off), SEEK_SET) != 0 || std::fread(dst, 1, n, f_) != n) throw Error("read error in " + path_);
}

}  // namespace arm11
