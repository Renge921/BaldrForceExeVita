#include "disc_fs.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#if defined(__vita__)
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#else
#include <fstream>
#endif

namespace fs = std::filesystem;

namespace bfe {

// ============================================================================
// HostFile64: full 64-bit offset read-only file wrapper
// ============================================================================
#if defined(__vita__)

HostFile64::~HostFile64() { close(); }

HostFile64::HostFile64(HostFile64&& other) noexcept : fd_(other.fd_) {
    other.fd_ = -1;
}

HostFile64& HostFile64::operator=(HostFile64&& other) noexcept {
    if (this != &other) {
        close();
        fd_ = other.fd_;
        other.fd_ = -1;
    }
    return *this;
}

bool HostFile64::open(const std::string& path) {
    close();
    fd_ = sceIoOpen(path.c_str(), SCE_O_RDONLY, 0);
    return fd_ >= 0;
}

void HostFile64::close() {
    if (fd_ >= 0) {
        sceIoClose(fd_);
        fd_ = -1;
    }
}

bool HostFile64::is_open() const {
    return fd_ >= 0;
}

uint64_t HostFile64::file_size() const {
    if (fd_ < 0) return 0;
    SceOff cur = sceIoLseek(fd_, 0, SCE_SEEK_CUR);
    SceOff end = sceIoLseek(fd_, 0, SCE_SEEK_END);
    if (cur >= 0) sceIoLseek(fd_, cur, SCE_SEEK_SET);
    return (end > 0) ? static_cast<uint64_t>(end) : 0;
}

size_t HostFile64::read_at(uint64_t offset, void* dst, size_t bytes) {
    if (fd_ < 0 || !dst || bytes == 0) return 0;
    SceOff pos = sceIoLseek(fd_, static_cast<SceOff>(offset), SCE_SEEK_SET);
    if (pos < 0) return 0;
    uint8_t* out = static_cast<uint8_t*>(dst);
    size_t total = 0;
    while (total < bytes) {
        int n = sceIoRead(fd_, out + total, static_cast<SceSize>(bytes - total));
        if (n <= 0) break;
        total += static_cast<size_t>(n);
    }
    return total;
}

#else

HostFile64::~HostFile64() { close(); }

HostFile64::HostFile64(HostFile64&& other) noexcept : stream_(std::move(other.stream_)) {}

HostFile64& HostFile64::operator=(HostFile64&& other) noexcept {
    if (this != &other) {
        stream_ = std::move(other.stream_);
    }
    return *this;
}

bool HostFile64::open(const std::string& path) {
    close();
    stream_.open(path, std::ios::binary);
    return static_cast<bool>(stream_);
}

void HostFile64::close() {
    if (stream_.is_open()) {
        stream_.close();
    }
}

bool HostFile64::is_open() const {
    return stream_.is_open();
}

uint64_t HostFile64::file_size() const {
    if (!stream_.is_open()) return 0;
    stream_.clear();
    auto cur = stream_.tellg();
    stream_.seekg(0, std::ios::end);
    auto end = stream_.tellg();
    if (cur >= 0) stream_.seekg(cur, std::ios::beg);
    return (end > 0) ? static_cast<uint64_t>(end) : 0;
}

size_t HostFile64::read_at(uint64_t offset, void* dst, size_t bytes) {
    if (!stream_.is_open() || !dst || bytes == 0) return 0;
    stream_.clear();
    stream_.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!stream_) return 0;
    stream_.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(bytes));
    return static_cast<size_t>(stream_.gcount());
}

#endif

bool HostFile64::read_file_at(const std::string& path, uint64_t offset,
                              void* dst, size_t bytes, size_t* out_read) {
    if (out_read) *out_read = 0;
    HostFile64 f;
    if (!f.open(path)) return false;
    size_t got = f.read_at(offset, dst, bytes);
    if (out_read) *out_read = got;
    return got > 0;
}

namespace {

constexpr uint64_t kSectorSize = 2048ull;

inline uint32_t rd_le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

bool ends_with_iso_ci(const std::string& s) {
    if (s.size() < 4) return false;
    std::string ext = s.substr(s.size() - 4);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".iso";
}

} // namespace

