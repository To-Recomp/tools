// SPDX-License-Identifier: GPL-3.0-or-later
// The save data archive of fs:USER (archive id 0x4) as a host directory: 3dbrew "Savegames", "FS:FormatSaveData", "FS:GetFormatInfo",
// "FS:ControlArchive". `<dir>/formatted` holds the format (block size, directory and file counts, buckets, duplicate data) written by
// FormatSaveData and says the archive exists; `<dir>/files/` is the file tree. The archive has a capacity (the ExHeader's save data size): a
// file takes whole blocks, creating or growing one past the capacity fails with "not enough space", GetFreeBytes reports what is left.
#pragma once
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "ctrhle/hle.hpp"

namespace ctrhle {

// The bytes behind a file session.
class Backing {
public:
    virtual ~Backing() = default;
    virtual uint64_t size() = 0;
    virtual bool read(uint64_t off, void* dst, uint32_t n, uint32_t& got) = 0;
    virtual uint32_t write(uint64_t, const void*, uint32_t, uint32_t&) { return res::FsAccessDenied; }
    virtual uint32_t set_size(uint64_t) { return res::FsAccessDenied; }
    virtual bool writable() const { return false; }
    virtual bool readable() const { return true; }
};

struct SaveFormat {
    uint32_t block_size = 0x200;
    uint32_t max_dirs = 0x20, max_files = 0x200;
    uint32_t dir_buckets = 0x20, file_buckets = 0x200;
    bool duplicate_data = true;
};

struct DirEntry {
    std::string name;
    bool is_dir = false;
    uint64_t size = 0;
};

class SaveFileBacking;

class SaveArchive : public std::enable_shared_from_this<SaveArchive> {
public:
    // `dir` is the host directory, `capacity` the size of the archive in bytes.
    SaveArchive(std::string dir, uint64_t capacity) : dir_(std::move(dir)), capacity_(capacity) {}

    bool formatted() const;
    uint32_t format(const SaveFormat& f);  // erases every file and directory
    SaveFormat format_info() const;        // the format written by `format` (defaults if the marker is empty)
    uint64_t capacity() const { return capacity_; }

    uint32_t create_file(const std::string& path, uint64_t size);
    uint32_t delete_file(const std::string& path);
    uint32_t rename_file(const std::string& from, const std::string& to);
    uint32_t create_dir(const std::string& path);
    uint32_t delete_dir(const std::string& path);  // an empty directory
    uint32_t delete_dir_recursive(const std::string& path);
    uint32_t rename_dir(const std::string& from, const std::string& to);
    // flags: 1 read, 2 write, 4 create (3dbrew "FS:OpenFile"); a missing file is created with the create flag only
    uint32_t open_file(const std::string& path, uint32_t flags, std::unique_ptr<Backing>& out);
    uint32_t list_dir(const std::string& path, std::vector<DirEntry>& out);
    uint64_t used_bytes() const;  // whole blocks of every file
    uint64_t free_bytes() const;
    uint32_t commit();  // ControlArchive action 0: every change is on the host disk already; this makes sure of it

    // Space accounting for a file that goes from `old_size` to `new_size` bytes (used by the file objects).
    uint32_t grow_check(uint64_t old_size, uint64_t new_size) const;

private:
    friend class SaveFileBacking;
    bool resolve(const std::string& path, std::filesystem::path& out) const;
    std::filesystem::path root() const { return std::filesystem::path(dir_) / "files"; }
    uint64_t blocks(uint64_t bytes) const;

    void track(SaveFileBacking* b, bool open);       // the open file objects of this archive
    void close_under(const std::filesystem::path& p);  // Windows: closes their streams on `p` or below, before it is deleted or moved

    std::string dir_;
    uint64_t capacity_;
    std::mutex open_mu_;
    std::vector<SaveFileBacking*> open_;
};

}  // namespace ctrhle
