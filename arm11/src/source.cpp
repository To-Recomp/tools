// SPDX-License-Identifier: GPL-3.0-or-later
#include "arm11/source.hpp"

#include <cstring>

namespace arm11 {

namespace {
// 64-bit file offsets: a 3DS image is 2 GiB, and `long` (fseek) is 32 bits on Windows.
#ifdef _WIN32
int seek64(FILE* f, uint64_t off, int whence) { return _fseeki64(f, int64_t(off), whence); }
int64_t tell64(FILE* f) { return _ftelli64(f); }
#else
int seek64(FILE* f, uint64_t off, int whence) { return fseeko(f, off_t(off), whence); }
int64_t tell64(FILE* f) { return int64_t(ftello(f)); }
#endif
}  // namespace

void MemorySource::read(uint64_t off, void* dst, size_t n) const {
    if (off > bytes_.size() || n > bytes_.size() - off) throw Error("read past the end of the data");
    if (n) std::memcpy(dst, bytes_.data() + off, n);
}

FileSource::FileSource(const std::string& path) : path_(path) {
    f_ = std::fopen(path.c_str(), "rb");
    if (!f_) throw Error("cannot open " + path);
    if (seek64(f_, 0, SEEK_END) != 0) throw Error("cannot seek in " + path);
    const int64_t end = tell64(f_);
    if (end < 0) throw Error("cannot size " + path);
    size_ = uint64_t(end);
}

FileSource::~FileSource() {
    if (f_) std::fclose(f_);
}

void FileSource::read(uint64_t off, void* dst, size_t n) const {
    if (off > size_ || n > size_ - off) throw Error("read past the end of " + path_);
    if (n == 0) return;
    if (seek64(f_, off, SEEK_SET) != 0 || std::fread(dst, 1, n, f_) != n) throw Error("read error in " + path_);
}

}  // namespace arm11
