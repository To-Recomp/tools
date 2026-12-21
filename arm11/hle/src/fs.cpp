// SPDX-License-Identifier: GPL-3.0-or-later
// fs:USER (3dbrew "Filesystem services", "FS:OpenFileDirectly", "FSFile:Read", "Savegames"). Archives provided:
//   SelfNCCH (0x3): the title's own RomFS and ExeFS, read from the player's plain NCCH;
//   SaveData (0x4): a directory on the host (Title::save_dir), created by FormatSaveData.
// Every other archive (extdata, system save data, SDMC, NAND ...) answers "archive not mounted"; nothing is faked.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "internal.hpp"

namespace ctrhle {

namespace fs = std::filesystem;

namespace {

constexpr uint32_t kArchiveSelfNcch = 0x3, kArchiveSaveData = 0x4;
constexpr uint32_t kPathEmpty = 1, kPathBinary = 2, kPathAscii = 3, kPathUtf16 = 4;
constexpr uint32_t kOpenRead = 1, kOpenWrite = 2, kOpenCreate = 4;
constexpr uint64_t kSaveFreeBytes = 1u << 20;  // the save archive has no size of its own: a fixed figure for GetFreeBytes

class Backing {
public:
    virtual ~Backing() = default;
    virtual uint64_t size() = 0;
    virtual bool read(uint64_t off, void* dst, uint32_t n, uint32_t& got) = 0;
    virtual bool write(uint64_t, const void*, uint32_t, uint32_t&) { return false; }
    virtual bool set_size(uint64_t) { return false; }
    virtual bool writable() const { return false; }
};

// A window of the NCCH inside the cartridge image
class SourceBacking : public Backing {
public:
    SourceBacking(std::shared_ptr<const arm11::Source> src, uint64_t off, uint64_t size) : src_(std::move(src)), off_(off), size_(size) {}
    uint64_t size() override { return size_; }
    bool read(uint64_t off, void* dst, uint32_t n, uint32_t& got) override {
        got = 0;
        if (off >= size_) return true;
        const uint32_t k = uint32_t(std::min<uint64_t>(n, size_ - off));
        try {
            src_->read(off_ + off, dst, k);
        } catch (const arm11::Error&) {
            return false;
        }
        got = k;
        return true;
    }

private:
    std::shared_ptr<const arm11::Source> src_;
    uint64_t off_, size_;
};

class HostFileBacking : public Backing {
public:
    explicit HostFileBacking(fs::path p, bool writable) : path_(std::move(p)), writable_(writable) {}
    uint64_t size() override {
        std::error_code ec;
        const auto s = fs::file_size(path_, ec);
        return ec ? 0 : s;
    }
    bool read(uint64_t off, void* dst, uint32_t n, uint32_t& got) override {
        got = 0;
        std::ifstream f(path_, std::ios::binary);
        if (!f) return false;
        f.seekg(std::streamoff(off));
        f.read(static_cast<char*>(dst), n);
        got = uint32_t(f.gcount());
        return true;
    }
    bool write(uint64_t off, const void* src, uint32_t n, uint32_t& put) override {
        put = 0;
        if (!writable_) return false;
        std::fstream f(path_, std::ios::binary | std::ios::in | std::ios::out);
        if (!f) return false;
        f.seekp(0, std::ios::end);
        uint64_t end = uint64_t(f.tellp());
        while (end < off) {  // a write past the end zero-fills the gap
            const char z = 0;
            f.write(&z, 1);
            end++;
        }
        f.seekp(std::streamoff(off));
        f.write(static_cast<const char*>(src), n);
        put = n;
        return bool(f);
    }
    bool set_size(uint64_t s) override {
        if (!writable_) return false;
        std::error_code ec;
        fs::resize_file(path_, s, ec);
        return !ec;
    }
    bool writable() const override { return writable_; }

private:
    fs::path path_;
    bool writable_;
};

// A file session (3dbrew "FSFile")
class FileObject : public TableService {
public:
    FileObject(Hle& h, std::string label, std::unique_ptr<Backing> b) : label_(std::move(label)), b_(std::move(b)) {
        hle_ = &h;
        cmd(0x0802, "Read", [this](Call& c) {  // [1-2] offset, [3] size, [4] buffer descriptor, [5] address
            if (closed_) return c.done(res::InvalidHandle);
            const uint64_t off = c.u64(1);
            const uint32_t size = c.in.w[3], ptr = c.in.w[5];
            std::vector<uint8_t> buf(size);
            uint32_t got = 0;
            if (!b_->read(off, buf.data(), size, got)) return c.done(res::FsNotFound);
            if (got && !c.env.write(ptr, buf.data(), got)) return c.done(res::BadAddress);
            c.reply(2, 2);
            c.out.w[2] = got;
            c.out.w[3] = c.in.w[4];
            c.out.w[4] = ptr;
        });
        cmd(0x0803, "Write", [this](Call& c) {  // [1-2] offset, [3] size, [4] flush option, [5] buffer descriptor, [6] address
            if (closed_) return c.done(res::InvalidHandle);
            if (!b_->writable()) return c.done(res::FsAccessDenied);
            const uint32_t size = c.in.w[3], ptr = c.in.w[6];
            std::vector<uint8_t> buf(size);
            if (size && !c.env.read(ptr, buf.data(), size)) return c.done(res::BadAddress);
            uint32_t put = 0;
            if (!b_->write(c.u64(1), buf.data(), size, put)) return c.done(res::FsAccessDenied);
            c.reply(2, 2);
            c.out.w[2] = put;
            c.out.w[3] = c.in.w[5];
            c.out.w[4] = ptr;
        });
        cmd(0x0804, "GetSize", [this](Call& c) {
            if (closed_) return c.done(res::InvalidHandle);
            const uint64_t s = b_->size();
            c.reply(3, 0);
            c.out.w[2] = uint32_t(s);
            c.out.w[3] = uint32_t(s >> 32);
        });
        cmd(0x0805, "SetSize", [this](Call& c) {
            if (closed_) return c.done(res::InvalidHandle);
            c.done(b_->set_size(c.u64(1)) ? res::Success : res::FsAccessDenied);
        });
        cmd(0x0806, "GetAttributes", [this](Call& c) {
            c.reply(2, 0);
            c.out.w[2] = 0;
        });
        cmd(0x0808, "Close", [this](Call& c) {
            closed_ = true;
            c.done();
        });
        cmd(0x0809, "Flush", [](Call& c) { c.done(); });
        cmd(0x080A, "SetPriority", [this](Call& c) {
            priority_ = c.in.w[1];
            c.done();
        });
        cmd(0x080B, "GetPriority", [this](Call& c) {
            c.reply(2, 0);
            c.out.w[2] = priority_;
        });
    }
    const char* name() const override { return "fs:USER file"; }

private:
    std::string label_;
    std::unique_ptr<Backing> b_;
    bool closed_ = false;
    uint32_t priority_ = 0;
};

struct Archive {
    uint32_t id;
};

class Fs : public TableService {
public:
    explicit Fs(Hle& h) {
        hle_ = &h;
        cmd(0x0801, "Initialize", [this](Call& c) {  // [1] 0x20, [2] process id
            initialized_ = true;
            c.done();
        });
        cmd(0x0861, "InitializeWithSdkVersion", [this](Call& c) {  // [1] version, [2] 0x20, [3] process id
            initialized_ = true;
            c.done();
        });
        cmd(0x0802, "OpenFile", [this](Call& c) {
            if (!initialized_) return c.done(res::FsNotInitialized);
            auto it = archives_.find(c.u64(2));
            if (it == archives_.end()) return c.done(res::InvalidHandle);
            std::string path;
            if (!path_of(c, c.in.w[4], c.in.w[5], c.in.w[9], path)) return c.done(res::FsInvalidPath);
            open_file(c, it->second.id, c.in.w[4], path, c.in.w[6]);
        });
        cmd(0x0803, "OpenFileDirectly", [this](Call& c) {
            if (!initialized_) return c.done(res::FsNotInitialized);
            std::string apath, fpath;
            if (!path_of(c, c.in.w[3], c.in.w[4], c.in.w[10], apath) || !path_of(c, c.in.w[5], c.in.w[6], c.in.w[12], fpath)) return c.done(res::FsInvalidPath);
            const uint32_t id = c.in.w[2];
            if (!archive_available(id, apath)) return c.done(unavailable(id));
            open_file(c, id, c.in.w[5], fpath, c.in.w[7]);
        });
        cmd(0x0804, "DeleteFile", [this](Call& c) {
            Archive* a = archive_of(c);
            std::string p;
            if (!a) return c.done(res::InvalidHandle);
            if (!path_of(c, c.in.w[4], c.in.w[5], c.in.w[7], p)) return c.done(res::FsInvalidPath);
            if (a->id != kArchiveSaveData) return c.done(res::FsAccessDenied);
            fs::path hp;
            if (!host_path(p, hp)) return c.done(res::FsInvalidPath);
            std::error_code ec;
            if (!fs::is_regular_file(hp, ec)) return c.done(res::FsNotFound);
            fs::remove(hp, ec);
            c.done(ec ? res::FsAccessDenied : res::Success);
        });
        cmd(0x0808, "CreateFile", [this](Call& c) {  // [6] attributes, [7-8] size
            Archive* a = archive_of(c);
            std::string p;
            if (!a) return c.done(res::InvalidHandle);
            if (!path_of(c, c.in.w[4], c.in.w[5], c.in.w[10], p)) return c.done(res::FsInvalidPath);
            if (a->id != kArchiveSaveData) return c.done(res::FsAccessDenied);
            fs::path hp;
            if (!host_path(p, hp)) return c.done(res::FsInvalidPath);
            std::error_code ec;
            if (fs::exists(hp, ec)) return c.done(res::FsAlreadyExists);
            if (!fs::is_directory(hp.parent_path(), ec)) return c.done(res::FsNotFound);
            std::ofstream(hp, std::ios::binary).close();
            fs::resize_file(hp, c.u64(7), ec);
            c.done(ec ? res::FsAccessDenied : res::Success);
        });
        cmd(0x0809, "CreateDirectory", [this](Call& c) {
            Archive* a = archive_of(c);
            std::string p;
            if (!a) return c.done(res::InvalidHandle);
            if (!path_of(c, c.in.w[4], c.in.w[5], c.in.w[8], p)) return c.done(res::FsInvalidPath);
            if (a->id != kArchiveSaveData) return c.done(res::FsAccessDenied);
            fs::path hp;
            if (!host_path(p, hp)) return c.done(res::FsInvalidPath);
            std::error_code ec;
            if (fs::exists(hp, ec)) return c.done(res::FsAlreadyExists);
            fs::create_directories(hp, ec);
            c.done(ec ? res::FsAccessDenied : res::Success);
        });
        cmd(0x080B, "OpenDirectory", [this](Call& c) {  // directories are created and removed, not enumerated
            c.done(res::FsNotSupported);
        });
        cmd(0x080C, "OpenArchive", [this](Call& c) {  // [1] archive id, [2] path type, [3] path size, [4] descriptor, [5] address
            if (!initialized_) return c.done(res::FsNotInitialized);
            std::string p;
            if (!path_of(c, c.in.w[2], c.in.w[3], c.in.w[5], p)) return c.done(res::FsInvalidPath);
            const uint32_t id = c.in.w[1];
            if (!archive_available(id, p)) return c.done(unavailable(id));
            const uint64_t h = next_archive_++;
            archives_[h] = Archive{id};
            c.reply(3, 0);
            c.out.w[2] = uint32_t(h);
            c.out.w[3] = uint32_t(h >> 32);
        });
        cmd(0x080E, "CloseArchive", [this](Call& c) {
            c.done(archives_.erase(c.u64(1)) ? res::Success : res::InvalidHandle);
        });
        cmd(0x0812, "GetFreeBytes", [this](Call& c) {
            Archive* a = archive_of(c, 1);
            if (!a) return c.done(res::InvalidHandle);
            c.reply(3, 0);
            c.out.w[2] = a->id == kArchiveSaveData ? uint32_t(kSaveFreeBytes) : 0;
            c.out.w[3] = 0;
        });
        cmd(0x0817, "IsSdmcDetected", [](Call& c) {
            c.reply(2, 0);
            c.out.w[2] = 0;
        });
        cmd(0x0818, "IsSdmcWritable", [](Call& c) {
            c.reply(2, 0);
            c.out.w[2] = 0;
        });
        cmd(0x0821, "CardSlotIsInserted", [](Call& c) {
            c.reply(2, 0);
            c.out.w[2] = 1;
        });
        cmd(0x0868, "GetMediaType", [](Call& c) {  // 2 = game card
            c.reply(2, 0);
            c.out.w[2] = 2;
        });
        cmd(0x084C, "FormatSaveData", [this](Call& c) {  // [1] archive id, [2] path type, [3] path size, ..., [10] descriptor, [11] address
            if (!initialized_) return c.done(res::FsNotInitialized);
            if (c.in.w[1] != kArchiveSaveData) return c.done(res::FsNotSupported);
            const std::string& dir = hle_->config().title.save_dir;
            if (dir.empty()) return c.done(res::FsArchiveNotMounted);
            std::error_code ec;
            fs::remove_all(fs::path(dir) / "files", ec);
            fs::create_directories(fs::path(dir) / "files", ec);
            if (ec) return c.done(res::FsAccessDenied);
            std::ofstream(fs::path(dir) / "formatted").close();
            c.done();
        });
        cmd(0x0862, "SetPriority", [this](Call& c) {
            priority_ = c.in.w[1];
            c.done();
        });
        cmd(0x0863, "GetPriority", [this](Call& c) {
            c.reply(2, 0);
            c.out.w[2] = priority_;
        });
    }
    const char* name() const override { return "fs:USER"; }

private:
    bool initialized_ = false;
    uint64_t next_archive_ = 1;
    std::map<uint64_t, Archive> archives_;
    uint32_t priority_ = 0;

