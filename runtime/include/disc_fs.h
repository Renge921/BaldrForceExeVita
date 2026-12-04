#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#if !defined(__vita__)
#include <fstream>
#endif

namespace bfe {

// 64-bit offset read-only file handle.
// On PS Vita, newlib's off_t / std::ifstream::seekg is 32-bit signed (2 GiB max),
// which breaks reading files past 2 GiB inside a 4.1 GB PS2 DVD ISO.
// Using sceIoOpen / sceIoLseek (SceOff = int64_t) / sceIoRead guarantees full 64-bit offsets.
class HostFile64 {
public:
    HostFile64() = default;
    ~HostFile64();
    HostFile64(const HostFile64&) = delete;
    HostFile64& operator=(const HostFile64&) = delete;
    HostFile64(HostFile64&& other) noexcept;
    HostFile64& operator=(HostFile64&& other) noexcept;

    bool open(const std::string& path);
    void close();
    bool is_open() const;
    uint64_t file_size() const;
    size_t read_at(uint64_t offset, void* dst, size_t bytes);

    static bool read_file_at(const std::string& path, uint64_t offset,
                             void* dst, size_t bytes, size_t* out_read = nullptr);

private:
#if defined(__vita__)
    int fd_ = -1; // SceUID
#else
    mutable std::ifstream stream_;
#endif
};

struct DiscFileEntry {
    std::string logical_name;    // Normalized uppercase path, e.g. "SLPM_659.04", "JYOCHU/FOO.BIN"
    std::string backing_path;    // Host file path OR .iso image path
    uint64_t    backing_offset = 0; // 0 for host files, LBA * 2048 for ISO entries
    uint64_t    size = 0;
    uint32_t    lsn = 0;         // Real ISO LBA or virtual LSN for host files
    uint32_t    sectors = 0;
    bool        from_iso = false;
};

// Unified PS2 disc filesystem supporting:
//  1. Direct ISO 9660 image mounting (zero extraction time, zero extra storage)
//  2. Extracted host directory trees (existing workflow)
//  3. Hybrid mode: scans a directory for an .iso image and overlays any extracted files on top
class DiscFs {
public:
    DiscFs() = default;

    // Mount either a single .iso file or a directory (containing .iso and/or extracted files)
    bool mount(const std::string& root_or_iso);
    void clear();

    static std::string normalize_path(const std::string& raw);

    const DiscFileEntry* find(const std::string& raw_name) const;
    const DiscFileEntry* find_by_lsn(uint32_t lsn) const;

    bool read_at(const DiscFileEntry& entry, uint64_t offset, void* dst, size_t bytes,
                 size_t* out_read = nullptr) const;
    bool read_all(const std::string& raw_name, std::vector<uint8_t>& out) const;
    bool read_sectors(uint32_t lsn, uint32_t num_sectors, std::vector<uint8_t>& out) const;

    bool has_iso() const { return !iso_path_.empty(); }
    const std::string& iso_path() const { return iso_path_; }
    size_t file_count() const { return entries_by_name_.size(); }

private:
    bool parse_iso9660(const std::string& iso_file);
    void scan_host_directory(const std::string& dir_path);

    std::string iso_path_;
    mutable std::mutex iso_mtx_;
    mutable HostFile64 iso_file_;
    uint32_t next_virtual_lsn_ = 100;
    std::unordered_map<std::string, DiscFileEntry> entries_by_name_;
    std::vector<DiscFileEntry> entries_list_;
};

} // namespace bfe