std::string DiscFs::normalize_path(const std::string& raw) {
    std::string s = raw;
    auto colon = s.find(':');
    if (colon != std::string::npos) {
        s = s.substr(colon + 1);
    }
    auto semi = s.find(';');
    if (semi != std::string::npos) {
        s = s.substr(0, semi);
    }
    for (char& c : s) {
        if (c == '\\') c = '/';
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    while (!s.empty() && s.front() == '/') {
        s.erase(s.begin());
    }
    return s;
}

void DiscFs::clear() {
    {
        std::lock_guard<std::mutex> lock(iso_mtx_);
        iso_file_.close();
    }
    iso_path_.clear();
    next_virtual_lsn_ = 100;
    entries_by_name_.clear();
    entries_list_.clear();
}

bool DiscFs::mount(const std::string& root_or_iso) {
    clear();
    std::error_code ec;
    if (root_or_iso.empty() || !fs::exists(root_or_iso, ec)) {
        std::fprintf(stderr, "[DISC] Path not found: %s\n", root_or_iso.c_str());
        return false;
    }

    if (fs::is_regular_file(root_or_iso, ec)) {
        if (!parse_iso9660(root_or_iso)) {
            std::fprintf(stderr, "[DISC] Failed to parse ISO 9660 image: %s\n", root_or_iso.c_str());
            return false;
        }
        std::printf("[DISC] Mounted ISO image: %s (%lu files)\n",
                    iso_path_.c_str(), static_cast<unsigned long>(entries_by_name_.size()));
        return true;
    }

    if (fs::is_directory(root_or_iso, ec)) {
        // 1. Look for any .iso image directly inside root_or_iso
        std::string found_iso;
        for (const auto& entry : fs::directory_iterator(root_or_iso, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            std::string p = entry.path().string();
            if (ends_with_iso_ci(p)) {
                found_iso = p;
                break;
            }
        }
        if (!found_iso.empty()) {
            if (parse_iso9660(found_iso)) {
                std::printf("[DISC] Auto-mounted ISO image: %s (%lu files)\n",
                            iso_path_.c_str(), static_cast<unsigned long>(entries_by_name_.size()));
            } else {
                std::fprintf(stderr, "[DISC] Warning: failed to parse ISO %s\n", found_iso.c_str());
            }
        }

        // 2. Scan extracted host files (override ISO entries if present)
        scan_host_directory(root_or_iso);
        std::printf("[DISC] Total indexed files under %s: %lu (iso=%s)\n",
                    root_or_iso.c_str(), static_cast<unsigned long>(entries_by_name_.size()),
                    iso_path_.empty() ? "none" : iso_path_.c_str());
        return !entries_by_name_.empty();
    }

    return false;
}

bool DiscFs::parse_iso9660(const std::string& iso_file) {
    HostFile64 ifs;
    if (!ifs.open(iso_file)) return false;

    // Locate Primary Volume Descriptor starting at sector 16
    uint8_t sec[kSectorSize];
    uint32_t root_lba = 0;
    uint32_t root_size = 0;
    bool found_pvd = false;

    for (uint32_t s = 16; s < 64; ++s) {
        if (ifs.read_at(static_cast<uint64_t>(s) * kSectorSize, sec, kSectorSize) != kSectorSize) break;
        if (std::memcmp(sec + 1, "CD001", 5) != 0) break;
        uint8_t vtype = sec[0];
        if (vtype == 1) { // Primary Volume Descriptor
            // Root directory record starts at offset 156 (34 bytes)
            root_lba  = rd_le32(sec + 156 + 2);
            root_size = rd_le32(sec + 156 + 10);
            found_pvd = true;
            break;
        }
        if (vtype == 255) break; // Volume Descriptor Set Terminator
    }

    if (!found_pvd || root_lba == 0 || root_size == 0) {
        return false;
    }

    iso_path_ = iso_file;

    struct DirJob {
        std::string prefix;
        uint32_t lba;
        uint32_t size;
    };
    std::vector<DirJob> queue;
    queue.push_back({ "", root_lba, root_size });

    uint32_t max_lsn = 100;
    std::vector<uint8_t> dir_buf;

    while (!queue.empty()) {
        DirJob job = std::move(queue.back());
        queue.pop_back();

        dir_buf.resize(job.size);
        if (ifs.read_at(static_cast<uint64_t>(job.lba) * kSectorSize, dir_buf.data(), job.size) != job.size) {
            continue;
        }

        size_t pos = 0;
        while (pos < dir_buf.size()) {
            uint8_t rec_len = dir_buf[pos];
            if (rec_len == 0) {
                // Advance to next 2048-byte sector boundary
                pos = ((pos / kSectorSize) + 1u) * kSectorSize;
                continue;
            }
            if (pos + rec_len > dir_buf.size() || rec_len < 34) break;

            uint32_t extent_lba = rd_le32(dir_buf.data() + pos + 2);
            uint32_t data_len   = rd_le32(dir_buf.data() + pos + 10);
            uint8_t  flags      = dir_buf[pos + 25];
            uint8_t  name_len   = dir_buf[pos + 32];

            if (name_len > 0 && pos + 33u + name_len <= dir_buf.size()) {
                const uint8_t* name_ptr = dir_buf.data() + pos + 33;
                // Skip '.' (0x00) and '..' (0x01)
                if (!(name_len == 1 && (name_ptr[0] == 0x00 || name_ptr[0] == 0x01))) {
                    std::string raw_name(reinterpret_cast<const char*>(name_ptr), name_len);
                    std::string full_name = job.prefix.empty() ? raw_name : (job.prefix + "/" + raw_name);
                    std::string norm = normalize_path(full_name);

                    if (flags & 0x02) {
                        // Directory
                        if (extent_lba != job.lba && data_len > 0 && data_len <= 16u * 1024u * 1024u) {
                            queue.push_back({ norm, extent_lba, data_len });
                        }
                    } else {
                        // Regular file
                        uint32_t secs = static_cast<uint32_t>((static_cast<uint64_t>(data_len) + kSectorSize - 1u) / kSectorSize);
                        if (secs == 0) secs = 1;

                        DiscFileEntry ent{};
                        ent.logical_name   = norm;
                        ent.backing_path   = iso_file;
                        ent.backing_offset = static_cast<uint64_t>(extent_lba) * kSectorSize;
                        ent.size           = data_len;
                        ent.lsn            = extent_lba;
                        ent.sectors        = secs;
                        ent.from_iso       = true;

                        entries_by_name_[norm] = ent;
                        entries_list_.push_back(ent);
                        if (extent_lba + secs + 16u > max_lsn) {
                            max_lsn = extent_lba + secs + 16u;
                        }
                    }
                }
            }
            pos += rec_len;
        }
    }

    next_virtual_lsn_ = max_lsn;
    if (!entries_by_name_.empty()) {
        std::lock_guard<std::mutex> lock(iso_mtx_);
        iso_file_.open(iso_path_);
    }
    return !entries_by_name_.empty();
}

void DiscFs::scan_host_directory(const std::string& dir_path) {
    std::error_code ec;
    for (const auto& entry : fs::recursive_directory_iterator(dir_path, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::string full_str = entry.path().string();
        if (ends_with_iso_ci(full_str)) continue; // Don't expose .iso itself as a PS2 disc file

        fs::path rel = fs::relative(entry.path(), dir_path, ec);
        std::string key = normalize_path(rel.generic_string());
        uint64_t fsz = entry.file_size(ec);
        uint32_t secs = static_cast<uint32_t>((fsz + kSectorSize - 1u) / kSectorSize);
        if (secs == 0) secs = 1;

        DiscFileEntry ent{};
        ent.logical_name   = key;
        ent.backing_path   = full_str;
        ent.backing_offset = 0;
        ent.size           = fsz;
        ent.lsn            = next_virtual_lsn_;
        ent.sectors        = secs;
        ent.from_iso       = false;
        next_virtual_lsn_ += secs + 16u;

        entries_by_name_[key] = ent;
        entries_list_.push_back(ent);
    }
}

const DiscFileEntry* DiscFs::find(const std::string& raw_name) const {
    std::string key = normalize_path(raw_name);
    auto it = entries_by_name_.find(key);
    return (it != entries_by_name_.end()) ? &it->second : nullptr;
}

const DiscFileEntry* DiscFs::find_by_lsn(uint32_t lsn) const {
    for (const auto& ent : entries_list_) {
        if (lsn >= ent.lsn && lsn < ent.lsn + ent.sectors) {
            return &ent;
        }
    }
    return nullptr;
}

bool DiscFs::read_at(const DiscFileEntry& entry, uint64_t offset, void* dst, size_t bytes,
                     size_t* out_read) const {
    if (out_read) *out_read = 0;
    if (!dst || bytes == 0 || offset >= entry.size) return true;

    size_t to_read = static_cast<size_t>(std::min<uint64_t>(bytes, entry.size - offset));
    if (entry.from_iso && !iso_path_.empty() && entry.backing_path == iso_path_) {
        std::lock_guard<std::mutex> lock(iso_mtx_);
        if (!iso_file_.is_open()) {
            iso_file_.open(iso_path_);
        }
        size_t got = iso_file_.read_at(entry.backing_offset + offset, dst, to_read);
        if (out_read) *out_read = got;
        return got > 0;
    }
    return HostFile64::read_file_at(entry.backing_path, entry.backing_offset + offset,
                                    dst, to_read, out_read);
}

bool DiscFs::read_all(const std::string& raw_name, std::vector<uint8_t>& out) const {
    const DiscFileEntry* ent = find(raw_name);
    if (!ent) return false;
    out.resize(static_cast<size_t>(ent->size));
    if (ent->size == 0) return true;
    size_t got = 0;
    if (!read_at(*ent, 0, out.data(), out.size(), &got)) {
        out.clear();
        return false;
    }
    out.resize(got);
    return true;
}

bool DiscFs::read_sectors(uint32_t lsn, uint32_t num_sectors, std::vector<uint8_t>& out) const {
    uint64_t total_bytes = static_cast<uint64_t>(num_sectors) * kSectorSize;
    out.assign(static_cast<size_t>(total_bytes), 0);
    if (total_bytes == 0) return true;

    const DiscFileEntry* ent = find_by_lsn(lsn);
    if (ent) {
        uint64_t byte_off = static_cast<uint64_t>(lsn - ent->lsn) * kSectorSize;
        size_t got = 0;
        return HostFile64::read_file_at(ent->backing_path, ent->backing_offset + byte_off,
                                        out.data(), static_cast<size_t>(total_bytes), &got);
    }

    // Fallback: if an ISO is mounted, allow raw LBA sector reads anywhere in the ISO
    if (!iso_path_.empty()) {
        size_t got = 0;
        return HostFile64::read_file_at(iso_path_, static_cast<uint64_t>(lsn) * kSectorSize,
                                        out.data(), static_cast<size_t>(total_bytes), &got);
    }

    return false;
}

} // namespace bfe