    Archive* archive_of(Call& c, uint32_t word = 2) {
        auto it = archives_.find(c.u64(word));
        return it == archives_.end() ? nullptr : &it->second;
    }

    // The path of a request: empty path, binary bytes (kept as raw bytes), ASCII, or UTF-16 narrowed to ASCII.
    bool path_of(Call& c, uint32_t type, uint32_t size, uint32_t ptr, std::string& out) {
        out.clear();
        if (type == kPathEmpty) return true;
        if (type != kPathBinary && type != kPathAscii && type != kPathUtf16) return false;
        if (size > 0x400) return false;
        std::vector<uint8_t> raw(size);
        if (size && !c.env.read(ptr, raw.data(), size)) return false;
        if (type == kPathUtf16) {
            for (uint32_t i = 0; i + 1 < size; i += 2) {
                const uint16_t ch = uint16_t(raw[i] | raw[i + 1] << 8);
                if (!ch) break;
                out.push_back(ch < 0x80 ? char(ch) : '?');
            }
        } else if (type == kPathAscii) {
            for (uint32_t i = 0; i < size && raw[i]; i++) out.push_back(char(raw[i]));
        } else {
            out.assign(raw.begin(), raw.end());
        }
        return true;
    }

    // A path inside the save archive on the host. Components may not leave the archive.
    bool host_path(const std::string& p, fs::path& out) {
        const std::string& dir = hle_->config().title.save_dir;
        if (dir.empty()) return false;
        fs::path r = fs::path(dir) / "files";
        size_t i = 0;
        while (i < p.size()) {
            size_t j = p.find('/', i);
            if (j == std::string::npos) j = p.size();
            const std::string comp = p.substr(i, j - i);
            if (comp == "..") return false;
            if (!comp.empty() && comp != ".") r /= comp;
            i = j + 1;
        }
        out = r;
        return true;
    }

