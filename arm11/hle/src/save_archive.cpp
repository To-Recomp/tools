// SPDX-License-Identifier: GPL-3.0-or-later
#include "save_archive.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <sstream>

namespace ctrhle {

namespace fs = std::filesystem;

namespace {

constexpr uint32_t kOpenRead = 1, kOpenWrite = 2, kOpenCreate = 4;

}  // namespace

// A file of the archive: its bytes are the host file; growing it is charged against the archive.
class SaveFileBacking : public Backing {
public:
    SaveFileBacking(std::shared_ptr<SaveArchive> a, fs::path p, uint32_t flags) : a_(std::move(a)), path_(std::move(p)), flags_(flags) {
        f_.open(path_, std::ios::binary | std::ios::in | ((flags & kOpenWrite) ? std::ios::out : std::ios::openmode{}));
        a_->track(this, true);
    }
    ~SaveFileBacking() override { a_->track(this, false); }
    // Windows cannot delete, rename or remove a file or directory that a stream of this process still has open (POSIX unlinks it and the
    // stream goes on): the archive closes the streams under the path first, and a later access to that handle fails.
    void close_stream() { f_.close(); }
    const fs::path& path() const { return path_; }
    bool ok() const { return f_.is_open(); }
    uint64_t size() override {
        std::error_code ec;
        const auto s = fs::file_size(path_, ec);
        return ec ? 0 : s;
    }
    bool read(uint64_t off, void* dst, uint32_t n, uint32_t& got) override {
        got = 0;
        if (!f_) return false;
        f_.clear();
        f_.seekg(std::streamoff(off));
        f_.read(static_cast<char*>(dst), n);
        got = uint32_t(f_.gcount());
        f_.clear();
        return true;
    }
    uint32_t write(uint64_t off, const void* src, uint32_t n, uint32_t& put) override {
        put = 0;
        if (!(flags_ & kOpenWrite)) return res::FsAccessDenied;
        const uint64_t old_size = size(), end = off + n;
        if (end > old_size) {
            const uint32_t r = a_->grow_check(old_size, end);
            if (r) return r;
            std::error_code ec;
            fs::resize_file(path_, end, ec);  // a write past the end zero-fills the gap
            if (ec) return res::FsAccessDenied;
        }
        f_.clear();
        f_.seekp(std::streamoff(off));
        f_.write(static_cast<const char*>(src), n);
        f_.flush();
        if (!f_) return res::FsAccessDenied;
        put = n;
        return res::Success;
    }
    uint32_t set_size(uint64_t s) override {
        if (!(flags_ & kOpenWrite)) return res::FsAccessDenied;
        const uint64_t old_size = size();
        if (s > old_size) {
            const uint32_t r = a_->grow_check(old_size, s);
            if (r) return r;
        }
        std::error_code ec;
        fs::resize_file(path_, s, ec);
        return ec ? res::FsAccessDenied : res::Success;
    }
    bool writable() const override { return flags_ & kOpenWrite; }
    bool readable() const override { return flags_ & kOpenRead; }

private:
    std::shared_ptr<SaveArchive> a_;
    fs::path path_;
    uint32_t flags_;
    std::fstream f_;
};

bool SaveArchive::resolve(const std::string& p, fs::path& out) const {
    if (dir_.empty()) return false;
    fs::path r = root();
    size_t i = 0;
    while (i < p.size()) {
        size_t j = p.find('/', i);
        if (j == std::string::npos) j = p.size();
        const std::string comp = p.substr(i, j - i);
        if (comp == "..") return false;
#ifdef _WIN32
        if (comp.find_first_of("\\:") != std::string::npos) return false;  // a drive or a root in a component would replace the archive's root
#endif
        if (!comp.empty() && comp != ".") r /= fs::u8path(comp);  // the guest's names are UTF-8
        i = j + 1;
    }
    out = r;
    return true;
}

bool SaveArchive::formatted() const {
    std::error_code ec;
    return !dir_.empty() && fs::exists(fs::path(dir_) / "formatted", ec) && fs::is_directory(root(), ec);
}

void SaveArchive::track(SaveFileBacking* b, bool open) {
    std::lock_guard<std::mutex> g(open_mu_);
    if (open) open_.push_back(b);
    else open_.erase(std::remove(open_.begin(), open_.end(), b), open_.end());
}

void SaveArchive::close_under([[maybe_unused]] const fs::path& p) {
#ifdef _WIN32
    std::lock_guard<std::mutex> g(open_mu_);
    for (SaveFileBacking* b : open_) {
        const fs::path rel = b->path().lexically_relative(p);
        if (rel.empty() || *rel.begin() != "..") b->close_stream();  // the path itself or something below it
    }
#endif
}

uint32_t SaveArchive::format(const SaveFormat& f) {
    if (dir_.empty()) return res::FsArchiveNotMounted;
    std::error_code ec;
    close_under(root());
    fs::remove_all(root(), ec);
    fs::create_directories(root(), ec);
    if (ec) return res::FsAccessDenied;
    std::ofstream m(fs::path(dir_) / "formatted", std::ios::trunc);
    m << "block_size " << f.block_size << "\nmax_dirs " << f.max_dirs << "\nmax_files " << f.max_files << "\ndir_buckets " << f.dir_buckets
      << "\nfile_buckets " << f.file_buckets << "\nduplicate_data " << int(f.duplicate_data) << "\n";
    m.flush();
    return m ? res::Success : res::FsAccessDenied;
}

SaveFormat SaveArchive::format_info() const {
    SaveFormat f;
    std::ifstream in(fs::path(dir_) / "formatted");
    std::string k;
    uint64_t v;
    while (in >> k >> v) {
        if (k == "block_size" && v) f.block_size = uint32_t(v);
        else if (k == "max_dirs") f.max_dirs = uint32_t(v);
        else if (k == "max_files") f.max_files = uint32_t(v);
        else if (k == "dir_buckets") f.dir_buckets = uint32_t(v);
        else if (k == "file_buckets") f.file_buckets = uint32_t(v);
        else if (k == "duplicate_data") f.duplicate_data = v != 0;
    }
    return f;
}

uint64_t SaveArchive::blocks(uint64_t bytes) const {
    const uint64_t b = format_info().block_size;
    return (bytes + b - 1) / b * b;
}

uint64_t SaveArchive::used_bytes() const {
    const uint64_t b = format_info().block_size;
    uint64_t used = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root(), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (it->is_regular_file(e2)) used += (it->file_size(e2) + b - 1) / b * b;
    }
    return used;
}

