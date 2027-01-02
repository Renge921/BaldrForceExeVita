#include "mc_hle.h"
#include "memory.h"
#include "recomp_runtime.h"
#if defined(__vita__)
#include <psp2/io/stat.h>
#include <psp2/rtc.h>
#else
#include <sys/stat.h>
#endif
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace bfe {

namespace {

struct McFile {
    std::fstream stream;
    fs::path     path;
    uint32_t     mode = 0;
};

fs::path g_save_root = "saves";
std::string g_mc_cwd = "/";
int32_t g_mc_last_cmd = 0;
int32_t g_mc_last_res = 0;
int32_t g_mc_next_fd  = 1;
bool g_mc_getinfo_logged = false;
std::string g_mc_last_getdir_raw;
int32_t g_mc_last_getdir_res = -9999;
std::unordered_map<int32_t, McFile> g_mc_files;

bool ensure_host_dirs(const fs::path& dir) {
    if (dir.empty()) return true;
#if defined(__vita__)
    std::string s = dir.string();
    for (char& c : s) {
        if (c == '\\') c = '/';
    }
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    size_t pos = 0;
    size_t colon = s.find(':');
    if (colon != std::string::npos) {
        pos = colon + 1;
        while (pos < s.size() && s[pos] == '/') ++pos;
    } else if (!s.empty() && s[0] == '/') {
        pos = 1;
    }
    while (pos < s.size()) {
        size_t next = s.find('/', pos);
        std::string sub = (next == std::string::npos) ? s : s.substr(0, next);
        if (!sub.empty()) {
            sceIoMkdir(sub.c_str(), 0777);
        }
        if (next == std::string::npos) break;
        pos = next + 1;
    }
    std::error_code ec;
    return fs::exists(dir, ec) && fs::is_directory(dir, ec);
#else
    std::error_code ec;
    fs::create_directories(dir, ec);
    return !ec;
#endif
}

// Normalize PS2 memory card path (e.g. "/BISLPM-65904/icon.sys" -> relative to g_save_root)
std::string normalize_mc_rel(const std::string& raw) {
    std::string p = raw;
    for (char& c : p) {
        if (c == '\\') c = '/';
    }
    // Strip leading "mc0:" if any
    if (p.size() >= 4 && (p.substr(0, 4) == "mc0:" || p.substr(0, 4) == "MC0:")) {
        p = p.substr(4);
    }
    if (p.empty() || p[0] != '/') {
        if (!g_mc_cwd.empty() && g_mc_cwd.back() == '/') p = g_mc_cwd + p;
        else p = g_mc_cwd + "/" + p;
    }
    while (!p.empty() && p.front() == '/') p.erase(p.begin());
    // Prevent path traversal
    std::string clean;
    size_t i = 0;
    while (i < p.size()) {
        size_t j = p.find('/', i);
        std::string seg = (j == std::string::npos) ? p.substr(i) : p.substr(i, j - i);
        if (!seg.empty() && seg != "." && seg != "..") {
            if (!clean.empty()) clean.push_back('/');
            clean += seg;
        }
        if (j == std::string::npos) break;
        i = j + 1;
    }
    return clean;
}

bool wildcard_match(const std::string& pat, const std::string& str) {
    size_t pi = 0, si = 0, star = std::string::npos, match = 0;
    while (si < str.size()) {
        if (pi < pat.size() && (pat[pi] == '?' || pat[pi] == str[si])) {
            ++pi; ++si;
        } else if (pi < pat.size() && pat[pi] == '*') {
            star = pi++;
            match = si;
        } else if (star != std::string::npos) {
            pi = star + 1;
            si = ++match;
        } else {
            return false;
        }
    }
    while (pi < pat.size() && pat[pi] == '*') ++pi;
    return pi == pat.size();
}

struct McTimestamp {
    uint8_t  sec   = 0;
    uint8_t  min   = 0;
    uint8_t  hour  = 0;
    uint8_t  day   = 1;
    uint8_t  month = 1;
    uint16_t year  = 2000;
};

McTimestamp get_current_local_timestamp() {
    McTimestamp ts{};
#if defined(__vita__)
    SceDateTime dt{};
    if (sceRtcGetCurrentClockLocalTime(&dt) >= 0) {
        ts.sec   = static_cast<uint8_t>(std::min<int>(dt.second, 59));
        ts.min   = static_cast<uint8_t>(std::min<int>(dt.minute, 59));
        ts.hour  = static_cast<uint8_t>(std::min<int>(dt.hour, 23));
        ts.day   = static_cast<uint8_t>(std::clamp<int>(dt.day, 1, 31));
        ts.month = static_cast<uint8_t>(std::clamp<int>(dt.month, 1, 12));
        ts.year  = static_cast<uint16_t>(dt.year);
    }
#else
    std::time_t now = std::time(nullptr);
    std::tm lt{};
#if defined(_WIN32)
    if (localtime_s(&lt, &now) == 0) {
#else
    if (localtime_r(&now, &lt) != nullptr) {
#endif
        ts.sec   = static_cast<uint8_t>(std::clamp(lt.tm_sec, 0, 59));
        ts.min   = static_cast<uint8_t>(std::clamp(lt.tm_min, 0, 59));
        ts.hour  = static_cast<uint8_t>(std::clamp(lt.tm_hour, 0, 23));
        ts.day   = static_cast<uint8_t>(std::clamp(lt.tm_mday, 1, 31));
        ts.month = static_cast<uint8_t>(std::clamp(lt.tm_mon + 1, 1, 12));
        ts.year  = static_cast<uint16_t>(lt.tm_year + 1900);
    }
#endif
    return ts;
}

void get_host_file_timestamps(const fs::path& host_path, McTimestamp& ctime_out, McTimestamp& mtime_out) {
    McTimestamp fallback = get_current_local_timestamp();
    ctime_out = fallback;
    mtime_out = fallback;
    if (host_path.empty()) return;

#if defined(__vita__)
    SceIoStat st{};
    std::string pstr = host_path.string();
    if (sceIoGetstat(pstr.c_str(), &st) >= 0) {
        auto from_sce = [](const SceDateTime& dt, const McTimestamp& fb) -> McTimestamp {
            if (dt.year == 0) return fb;
            McTimestamp t{};
            t.sec   = static_cast<uint8_t>(std::min<int>(dt.second, 59));
            t.min   = static_cast<uint8_t>(std::min<int>(dt.minute, 59));
            t.hour  = static_cast<uint8_t>(std::min<int>(dt.hour, 23));
            t.day   = static_cast<uint8_t>(std::clamp<int>(dt.day, 1, 31));
            t.month = static_cast<uint8_t>(std::clamp<int>(dt.month, 1, 12));
            t.year  = static_cast<uint16_t>(dt.year);
            return t;
        };
        ctime_out = from_sce(st.st_ctime, fallback);
        mtime_out = from_sce(st.st_mtime, fallback);
    }
#else
    struct stat st{};
    if (::stat(host_path.string().c_str(), &st) == 0) {
        auto from_time_t = [&](std::time_t tt) -> McTimestamp {
            std::tm lt{};
#if defined(_WIN32)
            if (localtime_s(&lt, &tt) != 0) return fallback;
#else
            if (localtime_r(&tt, &lt) == nullptr) return fallback;
#endif
            McTimestamp t{};
            t.sec   = static_cast<uint8_t>(std::clamp(lt.tm_sec, 0, 59));
            t.min   = static_cast<uint8_t>(std::clamp(lt.tm_min, 0, 59));
            t.hour  = static_cast<uint8_t>(std::clamp(lt.tm_hour, 0, 23));
            t.day   = static_cast<uint8_t>(std::clamp(lt.tm_mday, 1, 31));
            t.month = static_cast<uint8_t>(std::clamp(lt.tm_mon + 1, 1, 12));
            t.year  = static_cast<uint16_t>(lt.tm_year + 1900);
            return t;
        };
        ctime_out = from_time_t(st.st_ctime);
        mtime_out = from_time_t(st.st_mtime);
    }
#endif
}

void write_mc_dirent(EeMemory* mem, uint32_t addr, const std::string& name, bool is_dir, uint32_t size,
                     const fs::path& host_path) {
    // PS2 sceMcTblGetDir is 64 bytes
    for (uint32_t i = 0; i < 64; ++i) mem->write8(addr + i, 0);
    // +0x00: _Create (8 bytes: resv, sec, min, hour, day, month, year_lo, year_hi)
    // +0x08: _Modify (8 bytes)
    McTimestamp ctime_ts{}, mtime_ts{};
    get_host_file_timestamps(host_path, ctime_ts, mtime_ts);
    auto write_ts = [&](uint32_t off, const McTimestamp& ts) {
        mem->write8(addr + off + 1, ts.sec);
        mem->write8(addr + off + 2, ts.min);
        mem->write8(addr + off + 3, ts.hour);
        mem->write8(addr + off + 4, ts.day);
        mem->write8(addr + off + 5, ts.month);
        mem->write16(addr + off + 6, ts.year);
    };
    write_ts(0x00, ctime_ts);
    write_ts(0x08, mtime_ts);
    // +0x10: FileSizeByte (uint32_t)
    mem->write32(addr + 0x10u, size);
    // +0x14: AttrFile (uint16_t) — note: in PS2 SDK sceMcTblGetDir, AttrFile is at +0x14 (after 4B FileSizeByte)
    // Standard attributes: file=0x8427 (exists|r|w|x|file), dir=0x8427 | 0x0020
    uint16_t attr = is_dir ? 0x8427u : 0x8417u;
    mem->write16(addr + 0x14u, attr);
    // +0x20: EntryName[32]
    size_t n = std::min<size_t>(name.size(), 31u);
    for (size_t i = 0; i < n; ++i) {
        mem->write8(addr + 0x20u + static_cast<uint32_t>(i), static_cast<uint8_t>(name[i]));
    }
}

void hle_sceMcInit(CpuContext& ctx) {
    ensure_host_dirs(g_save_root);
    g_mc_last_cmd = 0;
    g_mc_last_res = 0;
    ctx.set_s32(2, 0);
}

void hle_sceMcGetInfo(CpuContext& ctx) {
    // sceMcGetInfo(port, slot, *type, *free, *format)
    // PS2 EE GCC uses EABI (up to 8 args in $a0..$a3 = r4..r7, $t0..$t3 = r8..r11)
    int32_t  port     = ctx.s32(4);
    int32_t  slot     = ctx.s32(5);
    uint32_t p_type   = ctx.u32(6);
    uint32_t p_free   = ctx.u32(7);
    uint32_t p_format = ctx.u32(8);

    if (port == 0 && slot == 0) {
        if (p_type)   ctx.mem->write32(p_type, 2);      // sceMcTypePS2 = 2
        if (p_free)   ctx.mem->write32(p_free, 7500);   // 7500 KB free
        if (p_format) ctx.mem->write32(p_format, 1);    // formatted = 1
        g_mc_last_res = 0; // sceMcResSucceed
        if (!g_mc_getinfo_logged) {
            g_mc_getinfo_logged = true;
            std::printf("[MC] GetInfo(port=0, slot=0) -> type=2 free=7500 format=1 (p_format=0x%08X)\n",
                        p_format);
        }
    } else {
        if (p_type)   ctx.mem->write32(p_type, 0);
        if (p_free)   ctx.mem->write32(p_free, 0);
        if (p_format) ctx.mem->write32(p_format, 0);
        g_mc_last_res = -10; // no card in slot 2
    }
    g_mc_last_cmd = 1; // sceMcFuncNoCardInfo
    ctx.set_s32(2, 0);
}

void hle_sceMcOpen(CpuContext& ctx) {
    // sceMcOpen(port, slot, name, mode)
    int32_t  port = ctx.s32(4);
    int32_t  slot = ctx.s32(5);
    std::string raw = ctx.mem->read_cstr(ctx.u32(6), 256);
    uint32_t mode = ctx.u32(7);
    g_mc_last_cmd = 2;

    if (port != 0 || slot != 0) {
        g_mc_last_res = -10;
        ctx.set_s32(2, 0);
        return;
    }

    std::string rel = normalize_mc_rel(raw);
    fs::path full = g_save_root / rel;

    if (mode & 0x40u) { // SCE_CREAT directory (sceMcMkdir)
        bool ok = ensure_host_dirs(full);
        std::printf("[MC] Mkdir '%s' -> %s\n", rel.c_str(), ok ? "OK" : "FAIL");
        g_mc_last_res = ok ? 0 : -4;
        ctx.set_s32(2, 0);
        return;
    }

    bool want_write = (mode & 0x02u) != 0 || (mode & 0x200u) != 0;
    std::ios::openmode om = std::ios::binary;
    if (want_write) {
        if (full.has_parent_path()) ensure_host_dirs(full.parent_path());
        if (mode & 0x200u) {
            om |= std::ios::in | std::ios::out | std::ios::trunc;
        } else {
            om |= std::ios::in | std::ios::out;
        }
    } else {
        om |= std::ios::in;
    }

    McFile mf;
    mf.path = full;
    mf.mode = mode;
    mf.stream.open(full, om);
    if (!mf.stream.is_open() && want_write) {
        mf.stream.clear();
        mf.stream.open(full, std::ios::binary | std::ios::out | std::ios::trunc);
        mf.stream.close();
        mf.stream.open(full, std::ios::binary | std::ios::in | std::ios::out);
    }

    if (!mf.stream.is_open()) {
        std::printf("[MC] Open('%s', mode=0x%X) -> NOT FOUND\n", rel.c_str(), mode);
        g_mc_last_res = -4; // sceMcResNoEntry
        ctx.set_s32(2, 0);
        return;
    }

    int32_t fd = g_mc_next_fd++;
    g_mc_files.emplace(fd, std::move(mf));
    std::printf("[MC] Open('%s', mode=0x%X) -> fd=%d\n", rel.c_str(), mode, fd);
    g_mc_last_res = fd;
    ctx.set_s32(2, 0);
}

void hle_sceMcMkdir(CpuContext& ctx) {
    int32_t port = ctx.s32(4);
    int32_t slot = ctx.s32(5);
    std::string raw = ctx.mem->read_cstr(ctx.u32(6), 256);
    g_mc_last_cmd = 11;
    if (port != 0 || slot != 0) {
        g_mc_last_res = -10;
        ctx.set_s32(2, 0);
        return;
    }
    std::string rel = normalize_mc_rel(raw);
    bool ok = ensure_host_dirs(g_save_root / rel);
    std::printf("[MC] sceMcMkdir('%s') -> %s\n", rel.c_str(), ok ? "OK" : "FAIL");
    g_mc_last_res = ok ? 0 : -4;
    ctx.set_s32(2, 0);
}

void hle_sceMcClose(CpuContext& ctx) {
    int32_t fd = ctx.s32(4);
    g_mc_last_cmd = 3;
    auto it = g_mc_files.find(fd);
    if (it != g_mc_files.end()) {
        it->second.stream.flush();
        it->second.stream.close();
        g_mc_files.erase(it);
        g_mc_last_res = 0;
    } else {
        g_mc_last_res = -4;
    }
    ctx.set_s32(2, 0);
}

void hle_sceMcRead(CpuContext& ctx) {
    int32_t  fd   = ctx.s32(4);
    uint32_t buf  = ctx.u32(5);
    int32_t  size = ctx.s32(6);
    g_mc_last_cmd = 5;
    auto it = g_mc_files.find(fd);
    if (it == g_mc_files.end() || size < 0 || buf == 0) {
        g_mc_last_res = -4;
        ctx.set_s32(2, 0);
        return;
    }
    uint8_t chunk[16384];
    it->second.stream.clear();
    int32_t total_got = 0;
    while (total_got < size) {
        int32_t step = std::min<int32_t>(static_cast<int32_t>(sizeof(chunk)), size - total_got);
        it->second.stream.read(reinterpret_cast<char*>(chunk), step);
        int32_t got = static_cast<int32_t>(it->second.stream.gcount());
        if (got <= 0) break;
        for (int32_t i = 0; i < got; ++i) {
            ctx.mem->write8(buf + static_cast<uint32_t>(total_got + i), chunk[static_cast<size_t>(i)]);
        }
        total_got += got;
        if (got < step) break;
    }
    std::printf("[MC] Read(fd=%d, size=%d) -> %d bytes\n", fd, size, total_got);
    g_mc_last_res = total_got;
    ctx.set_s32(2, 0);
}

void hle_sceMcWrite(CpuContext& ctx) {
    int32_t  fd   = ctx.s32(4);
    uint32_t buf  = ctx.u32(5);
    int32_t  size = ctx.s32(6);
    g_mc_last_cmd = 6;
    auto it = g_mc_files.find(fd);
    if (it == g_mc_files.end() || size < 0 || buf == 0) {
        g_mc_last_res = -4;
        ctx.set_s32(2, 0);
        return;
    }
    uint8_t chunk[16384];
    it->second.stream.clear();
    int32_t written = 0;
    while (written < size) {
        int32_t step = std::min<int32_t>(static_cast<int32_t>(sizeof(chunk)), size - written);
        for (int32_t i = 0; i < step; ++i) {
            chunk[static_cast<size_t>(i)] = ctx.mem->read8(buf + static_cast<uint32_t>(written + i));
        }
        it->second.stream.write(reinterpret_cast<const char*>(chunk), step);
        written += step;
    }
    it->second.stream.flush();
    std::printf("[MC] Write(fd=%d, size=%d) -> OK\n", fd, size);
    g_mc_last_res = size;
    ctx.set_s32(2, 0);
}

void hle_sceMcGetDir(CpuContext& ctx) {
    // sceMcGetDir(port, slot, name, mode, maxent, *table)
    // PS2 EE GCC uses EABI: 5th arg maxent in $t0 (r8), 6th arg *table in $t1 (r9)
    int32_t  port   = ctx.s32(4);
    int32_t  slot   = ctx.s32(5);
    std::string raw = ctx.mem->read_cstr(ctx.u32(6), 256);
    int32_t  mode   = ctx.s32(7);
    int32_t  maxent = ctx.s32(8);
    uint32_t table  = ctx.u32(9);
    (void)mode;
    g_mc_last_cmd = 13;

    if (port != 0 || slot != 0 || table == 0 || maxent <= 0) {
        g_mc_last_res = (port == 0 && slot == 0) ? 0 : -10;
        ctx.set_s32(2, 0);
        return;
    }

    ensure_host_dirs(g_save_root);
    std::string rel = normalize_mc_rel(raw);
    fs::path dir_path = g_save_root;
    std::string pat = "*";
    bool has_subdir = false;
    size_t slash = rel.rfind('/');
    if (slash != std::string::npos) {
        dir_path /= rel.substr(0, slash);
        pat = rel.substr(slash + 1);
        has_subdir = true;
    } else if (!rel.empty()) {
        pat = rel;
    }
    if (pat.empty()) pat = "*";

    std::error_code ec;
    if (!fs::exists(dir_path, ec) || !fs::is_directory(dir_path, ec)) {
        if (has_subdir) {
            if (g_mc_last_getdir_raw != raw || g_mc_last_getdir_res != -4) {
                g_mc_last_getdir_raw = raw;
                g_mc_last_getdir_res = -4;
                std::printf("[MC] GetDir('%s' -> dir='%s' pat='%s') -> NO ENTRY (-4)\n",
                            raw.c_str(), dir_path.string().c_str(), pat.c_str());
            }
            g_mc_last_res = -4; // sceMcResNoEntry
            ctx.set_s32(2, 0);
            return;
        }
    }

    int32_t count = 0;
    if (fs::exists(dir_path, ec) && fs::is_directory(dir_path, ec)) {
        // PS2 MCFS returns "." and ".." entries at the beginning of subdirectory listings
        if (has_subdir) {
            if (count < maxent && wildcard_match(pat, ".")) {
                write_mc_dirent(ctx.mem, table + static_cast<uint32_t>(count) * 64u, ".", true, 0u, dir_path);
                ++count;
            }
            if (count < maxent && wildcard_match(pat, "..")) {
                write_mc_dirent(ctx.mem, table + static_cast<uint32_t>(count) * 64u, "..", true, 0u,
                                dir_path.parent_path());
                ++count;
            }
        }
        for (const auto& ent : fs::directory_iterator(dir_path, ec)) {
            if (count >= maxent) break;
            std::string fname = ent.path().filename().string();
            if (!wildcard_match(pat, fname)) continue;
            bool is_dir = ent.is_directory(ec);
            uint32_t fsz = is_dir ? 0u : static_cast<uint32_t>(ent.file_size(ec));
            write_mc_dirent(ctx.mem, table + static_cast<uint32_t>(count) * 64u, fname, is_dir, fsz, ent.path());
            ++count;
        }
    }
    if (g_mc_last_getdir_raw != raw || g_mc_last_getdir_res != count) {
        g_mc_last_getdir_raw = raw;
        g_mc_last_getdir_res = count;
        std::printf("[MC] GetDir('%s' -> dir='%s' pat='%s') -> %d entries\n",
                    raw.c_str(), dir_path.string().c_str(), pat.c_str(), count);
    }
    g_mc_last_res = count;
    ctx.set_s32(2, 0);
}

void hle_sceMcDelete(CpuContext& ctx) {
    int32_t port = ctx.s32(4);
    int32_t slot = ctx.s32(5);
    std::string raw = ctx.mem->read_cstr(ctx.u32(6), 256);
    g_mc_last_cmd = 15;
    if (port != 0 || slot != 0) {
        g_mc_last_res = -10;
        ctx.set_s32(2, 0);
        return;
    }
    std::string rel = normalize_mc_rel(raw);
    std::error_code ec;
    fs::remove_all(g_save_root / rel, ec);
    std::printf("[MC] Delete('%s') -> OK\n", rel.c_str());
    g_mc_last_res = 0;
    ctx.set_s32(2, 0);
}

void hle_sceMcFormat(CpuContext& ctx) {
    int32_t port = ctx.s32(4);
    int32_t slot = ctx.s32(5);
    ensure_host_dirs(g_save_root);
    g_mc_last_cmd = 16;
    g_mc_last_res = (port == 0 && slot == 0) ? 0 : -10;
    std::printf("[MC] Format(port=%d, slot=%d) -> %d\n", port, slot, g_mc_last_res);
    ctx.set_s32(2, 0);
}

void hle_sceMcSync(CpuContext& ctx) {
    // sceMcSync(mode, *cmd, *result)
    uint32_t cmd_ptr = ctx.u32(5);
    uint32_t res_ptr = ctx.u32(6);
    if (cmd_ptr != 0) ctx.mem->write32(cmd_ptr, static_cast<uint32_t>(g_mc_last_cmd));
    if (res_ptr != 0) ctx.mem->write32(res_ptr, static_cast<uint32_t>(g_mc_last_res));
    ctx.set_s32(2, 1); // sceMcExecFinish
}

void hle_sceMcNopOk(CpuContext& ctx) {
    g_mc_last_res = 0;
    ctx.set_s32(2, 0);
}

} // namespace

void hle_mc_init(const std::string& save_root) {
    g_save_root = save_root.empty() ? fs::path("saves") : fs::path(save_root);
    g_mc_cwd = "/";
    g_mc_last_cmd = 0;
    g_mc_last_res = 0;
    g_mc_getinfo_logged = false;
    g_mc_last_getdir_raw.clear();
    g_mc_last_getdir_res = -9999;
    g_mc_files.clear();
    ensure_host_dirs(g_save_root);
}

void hle_mc_register_hooks() {
    register_hle_hook(0x001fdea8u, hle_sceMcInit,   "sceMcInit");
    register_hle_hook(0x001fe290u, hle_sceMcOpen,   "sceMcOpen");
    register_hle_hook(0x001fe3b8u, hle_sceMcMkdir,  "sceMcMkdir");
    register_hle_hook(0x001fe3f0u, hle_sceMcClose,  "sceMcClose");
    register_hle_hook(0x001fe628u, hle_sceMcRead,   "sceMcRead");
    register_hle_hook(0x001fe740u, hle_sceMcWrite,  "sceMcWrite");
    register_hle_hook(0x001fe8b8u, hle_sceMcSync,   "sceMcSync");
    register_hle_hook(0x001fe9d8u, hle_sceMcGetInfo,"sceMcGetInfo");
    register_hle_hook(0x001feb58u, hle_sceMcNopOk,  "sceMcUdCheckNewCard");
    register_hle_hook(0x001febc8u, hle_sceMcGetDir, "sceMcGetDir");
    register_hle_hook(0x001feee8u, hle_sceMcFormat, "sceMcFormat");
    register_hle_hook(0x001fefb8u, hle_sceMcDelete, "sceMcDelete");
    register_hle_hook(0x001ff4c8u, hle_sceMcNopOk,  "sceMcUnformat");
}

} // namespace bfe