    bool save_formatted() {
        const std::string& dir = hle_->config().title.save_dir;
        std::error_code ec;
        return !dir.empty() && fs::exists(fs::path(dir) / "formatted", ec);
    }

    bool archive_available(uint32_t id, const std::string&) {
        if (id == kArchiveSelfNcch) return true;
        if (id == kArchiveSaveData) return save_formatted();
        return false;
    }
    uint32_t unavailable(uint32_t id) {
        if (id == kArchiveSaveData && !hle_->config().title.save_dir.empty()) {
            hle_->logf("hle: fs:USER OpenArchive SaveData: the save archive is not formatted");
            return res::FsArchiveNotFound;
        }
        if (id == 0x9 || id == 0xA) {  // SDMC: there is no SD card
            hle_->logf("hle: fs:USER archive 0x%x (SDMC): no SD card (answered: media not found)", id);
            return res::FsMediaNotFound;
        }
        hle_->logf("hle: fs:USER archive 0x%x is not provided (answered: archive not mounted)", id);
        return res::FsArchiveNotMounted;
    }

    void open_file(Call& c, uint32_t archive, uint32_t ptype, const std::string& path, uint32_t flags) {
        std::unique_ptr<Backing> b;
        const Title& t = hle_->config().title;
        if (archive == kArchiveSelfNcch) {
            if (ptype != kPathBinary || path.size() < 12) return c.done(res::FsInvalidPath);
            if (flags & (kOpenWrite | kOpenCreate)) return c.done(res::FsAccessDenied);
            const uint32_t kind = rd32(reinterpret_cast<const uint8_t*>(path.data()));
            if (kind == 0) {  // RomFS: the level 3 data of the IVFC image (what fs shows as the archive), not the hash levels around it
                if (!t.source || !t.ncch.romfs_size) return c.done(res::FsNotFound);
                uint8_t ivfc[0x60];
                try {
                    t.source->read(t.ncch.offset + t.ncch.romfs_offset, ivfc, sizeof ivfc);
                } catch (const arm11::Error&) {
                    return c.done(res::FsNotFound);
                }
                // 3dbrew "RomFS": 'IVFC', 0x10000, master hash size at +8, level 3 size at +0x44 and block size (log2) at +0x4C; level 3 starts
                // after the header and master hash, aligned to its block size.
                const uint64_t block = 1ull << (ivfc[0x4C] & 31), master = rd32(ivfc + 8);
                uint64_t l3_size = rd32(ivfc + 0x44) | uint64_t(rd32(ivfc + 0x48)) << 32;
                const uint64_t l3_off = (0x60 + master + block - 1) / block * block;
                if (std::memcmp(ivfc, "IVFC", 4) != 0 || rd32(ivfc + 4) != 0x10000 || l3_off >= t.ncch.romfs_size) {
                    hle_->logf("hle: fs:USER RomFS: the partition does not start with an IVFC header");
                    return c.done(res::FsNotFound);
                }
                l3_size = std::min<uint64_t>(l3_size, t.ncch.romfs_size - l3_off);
                b = std::make_unique<SourceBacking>(t.source, t.ncch.offset + t.ncch.romfs_offset + l3_off, l3_size);
            } else if (kind == 2) {  // ExeFS file, name in the next 8 bytes
                std::string n(path.data() + 4, 8);
                n.resize(n.find('\0') == std::string::npos ? 8 : n.find('\0'));
                const arm11::ExeFsFile* f = nullptr;
                for (const auto& e : t.exefs)
                    if (e.name == n) f = &e;
                if (!f || !t.source) return c.done(res::FsNotFound);
                b = std::make_unique<SourceBacking>(t.source, t.ncch.offset + t.ncch.exefs_offset + 0x200 + f->offset, f->size);
            } else {
                hle_->logf("hle: fs:USER SelfNCCH file type %u is not provided", kind);
                return c.done(res::FsNotFound);
            }
        } else if (archive == kArchiveSaveData) {
            fs::path hp;
            if (!host_path(path, hp)) return c.done(res::FsInvalidPath);
            std::error_code ec;
            if (!fs::exists(hp, ec)) {
                if (!(flags & kOpenCreate)) return c.done(res::FsNotFound);
                if (!fs::is_directory(hp.parent_path(), ec)) return c.done(res::FsNotFound);
                std::ofstream(hp, std::ios::binary).close();
            } else if (!fs::is_regular_file(hp, ec)) {
                return c.done(res::FsNotFound);
            }
            b = std::make_unique<HostFileBacking>(hp, (flags & kOpenWrite) != 0);
        } else {
            return c.done(unavailable(archive));
        }
        if (!(flags & (kOpenRead | kOpenWrite))) return c.done(res::FsInvalidOpenFlags);
        const uint32_t h = c.env.create_session(std::make_shared<Session>(Session{"file", std::make_shared<FileObject>(*hle_, path, std::move(b))}));
        c.reply(1, 2);
        c.out.w[2] = desc_move_handles(1);
        c.out.w[3] = h;
    }
};

}  // namespace

std::shared_ptr<Service> make_fs(Hle& h) { return std::make_shared<Fs>(h); }

}  // namespace ctrhle