uint64_t SaveArchive::free_bytes() const {
    const uint64_t used = used_bytes();
    return used >= capacity_ ? 0 : capacity_ - used;
}

uint32_t SaveArchive::grow_check(uint64_t old_size, uint64_t new_size) const {
    const uint64_t extra = blocks(new_size) - blocks(old_size);
    return extra > free_bytes() ? res::FsNotEnoughSpace : res::Success;
}

uint32_t SaveArchive::create_file(const std::string& path, uint64_t size) {
    fs::path hp;
    if (!resolve(path, hp) || hp == root()) return res::FsInvalidPath;
    std::error_code ec;
    if (fs::exists(hp, ec)) return fs::is_directory(hp, ec) ? res::FsDirAlreadyExists : res::FsFileAlreadyExists;
    if (!fs::is_directory(hp.parent_path(), ec)) return res::FsNotFound;
    if (const uint32_t r = grow_check(0, size)) return r;
    {
        std::ofstream o(hp, std::ios::binary);
        if (!o) return res::FsAccessDenied;
    }
    fs::resize_file(hp, size, ec);
    if (ec) {
        fs::remove(hp, ec);
        return res::FsAccessDenied;
    }
    return res::Success;
}

uint32_t SaveArchive::delete_file(const std::string& path) {
    fs::path hp;
    if (!resolve(path, hp)) return res::FsInvalidPath;
    std::error_code ec;
    if (!fs::is_regular_file(hp, ec)) return res::FsNotFound;
    close_under(hp);
    fs::remove(hp, ec);
    return ec ? res::FsAccessDenied : res::Success;
}

uint32_t SaveArchive::rename_file(const std::string& from, const std::string& to) {
    fs::path a, b;
    if (!resolve(from, a) || !resolve(to, b) || b == root()) return res::FsInvalidPath;
    std::error_code ec;
    if (!fs::is_regular_file(a, ec)) return res::FsNotFound;
    if (fs::exists(b, ec)) return fs::is_directory(b, ec) ? res::FsDirAlreadyExists : res::FsFileAlreadyExists;
    if (!fs::is_directory(b.parent_path(), ec)) return res::FsNotFound;
    close_under(a);
    fs::rename(a, b, ec);
    return ec ? res::FsAccessDenied : res::Success;
}

