// SPDX-License-Identifier: GPL-3.0-or-later
// fs:USER (3dbrew "Filesystem services", "FS:OpenFileDirectly", "FSFile:Read", "Savegames"). Archives provided:
//   SelfNCCH (0x3): the title's own RomFS and ExeFS, read from the player's plain NCCH;
//   SaveData (0x4): a directory on the host (Title::save_dir), created by FormatSaveData (save_archive.hpp).
// Every other archive (extdata, system save data, SDMC, NAND ...) answers "archive not mounted"; nothing is faked.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "internal.hpp"
#include "save_archive.hpp"

namespace ctrhle {

namespace fs = std::filesystem;

namespace {

constexpr uint32_t kArchiveSelfNcch = 0x3, kArchiveSaveData = 0x4;
constexpr uint32_t kPathEmpty = 1, kPathBinary = 2, kPathAscii = 3, kPathUtf16 = 4;
constexpr uint32_t kOpenRead = 1, kOpenWrite = 2, kOpenCreate = 4;
constexpr uint64_t kDefaultSaveSize = 1u << 20;  // the capacity of the save archive when the ExHeader gives none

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
            if (!b_->readable()) return c.done(res::FsAccessDenied);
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
            if (const uint32_t r = b_->write(c.u64(1), buf.data(), size, put)) return c.done(r);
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
            c.done(b_->set_size(c.u64(1)));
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

// A directory session (3dbrew "FSDir"): the entries of a directory, read in batches.
class DirObject : public TableService {
public:
    static constexpr uint32_t kEntrySize = 0x228;  // 3dbrew "FSDir:Read": UTF-16 name (0x20C), 8.3 name, flags, u64 size
    DirObject(Hle& h, std::vector<DirEntry> entries) : entries_(std::move(entries)) {
        hle_ = &h;
        cmd(0x0801, "Read", [this](Call& c) {  // [1] entry count, [2] buffer descriptor, [3] address
            if (closed_) return c.done(res::InvalidHandle);
            const uint32_t want = c.in.w[1], ptr = c.in.w[3];
            const uint32_t n = uint32_t(std::min<size_t>(want, entries_.size() - pos_));
            std::vector<uint8_t> buf(size_t(n) * kEntrySize, 0);
            for (uint32_t i = 0; i < n; i++) encode(entries_[pos_ + i], buf.data() + size_t(i) * kEntrySize);
            if (n && !c.env.write(ptr, buf.data(), uint32_t(buf.size()))) return c.done(res::BadAddress);
            pos_ += n;
            c.reply(2, 2);
            c.out.w[2] = n;
            c.out.w[3] = c.in.w[2];
            c.out.w[4] = ptr;
        });
        cmd(0x0802, "Close", [this](Call& c) {
            closed_ = true;
            c.done();
        });
    }
    const char* name() const override { return "fs:USER directory"; }

private:
    static void encode(const DirEntry& e, uint8_t* out) {
        size_t i = 0;
        for (unsigned char ch : e.name) {  // names are ASCII (paths are narrowed on the way in)
            if (i >= 0x105) break;
            wr16(out + 2 * i++, ch);
        }
        // 8.3 name: upper case, the first eight characters of the stem and three of the extension (padded with spaces)
        std::string stem = e.name, ext;
        const size_t dot = e.name.rfind('.');
        if (dot != std::string::npos && dot > 0) stem = e.name.substr(0, dot), ext = e.name.substr(dot + 1);
        for (auto& ch : stem) ch = char(std::toupper(static_cast<unsigned char>(ch)));
        for (auto& ch : ext) ch = char(std::toupper(static_cast<unsigned char>(ch)));
        stem.resize(8, ' ');
        ext.resize(3, ' ');
        std::memcpy(out + 0x20C, stem.data(), 8);
        out[0x215] = 0x01;
        std::memcpy(out + 0x216, ext.data(), 3);
        out[0x21A] = 0x01;
        out[0x21C] = e.is_dir;
        wr64(out + 0x220, e.size);
    }
    std::vector<DirEntry> entries_;
    size_t pos_ = 0;
    bool closed_ = false;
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
        // [1] transaction, [2-3] archive, [4] path type, [5] path size, [6] descriptor, [7] address
        cmd(0x0804, "DeleteFile", [this](Call& c) { path_op(c, [](SaveArchive& a, const std::string& p) { return a.delete_file(p); }); });
        cmd(0x0806, "DeleteDirectory", [this](Call& c) { path_op(c, [](SaveArchive& a, const std::string& p) { return a.delete_dir(p); }); });
        cmd(0x0807, "DeleteDirectoryRecursively", [this](Call& c) { path_op(c, [](SaveArchive& a, const std::string& p) { return a.delete_dir_recursive(p); }); });
        // [1] transaction, [2-3] source archive, [4-5] source path type and size, [6-7] destination archive, [8-9] destination path type and size,
        // [10] descriptor, [11] address, [12] descriptor, [13] address
        cmd(0x0805, "RenameFile", [this](Call& c) { rename_op(c, false); });
        cmd(0x080A, "RenameDirectory", [this](Call& c) { rename_op(c, true); });
        cmd(0x0808, "CreateFile", [this](Call& c) {  // [1] transaction, [2-3] archive, [4] path type, [5] path size, [6] attributes, [7-8] size, [9] descriptor, [10] address
            const uint64_t size = c.u64(7);
            path_op(c, [size](SaveArchive& a, const std::string& p) { return a.create_file(p, size); }, 4, 5, 10);
        });
        cmd(0x0809, "CreateDirectory", [this](Call& c) {  // [1] transaction, [2-3] archive, [4] path type, [5] path size, [6] attributes, [7] descriptor, [8] address
            path_op(c, [](SaveArchive& a, const std::string& p) { return a.create_dir(p); }, 4, 5, 8);
        });
        cmd(0x080B, "OpenDirectory", [this](Call& c) {  // [1-2] archive, [3] path type, [4] path size, [5] descriptor, [6] address
            Archive* a = archive_of(c, 1);
            if (!a) return c.done(res::InvalidHandle);
            std::string p;
            if (!path_of(c, c.in.w[3], c.in.w[4], c.in.w[6], p)) return c.done(res::FsInvalidPath);
            if (a->id != kArchiveSaveData) {
                hle_->logf("hle: fs:USER OpenDirectory on archive 0x%x is not provided", a->id);
                return c.done(res::FsNotSupported);
            }
            std::vector<DirEntry> entries;
            if (const uint32_t r = save()->list_dir(p, entries)) return c.done(r);
            const uint32_t h = c.env.create_session(std::make_shared<Session>(Session{"directory", std::make_shared<DirObject>(*hle_, std::move(entries))}));
            c.reply(1, 2);
            c.out.w[2] = desc_move_handles(1);
            c.out.w[3] = h;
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
        cmd(0x080D, "ControlArchive", [this](Call& c) {  // [1-2] archive, [3] action, [4] input size, [5] output size, [6-9] buffers
            Archive* a = archive_of(c, 1);
            if (!a) return c.done(res::InvalidHandle);
            const uint32_t action = c.in.w[3];
            if (a->id != kArchiveSaveData || action != 0) {  // 0 = commit save data; the others are not documented
                hle_->logf("hle: fs:USER ControlArchive action %u on archive 0x%x is not provided", action, a->id);
                return c.done(res::FsNotSupported);
            }
            c.done(save()->commit());
        });
        cmd(0x080E, "CloseArchive", [this](Call& c) {
            c.done(archives_.erase(c.u64(1)) ? res::Success : res::InvalidHandle);
        });
        cmd(0x0812, "GetFreeBytes", [this](Call& c) {
            Archive* a = archive_of(c, 1);
            if (!a) return c.done(res::InvalidHandle);
            const uint64_t free = a->id == kArchiveSaveData ? save()->free_bytes() : 0;
            c.reply(3, 0);
            c.out.w[2] = uint32_t(free);
            c.out.w[3] = uint32_t(free >> 32);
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
        cmd(0x084C, "FormatSaveData", [this](Call& c) {  // [1] archive id, [2] path type, [3] path size, [4-9] format, [10] descriptor, [11] address
            if (!initialized_) return c.done(res::FsNotInitialized);
            if (c.in.w[1] != kArchiveSaveData) return c.done(res::FsNotSupported);
            format_save(c, 4);
        });
        cmd(0x080F, "FormatThisUserSaveData", [this](Call& c) {  // [1-6] format: the title's own save data
            if (!initialized_) return c.done(res::FsNotInitialized);
            format_save(c, 1);
        });
        cmd(0x0845, "GetFormatInfo", [this](Call& c) {  // [1] archive id, [2] path type, [3] path size, [4] descriptor, [5] address
            if (!initialized_) return c.done(res::FsNotInitialized);
            const uint32_t id = c.in.w[1];
            if (id != kArchiveSaveData) {
                hle_->logf("hle: fs:USER GetFormatInfo on archive 0x%x is not provided", id);
                return c.done(res::FsNotSupported);
            }
            if (!save() || !save()->formatted()) return c.done(res::FsNotFormatted);
            const SaveFormat f = save()->format_info();
            c.reply(5, 0);
            c.out.w[2] = uint32_t(save()->capacity());
            c.out.w[3] = f.max_dirs;
            c.out.w[4] = f.max_files;
            c.out.w[5] = f.duplicate_data;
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
    std::shared_ptr<SaveArchive> save_;

    // The save data archive (null without --save-dir). One object for the life of the service: files opened through it count against it.
    SaveArchive* save() {
        const Title& t = hle_->config().title;
        if (!save_ && !t.save_dir.empty()) save_ = std::make_shared<SaveArchive>(t.save_dir, t.save_data_size ? t.save_data_size : kDefaultSaveSize);
        return save_.get();
    }

    Archive* archive_of(Call& c, uint32_t word = 2) {
        auto it = archives_.find(c.u64(word));
        return it == archives_.end() ? nullptr : &it->second;
    }

    void format_save(Call& c, uint32_t first) {
        SaveArchive* a = save();
        if (!a) return c.done(res::FsArchiveNotMounted);
        SaveFormat f;
        f.block_size = c.in.w[first];
        f.max_dirs = c.in.w[first + 1];
        f.max_files = c.in.w[first + 2];
        f.dir_buckets = c.in.w[first + 3];
        f.file_buckets = c.in.w[first + 4];
        f.duplicate_data = c.in.w[first + 5] & 0xFF;
        if (f.block_size == 0) f.block_size = SaveFormat{}.block_size;
        hle_->logf("hle: fs:USER save data formatted (block size 0x%x, %u directories, %u files, duplicate data %d)", f.block_size, f.max_dirs, f.max_files,
                   int(f.duplicate_data));
        c.done(a->format(f));
    }

    // A command on one path of the save archive: the archive handle is at w[2-3], the path at the given words (the DeleteFile layout by default).
    template <class Fn>
    void path_op(Call& c, Fn fn, uint32_t type_w = 4, uint32_t size_w = 5, uint32_t ptr_w = 7) {
        Archive* a = archive_of(c);
        if (!a) return c.done(res::InvalidHandle);
        std::string p;
        if (!path_of(c, c.in.w[type_w], c.in.w[size_w], c.in.w[ptr_w], p)) return c.done(res::FsInvalidPath);
        if (a->id != kArchiveSaveData) return c.done(res::FsAccessDenied);
        c.done(fn(*save(), p));
    }

    void rename_op(Call& c, bool dir) {
        Archive* src = archive_of(c, 2);
        auto dit = archives_.find(c.u64(6));
        if (!src || dit == archives_.end()) return c.done(res::InvalidHandle);
        std::string from, to;
        if (!path_of(c, c.in.w[4], c.in.w[5], c.in.w[11], from) || !path_of(c, c.in.w[8], c.in.w[9], c.in.w[13], to)) return c.done(res::FsInvalidPath);
        if (src->id != kArchiveSaveData || dit->second.id != kArchiveSaveData) return c.done(res::FsAccessDenied);
        c.done(dir ? save()->rename_dir(from, to) : save()->rename_file(from, to));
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

    bool archive_available(uint32_t id, const std::string&) {
        if (id == kArchiveSelfNcch) return true;
        if (id == kArchiveSaveData) return save() && save()->formatted();
        return false;
    }
    uint32_t unavailable(uint32_t id) {
        if (id == kArchiveSaveData && !hle_->config().title.save_dir.empty()) {
            hle_->logf("hle: fs:USER OpenArchive SaveData: the save archive is not formatted");
            return res::FsNotFormatted;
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
            if (!(flags & (kOpenRead | kOpenWrite))) return c.done(res::FsInvalidOpenFlags);
        } else if (archive == kArchiveSaveData) {
            if (!save()) return c.done(res::FsArchiveNotMounted);
            if (const uint32_t r = save()->open_file(path, flags, b)) return c.done(r);
        } else {
            return c.done(unavailable(archive));
        }
        const uint32_t h = c.env.create_session(std::make_shared<Session>(Session{"file", std::make_shared<FileObject>(*hle_, path, std::move(b))}));
        c.reply(1, 2);
        c.out.w[2] = desc_move_handles(1);
        c.out.w[3] = h;
    }
};

}  // namespace

std::shared_ptr<Service> make_fs(Hle& h) { return std::make_shared<Fs>(h); }

}  // namespace ctrhle