uint32_t SaveArchive::create_dir(const std::string& path) {
    fs::path hp;
    if (!resolve(path, hp)) return res::FsInvalidPath;
    std::error_code ec;
    if (fs::exists(hp, ec)) return fs::is_directory(hp, ec) ? res::FsDirAlreadyExists : res::FsFileAlreadyExists;
    if (!fs::is_directory(hp.parent_path(), ec)) return res::FsNotFound;
    fs::create_directory(hp, ec);
    return ec ? res::FsAccessDenied : res::Success;
}

uint32_t SaveArchive::delete_dir(const std::string& path) {
    fs::path hp;
    if (!resolve(path, hp)) return res::FsInvalidPath;
    if (hp == root()) return res::FsAccessDenied;
    std::error_code ec;
    if (!fs::is_directory(hp, ec)) return res::FsNotFound;
    if (!fs::is_empty(hp, ec)) return res::FsDirNotEmpty;
    fs::remove(hp, ec);
    return ec ? res::FsAccessDenied : res::Success;
}

uint32_t SaveArchive::delete_dir_recursive(const std::string& path) {
    fs::path hp;
    if (!resolve(path, hp)) return res::FsInvalidPath;
    if (hp == root()) return res::FsAccessDenied;
    std::error_code ec;
    if (!fs::is_directory(hp, ec)) return res::FsNotFound;
    close_under(hp);
    fs::remove_all(hp, ec);
    return ec ? res::FsAccessDenied : res::Success;
}

uint32_t SaveArchive::rename_dir(const std::string& from, const std::string& to) {
    fs::path a, b;
    if (!resolve(from, a) || !resolve(to, b) || a == root() || b == root()) return res::FsInvalidPath;
    std::error_code ec;
    if (!fs::is_directory(a, ec)) return res::FsNotFound;
    if (fs::exists(b, ec)) return fs::is_directory(b, ec) ? res::FsDirAlreadyExists : res::FsFileAlreadyExists;
    if (!fs::is_directory(b.parent_path(), ec)) return res::FsNotFound;
    // a directory cannot move into itself
    const std::string as = a.string() + "/", bs = b.string() + "/";
    if (bs.compare(0, as.size(), as) == 0) return res::FsAccessDenied;
    close_under(a);
    fs::rename(a, b, ec);
    return ec ? res::FsAccessDenied : res::Success;
}

uint32_t SaveArchive::open_file(const std::string& path, uint32_t flags, std::unique_ptr<Backing>& out) {
    if (!(flags & (kOpenRead | kOpenWrite))) return res::FsInvalidOpenFlags;
    fs::path hp;
    if (!resolve(path, hp) || hp == root()) return res::FsInvalidPath;
    std::error_code ec;
    if (!fs::exists(hp, ec)) {
        if (!(flags & kOpenCreate)) return res::FsNotFound;
        if (!fs::is_directory(hp.parent_path(), ec)) return res::FsNotFound;
        if (const uint32_t r = create_file(path, 0)) return r;
    } else if (!fs::is_regular_file(hp, ec)) {
        return res::FsNotFound;
    }
    auto b = std::make_unique<SaveFileBacking>(shared_from_this(), hp, flags);
    if (!b->ok()) return res::FsAccessDenied;
    out = std::move(b);
    return res::Success;
}

uint32_t SaveArchive::list_dir(const std::string& path, std::vector<DirEntry>& out) {
    fs::path hp;
    if (!resolve(path, hp)) return res::FsInvalidPath;
    std::error_code ec;
    if (!fs::is_directory(hp, ec)) return res::FsNotFound;
    out.clear();
    for (fs::directory_iterator it(hp, ec), end; !ec && it != end; it.increment(ec)) {
        DirEntry e;
        const auto n8 = it->path().filename().u8string();  // C++17: std::string; C++20: char8_t
        e.name.assign(n8.begin(), n8.end());
        std::error_code e2;
        e.is_dir = it->is_directory(e2);
        e.size = e.is_dir ? 0 : it->file_size(e2);
        out.push_back(std::move(e));
    }
    std::sort(out.begin(), out.end(), [](const DirEntry& a, const DirEntry& b) { return a.name < b.name; });
    return res::Success;
}

uint32_t SaveArchive::commit() {
    // Every write has reached the host file already (flushed per write); a commit makes the format marker and the tree durable.
    std::error_code ec;
    return fs::exists(fs::path(dir_) / "formatted", ec) ? res::Success : res::FsNotFormatted;
}

}  // namespace ctrhle
