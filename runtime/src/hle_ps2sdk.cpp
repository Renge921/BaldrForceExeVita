#include "hle.h"
#include "app_config.h"
#include "weapon_chart.h"
#include "force_crash_list.h"
#include "adv_rewind.h"
#include "adv_read_text.h"
#include "disc_fs.h"
#include "gs_state.h"
#include "vif1_vu1.h"
#include "input.h"
#include "touch_controller.h"
#include "mc_hle.h"
#include "audio_mixer.h"
#include "pss_player.h"
#include "recomp_runtime.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#if defined(__vita__)
#include <psp2/rtc.h>
#endif

namespace fs = std::filesystem;

namespace bfe {

HleConfig g_hle_cfg;
HleStats  g_hle_stats;

extern void hle_reset_kernel_state();
extern void hle_fire_vblank_intc(CpuContext& ctx);

namespace {

DiscFs  g_owned_disc_fs;
DiscFs* g_disc_fs = &g_owned_disc_fs;

struct OpenFile {
    HostFile64  file;
    uint64_t    base_offset = 0;
    uint64_t    size = 0;
    uint64_t    pos = 0;
    std::string logical_name;
};

int32_t g_next_fd = 3;
std::unordered_map<int32_t, OpenFile> g_open_files;

// CDVD Stream state (sceCdStStart / sceCdStRead)
uint32_t g_cdst_cur_lsn = 0;

std::string normalize_disc_path(const std::string& raw) {
    return DiscFs::normalize_path(raw);
}

void record_opened_file(const std::string& name) {
    if (std::find(g_hle_stats.files_opened.begin(), g_hle_stats.files_opened.end(), name) ==
        g_hle_stats.files_opened.end()) {
        g_hle_stats.files_opened.push_back(name);
    }
}

bool read_virtual_cd_sectors(EeMemory* mem, uint32_t lsn, uint32_t num_sectors, uint32_t dst_addr) {
    if (!g_disc_fs) return false;
    const DiscFileEntry* ent = g_disc_fs->find_by_lsn(lsn);
    std::vector<uint8_t> buf;
    if (!g_disc_fs->read_sectors(lsn, num_sectors, buf)) {
        return false;
    }
    for (size_t i = 0; i < buf.size(); ++i) {
        mem->write8(dst_addr + static_cast<uint32_t>(i), buf[i]);
    }
    if (ent) record_opened_file(ent->logical_name);
    return true;
}

// --- Guest printf HLE ---
void hle_printf(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    std::string fmt = ctx.mem->read_cstr(ctx.u32(4), 1024);
    uint32_t args[8] = {
        ctx.u32(5), ctx.u32(6), ctx.u32(7),
        ctx.mem->read32(ctx.u32(29) + 16),
        ctx.mem->read32(ctx.u32(29) + 20),
        ctx.mem->read32(ctx.u32(29) + 24),
        ctx.mem->read32(ctx.u32(29) + 28),
        ctx.mem->read32(ctx.u32(29) + 32),
    };
    int arg_i = 0;
    std::string out;
    for (size_t i = 0; i < fmt.size(); ++i) {
        if (fmt[i] != '%' || i + 1 >= fmt.size()) {
            out.push_back(fmt[i]);
            continue;
        }
        if (fmt[i + 1] == '%') {
            out.push_back('%');
            ++i;
            continue;
        }
        size_t j = i + 1;
        while (j < fmt.size() && (std::isdigit(static_cast<unsigned char>(fmt[j])) ||
                                  fmt[j] == '-' || fmt[j] == '+' || fmt[j] == '.' ||
                                  fmt[j] == ' ' || fmt[j] == '#' || fmt[j] == 'l')) {
            ++j;
        }
        if (j >= fmt.size()) break;
        char spec = fmt[j];
        uint32_t v = (arg_i < 8) ? args[arg_i++] : 0u;
        char buf[128];
        if (spec == 's') {
            out += ctx.mem->read_cstr(v, 256);
        } else if (spec == 'd' || spec == 'i') {
            std::snprintf(buf, sizeof(buf), "%d", static_cast<int32_t>(v));
            out += buf;
        } else if (spec == 'u') {
            std::snprintf(buf, sizeof(buf), "%u", v);
            out += buf;
        } else if (spec == 'x') {
            std::snprintf(buf, sizeof(buf), "%x", v);
            out += buf;
        } else if (spec == 'X' || spec == 'p') {
            std::snprintf(buf, sizeof(buf), "%08X", v);
            out += buf;
        } else if (spec == 'c') {
            out.push_back(static_cast<char>(v & 0xFF));
        } else {
            out.push_back(spec);
        }
        i = j;
    }
    if (!out.empty()) {
        std::printf("[GUEST] %s", out.c_str());
        if (out.back() != '\n') std::printf("\n");
    }
    ctx.set_s32(2, static_cast<int32_t>(out.size()));
}

void hle_ret0(CpuContext& ctx) { ++g_hle_stats.hle_call_count; ctx.set_s32(2, 0); }
void hle_ret1(CpuContext& ctx) { ++g_hle_stats.hle_call_count; ctx.set_s32(2, 1); }

// --- _init (0x00254458): run C++ global constructors from .ctors ---
void hle_crt_init(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    static const uint32_t kCtors[] = { 0x001f3000u, 0x001874a8u, 0x0014bfc8u };
    for (uint32_t addr : kCtors) {
        std::printf("[HLE] _init calling ctor 0x%08X\n", addr);
        dispatch_indirect_call(ctx, addr);
    }
    ctx.set_s32(2, 0);
}

// --- PS2 File I/O HLE (sceOpen / sceClose / sceLseek / sceRead) ---
void hle_sceOpen(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    std::string raw_name = ctx.mem->read_cstr(ctx.u32(4), 256);
    std::string key = normalize_disc_path(raw_name);
    const DiscFileEntry* ent = g_disc_fs ? g_disc_fs->find(key) : nullptr;
    if (!ent) {
        std::printf("[HLE] sceOpen('%s' -> '%s') -> -1 (NOT FOUND)\n", raw_name.c_str(), key.c_str());
        ctx.set_s32(2, -1);
        return;
    }
    OpenFile of;
    if (!of.file.open(ent->backing_path)) {
        ctx.set_s32(2, -1);
        return;
    }
    of.base_offset = ent->backing_offset;
    of.size = ent->size;
    of.pos = 0;
    of.logical_name = key;
    int32_t fd = g_next_fd++;
    g_open_files.emplace(fd, std::move(of));
    record_opened_file(key);
    std::printf("[HLE] sceOpen('%s') -> fd=%d size=%llu\n",
                key.c_str(), fd, static_cast<unsigned long long>(g_open_files[fd].size));
    ctx.set_s32(2, fd);
}

void hle_sceClose(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    int32_t fd = ctx.s32(4);
    g_open_files.erase(fd);
    ctx.set_s32(2, 0);
}

void hle_sceLseek(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    int32_t fd = ctx.s32(4);
    int32_t offset = ctx.s32(5);
    int32_t whence = ctx.s32(6);
    auto it = g_open_files.find(fd);
    if (it == g_open_files.end()) {
        ctx.set_s32(2, -1);
        return;
    }
    auto& of = it->second;
    int64_t new_pos = 0;
    if (whence == 0)      new_pos = offset;
    else if (whence == 1) new_pos = static_cast<int64_t>(of.pos) + offset;
    else if (whence == 2) new_pos = static_cast<int64_t>(of.size) + offset;
    if (new_pos < 0) new_pos = 0;
    if (new_pos > static_cast<int64_t>(of.size)) new_pos = static_cast<int64_t>(of.size);
    of.pos = static_cast<uint64_t>(new_pos);
    ctx.set_s32(2, static_cast<int32_t>(of.pos));
}

void hle_sceRead(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    int32_t  fd   = ctx.s32(4);
    uint32_t buf  = ctx.u32(5);
    uint32_t size = ctx.u32(6);
    auto it = g_open_files.find(fd);
    if (it == g_open_files.end() || buf == 0) {
        ctx.set_s32(2, -1);
        return;
    }
    auto& of = it->second;
    uint64_t avail = (of.pos < of.size) ? (of.size - of.pos) : 0;
    uint64_t to_read = std::min<uint64_t>(size, avail);
    if (to_read > EeMemory::MAIN_RAM_SIZE) {
        to_read = EeMemory::MAIN_RAM_SIZE;
    }
    uint64_t total_got = 0;
    if (to_read > 0) {
        uint8_t chunk[16384];
        while (total_got < to_read) {
            size_t step = static_cast<size_t>(std::min<uint64_t>(sizeof(chunk), to_read - total_got));
            uint64_t got = of.file.read_at(of.base_offset + of.pos + total_got, chunk, step);
            if (got == 0) break;
            for (uint64_t i = 0; i < got; ++i) {
                ctx.mem->write8(buf + static_cast<uint32_t>(total_got + i), chunk[static_cast<size_t>(i)]);
            }
            total_got += got;
            if (got < step) break;
        }
        of.pos += total_got;
    }
    ctx.set_s32(2, static_cast<int32_t>(total_got));
}

// --- libcdvd HLE ---
void hle_sceCdInit(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    std::printf("[HLE] sceCdInit(mode=%d) -> 1\n", ctx.s32(4));
    ctx.set_s32(2, 1);
}

void hle_sceCdDiskReady(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    ctx.set_s32(2, 2); // SCECdComplete = 2
}

void hle_sceCdMmode(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    ctx.set_s32(2, 1);
}

void hle_sceCdReadClock(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    uint32_t p = ctx.u32(4);
    if (p != 0) {
        int year = 2005, month = 4, day = 7, hour = 12, minute = 0, second = 0;
#if defined(__vita__)
        SceDateTime dt{};
        if (sceRtcGetCurrentClockLocalTime(&dt) >= 0) {
            year   = static_cast<int>(dt.year);
            month  = static_cast<int>(dt.month);
            day    = static_cast<int>(dt.day);
            hour   = static_cast<int>(dt.hour);
            minute = static_cast<int>(dt.minute);
            second = static_cast<int>(dt.second);
        }
#else
        std::time_t now = std::time(nullptr);
        std::tm lt{};
#if defined(_WIN32)
        if (localtime_s(&lt, &now) == 0) {
#else
        if (localtime_r(&now, &lt) != nullptr) {
#endif
            year   = lt.tm_year + 1900;
            month  = lt.tm_mon + 1;
            day    = lt.tm_mday;
            hour   = lt.tm_hour;
            minute = lt.tm_min;
            second = lt.tm_sec;
        }
#endif
        auto to_bcd = [](int v, int lo, int hi) -> uint8_t {
            if (v < lo) v = lo;
            if (v > hi) v = hi;
            return static_cast<uint8_t>(((v / 10) << 4) | (v % 10));
        };
        int year2 = year % 100;
        if (year2 < 0) year2 += 100;

        ctx.mem->write8(p + 0, 0x00); // stat (0 = OK)
        ctx.mem->write8(p + 1, to_bcd(second, 0, 59));
        ctx.mem->write8(p + 2, to_bcd(minute, 0, 59));
        ctx.mem->write8(p + 3, to_bcd(hour,   0, 23));
        ctx.mem->write8(p + 4, 0x00); // pad
        ctx.mem->write8(p + 5, to_bcd(day,    1, 31));
        ctx.mem->write8(p + 6, to_bcd(month,  1, 12));
        ctx.mem->write8(p + 7, to_bcd(year2,  0, 99));
    }
    ctx.set_s32(2, 1);
}

void hle_sceCdSearchFile(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    uint32_t fp_addr = ctx.u32(4);
    std::string raw_name = ctx.mem->read_cstr(ctx.u32(5), 256);
    std::string key = normalize_disc_path(raw_name);
    const DiscFileEntry* ent = g_disc_fs ? g_disc_fs->find(key) : nullptr;
    if (!ent) {
        std::printf("[HLE] sceCdSearchFile('%s' -> '%s') -> NOT FOUND\n", raw_name.c_str(), key.c_str());
        ctx.set_s32(2, 0);
        return;
    }
    if (fp_addr != 0) {
        ctx.mem->write32(fp_addr + 0, ent->lsn);
        ctx.mem->write32(fp_addr + 4, static_cast<uint32_t>(ent->size));
        for (uint32_t i = 0; i < 16; ++i) {
            uint8_t ch = (i < key.size()) ? static_cast<uint8_t>(key[i]) : 0u;
            ctx.mem->write8(fp_addr + 8 + i, ch);
        }
    }
    record_opened_file(key);
    std::printf("[HLE] sceCdSearchFile('%s') -> lsn=%u size=%llu\n",
                key.c_str(), ent->lsn, static_cast<unsigned long long>(ent->size));
    ctx.set_s32(2, 1);
}

void hle_sceCdStStart(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    g_cdst_cur_lsn = ctx.u32(4);
    ctx.set_s32(2, 1);
}

void hle_sceCdStRead(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    uint32_t sectors = ctx.u32(4);
    uint32_t buf     = ctx.u32(5);
    uint32_t err_ptr = ctx.u32(7);
    bool ok = read_virtual_cd_sectors(ctx.mem, g_cdst_cur_lsn, sectors, buf);
    if (ok) {
        g_cdst_cur_lsn += sectors;
        if (err_ptr != 0) ctx.mem->write32(err_ptr, 0);
        ctx.set_u32(2, sectors);
    } else {
        if (err_ptr != 0) ctx.mem->write32(err_ptr, 1);
        ctx.set_u32(2, 0);
    }
}

// --- CRI ADXF HLE (ADXF_Open / ReadNw / Seek / GetStat / GetFsizeSct / Close) ---
struct AdxfHandle {
    const DiscFileEntry* entry = nullptr;
    HostFile64  file;
    uint64_t    base_offset = 0;
    uint64_t    size = 0;
    uint32_t    pos_sct = 0;
    uint32_t    last_read_sct = 0;
    int32_t     stat = 1; // 1=STOP, 3=READEND
    std::string logical_name;
};

uint32_t g_next_adxf_handle = 0x7F100000u;
std::unordered_map<uint32_t, AdxfHandle> g_adxf_handles;

void hle_adxf_open(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    std::string raw_name = ctx.mem->read_cstr(ctx.u32(4), 256);
    std::string key = normalize_disc_path(raw_name);
    const DiscFileEntry* ent = g_disc_fs ? g_disc_fs->find(key) : nullptr;
    if (!ent) {
        std::printf("[HLE] ADXF_Open('%s' -> '%s') -> NULL (NOT FOUND)\n", raw_name.c_str(), key.c_str());
        ctx.set_u32(2, 0);
        return;
    }
    AdxfHandle h;
    h.entry = ent;
    if (!ent->from_iso) {
        if (!h.file.open(ent->backing_path)) {
            std::printf("[HLE] ADXF_Open('%s') -> NULL (OPEN FAILED: %s)\n", key.c_str(), ent->backing_path.c_str());
            ctx.set_u32(2, 0);
            return;
        }
    }
    h.base_offset = ent->backing_offset;
    h.size = ent->size;
    h.pos_sct = 0;
    h.last_read_sct = 0;
    h.stat = 1;
    h.logical_name = key;
    uint32_t handle = g_next_adxf_handle;
    g_next_adxf_handle += 0x10u;
    g_adxf_handles.emplace(handle, std::move(h));
    record_opened_file(key);
    std::printf("[HLE] ADXF_Open('%s') -> handle=0x%08X size=%llu (%llu sct)\n",
                key.c_str(), handle,
                static_cast<unsigned long long>(g_adxf_handles[handle].size),
                static_cast<unsigned long long>((g_adxf_handles[handle].size + 2047ull) / 2048ull));
    ctx.set_u32(2, handle);
}

void hle_adxf_close(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    g_adxf_handles.erase(ctx.u32(4));
    ctx.set_s32(2, 0);
}

void hle_adxf_seek(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    uint32_t handle = ctx.u32(4);
    int32_t  pos    = ctx.s32(5);
    int32_t  type   = ctx.s32(6); // 0=SET, 1=CUR, 2=END
    auto it = g_adxf_handles.find(handle);
    if (it == g_adxf_handles.end()) { ctx.set_s32(2, -1); return; }
    auto& h = it->second;
    int64_t total_sct = static_cast<int64_t>((h.size + 2047ull) / 2048ull);
    int64_t np = 0;
    if (type == 0)      np = pos;
    else if (type == 1) np = static_cast<int64_t>(h.pos_sct) + pos;
    else if (type == 2) np = total_sct + pos;
    if (np < 0) np = 0;
    if (np > total_sct) np = total_sct;
    h.pos_sct = static_cast<uint32_t>(np);
    static int seek_logs = 0;
    if (seek_logs < 15 && h.logical_name == "ALLPAC.MRG") {
        std::printf("[HLE] ADXF_Seek('%s', pos=%d, type=%d) -> %u\n", h.logical_name.c_str(), pos, type, h.pos_sct);
        ++seek_logs;
    }
    ctx.set_s32(2, static_cast<int32_t>(h.pos_sct));
}

void hle_adxf_tell(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    auto it = g_adxf_handles.find(ctx.u32(4));
    ctx.set_s32(2, (it != g_adxf_handles.end()) ? static_cast<int32_t>(it->second.pos_sct) : 0);
}

void hle_adxf_get_fsize_sct(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    auto it = g_adxf_handles.find(ctx.u32(4));
    if (it == g_adxf_handles.end()) { ctx.set_s32(2, 0); return; }
    uint32_t sct = static_cast<uint32_t>((it->second.size + 2047ull) / 2048ull);
    ctx.set_u32(2, sct);
}

void hle_adxf_read_nw(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    uint32_t handle = ctx.u32(4);
    int32_t  nsct   = ctx.s32(5);
    uint32_t buf    = ctx.u32(6);
    auto it = g_adxf_handles.find(handle);
    if (it == g_adxf_handles.end() || nsct <= 0 || buf == 0) {
        ctx.set_s32(2, 0);
        return;
    }
    auto& h = it->second;
    uint64_t byte_off = static_cast<uint64_t>(h.pos_sct) * 2048ull;
    uint64_t req_bytes = static_cast<uint64_t>(nsct) * 2048ull;
    if (req_bytes > EeMemory::MAIN_RAM_SIZE) {
        req_bytes = EeMemory::MAIN_RAM_SIZE;
    }
    uint64_t avail = (byte_off < h.size) ? (h.size - byte_off) : 0;
    uint64_t to_read = std::min<uint64_t>(req_bytes, avail);
    uint8_t chunk[16384];
    uint64_t copied = 0;
    while (copied < to_read) {
        size_t step = static_cast<size_t>(std::min<uint64_t>(sizeof(chunk), to_read - copied));
        size_t got = 0;
        if (h.entry && h.entry->from_iso && g_disc_fs) {
            g_disc_fs->read_at(*h.entry, byte_off + copied, chunk, step, &got);
        } else {
            got = static_cast<size_t>(h.file.read_at(h.base_offset + byte_off + copied, chunk, step));
        }
        if (got < step) {
            std::memset(chunk + got, 0, step - got);
        }
        for (size_t i = 0; i < step; ++i) {
            ctx.mem->write8(buf + static_cast<uint32_t>(copied + i), chunk[i]);
        }
        copied += step;
    }
    while (copied < req_bytes) {
        ctx.mem->write8(buf + static_cast<uint32_t>(copied), 0u);
        ++copied;
    }
    uint32_t read_sct = static_cast<uint32_t>((to_read + 2047ull) / 2048ull);
    h.pos_sct += read_sct;
    h.last_read_sct = read_sct;
    h.stat = 3; // ADXF_STAT_READEND
    ctx.set_u32(2, read_sct);
}

void hle_adxf_get_num_read_sct(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    auto it = g_adxf_handles.find(ctx.u32(4));
    ctx.set_u32(2, (it != g_adxf_handles.end()) ? it->second.last_read_sct : 0u);
}

void hle_adxf_get_stat(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    auto it = g_adxf_handles.find(ctx.u32(4));
    ctx.set_s32(2, (it != g_adxf_handles.end()) ? it->second.stat : 3);
}

void hle_adxf_load_partition_nw(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    int32_t ptid = ctx.s32(4);
    std::string raw_name = ctx.mem->read_cstr(ctx.u32(5), 256);
    std::string key = normalize_disc_path(raw_name);
    if (!key.empty()) record_opened_file(key);
    const DiscFileEntry* ent = g_disc_fs ? g_disc_fs->find(key) : nullptr;
    if (ent && g_hle_cfg.audio) {
        g_hle_cfg.audio->load_afs_partition(ptid, ent->backing_path, ent->backing_offset);
    }
    std::printf("[HLE] ADXF_LoadPartitionNw(ptid=%d, '%s') -> OK\n", ptid, key.c_str());
    ctx.set_s32(2, 0);
}

void hle_adxf_get_pt_stat(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    ctx.set_s32(2, 3); // ADXF_STAT_READEND
}

uint32_t g_next_adxt_handle = 0x7F200000u;
void hle_adxt_create(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    uint32_t h = g_next_adxt_handle;
    g_next_adxt_handle += 0x10u;
    ctx.set_u32(2, h);
}

void hle_adxt_start_afs(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    uint32_t handle = ctx.u32(4);
    int32_t  ptid   = ctx.s32(5);
    int32_t  fid    = ctx.s32(6);
    if (g_hle_cfg.audio) {
        g_hle_cfg.audio->adxt_start_afs(handle, ptid, fid);
    }
    ctx.set_s32(2, 0);
}

void hle_adxt_start_fname(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    uint32_t handle = ctx.u32(4);
    uint32_t arg1   = ctx.u32(5);
    if (g_hle_cfg.audio) {
        if (arg1 < 0x10000u) {
            g_hle_cfg.audio->adxt_start_afs(handle, 0, static_cast<int>(arg1));
        } else {
            std::string raw = ctx.mem->read_cstr(arg1, 256);
            std::string key = normalize_disc_path(raw);
            const DiscFileEntry* ent = g_disc_fs ? g_disc_fs->find(key) : nullptr;
            if (ent) {
                g_hle_cfg.audio->adxt_start_file(handle, ent->backing_path, ent->backing_offset, ent->size);
            }
        }
    }
    ctx.set_s32(2, 0);
}

void hle_adxt_start_mem(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    if (g_hle_cfg.ui && g_hle_cfg.ui->is_adv_jump_active()) {
        ctx.set_s32(2, 0);
        return;
    }
    uint32_t handle = ctx.u32(4);
    uint32_t addr   = ctx.u32(5);
    if (g_hle_cfg.audio && addr != 0) {
        const uint8_t* ptr = ctx.mem->translate(addr);
        if (ptr) {
            uint32_t phys = addr & 0x01FFFFFFu;
            size_t avail = (phys < EeMemory::MAIN_RAM_SIZE) ? (EeMemory::MAIN_RAM_SIZE - phys) : 0;
            g_hle_cfg.audio->adxt_start_mem(handle, ptr, avail);
        }
    }
    ctx.set_s32(2, 0);
}

void hle_adxt_stop(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    if (g_hle_cfg.audio) g_hle_cfg.audio->adxt_stop(ctx.u32(4));
    ctx.set_s32(2, 0);
}

void hle_adxt_destroy(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    if (g_hle_cfg.audio) g_hle_cfg.audio->adxt_destroy(ctx.u32(4));
    ctx.set_s32(2, 0);
}

void hle_adxt_get_stat(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    int st = g_hle_cfg.audio ? g_hle_cfg.audio->adxt_get_stat(ctx.u32(4)) : 0;
    ctx.set_s32(2, st);
}

void hle_adxt_set_out_vol(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    if (g_hle_cfg.audio) g_hle_cfg.audio->adxt_set_vol(ctx.u32(4), ctx.s32(5));
    ctx.set_s32(2, 0);
}

void hle_adxt_set_out_pan(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    if (g_hle_cfg.audio) g_hle_cfg.audio->adxt_set_pan(ctx.u32(4), ctx.s32(6));
    ctx.set_s32(2, 0);
}

void hle_adxt_pause(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    if (g_hle_cfg.audio) g_hle_cfg.audio->adxt_pause(ctx.u32(4), ctx.s32(5) != 0);
    ctx.set_s32(2, 0);
}

// --- System 2: CStream / SE.MSH + SE.MSB (PS2 VAG ADPCM) ---
// func_00119860(this, se_id, voice_ch, vol_l, vol_r, pitch, ...)
// Sends STREAM.IRX command 0 (PlaySE): vol_l/vol_r are PS2 SPU2 0..0x3FFF (16383),
// pitch is PS2 SPU2 pitch (4096 = 48kHz, 1881 = 22050Hz, 940 = 11025Hz).
void hle_cstream_play_se(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    if (g_hle_cfg.ui && g_hle_cfg.ui->is_adv_jump_active()) {
        ctx.set_s32(2, 0);
        return;
    }
    int32_t se_id = ctx.s32(5);
    int32_t voice = ctx.s32(6);
    int32_t vol_l = ctx.s32(7);
    int32_t vol_r = ctx.s32(8);
    int32_t pitch = ctx.s32(9);
    if (voice < 0 || voice >= 48) {
        ctx.set_s32(2, -1);
        return;
    }
    float fl = (vol_l > 0) ? std::min(1.0f, static_cast<float>(vol_l) / 16383.0f) : 0.0f;
    float fr = (vol_r > 0) ? std::min(1.0f, static_cast<float>(vol_r) / 16383.0f) : 0.0f;
    float vol = std::max(fl, fr);
    if (vol_l == 0 && vol_r == 0) vol = 0.8f;
    float pan = (vol > 0.01f) ? std::clamp((fr - fl) / vol, -1.0f, 1.0f) : 0.0f;
    int rate = (pitch > 0) ? static_cast<int>((static_cast<int64_t>(pitch) * 48000) / 4096) : 0;
    if (g_hle_cfg.audio) {
        g_hle_cfg.audio->play_se(se_id, vol, pan, voice, rate);
    }
    ctx.set_s32(2, 0);
}

// func_00119b18(this, voice_ch): Sends STREAM.IRX command 4 (StopSE)
void hle_cstream_stop_se(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    int32_t voice = ctx.s32(5);
    if (voice < 0 || voice >= 48) {
        ctx.set_s32(2, -1);
        return;
    }
    if (g_hle_cfg.audio) {
        g_hle_cfg.audio->stop_se_voice(voice);
    }
    ctx.set_s32(2, 0);
}

// --- SIF RPC HLE (sceSifBindRpc / sceSifCallRpc) ---
void hle_sceSifBindRpc(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    uint32_t cd  = ctx.u32(4);
    uint32_t sid = ctx.u32(5);
    std::printf("[HLE] sceSifBindRpc(cd=0x%08X, sid=0x%08X) -> bound\n", cd, sid);
    if (cd != 0) {
        // SifRpcClientData.server is at offset 0x24 (36 bytes)
        ctx.mem->write32(cd + 0x24u, 0x10000000u | (sid & 0x0FFFFFFFu));
    }
    ctx.set_s32(2, 0);
}

// --- H3D IOP/IRX Init stub ---
void hle_iop_init(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    std::printf("[HLE] H3D IOP/IRX init (0x001e6010) -> OK\n");
    ctx.set_s32(2, 1);
}

// Pending extra VSync intervals requested by func_001071c8 (game_wait_vblank).
// In the original PS2 binary, the main loop runs:
//   func_00122280() -> func_001071c8() (waits target VBlanks) -> func_00102490() (sceGsSyncV: +1 VBlank) -> func_00107228() (clears counter).
// With default target=1 ("通常"), each game step takes 1 + 1 = 2 VBlanks (30Hz logic).
// We pace the renderer across (1 + extra_vsyncs) 60Hz VSyncs with motion interpolation so gameplay runs at
// exact original speed (1.0x) while displaying smoothly at 60fps.
int g_pending_extra_vsyncs = 0;

// --- Game VBlank wait (0x001071c8): replaces 10,000,000-iteration timeout busy-loop ---
// In the original PS2 binary, func_001071c8 spins up to 0x00989680 (10M) times waiting for
// VBlank INTC handler (func_00106f00) to increment uint16_t @ 0x00257eb4 to >= int32_t @ 0x00257ebc,
// then clears 0x00257eb4 = 0. Without firing INTC_VBLANK handlers, every frame stalls ~900ms on Vita.
void hle_game_wait_vblank(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    if (ctx.mem) {
        constexpr uint32_t kVSyncCounterAddr = 0x00250000u + 32436u; // 0x00257EB4
        constexpr uint32_t kVSyncTargetAddr  = 0x00250000u + 32444u; // 0x00257EBC
        int32_t target = static_cast<int32_t>(ctx.mem->read32(kVSyncTargetAddr));
        if (target < 0) target = 0;
        if (target > 8) target = 8;
        int16_t cur = static_cast<int16_t>(ctx.mem->read16(kVSyncCounterAddr));
        int missing = 0;
        while (cur < target && missing < 8) {
            hle_fire_vblank_intc(ctx);
            int16_t next = static_cast<int16_t>(ctx.mem->read16(kVSyncCounterAddr));
            if (next == cur) {
                next = static_cast<int16_t>(cur + 1);
                ctx.mem->write16(kVSyncCounterAddr, static_cast<uint16_t>(next));
            }
            cur = next;
            ++missing;
        }
        ctx.mem->write16(kVSyncCounterAddr, 0);
        if (missing > 0) {
            g_pending_extra_vsyncs = std::min(4, g_pending_extra_vsyncs + missing);
        }
    }
    ctx.set_s32(2, 0);
}

// --- Game scene detection & Battle 16:9 dynamic viewport helper ---
// Helper: invoke ADV game menu item (func_0015d8a0) directly with the exact button object
// matching `target_id` (e.g. id=3 Backlog, id=8 Hide/Show Message Window).
bool trigger_adv_menu_item(CpuContext& ctx, int16_t target_id) {
    if (!ctx.mem) return false;
    uint32_t menu_obj = ctx.mem->read32(0x002e2908u);
    if (menu_obj < 0x00100000u || menu_obj >= EeMemory::MAIN_RAM_SIZE - 256u) return false;
    int32_t n_items = static_cast<int32_t>(ctx.mem->read32(menu_obj + 140u));
    if (n_items <= 0 || n_items > 16) return false;

    uint32_t found_btn = 0;
    for (int32_t i = 0; i < n_items; ++i) {
        uint32_t btn = ctx.mem->read32(menu_obj + 40u + static_cast<uint32_t>(i) * 4u);
        if (btn < 0x00100000u || btn >= EeMemory::MAIN_RAM_SIZE - 128u) continue;
        int16_t id = static_cast<int16_t>(ctx.mem->read16(btn + 28u));
        if (id == target_id) {
            if (ctx.mem->read8(btn + 89u) != 0u) {
                found_btn = btn;
            }
            break;
        }
    }
    if (!found_btn) return false;

    uint32_t saved_cur = ctx.mem->read32(menu_obj + 104u);
    int16_t  cur_st    = static_cast<int16_t>(ctx.mem->read16(menu_obj + 34u));
    if (cur_st == 0) {
        ctx.mem->write16(menu_obj + 34u, 1u);
        ctx.mem->write8(menu_obj + 108u, 0u); // Mark as direct launch (not from open menu)
    }
    ctx.mem->write32(menu_obj + 104u, found_btn);

    CpuContext sub = ctx;
    sub.set_u32(4, menu_obj);
    sub.set_u32(31, 0u);
    dispatch_indirect_call(sub, 0x0015d8a0u);
    ctx.mem->write32(menu_obj + 104u, saved_cur);
    return true;
}

bool g_in_adv_story = false;
bool g_event_battle_seen_this_frame = false;
bool g_event_battle_active = false;
int  g_event_battle_miss_frames = 0;
bool g_frame_disp_synced = false;
bool g_in_mc_fast_wait = false;
int  g_mc_fast_wait_skips = 0;

AdvRewindManager   g_adv_rewind;
AdvReadTextManager g_adv_read_text;
uint16_t         g_prev_adv_raw_buttons = 0;
uint16_t         g_prev_boot_logo_buttons = 0;
int              g_backlog_close_pulse_frames = 0;
bool             g_suppress_cross_until_release = false;
uint64_t         g_adv_jump_frames = 0;
uint32_t         g_adv_jump_stall_frames = 0;
uint64_t         g_adv_jump_last_sig = 0;
bool             g_prev_jump_touch_active = false;

bool is_adv_story_anchor_sub(uint32_t sub_st) {
    // States that only occur inside active ADV story progression (never on title/logos):
    //   2: text input wait, 4/5: message window open/close, 6/7/8: stand/CG anim/clear,
    //   45: auto/timed message wait.
    return sub_st == 2u || sub_st == 4u || sub_st == 5u ||
           sub_st == 6u || sub_st == 7u || sub_st == 8u ||
           sub_st == 45u;
}

bool is_adv_story_transient_sub(uint32_t sub_st) {
    // Transient script execution / wait / fade / effect states traversed between ADV lines:
    //   0: scene/script transition gap, 1: script command loop, 3/10/11: fade/wipe,
    //   12: voice/SE wait, 13/14: frame/time wait, 25: sprite anim wait, 40: key wait.
    return sub_st == 0u || sub_st == 1u ||
           sub_st == 3u || sub_st == 10u || sub_st == 11u ||
           sub_st == 12u || sub_st == 13u || sub_st == 14u ||
           sub_st == 25u || sub_st == 40u;
}

} // namespace

void reset_scene_detector_state() {
    g_in_adv_story = false;
    g_event_battle_seen_this_frame = false;
    g_event_battle_active = false;
    g_event_battle_miss_frames = 0;
    g_frame_disp_synced = false;
    g_in_mc_fast_wait = false;
    g_mc_fast_wait_skips = 0;
    g_adv_rewind.clear();
    g_prev_adv_raw_buttons = 0;
    g_prev_boot_logo_buttons = 0;
    g_backlog_close_pulse_frames = 0;
    g_suppress_cross_until_release = false;
    g_adv_jump_frames = 0;
    g_adv_jump_stall_frames = 0;
    g_adv_jump_last_sig = 0;
    g_prev_jump_touch_active = false;
    if (g_hle_cfg.gs) {
        g_hle_cfg.gs->set_skip_draw(false);
    }
}

const char* hle_adv_jump_stop_toast(AdvJumpStopReason reason) {
    switch (reason) {
        case AdvJumpStopReason::UnreadText: return "UNREAD TEXT - JUMP STOPPED";
        case AdvJumpStopReason::Choice:     return "CHOICE REACHED";
        case AdvJumpStopReason::SetupMenu:  return "SETUP MENU REACHED";
        case AdvJumpStopReason::SaveScreen: return "SAVE SCREEN REACHED";
        case AdvJumpStopReason::Battle:     return "BATTLE STARTED - JUMP STOPPED";
        case AdvJumpStopReason::Movie:      return "MOVIE - JUMP STOPPED";
        case AdvJumpStopReason::SceneExit:  return "JUMP STOPPED";
        case AdvJumpStopReason::Stalled:    return "JUMP STOPPED";
        case AdvJumpStopReason::None:
        default:                            return "";
    }
}

AdvJumpStopReason hle_check_adv_jump_stop_reason(EeMemory* mem) {
    if (!mem) return AdvJumpStopReason::SceneExit;

    // Full player-controlled battle (OPEN COMBAT): always stop.
    // ADV embedded event-battle dialogue/dive scenes (in_battle == 0) continue jumping.
    if (mem->read32(0x00299c44u) != 0u) {
        return AdvJumpStopReason::Battle;
    }

    uint32_t menu_obj = mem->read32(0x002e2908u);
    if (menu_obj < 0x00100000u || menu_obj >= EeMemory::MAIN_RAM_SIZE - 256u) {
        return AdvJumpStopReason::SceneExit;
    }

    int16_t menu_st = static_cast<int16_t>(mem->read16(menu_obj + 34u));
    if (menu_st != 0) {
        return AdvJumpStopReason::SceneExit;
    }

    uint32_t main_st = mem->read32(adv_addr::kMainState);
    uint32_t sub_st  = mem->read32(adv_addr::kSubState);
    uint32_t sel_ptr = mem->read32(adv_addr::kSelObjPtr);
    uint32_t mod_ptr = mem->read32(adv_addr::kModalObjPtr);

    // Choice prompt
    if (sel_ptr != 0u || sub_st == 9u) {
        return AdvJumpStopReason::Choice;
    }

    // Setup / briefing / equipment / weapon-get menus & modal subscreens
    if (mod_ptr != 0u || (sub_st >= 27u && sub_st <= 33u) ||
        sub_st == 20u || sub_st == 21u || sub_st == 22u || sub_st == 24u ||
        sub_st == 41u || sub_st == 42u || sub_st == 43u) {
        return AdvJumpStopReason::SetupMenu;
    }

    if (sub_st == 38u) {
        return AdvJumpStopReason::SaveScreen;
    }
    if (sub_st == 17u) {
        return AdvJumpStopReason::Movie;
    }

    if (main_st == 0u) {
        if (is_adv_story_anchor_sub(sub_st) || is_adv_story_transient_sub(sub_st) || sub_st == 39u) {
            return AdvJumpStopReason::None;
        }
        return AdvJumpStopReason::SceneExit;
    }

    if (main_st == 4u || main_st == 8u || main_st == 9u ||
        main_st == 11u || main_st == 12u || main_st == 13u ||
        main_st == 14u || main_st == 15u) {
        return AdvJumpStopReason::None;
    }

    return AdvJumpStopReason::SceneExit;
}

namespace {

void stop_adv_jump_now(EeMemory* mem, const char* toast_msg) {
    if (g_hle_cfg.ui) {
        g_hle_cfg.ui->cancel_adv_jump(toast_msg ? toast_msg : "");
    }
    if (g_hle_cfg.touch) {
        g_hle_cfg.touch->cancel_skip();
    }
    if (g_hle_cfg.gs) {
        g_hle_cfg.gs->set_skip_draw(false);
    }
    g_adv_jump_frames = 0;
    g_adv_jump_stall_frames = 0;
    g_adv_jump_last_sig = 0;
    if (mem) {
        mem->write8(0x002e2bc1u, 0u);
        mem->write8(adv_addr::kSkipHoldFlag, 0u);
        mem->write8(adv_addr::kSkipToggleFlag, 0u);
    }
}

uint64_t compute_adv_progress_sig(EeMemory* mem) {
    if (!mem) return 0;
    uint32_t main_st = mem->read32(adv_addr::kMainState);
    uint32_t sub_st  = mem->read32(adv_addr::kSubState);
    uint32_t sid     = 0xFFFFu;
    uint32_t cmd_idx = 0xFFFFu;
    uint32_t save_obj = mem->read32(adv_addr::kSaveObjPtr);
    if (save_obj != 0u && save_obj + adv_read_addr::kSaveOffCmdIdx + 4u <= EeMemory::MAIN_RAM_SIZE) {
        sid     = mem->read32(save_obj + adv_read_addr::kSaveOffScenarioId) & 0xFFFFu;
        cmd_idx = mem->read32(save_obj + adv_read_addr::kSaveOffCmdIdx) & 0xFFFFu;
    }
    return (static_cast<uint64_t>(sid) << 48) |
           (static_cast<uint64_t>(cmd_idx) << 32) |
           (static_cast<uint64_t>(main_st & 0xFFFFu) << 16) |
           static_cast<uint64_t>(sub_st & 0xFFFFu);
}

} // namespace

bool hle_is_event_battle_active() {
    return g_event_battle_active;
}

bool hle_has_active_adv_bg(EeMemory* mem) {
    if (!mem) return false;
    uint32_t bg_obj = mem->read32(adv_addr::kBgObjPtr);
    if (bg_obj < 0x00100000u || bg_obj + 92u > EeMemory::MAIN_RAM_SIZE) {
        return false;
    }
    // func_0014dba8 stores kBgObjPtr even when bg_id < 0, leaving *(bg_obj + 4) == 0.
    // Only treat as an active full-screen 1-sheet CG/background when its main texture is loaded.
    uint32_t bg_tex = mem->read32(bg_obj + 4u);
    return (bg_tex >= 0x00100000u && bg_tex < EeMemory::MAIN_RAM_SIZE);
}

void detect_game_scene(EeMemory* mem, SceneMode& out_mode, bool& out_backlog) {
    out_mode = SceneMode::Other;
    out_backlog = false;
    if (!mem) {
        g_in_adv_story = false;
        return;
    }

    uint32_t in_battle = mem->read32(0x00299c44u);
    if (in_battle != 0u) {
        // Clear g_in_adv_story on battle entry so post-battle non-ADV screens (weapon growth /
        // result / equipment screens that run under main_st==0, sub_st==1) stay 4:3 (SceneMode::Other)
        // until the next ADV dialogue anchor (sub_st==2/4/5/6/7/8) resumes 16:9.
        g_in_adv_story = false;
        g_adv_rewind.clear();
        out_mode = SceneMode::Battle;
        return;
    }

    // Check ADV menu controller state (0x002e2908 -> +34):
    //   0 = closed, 1/2/3 = menu opening/open, 4 = VIEW SCREEN (message window hidden),
    //   5 = save/load, 7 = backlog open, 8/9 = config/other submenus.
    uint32_t menu_obj = mem->read32(0x002e2908u);
    if (menu_obj < 0x00100000u || menu_obj >= EeMemory::MAIN_RAM_SIZE - 256u) {
        // Before ADV engine init (boot, logos, etc.)
        g_in_adv_story = false;
        out_mode = SceneMode::Other;
        return;
    }

    int16_t menu_st = static_cast<int16_t>(mem->read16(menu_obj + 34u));
    if (menu_st == 4) {
        g_in_adv_story = true;
        // While CMessageWindow is still playing its 8-frame hide animation (state == 4),
        // keep SceneMode::AdvNormal so the shrinking window stays 4:3 instead of briefly
        // zooming to 16:9 before disappearing (state == 5).
        bool hiding_anim_active = false;
        for (uint32_t i = 0; i < 16u; ++i) {
            uint32_t win_obj = mem->read32(adv_addr::kMsgWinArray + i * 4u);
            if (win_obj >= 0x00100000u && win_obj + 64u <= EeMemory::MAIN_RAM_SIZE) {
                if (mem->read32(win_obj + 60u) == 4u) {
                    hiding_anim_active = true;
                    break;
                }
            }
        }
        out_mode = hiding_anim_active ? SceneMode::AdvNormal : SceneMode::AdvHideWindow;
        return;
    }
    if (menu_st == 7) {
        out_mode = SceneMode::AdvModal;
        out_backlog = true;
        return;
    }
    if (menu_st != 0) {
        out_mode = SceneMode::AdvModal;
        return;
    }

    uint32_t main_st  = mem->read32(0x002e2ba8u);
    uint32_t sub_st   = mem->read32(0x002e2bacu);
    uint32_t sel_ptr  = mem->read32(0x002e2910u);
    uint32_t mod_ptr  = mem->read32(0x002e2940u);

    if (main_st == 0u) {
        if (sel_ptr != 0u || mod_ptr != 0u || sub_st == 9u ||
            (sub_st >= 27u && sub_st <= 33u)) {
            out_mode = SceneMode::AdvModal;
        } else if (is_adv_story_anchor_sub(sub_st)) {
            g_in_adv_story = true;
            out_mode = SceneMode::AdvNormal;
        } else if ((g_in_adv_story || g_event_battle_active) && is_adv_story_transient_sub(sub_st)) {
            out_mode = SceneMode::AdvNormal;
        } else {
            // Title screen (sub_st == 19), OP/event movie (sub_st == 17), gallery/subscreens,
            // or pre-title transitions before entering ADV story.
            g_in_adv_story = false;
            out_mode = SceneMode::Other;
        }
    } else if (main_st == 2u) {
        out_mode = SceneMode::AdvModal;
    } else if (main_st == 4u || main_st == 8u || main_st == 9u) {
        // Closing START menu / submenu back to ADV (main_st==4), or in-memory snapshot load
        // transition (main_st==8 -> 9) during rewind / backlog jump.
        // Keep ADV 16:9 seamlessly instead of dropping to 4:3 (SceneMode::Other).
        if (sel_ptr != 0u || mod_ptr != 0u) {
            out_mode = SceneMode::AdvModal;
        } else if (g_in_adv_story || is_adv_story_anchor_sub(sub_st)) {
            g_in_adv_story = true;
            out_mode = SceneMode::AdvNormal;
        } else {
            out_mode = SceneMode::Other;
        }
    } else if (main_st == 11u || main_st == 13u || main_st == 14u || main_st == 15u ||
               (main_st == 12u && g_event_battle_active)) {
        // Event battle entry / dive-in descent & landing wait (func_001b1aa8 / func_001b1ca0 / func_001b1d38).
        // Keep SceneMode::AdvNormal so event-battle true widescreen activates immediately on dive-in
        // rather than staying 4:3 with pillarbox wallpaper until the unit lands (main_st -> 0).
        if (sel_ptr != 0u || mod_ptr != 0u) {
            out_mode = SceneMode::AdvModal;
        } else {
            out_mode = SceneMode::AdvNormal;
        }
    } else {
        g_in_adv_story = false;
        out_mode = SceneMode::Other;
    }
}

namespace {

bool g_battle_wide_active = false;

void sync_battle_widescreen_viewport(EeMemory* mem, bool want_wide) {
    g_battle_wide_active = want_wide;
    if (!mem) return;

    // H3D 2D sprite/tilemap horizontal cull-limit constants (all paired with 480.0f in .rodata),
    // plus the frame-end right-border black mask rect [640..740] -> [848..948] (0x003AAD74/78).
    static constexpr uint32_t kH3dCullXAddrs[] = {
        0x003AAD74u,
        0x003AADB0u, 0x003AADB8u, 0x003AADD4u, 0x003AADF0u, 0x003AAE10u,
        0x003AAE28u, 0x003AAE40u, 0x003AAE50u, 0x003AAE68u, 0x003AAE8Cu,
    };
    const uint32_t target_cull_f32 = want_wide ? 0x44540000u : 0x44200000u; // 848.0f vs 640.0f
    const uint32_t target_mask_r   = want_wide ? 0x446D0000u : 0x44390000u; // 948.0f vs 740.0f
    if (mem->read32(kH3dCullXAddrs[0]) != target_cull_f32) {
        for (uint32_t addr : kH3dCullXAddrs) {
            mem->write32(addr, target_cull_f32);
        }
        mem->write32(0x003AAD78u, target_mask_r);
    }

    if (!want_wide) return;
    uint32_t mgr = mem->read32(0x00343420u);
    if (mgr < 0x00100000u || mgr >= EeMemory::MAIN_RAM_SIZE - 128u) return;
    uint32_t vp = mem->read32(mgr + 56u);
    if (vp < 0x00100000u || vp >= EeMemory::MAIN_RAM_SIZE - 300u) return;
    uint32_t cur_h = mem->read32(vp + 20u);
    if (cur_h != 480u) return; // Only expand full battle/event-battle viewport (leave 304px equipment preview untouched)

    // Always expand battle & ADV event-battle horizontal viewport to 848px (53 tiles) to preserve
    // original 4:3 pixel size across the full 960x544 Vita screen (independent of ADV 16:9 option).
    constexpr uint32_t target_w = kBattleWideVirtWU32; // 848
    uint32_t cur_w = mem->read32(vp + 16u);
    if (cur_w != target_w) {
        mem->write32(vp + 16u, target_w);
        mem->write32(vp + 32u, target_w);
        mem->write32(vp + 48u, target_w);
        mem->write16(vp + 24u, static_cast<uint16_t>(target_w >> 1));
        mem->write16(vp + 40u, static_cast<uint16_t>(target_w >> 1));
        mem->write16(vp + 28u, static_cast<uint16_t>(target_w >> 4));
        mem->write16(vp + 44u, static_cast<uint16_t>(target_w >> 4));
    }
}

// Wrap ADV character stand Draw (vt 0x3a7c28 -> func_0017e670) to tag its vertices via
// the H3D current-Z global (0x00518948). GsState detects z >= 128.0f and emits a negative
// vertex Z sentinel so character stands remain 4:3 even in ADV 16:9 mode.
void hle_adv_draw_stand(CpuContext& ctx) {
    if (!ctx.mem) return;
    constexpr uint32_t kH3dCurZAddr = 0x00518948u;
    constexpr float kStandZTagOffset = 256.0f;

    uint32_t saved_bits = ctx.mem->read32(kH3dCurZAddr);
    float z_val = 0.0f;
    std::memcpy(&z_val, &saved_bits, sizeof(float));
    float tagged_z = z_val + kStandZTagOffset;
    uint32_t tagged_bits = 0u;
    std::memcpy(&tagged_bits, &tagged_z, sizeof(float));
    ctx.mem->write32(kH3dCurZAddr, tagged_bits);

    // Temporarily clear hook while calling original function so re-translation with try_invoke_hle never recurses
    register_hle_hook(0x0017e670u, nullptr, "adv_draw_stand");
    if (auto orig = lookup_recomp_func(0x0017e670u)) {
        orig(ctx);
    }
    register_hle_hook(0x0017e670u, hle_adv_draw_stand, "adv_draw_stand");

    // Preserve any internal H3D Z auto-increment while removing our +256.0f tag
    uint32_t after_bits = ctx.mem->read32(kH3dCurZAddr);
    float after_z = 0.0f;
    std::memcpy(&after_z, &after_bits, sizeof(float));
    if (after_z >= 128.0f) {
        after_z -= kStandZTagOffset;
        uint32_t restored_bits = 0u;
        std::memcpy(&restored_bits, &after_z, sizeof(float));
        ctx.mem->write32(kH3dCurZAddr, restored_bits);
    } else {
        ctx.mem->write32(kH3dCurZAddr, saved_bits);
    }
}

// Safely skip stand-only crossfade setup functions (0x00139e58: stand appear/disappear from
// ADV script func_0013cf18; 0x00139f58: stand expression/pose change from func_0017e960).
// Both functions already early-return at entry when *(0x002e2904) != 0 and are completely
// unrelated to save-data loading (unlike 0x00139d58, which MUST NOT be no-op'd because it
// invokes the transition/load completion callback at (*(0x002e2904))->vtable[+40]).
// Skipping 0x00139e58/0x00139f58 prevents their trailing func_0011d670 -> func_0016cf68 ->
// func_0011d760 call from presenting a single frame with only the message window (no BG/stands),
// which caused a 1-frame flicker on stand expression/pose changes even when func_0014e500 skipped
// drawing the black offscreen capture texture.
// Clear the 1-frame offscreen-capture replacement flag (*(mgr + 60), where mgr = *(0x00299c8c)).
// When *(mgr + 60) != 0, the main render pass (L_0016ce6c) calls func_0011d670() right after
// queueing the BG and character stands, which clears H3D render queue 0 and substitutes the
// unimplemented offscreen capture texture (tex_id=1, solid black) for 1 frame before resetting
// *(mgr + 60) = 0. Clearing it after stand/crossfade updates keeps BG + stands visible every frame.
void clear_adv_capture_swap_flag(EeMemory* mem) {
    if (!mem) return;
    uint32_t mgr = mem->read32(0x00299c8cu); // 0x002a0000 - 25460
    if (mgr >= 0x00100000u && mgr + 64u <= EeMemory::MAIN_RAM_SIZE) {
        mem->write32(mgr + 60u, 0u);
    }
}

void hle_adv_stand_crossfade_noop(CpuContext& /*ctx*/) {
    ++g_hle_stats.hle_call_count;
}

void hle_adv_stand_change(CpuContext& ctx) {
    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x0017e960u);
    register_hle_hook(0x0017e960u, nullptr, "adv_stand_change");
    if (s_orig) s_orig(ctx);
    register_hle_hook(0x0017e960u, hle_adv_stand_change, "adv_stand_change");
    clear_adv_capture_swap_flag(ctx.mem);
}

void hle_adv_trans_d58(CpuContext& ctx) {
    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x00139d58u);
    register_hle_hook(0x00139d58u, nullptr, "adv_trans_d58");
    if (s_orig) s_orig(ctx);
    register_hle_hook(0x00139d58u, hle_adv_trans_d58, "adv_trans_d58");
    clear_adv_capture_swap_flag(ctx.mem);
}

// Wrap func_0013ae90 (push_backlog) to capture an in-memory ADV state snapshot aligned 1:1
// with every backlog dialogue entry (max 100 entries, ~7 MiB), and to evaluate/record
// cross-route read-text status (stopping active skip mode on genuinely unread lines).
} // namespace

void hle_adv_push_backlog(CpuContext& ctx) {
    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(adv_addr::kFuncPushBacklog);

    const uint32_t voice_id = ctx.u32(4);
    const uint32_t str_ptr  = ctx.u32(5);
    std::string text;
    if (ctx.mem && str_ptr >= 0x00100000u && str_ptr < EeMemory::MAIN_RAM_SIZE) {
        text = ctx.mem->read_cstr(str_ptr, 1024u);
    }

    if (ctx.mem) {
        const uint32_t main_st  = ctx.mem->read32(adv_addr::kMainState);
        const bool is_restoring = (main_st == 8u || main_st == 9u);
        const uint32_t save_obj = ctx.mem->read32(adv_addr::kSaveObjPtr);
        uint32_t scenario_id = 0xFFFFFFFFu;
        uint32_t cmd_idx     = 0u;
        bool native_read     = false;
        if (save_obj != 0u && save_obj + adv_read_addr::kSaveOffCmdIdx + 4u <= EeMemory::MAIN_RAM_SIZE) {
            scenario_id = ctx.mem->read32(save_obj + adv_read_addr::kSaveOffScenarioId);
            cmd_idx     = ctx.mem->read32(save_obj + adv_read_addr::kSaveOffCmdIdx);
            if (scenario_id < adv_read_addr::kScenarioCount) {
                const int16_t max_cmd = static_cast<int16_t>(
                    ctx.mem->read16(adv_read_addr::kSysReadMaxArray + scenario_id * 2u));
                native_read = (static_cast<int32_t>(cmd_idx) < static_cast<int32_t>(max_cmd));
            }
        }

        const bool cross_enabled = g_hle_cfg.ui ? g_hle_cfg.ui->config().cross_route_read_skip : true;
        DialogueEvalResult eval = g_adv_read_text.on_dialogue_shown(
            voice_id, text, scenario_id, cmd_idx, native_read, cross_enabled, !is_restoring);

        const bool ui_was_jump = (g_hle_cfg.ui && g_hle_cfg.ui->is_adv_jump_active());
        if (!is_restoring && !eval.effective_read) {
            if (ui_was_jump) {
                // Turbo jump ALWAYS stops on unread text regardless of the game's Skip-All option.
                stop_adv_jump_now(ctx.mem, hle_adv_jump_stop_toast(AdvJumpStopReason::UnreadText));
            } else {
                const int16_t skip_all_cfg =
                    static_cast<int16_t>(ctx.mem->read16(adv_read_addr::kSysSkipAllConfig));
                // 0 = Skip All (game option), non-0 = Read Only
                if (skip_all_cfg != 0) {
                    const bool ui_was_skip    = (g_hle_cfg.ui && g_hle_cfg.ui->is_adv_skip_active());
                    const bool touch_was_skip = (g_hle_cfg.touch && g_hle_cfg.touch->is_skip_active());
                    const bool game_was_skip  = (ctx.mem->read8(adv_addr::kSkipToggleFlag) != 0u);
                    // Immediately clear active in-frame skip flags so the newly displayed unread line
                    // cannot be skipped through on the same frame.
                    ctx.mem->write8(0x002e2bc1u, 0u);
                    ctx.mem->write8(adv_addr::kSkipHoldFlag, 0u);
                    if (ui_was_skip || touch_was_skip || game_was_skip) {
                        if (g_hle_cfg.ui) g_hle_cfg.ui->cancel_adv_skip();
                        if (g_hle_cfg.touch) g_hle_cfg.touch->cancel_skip();
                        ctx.mem->write8(adv_addr::kSkipToggleFlag, 0u);
                        if (g_hle_cfg.ui) {
                            g_hle_cfg.ui->show_toast("UNREAD TEXT - SKIP STOPPED", 60);
                        }
                    }
                }
            }
        }
    }

    register_hle_hook(adv_addr::kFuncPushBacklog, nullptr, "adv_push_backlog");
    if (s_orig) s_orig(ctx);
    register_hle_hook(adv_addr::kFuncPushBacklog, hle_adv_push_backlog, "adv_push_backlog");

    g_adv_rewind.snap_open_windows_if_needed(ctx);
    if (g_hle_cfg.ui && g_hle_cfg.ui->is_adv_jump_active()) {
        // Keep rewind snapshots aligned with backlog by clearing skipped lines;
        // once jump stops (e.g., on unread text), subsequent lines are captured normally.
        g_adv_rewind.clear();
    } else if (!g_event_battle_active) {
        g_adv_rewind.schedule_capture(voice_id, text);
    }
}

void hle_adv_clear_backlog_1(CpuContext& ctx) {
    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(adv_addr::kFuncClearLog1);
    register_hle_hook(adv_addr::kFuncClearLog1, nullptr, "adv_clear_backlog_1");
    if (s_orig) s_orig(ctx);
    register_hle_hook(adv_addr::kFuncClearLog1, hle_adv_clear_backlog_1, "adv_clear_backlog_1");
    g_adv_rewind.clear();
    g_adv_read_text.on_scene_reset();
    g_event_battle_active = false;
    g_event_battle_miss_frames = 0;
}

void hle_adv_clear_backlog_2(CpuContext& ctx) {
    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(adv_addr::kFuncClearLog2);
    register_hle_hook(adv_addr::kFuncClearLog2, nullptr, "adv_clear_backlog_2");
    if (s_orig) s_orig(ctx);
    register_hle_hook(adv_addr::kFuncClearLog2, hle_adv_clear_backlog_2, "adv_clear_backlog_2");
    g_adv_rewind.clear();
    g_adv_read_text.on_scene_reset();
    g_event_battle_active = false;
    g_event_battle_miss_frames = 0;
}

// Wrap func_0013c640 (ADV frame step) to temporarily satisfy the game's native
// cmd_idx < max_cmd[scenario_id] read-check when the current line is known read across routes,
// without permanently polluting the system save's max_cmd_index array.
void hle_adv_frame_step(CpuContext& ctx) {
    if (ctx.mem) {
        // Exclude the currently playing scenario from .BIN auto-import while in ADV gameplay
        // so freshly reached unread lines are never pre-imported as read. On the title screen
        // (sub_st == 19) or before save_obj is initialized, all 583 scenarios are synced.
        uint32_t exclude_sid = 0xFFFFFFFFu;
        const uint32_t sub_st   = ctx.mem->read32(adv_addr::kSubState);
        const uint32_t save_obj = ctx.mem->read32(adv_addr::kSaveObjPtr);
        if (sub_st != 19u && save_obj != 0u &&
            save_obj + adv_read_addr::kSaveOffCmdIdx + 4u <= EeMemory::MAIN_RAM_SIZE) {
            exclude_sid = ctx.mem->read32(save_obj + adv_read_addr::kSaveOffScenarioId);
        }
        g_adv_read_text.sync_from_system_save(ctx.mem, g_disc_fs, exclude_sid);
    }

    const bool cross_enabled = g_hle_cfg.ui ? g_hle_cfg.ui->config().cross_route_read_skip : true;
    bool overridden = false;
    uint32_t ov_sid = 0;
    int32_t ov_cmd_idx = 0;
    int16_t ov_orig_max = 0;
    uint32_t ov_addr = 0;

    if (g_adv_read_text.should_override_native_read(ctx.mem, cross_enabled)) {
        const uint32_t save_obj = ctx.mem->read32(adv_addr::kSaveObjPtr);
        ov_sid     = ctx.mem->read32(save_obj + adv_read_addr::kSaveOffScenarioId);
        ov_cmd_idx = static_cast<int32_t>(ctx.mem->read32(save_obj + adv_read_addr::kSaveOffCmdIdx));
        ov_addr    = adv_read_addr::kSysReadMaxArray + ov_sid * 2u;
        ov_orig_max = static_cast<int16_t>(ctx.mem->read16(ov_addr));
        if (ov_cmd_idx >= static_cast<int32_t>(ov_orig_max)) {
            const int32_t temp_max = std::min<int32_t>(32767, ov_cmd_idx + 1);
            ctx.mem->write16(ov_addr, static_cast<uint16_t>(static_cast<int16_t>(temp_max)));
            overridden = true;
        }
    }

    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(adv_read_addr::kFuncAdvStep);
    register_hle_hook(0x0013c640u, nullptr, "adv_frame_step");
    if (s_orig) s_orig(ctx);
    register_hle_hook(0x0013c640u, hle_adv_frame_step, "adv_frame_step");

    if (overridden && ctx.mem) {
        const uint32_t save_obj = ctx.mem->read32(adv_addr::kSaveObjPtr);
        int32_t restore_max = static_cast<int32_t>(ov_orig_max);
        if (save_obj != 0u && save_obj + adv_read_addr::kSaveOffCmdIdx + 4u <= EeMemory::MAIN_RAM_SIZE) {
            const uint32_t after_sid = ctx.mem->read32(save_obj + adv_read_addr::kSaveOffScenarioId);
            if (after_sid == ov_sid) {
                const int32_t after_cmd = static_cast<int32_t>(ctx.mem->read32(save_obj + adv_read_addr::kSaveOffCmdIdx));
                if (after_cmd > ov_cmd_idx && after_cmd > restore_max) {
                    restore_max = std::min<int32_t>(32767, after_cmd);
                }
            }
        }
        ctx.mem->write16(ov_addr, static_cast<uint16_t>(static_cast<int16_t>(restore_max)));
    }
}

// Wrap CMessageWindow::Draw (func_001601e0) to show the native "READ" indicator when the
// current line is known read across routes, restoring system save data immediately afterward.
void hle_adv_msg_win_draw(CpuContext& ctx) {
    const bool cross_enabled = g_hle_cfg.ui ? g_hle_cfg.ui->config().cross_route_read_skip : true;
    bool overridden = false;
    int16_t ov_orig_max = 0;
    uint32_t ov_addr = 0;

    if (g_adv_read_text.should_override_native_read(ctx.mem, cross_enabled)) {
        const uint32_t save_obj = ctx.mem->read32(adv_addr::kSaveObjPtr);
        const uint32_t ov_sid     = ctx.mem->read32(save_obj + adv_read_addr::kSaveOffScenarioId);
        const int32_t  ov_cmd_idx = static_cast<int32_t>(ctx.mem->read32(save_obj + adv_read_addr::kSaveOffCmdIdx));
        ov_addr     = adv_read_addr::kSysReadMaxArray + ov_sid * 2u;
        ov_orig_max = static_cast<int16_t>(ctx.mem->read16(ov_addr));
        if (ov_cmd_idx >= static_cast<int32_t>(ov_orig_max)) {
            const int32_t temp_max = std::min<int32_t>(32767, ov_cmd_idx + 1);
            ctx.mem->write16(ov_addr, static_cast<uint16_t>(static_cast<int16_t>(temp_max)));
            overridden = true;
        }
    }

    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(adv_read_addr::kFuncMsgWinDraw);
    register_hle_hook(0x001601e0u, nullptr, "adv_msg_win_draw");
    if (s_orig) s_orig(ctx);
    register_hle_hook(0x001601e0u, hle_adv_msg_win_draw, "adv_msg_win_draw");

    if (overridden && ctx.mem) {
        ctx.mem->write16(ov_addr, static_cast<uint16_t>(ov_orig_max));
    }
}

namespace {

// Wrap CMessageWindow::Update (0x0015fd20) so that right after a seamless same-scene rewind,
// the recreated message window snaps directly from state 0 (opening) to state 1 (fully open)
// before its very first frame is drawn (zero 1-frame window flicker).
void hle_adv_msg_win_update(CpuContext& ctx) {
    g_adv_rewind.snap_open_windows_if_needed(ctx);
    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x0015fd20u);
    register_hle_hook(0x0015fd20u, nullptr, "adv_msg_win_update");
    if (s_orig) s_orig(ctx);
    register_hle_hook(0x0015fd20u, hle_adv_msg_win_update, "adv_msg_win_update");
}

// Safely skip pure offscreen-capture crossfade drawing (mode 1 & mode 9 in func_0014e500,
// vtable 0x003a6428 -> L_0014e944) without suppressing the transition setup/callback lifecycle
// in func_00139d58 (which save-data loading & menu transitions rely on).
// Without GPU render-to-VRAM-texture, offscreen capture tex_id=1 reads as solid black;
// marking the transition complete identically to the game's own button-skip path (L_0014e57c:
// obj+20 = 256, obj+34 = 1) prevents black screen flashes while preserving save/load callbacks
// and black fade-out/in transitions (mode 0, etc.).
void hle_adv_transition_draw(CpuContext& ctx) {
    uint32_t obj = ctx.u32(4);
    if (ctx.mem && obj >= 0x00100000u && obj + 44u <= EeMemory::MAIN_RAM_SIZE) {
        int16_t state = static_cast<int16_t>(ctx.mem->read16(obj + 34u));
        uint32_t mode = ctx.mem->read32(obj + 40u);
        if (state == 0 && (mode == 1u || mode == 9u)) {
            ctx.mem->write32(obj + 20u, 256u);
            ctx.mem->write16(obj + 34u, 1u);
            ++g_hle_stats.hle_call_count;
            return;
        }
    }
    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x0014e500u);
    register_hle_hook(0x0014e500u, nullptr, "adv_transition_draw");
    if (s_orig) s_orig(ctx);
    register_hle_hook(0x0014e500u, hle_adv_transition_draw, "adv_transition_draw");
    register_hle_hook(0x0015fd20u, hle_adv_msg_win_update, "adv_msg_win_update");
}

// Propagate the character-stand Z tag (>= 128.0f) from H3D render-queue vertices (verts[0].z)
// Propagate the character-stand Z tag (>= 128.0f) from H3D render-queue vertices (verts[0].z)
// through func_001042a0 / func_00104aa8 into func_001f22f0's DMA vertex packet.
bool     g_emit_vtx_z_tag_active = false;
uint32_t g_emit_vtx_z_tag_bits = 0x43800000u; // 256.0f (stand) or 512.0f (battle BG)
bool     g_battle_cam_valid = false;
int32_t  g_battle_cam_x = 0;
int32_t  g_battle_cam_y = 0;

static inline uint32_t h3d_float_to_u32(float f) {
    if (!(f > 0.0f)) return 0u;
    if (f >= 4294967296.0f) return 0xFFFFFFFFu;
    return static_cast<uint32_t>(f);
}

static inline float h3d_read_f32(const uint8_t* __restrict ram, const EeMemory* mem, uint32_t addr) {
    uint32_t u = ee_r32(ram, mem, addr);
    float f;
    std::memcpy(&f, &u, sizeof(f));
    return f;
}

// Native C++ HLE for H3D DMA packet allocator commit: func_001ef380(pkt_mgr, end_ptr)
static inline bool h3d_pkt_commit_fast(uint8_t* __restrict ram, EeMemory* mem,
                                       uint32_t pkt_mgr, uint32_t end_ptr, uint32_t& out_addr) {
    const uint32_t start_ptr = ee_r32(ram, mem, pkt_mgr + 12u);
    const uint32_t qwc       = (end_ptr - start_ptr) >> 4;
    const uint32_t used      = ee_r32(ram, mem, pkt_mgr + 8u);
    const uint32_t next_used = used + qwc;
    if (__builtin_expect(static_cast<int32_t>(0x0003087Fu) < static_cast<int32_t>(next_used), 0)) {
        return false; // Fall back to original error/printf/exit handler
    }
    ee_w32(ram, mem, pkt_mgr + 8u, next_used);
    const uint32_t buf_idx = ee_r32(ram, mem, pkt_mgr);
    const uint32_t base    = ee_r32(ram, mem, pkt_mgr + 16u + (buf_idx << 2));
    out_addr = base + (used << 4);
    return true;
}

static void hle_h3d_pkt_commit(CpuContext& ctx) {
    EeMemory* const mem = ctx.mem;
    uint8_t* const __restrict ram = mem->main_ram();
    uint32_t res = 0;
    if (__builtin_expect(h3d_pkt_commit_fast(ram, mem, ctx.u32(4), ctx.u32(5), res), 1)) {
        ctx.set_u32(2, res);
        return;
    }
    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x001ef380u);
    register_hle_hook(0x001ef380u, nullptr, "h3d_pkt_commit");
    if (s_orig) s_orig(ctx);
    register_hle_hook(0x001ef380u, hle_h3d_pkt_commit, "h3d_pkt_commit");
}

// Native C++ HLE for H3D circular doubly-linked draw list push: func_00254270(list, item, float_key)
static inline bool h3d_list_push_fast(uint8_t* __restrict ram, EeMemory* mem,
                                      uint32_t list, uint32_t item, uint32_t key_bits) {
    const uint32_t node_sz    = ee_r32(ram, mem, list + 4u);
    const uint32_t cur_alloc  = ee_r32(ram, mem, list + 20u);
    const uint32_t end_alloc  = ee_r32(ram, mem, list + 24u);
    const uint32_t aligned_sz = (node_sz + 15u) & (0u - node_sz);
    const uint32_t next_alloc = cur_alloc + aligned_sz;
    if (__builtin_expect(end_alloc < next_alloc, 0)) {
        return false; // Fall back to original pool-exhausted printf path
    }
    ee_w32(ram, mem, list + 20u, next_alloc);
    const uint32_t node = cur_alloc;
    const uint32_t cnt  = ee_r32(ram, mem, list + 36u);
    ee_w32(ram, mem, node + 0u, item);
    ee_w32(ram, mem, node + 4u, key_bits);
    if (cnt == 0u) {
        ee_w32(ram, mem, list + 28u, node);
        ee_w32(ram, mem, node + 8u, node);
        ee_w32(ram, mem, node + 12u, node);
        ee_w32(ram, mem, list + 36u, 1u);
    } else if (cnt == 1u) {
        const uint32_t head = ee_r32(ram, mem, list + 28u);
        ee_w32(ram, mem, node + 8u, head);
        ee_w32(ram, mem, node + 12u, head);
        ee_w32(ram, mem, head + 8u, node);
        ee_w32(ram, mem, head + 12u, node);
        ee_w32(ram, mem, list + 28u, node);
        ee_w32(ram, mem, list + 36u, 2u);
    } else {
        const uint32_t head = ee_r32(ram, mem, list + 28u);
        const uint32_t tail = ee_r32(ram, mem, head + 12u);
        ee_w32(ram, mem, node + 8u, head);
        ee_w32(ram, mem, node + 12u, tail);
        ee_w32(ram, mem, tail + 8u, node);
        ee_w32(ram, mem, head + 12u, node);
        ee_w32(ram, mem, list + 28u, node);
        ee_w32(ram, mem, list + 36u, cnt + 1u);
    }
    return true;
}

static void hle_h3d_list_push(CpuContext& ctx) {
    EeMemory* const mem = ctx.mem;
    uint8_t* const __restrict ram = mem->main_ram();
    if (__builtin_expect(h3d_list_push_fast(ram, mem, ctx.u32(4), ctx.u32(5), ctx.f[12].u), 1)) {
        return;
    }
    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x00254270u);
    register_hle_hook(0x00254270u, nullptr, "h3d_list_push");
    if (s_orig) s_orig(ctx);
    register_hle_hook(0x00254270u, hle_h3d_list_push, "h3d_list_push");
}

// Native C++ HLE for H3D circular doubly-linked draw list pop: func_00254400(list)
static void hle_h3d_list_pop(CpuContext& ctx) {
    EeMemory* const mem = ctx.mem;
    uint8_t* const __restrict ram = mem->main_ram();
    const uint32_t list = ctx.u32(4);
    const uint32_t cnt  = ee_r32(ram, mem, list + 36u);
    if (cnt == 0u) {
        ctx.set_u64(2, 0ull);
        return;
    }
    const uint32_t head = ee_r32(ram, mem, list + 28u);
    if (cnt == 1u) {
        ctx.set_u32(2, ee_r32(ram, mem, head));
        ee_w32(ram, mem, list + 36u, 0u);
        ee_w32(ram, mem, list + 28u, 0u);
        return;
    }
    const uint32_t tail      = ee_r32(ram, mem, head + 12u);
    const uint32_t tail_prev = ee_r32(ram, mem, tail + 8u);
    const uint32_t tail_next = ee_r32(ram, mem, tail + 12u);
    ctx.set_u32(2, ee_r32(ram, mem, tail));
    ee_w32(ram, mem, tail_next + 8u, tail_prev);
    ee_w32(ram, mem, tail_prev + 12u, tail_next);
    ee_w32(ram, mem, list + 36u, cnt - 1u);
}

// Native C++ HLE for H3D DMA vertex emission:
//   func_001f22f0 (textured: 48B/vtx, max 64 vtx/chunk, mode=20, mscal=0x14/0x16)
//   func_001f2130 (untextured: 32B/vtx, max 96 vtx/chunk, mode=24, mscal=0x18/0x1A)
// Eliminates 4x __fixunssfsi calls per vertex and supports zero-overhead Z-tag injection.
template <bool HasUv>
static void hle_h3d_emit_vtx_impl(CpuContext& ctx) {
    EeMemory* const mem = ctx.mem;
    uint8_t* const __restrict ram = mem->main_ram();
    const uint32_t dma_obj = ctx.u32(4);
    const uint32_t vtx     = ctx.u32(5);
    if (__builtin_expect(ee_r32(ram, mem, dma_obj + 32u) == 0u, 0)) return;

    constexpr uint32_t kMaxVerts    = HasUv ? 64u : 96u;
    constexpr uint32_t kModeVal     = HasUv ? 20u : 24u;
    constexpr uint32_t kMscalCol    = HasUv ? 0x14000014u : 0x14000018u;
    constexpr uint32_t kMscalNoCol  = HasUv ? 0x14000016u : 0x1400001Au;

    uint32_t vtx_cnt = ee_r32(ram, mem, dma_obj + 44u);
    ee_w32(ram, mem, dma_obj + 48u, kModeVal);
    uint32_t cur = ee_r32(ram, mem, dma_obj + 56u);
    const uint32_t z_bits = g_emit_vtx_z_tag_active ? g_emit_vtx_z_tag_bits
                                                    : ee_r32(ram, mem, dma_obj + 36u);

    auto emit_one = [&](uint32_t src_vtx) {
        if (__builtin_expect(((cur & 0xCE000000u) == 0u) && ((src_vtx & 0xCE000000u) == 0u), 1)) {
            uint8_t* const dst = ram + (cur & 0x01FFFFFFu);
            const uint8_t* const src = ram + (src_vtx & 0x01FFFFFFu);
            uint32_t pos_qw[4] = { 0u, 0u, z_bits, 0u };
            std::memcpy(&pos_qw[0], src + 0u, 8u);
            std::memcpy(dst, pos_qw, 16u);
            size_t col_off = 16u;
            if constexpr (HasUv) {
                uint32_t uv_qw[4] = { 0u, 0u, 0u, 0u };
                std::memcpy(&uv_qw[0], src + 32u, 8u);
                std::memcpy(dst + 16u, uv_qw, 16u);
                col_off = 32u;
            }
            float rgba_f[4];
            std::memcpy(rgba_f, src + 16u, 16u);
            uint32_t col_qw[4] = {
                h3d_float_to_u32(rgba_f[0]),
                h3d_float_to_u32(rgba_f[1]),
                h3d_float_to_u32(rgba_f[2]),
                h3d_float_to_u32(rgba_f[3])
            };
            std::memcpy(dst + col_off, col_qw, 16u);
            cur += static_cast<uint32_t>(col_off + 16u);
            return;
        }
        ee_w32(ram, mem, cur + 0u,  ee_r32(ram, mem, src_vtx + 0u));
        ee_w32(ram, mem, cur + 4u,  ee_r32(ram, mem, src_vtx + 4u));
        ee_w32(ram, mem, cur + 8u,  z_bits);
        ee_w32(ram, mem, cur + 12u, 0u);
        cur += 16u;
        if constexpr (HasUv) {
            ee_w32(ram, mem, cur + 0u,  ee_r32(ram, mem, src_vtx + 32u));
            ee_w32(ram, mem, cur + 4u,  ee_r32(ram, mem, src_vtx + 36u));
            ee_w32(ram, mem, cur + 8u,  0u);
            ee_w32(ram, mem, cur + 12u, 0u);
            cur += 16u;
        }
        ee_w32(ram, mem, cur + 0u,  h3d_float_to_u32(h3d_read_f32(ram, mem, src_vtx + 16u)));
        ee_w32(ram, mem, cur + 4u,  h3d_float_to_u32(h3d_read_f32(ram, mem, src_vtx + 20u)));
        ee_w32(ram, mem, cur + 8u,  h3d_float_to_u32(h3d_read_f32(ram, mem, src_vtx + 24u)));
        ee_w32(ram, mem, cur + 12u, h3d_float_to_u32(h3d_read_f32(ram, mem, src_vtx + 28u)));
        cur += 16u;
    };

    if (__builtin_expect(vtx_cnt >= kMaxVerts, 0)) {
        const uint32_t pkt_start = ee_r32(ram, mem, dma_obj + 52u);
        const uint32_t qwc = ((cur - pkt_start) >> 4) - 1u;
        ee_w32(ram, mem, pkt_start + 0u,  0x10000000u | qwc);
        ee_w32(ram, mem, pkt_start + 4u,  0u);
        ee_w32(ram, mem, pkt_start + 8u,  0x01000101u);
        ee_w32(ram, mem, pkt_start + 12u, 0x6c008000u | (qwc << 16));
        ee_w32(ram, mem, pkt_start + 16u, vtx_cnt);
        ee_w32(ram, mem, pkt_start + 20u, 0u);
        ee_w32(ram, mem, pkt_start + 24u, 0u);
        ee_w32(ram, mem, pkt_start + 28u, 0u);

        const uint8_t col_flag = ee_r8(ram, mem, dma_obj + 40u);
        ee_w32(ram, mem, cur + 0u,  0x10000000u);
        ee_w32(ram, mem, cur + 4u,  0u);
        ee_w32(ram, mem, cur + 8u,  0u);
        ee_w32(ram, mem, cur + 12u, col_flag ? kMscalCol : kMscalNoCol);
        cur += 16u;
        ee_w32(ram, mem, dma_obj + 52u, cur);
        cur += 32u;

        emit_one(dma_obj + 64u);
        vtx_cnt = 1u;
    }

    emit_one(vtx);
    ee_w32(ram, mem, dma_obj + 44u, vtx_cnt + 1u);
    ee_w128(ram, mem, dma_obj + 64u, ee_r128(ram, mem, vtx + 0u));
    ee_w128(ram, mem, dma_obj + 80u, ee_r128(ram, mem, vtx + 16u));
    if constexpr (HasUv) {
        ee_w128(ram, mem, dma_obj + 96u, ee_r128(ram, mem, vtx + 32u));
    }
    ee_w32(ram, mem, dma_obj + 56u, cur);
}

static void hle_h3d_emit_vtx_tex(CpuContext& ctx)   { hle_h3d_emit_vtx_impl<true>(ctx); }
static void hle_h3d_emit_vtx_notex(CpuContext& ctx) { hle_h3d_emit_vtx_impl<false>(ctx); }

// Native C++ HLE for H3D DMA vertex packet close/flush: func_001f2010(dma_obj)
static void hle_h3d_flush_vtx_pkt(CpuContext& ctx) {
    EeMemory* const mem = ctx.mem;
    uint8_t* const __restrict ram = mem->main_ram();
    const uint32_t dma_obj = ctx.u32(4);
    if (__builtin_expect(ee_r32(ram, mem, dma_obj + 32u) == 0u, 0)) return;

    const uint32_t pkt_start = ee_r32(ram, mem, dma_obj + 52u);
    uint32_t       cur       = ee_r32(ram, mem, dma_obj + 56u);
    const uint32_t qwc       = ((cur - pkt_start) >> 4) - 1u;

    ee_w32(ram, mem, pkt_start + 0u,  0x10000000u | qwc);
    ee_w32(ram, mem, pkt_start + 4u,  0u);
    ee_w32(ram, mem, pkt_start + 8u,  0x01000101u);
    ee_w32(ram, mem, pkt_start + 12u, 0x6c008000u | (qwc << 16));
    ee_w32(ram, mem, pkt_start + 16u, ee_r32(ram, mem, dma_obj + 44u));
    ee_w32(ram, mem, pkt_start + 20u, 0u);
    ee_w32(ram, mem, pkt_start + 24u, 0u);
    ee_w32(ram, mem, pkt_start + 28u, 0u);

    const uint8_t  col_flag = ee_r8(ram, mem, dma_obj + 40u);
    const uint32_t mode     = ee_r32(ram, mem, dma_obj + 48u) + (col_flag == 0u ? 2u : 0u);
    ee_w32(ram, mem, cur + 0u,  0x10000000u);
    ee_w32(ram, mem, cur + 4u,  0u);
    ee_w32(ram, mem, cur + 8u,  0u);
    ee_w32(ram, mem, cur + 12u, 0x14000000u | mode);
    cur += 16u;
    ee_w32(ram, mem, cur + 0u,  0x60000000u);
    ee_w32(ram, mem, cur + 4u,  0u);
    ee_w32(ram, mem, cur + 8u,  0u);
    ee_w32(ram, mem, cur + 12u, 0u);
    cur += 16u;

    const uint32_t h3d_ctx = ee_r32(ram, mem, dma_obj + 112u);
    uint32_t pkt_addr = 0u;
    if (__builtin_expect(!h3d_pkt_commit_fast(ram, mem, h3d_ctx + 288u, cur, pkt_addr), 0)) {
        // Rare overflow path: delegate to original func_001ef380
        ctx.set_u32(4, h3d_ctx + 288u);
        ctx.set_u32(5, cur);
        hle_h3d_pkt_commit(ctx);
        pkt_addr = ctx.u32(2);
    }
    if (__builtin_expect(!h3d_list_push_fast(ram, mem, h3d_ctx + 13760u, pkt_addr, 0u), 0)) {
        ctx.set_u32(4, h3d_ctx + 13760u);
        ctx.set_u32(5, pkt_addr);
        ctx.f[12].u = 0u;
        hle_h3d_list_push(ctx);
    }

    ee_w32(ram, mem, dma_obj + 32u, 0u);
    ee_w32(ram, mem, dma_obj + 36u, 0u);
    ee_w8 (ram, mem, dma_obj + 40u, 1u);
    ee_w32(ram, mem, dma_obj + 44u, 0u);
    ee_w32(ram, mem, dma_obj + 48u, 0u);
    ee_w32(ram, mem, dma_obj + 52u, 0u);
    ee_w32(ram, mem, dma_obj + 56u, 0u);
}

template <uint32_t Addr>
void hle_h3d_submit_quad_impl(CpuContext& ctx) {
    bool is_stand = false;
    bool is_battle_bg = false;
    bool shifted_pause = false;
    uint32_t saved_x[4] = {};
    const uint32_t vptr = ctx.u32(4); // a0 = 4 x 24-byte H3D vertices {x, y, z, u, v, rgba}
    if (ctx.mem && vptr >= 0x00001000u && vptr + 96u <= EeMemory::MAIN_RAM_SIZE) {
        uint8_t* const __restrict ram = ctx.mem->main_ram();
        float z = 0.0f;
        std::memcpy(&z, ram + vptr + 8u, sizeof(float));
        is_battle_bg = (z >= 384.0f);
        is_stand = (!is_battle_bg && z >= 128.0f);

        // Center battle PAUSE graphic (100x40 at [270..370] x [220..260] in 640x480 space)
        // onto the 848px true-widescreen center (+104.0f -> [374..474]).
        // Fast reject on vertex 0's X coordinate so 99.9% of battle quads skip 7 reads + min/max.
        if (Addr == 0x001042a0u && g_battle_wide_active && !is_stand && !is_battle_bg) {
            float vx0 = 0.0f;
            std::memcpy(&vx0, ram + vptr, sizeof(float));
            if (__builtin_expect(std::fabs(vx0 - 270.0f) < 0.5f || std::fabs(vx0 - 370.0f) < 0.5f, 0)) {
                float vx[4], vy[4];
                for (int i = 0; i < 4; ++i) {
                    const uint32_t off = vptr + static_cast<uint32_t>(i * 24);
                    std::memcpy(&saved_x[i], ram + off, 4);
                    std::memcpy(&vx[i], ram + off, 4);
                    std::memcpy(&vy[i], ram + off + 4u, 4);
                }
                float min_x = std::min({vx[0], vx[1], vx[2], vx[3]});
                float max_x = std::max({vx[0], vx[1], vx[2], vx[3]});
                float min_y = std::min({vy[0], vy[1], vy[2], vy[3]});
                float max_y = std::max({vy[0], vy[1], vy[2], vy[3]});
                if (std::fabs(min_x - 270.0f) < 0.5f && std::fabs(max_x - 370.0f) < 0.5f &&
                    std::fabs(min_y - 220.0f) < 1.0f && std::fabs(max_y - 260.0f) < 1.0f) {
                    constexpr float kPauseShiftX = (kBattleWideVirtW - 640.0f) * 0.5f; // +104.0f
                    for (int i = 0; i < 4; ++i) {
                        float nx = vx[i] + kPauseShiftX;
                        std::memcpy(ram + vptr + static_cast<uint32_t>(i * 24), &nx, 4);
                    }
                    shifted_pause = true;
                }
            }
        }
    }
    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(Addr);
    register_hle_hook(Addr, nullptr, "h3d_submit_quad");
    const bool has_z_tag = (is_stand || is_battle_bg);
    const bool prev_z_active = g_emit_vtx_z_tag_active;
    const uint32_t prev_z_bits = g_emit_vtx_z_tag_bits;
    if (has_z_tag) {
        g_emit_vtx_z_tag_active = true;
        g_emit_vtx_z_tag_bits = is_battle_bg ? 0x44000000u : 0x43800000u; // 512.0f vs 256.0f
    }
    if (s_orig) s_orig(ctx);
    if (has_z_tag) {
        g_emit_vtx_z_tag_active = prev_z_active;
        g_emit_vtx_z_tag_bits = prev_z_bits;
    }
    if (shifted_pause && ctx.mem) {
        uint8_t* const __restrict ram = ctx.mem->main_ram();
        for (int i = 0; i < 4; ++i) {
            std::memcpy(ram + vptr + static_cast<uint32_t>(i * 24), &saved_x[i], 4);
        }
    }
    register_hle_hook(Addr, hle_h3d_submit_quad_impl<Addr>, "h3d_submit_quad");
}

void hle_h3d_submit_quad(CpuContext& ctx)      { hle_h3d_submit_quad_impl<0x001042a0u>(ctx); }
void hle_h3d_submit_quad_zoom(CpuContext& ctx) { hle_h3d_submit_quad_impl<0x00104aa8u>(ctx); }

// Right-align battle enemy HP/HG/FC gauges to the 848px true-widescreen right edge.
// func_0019fd90 initializes each gauge slot: team==0 (ally) X=4, team!=0 (enemy) X=452.
// func_0019fb30 updates gauge positions later: ally X=4, enemy X=452.
// Shifting X=452 -> 660 (+208px = 848 - 640) aligns enemy gauges to [660..844] (4px right margin).
void hle_battle_init_gauge_pos(CpuContext& ctx) {
    uint32_t obj = ctx.u32(4);
    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x0019fd90u);
    register_hle_hook(0x0019fd90u, nullptr, "battle_init_gauge_pos");
    if (s_orig) s_orig(ctx);
    register_hle_hook(0x0019fd90u, hle_battle_init_gauge_pos, "battle_init_gauge_pos");
    if (ctx.mem && obj >= 0x00100000u && obj + 60u <= EeMemory::MAIN_RAM_SIZE) {
        uint32_t gdata = ctx.mem->read32(obj + 56u);
        if (gdata >= 0x00100000u && gdata + 8u <= EeMemory::MAIN_RAM_SIZE) {
            if (ctx.mem->read32(gdata) == 452u) {
                ctx.mem->write32(gdata, 452u + (kBattleWideVirtWU32 - 640u)); // 660
            }
        }
    }
}

void hle_battle_set_gauge_pos(CpuContext& ctx) {
    if (ctx.u32(5) == 452u) {
        ctx.set_u32(5, 452u + (kBattleWideVirtWU32 - 640u)); // 660
    }
    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x0019fb30u);
    register_hle_hook(0x0019fb30u, nullptr, "battle_set_gauge_pos");
    if (s_orig) s_orig(ctx);
    register_hle_hook(0x0019fb30u, hle_battle_set_gauge_pos, "battle_set_gauge_pos");
}

// --- libgraph / VSync HLE ---
void hle_vsync(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    if (g_in_mc_fast_wait && g_mc_fast_wait_skips < 120) {
        ++g_mc_fast_wait_skips;
        g_pending_extra_vsyncs = 0;
        hle_fire_vblank_intc(ctx);
        ctx.set_s32(2, static_cast<int32_t>((g_hle_stats.vsync_count + static_cast<uint64_t>(g_mc_fast_wait_skips)) & 1u));
        return;
    }
    int extra = g_pending_extra_vsyncs;
    g_pending_extra_vsyncs = 0;

    if (g_hle_cfg.ui && ctx.mem) {
        // Handle ADV Turbo Jump fast-forwarding (15/16 frames skip real VSync & GPU draw)
        if (g_hle_cfg.ui->is_adv_jump_active()) {
            AdvJumpStopReason stop_reason = hle_check_adv_jump_stop_reason(ctx.mem);
            if (stop_reason == AdvJumpStopReason::None) {
                uint64_t sig = compute_adv_progress_sig(ctx.mem);
                if (sig == g_adv_jump_last_sig) {
                    ++g_adv_jump_stall_frames;
                    if (g_adv_jump_stall_frames >= 360u) {
                        stop_reason = AdvJumpStopReason::Stalled;
                    }
                } else {
                    g_adv_jump_last_sig = sig;
                    g_adv_jump_stall_frames = 0;
                }
            }
            if (stop_reason != AdvJumpStopReason::None) {
                stop_adv_jump_now(ctx.mem, hle_adv_jump_stop_toast(stop_reason));
            } else {
                ++g_adv_jump_frames;
                if ((g_adv_jump_frames % 16u) != 0u) {
                    if (g_hle_cfg.gs) g_hle_cfg.gs->set_skip_draw(true);
                    hle_fire_vblank_intc(ctx);
                    ctx.set_s32(2, static_cast<int32_t>((g_hle_stats.vsync_count + g_adv_jump_frames) & 1u));
                    return;
                }
                if (g_hle_cfg.gs) g_hle_cfg.gs->set_skip_draw(false);
                g_hle_cfg.ui->show_toast("JUMPING TO NEXT EVENT...", 60);
                extra = 0;
            }
        } else {
            if (g_hle_cfg.gs && g_hle_cfg.gs->skip_draw()) {
                g_hle_cfg.gs->set_skip_draw(false);
            }
            g_adv_jump_frames = 0;
            g_adv_jump_stall_frames = 0;
            g_adv_jump_last_sig = 0;
        }

        if (g_hle_cfg.ui->config().fast_save_screen && hle_is_save_screen_active(ctx.mem)) {
            extra = 0;
        }
        SceneMode scene = SceneMode::Other;
        bool backlog_open = false;
        detect_game_scene(ctx.mem, scene, backlog_open);

        if (scene == SceneMode::Battle) {
            g_event_battle_active = false;
            g_event_battle_miss_frames = 0;
        } else if (g_event_battle_seen_this_frame) {
            g_event_battle_active = true;
            g_event_battle_miss_frames = 0;
        } else if (g_event_battle_active && scene != SceneMode::AdvModal) {
            ++g_event_battle_miss_frames;
            if (g_event_battle_miss_frames >= 2) {
                g_event_battle_active = false;
            }
        }
        g_event_battle_seen_this_frame = false;

        const bool has_adv_bg = hle_has_active_adv_bg(ctx.mem);
        const bool ev_battle =
            g_event_battle_active && !has_adv_bg &&
            scene != SceneMode::Battle && scene != SceneMode::AdvModal;
        g_hle_cfg.ui->set_scene_state(scene, backlog_open, ev_battle);
        g_hle_cfg.ui->tick_frame();
        sync_battle_widescreen_viewport(ctx.mem, scene == SceneMode::Battle || ev_battle);

        DisplayConfig disp = g_hle_cfg.ui->display_config();
        disp.battle_cam_valid = g_battle_cam_valid;
        disp.battle_cam_x = g_battle_cam_x;
        disp.battle_cam_y = g_battle_cam_y;
        if (g_hle_cfg.vif) g_hle_cfg.vif->set_widescreen_width(disp.battle_virt_w);
        if (g_hle_cfg.gs) {
            g_hle_cfg.gs->set_widescreen_width(disp.battle_virt_w);
            if (g_hle_cfg.gs->renderer()) {
                g_hle_cfg.gs->renderer()->set_display_config(disp, g_hle_cfg.ui->config());
            }
        }
    }

    hle_fire_vblank_intc(ctx);
    hle_notify_vsync(extra);
    g_battle_cam_valid = false;
    ctx.set_s32(2, static_cast<int32_t>(g_hle_stats.vsync_count & 1u));
}

} // namespace

// Game-level ADV voice stop (func_0011c3f8 -> func_00111608 -> ADXT_Stop(*(0x002590E8)) + *(0x00515B60)=0).
// Callers in SLPM_659.04:
//   - 0x0018550c (func_001854b8), 0x00185584 (func_00185530), 0x00186810 (func_001867e0):
//       ADV message-window clear / text advance. When voice_continue is ON, suppress these stops so
//       a playing voice continues across unvoiced lines until it finishes naturally or the next voice
//       starts (func_00111480 -> func_00111350 -> ADXT_Stop, or func_001115a0 -> ADXT_StartMem).
//   - 0x00138be0 (scene exit / load / battle / title), 0x00166274 (backlog UI close):
//       Always stop voice normally.
bool hle_should_suppress_adv_voice_stop(bool voice_continue, uint32_t return_addr) {
    if (!voice_continue) return false;
    return return_addr == 0x0018550cu ||
           return_addr == 0x00185584u ||
           return_addr == 0x00186810u;
}

void hle_adv_stop_voice(CpuContext& ctx) {
    const bool voice_continue = (g_hle_cfg.ui != nullptr) && g_hle_cfg.ui->config().voice_continue;
    if (hle_should_suppress_adv_voice_stop(voice_continue, ctx.u32(31))) {
        ++g_hle_stats.hle_call_count;
        return;
    }

    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x0011c3f8u);
    if (s_orig) {
        register_hle_hook(0x0011c3f8u, nullptr, "adv_stop_voice");
        s_orig(ctx);
        register_hle_hook(0x0011c3f8u, hle_adv_stop_voice, "adv_stop_voice");
    register_hle_hook(0x00120700u, hle_boot_logo_step, "boot_logo_step");
    register_hle_hook(0x00122550u, hle_mc_wait_loop, "mc_wait_loop");
        return;
    }

    // Fallback for unit-test binaries linked with empty_func_table.cpp
    if (ctx.mem) {
        uint32_t voice_handle = ctx.mem->read32(0x002590E8u);
        if (g_hle_cfg.audio && voice_handle != 0u) {
            g_hle_cfg.audio->adxt_stop(voice_handle);
        }
        ctx.mem->write16(0x00515B60u, 0u);
    }
    ++g_hle_stats.hle_call_count;
}

// Center battle "OPEN COMBAT" start banner and upper/lower scrolling text bars
// onto the 848px true-widescreen viewport (+104px = (848 - 640) / 2).
// func_001a2210 creates 3 sprites via func_001a0f28(tex, prio, x, y, rect):
//   - Main banner (640x116): x=0 -> 104 ([104..744], centered in 848px)
//   - Upper scrolling text bar (1052x12): x=320 -> 424
//   - Lower scrolling text bar (1052x12): x=-732 -> -628
void hle_battle_open_combat_sprite(CpuContext& ctx) {
    constexpr int32_t kShiftX = static_cast<int32_t>((kBattleWideVirtWU32 - 640u) / 2u); // +104
    const int32_t x = static_cast<int32_t>(ctx.u32(6));
    ctx.set_s32(6, x + kShiftX);
    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x001a0f28u);
    register_hle_hook(0x001a0f28u, nullptr, "battle_open_combat_sprite");
    if (s_orig) s_orig(ctx);
    register_hle_hook(0x001a0f28u, hle_battle_open_combat_sprite, "battle_open_combat_sprite");
}

void hle_battle_open_combat_create(CpuContext& ctx) {
    std::printf("[HLE] Battle OPEN COMBAT centered (+%dpx) at VSync #%lu\n",
                static_cast<int>((kBattleWideVirtWU32 - 640u) / 2u),
                static_cast<unsigned long>(g_hle_stats.vsync_count));
    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x001a2210u);
    register_hle_hook(0x001a2210u, nullptr, "battle_open_combat_create");
    register_hle_hook(0x001a0f28u, hle_battle_open_combat_sprite, "battle_open_combat_sprite");
    if (s_orig) s_orig(ctx);
    register_hle_hook(0x001a0f28u, nullptr, "battle_open_combat_sprite");
    register_hle_hook(0x001a2210u, hle_battle_open_combat_create, "battle_open_combat_create");
}

void hle_set_battle_wide_active_for_test(bool active) {
    g_battle_wide_active = active;
}

// Center ADV/event-battle VoiceMessage effects (LOGIN / LOGOUT / ABORT / FLIP-FLOP / DRAIN / MOVE)
// in 848px true widescreen (+104px = (848 - 640) / 2) and widen the translucent horizontal bar
// and upper/lower flash lines from 640px to 848px.
void hle_voice_msg_draw(CpuContext& ctx) {
    constexpr int32_t kShiftX = static_cast<int32_t>((kBattleWideVirtWU32 - 640u) / 2u); // +104
    const uint32_t self_ptr = ctx.u32(4);
    const bool shift = g_battle_wide_active && ctx.mem &&
                       self_ptr >= 0x00100000u &&
                       self_ptr + 16u < EeMemory::MAIN_RAM_SIZE;
    int32_t saved_x = 0;
    if (shift) {
        saved_x = static_cast<int32_t>(ctx.mem->read32(self_ptr + 12u));
        ctx.mem->write32(self_ptr + 12u, static_cast<uint32_t>(saved_x + kShiftX));
    }

    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x0018a5c0u);
    register_hle_hook(0x0018a5c0u, nullptr, "voice_msg_draw");
    if (s_orig) s_orig(ctx);
    register_hle_hook(0x0018a5c0u, hle_voice_msg_draw, "voice_msg_draw");

    if (shift) {
        ctx.mem->write32(self_ptr + 12u, static_cast<uint32_t>(saved_x));
    }
}

void hle_voice_msg_bar_rect(CpuContext& ctx) {
    if (ctx.u32(7) == 640u) {
        ctx.set_u32(7, kBattleWideVirtWU32); // 848
    }
    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x00188090u);
    register_hle_hook(0x00188090u, nullptr, "voice_msg_bar_rect");
    if (s_orig) s_orig(ctx);
    register_hle_hook(0x00188090u, hle_voice_msg_bar_rect, "voice_msg_bar_rect");
}

void hle_voice_msg_ani_draw(CpuContext& ctx) {
    constexpr int32_t kShiftX = static_cast<int32_t>((kBattleWideVirtWU32 - 640u) / 2u); // +104
    const int32_t x = static_cast<int32_t>(ctx.u32(6));
    ctx.set_s32(6, x + kShiftX);
    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x00132ae8u);
    register_hle_hook(0x00132ae8u, nullptr, "voice_msg_ani_draw");
    if (s_orig) s_orig(ctx);
    register_hle_hook(0x00132ae8u, hle_voice_msg_ani_draw, "voice_msg_ani_draw");
}

void hle_voice_msg_flash_line_init(CpuContext& ctx) {
    uint32_t patched_addrs[8];
    int patched_count = 0;
    const uint32_t params = ctx.u32(5);
    if (ctx.mem && params >= 0x00100000u && params + 92u < EeMemory::MAIN_RAM_SIZE) {
        const uint32_t pts = ctx.mem->read32(params + 88u);
        if (pts >= 0x00100000u && pts + 64u < EeMemory::MAIN_RAM_SIZE) {
            for (int i = 0; i < 8; ++i) {
                const uint32_t addr = pts + static_cast<uint32_t>(i * 8);
                const int32_t px = static_cast<int32_t>(ctx.mem->read32(addr));
                if (px == -1) break;
                if (px == 640) {
                    ctx.mem->write32(addr, kBattleWideVirtWU32);
                    patched_addrs[patched_count++] = addr;
                }
            }
        }
    }

    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x0015ec28u);
    register_hle_hook(0x0015ec28u, nullptr, "voice_msg_flash_line_init");
    if (s_orig) s_orig(ctx);
    register_hle_hook(0x0015ec28u, hle_voice_msg_flash_line_init, "voice_msg_flash_line_init");

    for (int i = 0; i < patched_count; ++i) {
        ctx.mem->write32(patched_addrs[i], 640u);
    }
}

void hle_voice_msg_ctrl_init(CpuContext& ctx) {
    const bool wide = g_battle_wide_active && (ctx.mem != nullptr);
    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x0018a920u);
    register_hle_hook(0x0018a920u, nullptr, "voice_msg_ctrl_init");
    if (wide) {
        register_hle_hook(0x0015ec28u, hle_voice_msg_flash_line_init, "voice_msg_flash_line_init");
    }
    if (s_orig) s_orig(ctx);
    if (wide) {
        register_hle_hook(0x0015ec28u, nullptr, "voice_msg_flash_line_init");
    }
    register_hle_hook(0x0018a920u, hle_voice_msg_ctrl_init, "voice_msg_ctrl_init");
}

void hle_voice_msg_ctrl_draw(CpuContext& ctx) {
    constexpr uint32_t kTextXAddr = 0x003b5a84u; // 220.0f in SLPM_659.04 .rodata
    constexpr float kShiftXF = (kBattleWideVirtW - 640.0f) * 0.5f; // +104.0f
    const bool wide = g_battle_wide_active && (ctx.mem != nullptr);

    uint32_t saved_x_bits = 0u;
    if (wide) {
        saved_x_bits = ctx.mem->read32(kTextXAddr);
        float orig_x = 0.0f;
        std::memcpy(&orig_x, &saved_x_bits, sizeof(float));
        float shifted_x = orig_x + kShiftXF;
        uint32_t shifted_bits = 0u;
        std::memcpy(&shifted_bits, &shifted_x, sizeof(float));
        ctx.mem->write32(kTextXAddr, shifted_bits);
    }

    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x0018af90u);
    register_hle_hook(0x0018af90u, nullptr, "voice_msg_ctrl_draw");
    if (wide) {
        register_hle_hook(0x00188090u, hle_voice_msg_bar_rect, "voice_msg_bar_rect");
        register_hle_hook(0x00132ae8u, hle_voice_msg_ani_draw, "voice_msg_ani_draw");
    }
    if (s_orig) s_orig(ctx);
    if (wide) {
        register_hle_hook(0x00132ae8u, nullptr, "voice_msg_ani_draw");
        register_hle_hook(0x00188090u, nullptr, "voice_msg_bar_rect");
        ctx.mem->write32(kTextXAddr, saved_x_bits);
    }
    register_hle_hook(0x0018af90u, hle_voice_msg_ctrl_draw, "voice_msg_ctrl_draw");
}

void hle_notify_event_battle_map_drawn(EeMemory* mem) {
    if (!mem) return;
    if (mem->read32(0x00299c44u) != 0u) return; // Full battle is already handled via in_battle
    uint32_t mgr = mem->read32(0x00343420u);
    if (mgr < 0x00100000u || mgr >= EeMemory::MAIN_RAM_SIZE - 128u) return;
    uint32_t vp = mem->read32(mgr + 56u);
    if (vp < 0x00100000u || vp >= EeMemory::MAIN_RAM_SIZE - 300u) return;
    if (mem->read32(vp + 20u) != 480u) return; // Ignore 304px equipment preview

    g_event_battle_seen_this_frame = true;
    if (!g_event_battle_active) {
        g_adv_rewind.clear();
    }
    g_event_battle_active = true;
    g_event_battle_miss_frames = 0;

    // Immediately expand viewport & H3D cull constants when the 2D battle map is visible.
    // When a full-screen 640x480 ADV background / event CG still (kBgObjPtr) is drawn over
    // the event battle, temporarily suspend 848px event-battle transform so the still renders
    // with the user's ADV display mode (16:9 full-screen or centered 4:3) instead of being
    // left-aligned at 4:3 with the 2D map exposed on the right.
    const bool has_adv_bg = hle_has_active_adv_bg(mem);
    const bool want_ev_wide = !has_adv_bg;
    sync_battle_widescreen_viewport(mem, want_ev_wide);
    const float target_w = want_ev_wide ? kBattleWideVirtW : 640.0f;
    if (g_hle_cfg.vif) g_hle_cfg.vif->set_widescreen_width(target_w);
    if (g_hle_cfg.gs)  g_hle_cfg.gs->set_widescreen_width(target_w);
    if (g_hle_cfg.ui && g_hle_cfg.ui->display_config().event_battle_active != want_ev_wide) {
        g_frame_disp_synced = false;
        hle_sync_display_config_before_draw(mem);
    }
}

bool hle_is_save_screen_active(EeMemory* mem) {
    if (!mem) return false;
    // 1. Save/Load menu controller (CSaveMenuControler @ 0x002e290c)
    uint32_t save_ctrl = mem->read32(0x002e290cu);
    if (save_ctrl >= 0x00100000u && save_ctrl < EeMemory::MAIN_RAM_SIZE) {
        return true;
    }
    // 2. Standalone save/MC message dialog (0x002e2950, e.g. system save after config/clear)
    uint32_t mc_dlg = mem->read32(0x002e2950u);
    if (mc_dlg >= 0x00100000u && mc_dlg < EeMemory::MAIN_RAM_SIZE) {
        return true;
    }
    // 3. Boot memory card check & system data load sequence (func_00120700, before boot_done @ 0x00256180)
    //    Exclude company logos (states 6..15) so logo pacing remains normal while MC check/load runs at 2x.
    if (mem->read32(0x00256180u) == 0u) {
        uint16_t boot_st = mem->read16(0x005194C8u);
        if (boot_st <= 5u || (boot_st >= 16u && boot_st <= 33u)) {
            return true;
        }
    }
    return false;
}

void hle_mc_wait_loop(CpuContext& ctx) {
    const bool fast = (g_hle_cfg.ui != nullptr) && g_hle_cfg.ui->config().fast_save_screen;
    const bool prev_fast = g_in_mc_fast_wait;
    const int  prev_skips = g_mc_fast_wait_skips;
    if (fast) {
        g_in_mc_fast_wait = true;
        g_mc_fast_wait_skips = 0;
    }

    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x00122550u);
    register_hle_hook(0x00122550u, nullptr, "mc_wait_loop");
    if (s_orig) s_orig(ctx);
    register_hle_hook(0x00122550u, hle_mc_wait_loop, "mc_wait_loop");

    g_in_mc_fast_wait = prev_fast;
    g_mc_fast_wait_skips = prev_skips;
}

bool hle_try_skip_boot_logo_state(EeMemory* mem, uint16_t newly_pressed) {
    if (!mem) return false;
    if ((newly_pressed & (PS2_BTN_CIRCLE | PS2_BTN_CROSS)) == 0u) return false;

    constexpr uint32_t kLogoStateAddr   = 0x005194C8u; // uint16_t (0x00520000 - 27448)
    constexpr uint32_t kLogoWhiteBgAddr = 0x005194CAu; // uint16_t (0x00520000 - 27446)
    constexpr uint32_t kLogoAlphaAddr   = 0x005194D0u; // float    (0x00520000 - 27440)

    const uint16_t st = mem->read16(kLogoStateAddr);
    if (st >= 7u && st <= 9u) {
        // Logo 1 (CRI ADX): jump to end of fade-out (state 9, alpha=0) so func_00120700 loads Logo 2 (Alchemist)
        mem->write16(kLogoWhiteBgAddr, 1u);
        mem->write32(kLogoAlphaAddr, 0u);
        mem->write16(kLogoStateAddr, 9u);
        return true;
    }
    if (st >= 10u && st <= 12u) {
        // Logo 2 (Alchemist): jump to end of fade-out (state 12, alpha=0) so func_00120700 loads Logo 3 (GIGA)
        mem->write32(kLogoAlphaAddr, 0u);
        mem->write16(kLogoStateAddr, 12u);
        return true;
    }
    if (st >= 13u && st <= 15u) {
        // Logo 3 (GIGA): jump to end of fade-out (state 15, alpha=0) so func_00120700 frees slot 9 & enters state 34
        mem->write16(kLogoWhiteBgAddr, 0u);
        mem->write32(kLogoAlphaAddr, 0u);
        mem->write16(kLogoStateAddr, 15u);
        return true;
    }
    return false;
}

void hle_boot_logo_step(CpuContext& ctx) {
    if (ctx.mem && g_hle_cfg.input) {
        g_hle_cfg.input->poll();
        const uint16_t raw = g_hle_cfg.input->get_pad(0).buttons;
        const bool overlay_open = g_hle_cfg.ui && g_hle_cfg.ui->is_any_overlay_open();
        const uint16_t newly_pressed = overlay_open ? 0u : static_cast<uint16_t>(raw & ~g_prev_boot_logo_buttons);
        g_prev_boot_logo_buttons = raw;
        if (hle_try_skip_boot_logo_state(ctx.mem, newly_pressed)) {
            std::printf("[HLE] Boot logo skipped at VSync #%lu\n",
                        static_cast<unsigned long>(g_hle_stats.vsync_count));
        }
    }

    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x00120700u);
    register_hle_hook(0x00120700u, nullptr, "boot_logo_step");
    if (s_orig) s_orig(ctx);
    register_hle_hook(0x00120700u, hle_boot_logo_step, "boot_logo_step");
}

void hle_set_battle_camera(int32_t cam_x, int32_t cam_y) {
    g_battle_cam_valid = true;
    g_battle_cam_x = cam_x;
    g_battle_cam_y = cam_y;
}

void hle_sync_display_config_before_draw(EeMemory* mem) {
    if (g_frame_disp_synced || !mem || !g_hle_cfg.ui) return;
    g_frame_disp_synced = true;

    SceneMode scene = SceneMode::Other;
    bool backlog_open = false;
    detect_game_scene(mem, scene, backlog_open);

    const bool has_adv_bg = hle_has_active_adv_bg(mem);
    const bool ev_battle =
        g_event_battle_active && !has_adv_bg &&
        scene != SceneMode::Battle && scene != SceneMode::AdvModal;
    g_hle_cfg.ui->set_scene_state(scene, backlog_open, ev_battle);
    sync_battle_widescreen_viewport(mem, scene == SceneMode::Battle || ev_battle);

    DisplayConfig disp = g_hle_cfg.ui->display_config();
    disp.battle_cam_valid = g_battle_cam_valid;
    disp.battle_cam_x = g_battle_cam_x;
    disp.battle_cam_y = g_battle_cam_y;
    if (g_hle_cfg.vif) g_hle_cfg.vif->set_widescreen_width(disp.battle_virt_w);
    if (g_hle_cfg.gs) {
        g_hle_cfg.gs->set_widescreen_width(disp.battle_virt_w);
        if (g_hle_cfg.gs->renderer()) {
            g_hle_cfg.gs->renderer()->set_display_config(disp, g_hle_cfg.ui->config());
        }
    }
}

namespace {

// Play the battle combo-limit error SE (func_0012efe0(5, 0) -> SE.MSH se_id=12 "BEEP")
// when rewind or backlog jump is invoked in a disabled scene (e.g. ADV event battle).
void play_event_battle_disabled_se(CpuContext& ctx) {
    CpuContext sub = ctx;
    sub.set_u32(4, adv_addr::kBatSeComboLimit);
    sub.set_u32(5, 0u);
    sub.set_u32(31, 0u);
    dispatch_indirect_call(sub, adv_addr::kFuncPlayBatSe);
}

// --- libpad HLE ---
void hle_scePadGetState(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    ctx.set_s32(2, 6); // scePadStateStable
}

void hle_scePadRead(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    int32_t  port  = ctx.s32(4);
    uint32_t rdata = ctx.u32(6); // (port, slot, rdata)

    PadState ps{};
    TouchState ts{};
    if (g_hle_cfg.input) {
        g_hle_cfg.input->poll();
        ps = g_hle_cfg.input->get_pad(port);
        if (port == 0) {
            ts = g_hle_cfg.input->get_touch();
        }
    }

    if (port == 0 && g_hle_cfg.ui && ctx.mem) {
        // Capture any dialogue snapshot scheduled during the previous frame's script step
        // now that func_00160d68 and all window/save_obj fields are finalized.
        g_adv_rewind.snap_open_windows_if_needed(ctx);
        if (!g_event_battle_active) {
            g_adv_rewind.flush_pending_capture(ctx);
        }

        SceneMode scene = SceneMode::Other;
        bool backlog_open = false;
        detect_game_scene(ctx.mem, scene, backlog_open);
        const bool has_adv_bg = hle_has_active_adv_bg(ctx.mem);
        const bool ev_battle =
            g_event_battle_active && !has_adv_bg &&
            scene != SceneMode::Battle && scene != SceneMode::AdvModal;
        g_hle_cfg.ui->set_scene_state(scene, backlog_open, ev_battle);

        const uint16_t raw_buttons = ps.buttons;
        const bool was_overlay_open = g_hle_cfg.ui->is_any_overlay_open();
        const bool was_jump_active = g_hle_cfg.ui->is_adv_jump_active();
        ps.buttons = g_hle_cfg.ui->process_pad_input(raw_buttons);

        // Allow touch tap to cancel an active turbo jump when touch controls are enabled
        const bool touch_active = (ts.count >= 1 && ts.points[0].active);
        if (g_hle_cfg.ui->is_adv_jump_active() && g_hle_cfg.ui->config().touch_enabled &&
            touch_active && !g_prev_jump_touch_active) {
            stop_adv_jump_now(ctx.mem, "JUMP CANCELLED");
            ps.buttons = 0;
        }
        g_prev_jump_touch_active = touch_active;

        // If turbo jump is active, immediately verify stop conditions before feeding injected R1/CIRCLE
        // so choices, setup menus, or battle start never receive leaked skip/confirm inputs.
        if (g_hle_cfg.ui->is_adv_jump_active()) {
            AdvJumpStopReason stop_reason = hle_check_adv_jump_stop_reason(ctx.mem);
            if (stop_reason != AdvJumpStopReason::None) {
                stop_adv_jump_now(ctx.mem, hle_adv_jump_stop_toast(stop_reason));
                ps.buttons = 0;
            }
        } else if (was_jump_active) {
            if (g_hle_cfg.gs) g_hle_cfg.gs->set_skip_draw(false);
            g_adv_jump_frames = 0;
            g_adv_jump_stall_frames = 0;
            g_adv_jump_last_sig = 0;
        }

        // Keep weapon development chart snapshot synchronized with live EE RAM while chart is open
        if (g_hle_cfg.ui->is_chart_open()) {
            WeaponChartSnapshot snap;
            global_weapon_chart_data().read_runtime_snapshot(ctx.mem, snap);
            g_hle_cfg.ui->set_weapon_chart_snapshot(snap);
        }
        // Keep Force Crash list snapshot synchronized with live EE RAM while FC list is open
        if (g_hle_cfg.ui->is_fc_list_open()) {
            ForceCrashSnapshot snap;
            global_force_crash_list_data().read_runtime_snapshot(ctx.mem, snap);
            g_hle_cfg.ui->set_fc_list_snapshot(snap);
        }

        // Handle completion of backlog-jump confirmation dialog
        int confirmed_jump_idx = -1;
        ConfirmResult confirm_res = g_hle_cfg.ui->consume_confirm_result(&confirmed_jump_idx);
        if (confirm_res == ConfirmResult::Confirmed && confirmed_jump_idx >= 0) {
            if (g_event_battle_active) {
                play_event_battle_disabled_se(ctx);
                g_hle_cfg.ui->show_toast("NOT AVAILABLE IN EVENT BATTLE", 60);
            } else {
                g_hle_cfg.ui->cancel_adv_skip();
                if (g_hle_cfg.touch) g_hle_cfg.touch->cancel_skip();
                if (g_adv_rewind.restore_by_backlog_index(ctx, confirmed_jump_idx)) {
                    g_hle_cfg.ui->show_toast("JUMPED TO SELECTED SCENE", 60);
                } else {
                    g_hle_cfg.ui->show_toast("CANNOT JUMP TO THIS SCENE", 60);
                }
            }
            ps.buttons = 0;
            g_prev_adv_raw_buttons = raw_buttons;
        } else if (confirm_res == ConfirmResult::Cancelled) {
            ps.buttons = 0;
            g_prev_adv_raw_buttons = raw_buttons;
        } else if (was_overlay_open || g_hle_cfg.ui->is_any_overlay_open() ||
                   was_jump_active || g_hle_cfg.ui->is_adv_jump_active()) {
            // Track raw buttons while overlay or turbo jump is active so releasing/cancelling
            // doesn't false-trigger ADV shortcuts (e.g., CROSS rewind or L1 backlog).
            g_prev_adv_raw_buttons = raw_buttons;
        } else {
            const uint16_t newly_pressed = static_cast<uint16_t>(raw_buttons & ~g_prev_adv_raw_buttons);
            g_prev_adv_raw_buttons = raw_buttons;

            if (!(raw_buttons & PS2_BTN_CROSS)) {
                g_suppress_cross_until_release = false;
            }

            // Emit any active multi-frame CROSS pulse used to close backlog via L1 toggle
            if (g_backlog_close_pulse_frames > 0) {
                if (backlog_open) {
                    ps.buttons |= PS2_BTN_CROSS;
                }
                --g_backlog_close_pulse_frames;
            }

            const bool l1_combo_held = (raw_buttons & (PS2_BTN_R1 | PS2_BTN_SELECT)) != 0;
            const bool adv_choice = AdvRewindManager::is_adv_choice_active(ctx.mem);

            if (backlog_open) {
                // Backlog screen:
                // - SQUARE: Open jump confirmation dialog for highlighted backlog line (pure ADV only;
                //           play combo-limit error SE & toast in event-battle scenes)
                // - L1: Close backlog (toggle behavior)
                if (newly_pressed & PS2_BTN_SQUARE) {
                    int sel_idx = AdvRewindManager::get_selected_backlog_index(ctx.mem);
                    if (sel_idx >= 0) {
                        if (g_event_battle_active) {
                            play_event_battle_disabled_se(ctx);
                            g_hle_cfg.ui->show_toast("NOT AVAILABLE IN EVENT BATTLE", 60);
                        } else if (g_adv_rewind.can_jump_to_backlog_index(sel_idx)) {
                            g_hle_cfg.ui->open_jump_confirm(sel_idx);
                        } else {
                            g_hle_cfg.ui->show_toast("HISTORY LIMIT REACHED (MAX 100)", 60);
                        }
                    }
                    ps.buttons &= static_cast<uint16_t>(~PS2_BTN_SQUARE);
                } else if ((newly_pressed & PS2_BTN_L1) && !l1_combo_held) {
                    ps.buttons &= static_cast<uint16_t>(~PS2_BTN_L1);
                    ps.buttons |= PS2_BTN_CROSS;
                    g_backlog_close_pulse_frames = 2; // 3 frames total so 30Hz game logic catches it
                }
            } else if (scene == SceneMode::AdvNormal) {
                const uint32_t cur_main_st = ctx.mem->read32(adv_addr::kMainState);
                if (cur_main_st == 8u || cur_main_st == 9u) {
                    // Wait until snapshot load transition (main_st 8 -> 9 -> 0) completes
                    ps.buttons &= static_cast<uint16_t>(~(PS2_BTN_L1 | PS2_BTN_CROSS));
                } else if ((newly_pressed & PS2_BTN_L1) && !l1_combo_held) {
                    g_hle_cfg.ui->cancel_adv_skip();
                    if (g_hle_cfg.touch) g_hle_cfg.touch->cancel_skip();
                    if (!(raw_buttons & PS2_BTN_R1)) {
                        ps.buttons &= static_cast<uint16_t>(~PS2_BTN_R1);
                    }
                    trigger_adv_menu_item(ctx, 3); // Menu item id=3: BACK LOG
                    ps.buttons &= static_cast<uint16_t>(~PS2_BTN_L1);
                } else if ((raw_buttons & PS2_BTN_L1) && !l1_combo_held) {
                    // Suppress native L1 behavior while L1 is held in ADV (including event-battle scenes)
                    ps.buttons &= static_cast<uint16_t>(~PS2_BTN_L1);
                } else if (newly_pressed & PS2_BTN_CROSS) {
                    if (ev_battle) {
                        play_event_battle_disabled_se(ctx);
                        g_hle_cfg.ui->show_toast("NOT AVAILABLE IN EVENT BATTLE", 60);
                    } else {
                        g_hle_cfg.ui->cancel_adv_skip();
                        if (g_hle_cfg.touch) g_hle_cfg.touch->cancel_skip();
                        if (!(raw_buttons & PS2_BTN_R1)) {
                            ps.buttons &= static_cast<uint16_t>(~PS2_BTN_R1);
                        }
                        if (g_adv_rewind.can_rewind()) {
                            g_adv_rewind.restore_by_backlog_index(ctx, 1);
                            g_hle_cfg.ui->show_toast("REWIND", 45);
                        } else {
                            ctx.mem->write8(adv_addr::kSkipToggleFlag, 0u);
                            ctx.mem->write8(adv_addr::kAutoToggleFlag, 0u);
                            g_hle_cfg.ui->show_toast("NO PREVIOUS LINE", 45);
                        }
                    }
                    g_suppress_cross_until_release = true;
                    ps.buttons &= static_cast<uint16_t>(~PS2_BTN_CROSS);
                }
            } else if (adv_choice) {
                // ADV choice prompt:
                // - CROSS: Rewind to the previous dialogue line before the choice (pure ADV only;
                //          play combo-limit error SE & toast in event-battle scenes)
                if (newly_pressed & PS2_BTN_CROSS) {
                    if (g_event_battle_active) {
                        play_event_battle_disabled_se(ctx);
                        g_hle_cfg.ui->show_toast("NOT AVAILABLE IN EVENT BATTLE", 60);
                    } else {
                        g_hle_cfg.ui->cancel_adv_skip();
                        if (g_hle_cfg.touch) g_hle_cfg.touch->cancel_skip();
                        int target_idx = g_adv_rewind.can_rewind() ? 1 : (g_adv_rewind.count() >= 1u ? 0 : -1);
                        if (target_idx >= 0 && g_adv_rewind.restore_by_backlog_index(ctx, target_idx)) {
                            g_hle_cfg.ui->show_toast("REWIND", 45);
                        } else {
                            g_hle_cfg.ui->show_toast("NO PREVIOUS LINE", 45);
                        }
                    }
                    g_suppress_cross_until_release = true;
                    ps.buttons &= static_cast<uint16_t>(~PS2_BTN_CROSS);
                }
            }

            if (g_suppress_cross_until_release) {
                ps.buttons &= static_cast<uint16_t>(~PS2_BTN_CROSS);
            }
        }

        if (!g_hle_cfg.ui->is_any_overlay_open() && !g_hle_cfg.ui->is_adv_jump_active() &&
            !was_jump_active && g_hle_cfg.touch) {
            const bool was_skip = g_hle_cfg.ui->is_adv_skip_active();
            g_hle_cfg.touch->set_skip_active(was_skip);
            TouchAction ta = g_hle_cfg.touch->update(
                ts, scene, backlog_open, g_hle_cfg.ui->config().touch_enabled);
            const bool now_skip = g_hle_cfg.touch->is_skip_active();
            g_hle_cfg.ui->set_adv_skip_active(now_skip);
            if (was_skip && !now_skip && !(raw_buttons & PS2_BTN_R1)) {
                ps.buttons &= static_cast<uint16_t>(~PS2_BTN_R1);
            }
            if (ta.request_toggle_adv_display) {
                g_hle_cfg.ui->toggle_adv_display_mode();
            }
            if (ta.request_open_backlog && scene == SceneMode::AdvNormal) {
                trigger_adv_menu_item(ctx, 3); // Menu item id=3: BACK LOG
            }
            if (ta.request_hide_window && scene == SceneMode::AdvNormal) {
                trigger_adv_menu_item(ctx, 0); // Menu item id=0: VIEW SCREEN (Hide Message Window)
            }
            if (ta.request_show_window && scene == SceneMode::AdvHideWindow) {
                ps.buttons |= PS2_BTN_CIRCLE; // Native VIEW SCREEN (menu_st==4) restore via pad button
            }
            if (!ta.toast_msg.empty()) {
                g_hle_cfg.ui->show_toast(ta.toast_msg, 60);
            }
            ps.buttons |= ta.injected_buttons;
        }
    }

    // Optional headless auto-input script (--auto-input) for automated gameplay verification
    if (g_hle_cfg.auto_input && port == 0) {
        uint64_t f = g_hle_stats.vsync_count;
        if (f >= 680 && f < 685) {
            ps.buttons |= PS2_BTN_START;  // Title: Press Start
        } else if (f >= 740 && f < 745) {
            ps.buttons |= PS2_BTN_CIRCLE; // Main menu: Select NEW GAME
        } else if (f >= 820 && f < 825) {
            ps.buttons |= PS2_BTN_CIRCLE; // Confirm / Advance ADV
        } else if (f >= 900 && (f % 45) < 4) {
            ps.buttons |= PS2_BTN_CIRCLE; // Advance ADV dialogue
        }
    }

    // PS2 DualShock 2 buttons are active-low (0 = pressed, 1 = released)
    uint16_t inv = static_cast<uint16_t>(~ps.buttons);
    uint8_t btn_lo = static_cast<uint8_t>(inv & 0xFFu);
    uint8_t btn_hi = static_cast<uint8_t>((inv >> 8) & 0xFFu);

    if (rdata != 0) {
        for (uint32_t i = 0; i < 32; ++i) ctx.mem->write8(rdata + i, 0);
        ctx.mem->write8(rdata + 0, 0x00); // OK
        ctx.mem->write8(rdata + 1, 0x73); // DualShock 2 (analog)
        ctx.mem->write8(rdata + 2, btn_lo);
        ctx.mem->write8(rdata + 3, btn_hi);
        ctx.mem->write8(rdata + 4, ps.rx);
        ctx.mem->write8(rdata + 5, ps.ry);
        ctx.mem->write8(rdata + 6, ps.lx);
        ctx.mem->write8(rdata + 7, ps.ly);
    }
    ctx.set_s32(2, 32);
}

// --- libmpeg / game_play_movie (0x001039f8) ---
void hle_game_play_movie(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    if (g_hle_cfg.ui && g_hle_cfg.ui->is_adv_jump_active()) {
        stop_adv_jump_now(ctx.mem, hle_adv_jump_stop_toast(AdvJumpStopReason::Movie));
    }
    int16_t movie_id = static_cast<int16_t>(ctx.u32(4) & 0xFFFFu);
    std::string movie_name;
    if (ctx.mem && movie_id >= 0 && movie_id < 16) {
        constexpr uint32_t kMovieTableAddr = 0x00250000u + 25064u; // 0x002561E8
        uint32_t str_ptr = ctx.mem->read32(kMovieTableAddr + static_cast<uint32_t>(movie_id) * 4u);
        if (str_ptr != 0) {
            movie_name = ctx.mem->read_cstr(str_ptr, 128);
        }
    }
    if (movie_name.empty()) {
        std::printf("[HLE] game_play_movie(id=%d): empty movie name, skipping.\n", movie_id);
        ctx.set_s32(2, 0);
        return;
    }

    // In automated headless runs (max_vsync > 0), skip long movie playback so CI/regression runs stay fast.
    if (g_hle_cfg.max_vsync > 0) {
        std::printf("[HLE] game_play_movie(id=%d, '%s'): skipped in headless max_vsync mode.\n",
                    movie_id, movie_name.c_str());
        ctx.set_s32(2, 0);
        return;
    }

    if (g_hle_cfg.vif) {
        g_hle_cfg.vif->wait_dma_idle();
    }
    IRenderer* ren = g_hle_cfg.gs ? g_hle_cfg.gs->renderer() : nullptr;
    play_pss_movie(g_disc_fs, movie_name, ren, g_hle_cfg.input, g_hle_cfg.audio, 0, true);
    ctx.set_s32(2, 0);
}

void hle_mpeg_skip(CpuContext& ctx) {
    ++g_hle_stats.hle_call_count;
    ctx.set_s32(2, 0);
}

} // namespace

float compute_fc_gauge_glow_pulse(uint64_t frame_index) {
    constexpr float kTwoPi = 6.28318530717958647692f;
    constexpr uint64_t kPeriodFrames = 36u; // ~1.2s at 30Hz battle logic
    const float phase = static_cast<float>(frame_index % kPeriodFrames) * (kTwoPi / static_cast<float>(kPeriodFrames));
    const float wave = 0.5f - 0.5f * std::cos(phase); // 0.0 -> 1.0 -> 0.0
    return 0.25f + 0.75f * wave;
}

bool read_battle_gauge_fc_info(EeMemory* mem, uint32_t gauge_obj,
                               int32_t& out_x, int32_t& out_y, int16_t& out_fc_val) {
    if (!mem || gauge_obj < 0x00100000u || gauge_obj + 60u > EeMemory::MAIN_RAM_SIZE) {
        return false;
    }
    const uint32_t gdata = mem->read32(gauge_obj + 56u);
    if (gdata < 0x00100000u || gdata + 44u > EeMemory::MAIN_RAM_SIZE) {
        return false;
    }
    const uint32_t unit_obj = mem->read32(gdata + 40u);
    if (unit_obj < 0x00100000u || unit_obj + 60u > EeMemory::MAIN_RAM_SIZE) {
        return false;
    }
    const uint32_t udata = mem->read32(unit_obj + 56u);
    if (udata < 0x00100000u || udata + 60u > EeMemory::MAIN_RAM_SIZE) {
        return false;
    }
    out_x = static_cast<int32_t>(mem->read32(gdata + 0u));
    out_y = static_cast<int32_t>(mem->read32(gdata + 4u));
    out_fc_val = static_cast<int16_t>(mem->read16(udata + 58u));
    return true;
}

int16_t read_battle_gauge_tex_id(EeMemory* mem) {
    if (!mem) return -1;
    // Matches func_0019fea0: idx = *(uint32_t*)0x0030fe78, entry = 0x00285b08 + idx * 44, tex_id = *(int16_t*)(entry + 2)
    const uint32_t tex_idx = mem->read32(0x0030fe78u);
    if (tex_idx > 4096u) return -1;
    const uint32_t entry_addr = 0x00285b08u + tex_idx * 44u;
    if (entry_addr + 4u > EeMemory::MAIN_RAM_SIZE) return -1;
    return static_cast<int16_t>(mem->read16(entry_addr + 2u));
}

// Wrap func_0019fea0 (battle unit gauge renderer) to overlay a shape-fitted additive
// pulse glow using the FC gauge's own full-bar sprite (u=[244..255], v=[336..368])
// whenever a unit's FC gauge is full (>= 10000), covering both player/ally and enemy units.
void hle_battle_draw_gauge(CpuContext& ctx) {
    const uint32_t gauge_obj = ctx.u32(4);
    const uint64_t saved_ra = ctx.u64(31);

    static RecompFunc s_orig = nullptr;
    if (!s_orig) s_orig = lookup_recomp_func(0x0019fea0u);
    register_hle_hook(0x0019fea0u, nullptr, "battle_draw_gauge");
    if (s_orig) s_orig(ctx);
    register_hle_hook(0x0019fea0u, hle_battle_draw_gauge, "battle_draw_gauge");

    int32_t gx = 0;
    int32_t gy = 0;
    int16_t fc_val = 0;
    const int16_t tex_id = read_battle_gauge_tex_id(ctx.mem);
    if (tex_id >= 0 && read_battle_gauge_fc_info(ctx.mem, gauge_obj, gx, gy, fc_val) &&
        fc_val >= kBattleFcGaugeMax) {
        static RecompFunc s_set_color   = nullptr;
        static RecompFunc s_reset_color = nullptr;
        static RecompFunc s_set_scale   = nullptr;
        static RecompFunc s_draw_sprite = nullptr;
        if (!s_set_color)   s_set_color   = lookup_recomp_func(0x0010b6b8u);
        if (!s_reset_color) s_reset_color = lookup_recomp_func(0x0010b780u);
        if (!s_set_scale)   s_set_scale   = lookup_recomp_func(0x0010bfb0u);
        if (!s_draw_sprite) s_draw_sprite = lookup_recomp_func(0x0011d078u);

        auto call_guest = [&](RecompFunc fn, uint32_t addr) {
            if (fn) {
                fn(ctx);
            } else {
                try_invoke_hle(ctx, addr);
            }
        };

        const uint32_t saved_sp = ctx.u32(29);
        if (saved_sp >= 0x00100020u && saved_sp <= EeMemory::MAIN_RAM_SIZE &&
            ((s_set_color && s_reset_color && s_set_scale && s_draw_sprite) || !s_orig)) {
            // Stage full FC bar UV rect {244, 336, 255, 368} on guest stack so the additive
            // glow inherits the exact tapered silhouette (narrow bottom, wide top) of the FC gauge.
            const uint32_t rect_sp = saved_sp - 16u;
            ctx.set_u32(29, rect_sp);
            ctx.mem->write16(rect_sp + 0u, 244u);
            ctx.mem->write16(rect_sp + 2u, 336u);
            ctx.mem->write16(rect_sp + 4u, 255u);
            ctx.mem->write16(rect_sp + 6u, 368u);

            const int32_t fc_x = gx + 169;
            const int32_t fc_y = gy + 4;
            const float pulse = compute_fc_gauge_glow_pulse(g_hle_stats.vsync_count);

            ctx.f[12].f = 1.0f;
            ctx.f[13].f = 1.0f;
            call_guest(s_set_scale, 0x0010bfb0u);

            auto emit_glow_sprite = [&](int32_t x, int32_t y, float a, float r, float g, float b) {
                ctx.f[12].f = a;
                ctx.f[13].f = r;
                ctx.f[14].f = g;
                ctx.f[15].f = b;
                call_guest(s_set_color, 0x0010b6b8u);

                ctx.set_s32(4, tex_id);
                ctx.set_s32(5, x);
                ctx.set_s32(6, y);
                ctx.set_u32(7, 0u);       // flip_flags = 0
                ctx.set_u32(8, rect_sp);  // UV rect {244, 336, 255, 368}
                ctx.set_u32(9, 1u);       // H3D additive blend (Cs * As + Cd)
                ctx.f[12].f = 0.0f;       // z_offset = 0
                call_guest(s_draw_sprite, 0x0011d078u);
            };

            // Subtle 1px silhouette-conforming outer glow (4 cardinal offsets)
            const float halo_a = pulse * 0.14f;
            emit_glow_sprite(fc_x - 1, fc_y,     halo_a, 0.85f, 0.96f, 1.00f);
            emit_glow_sprite(fc_x + 1, fc_y,     halo_a, 0.85f, 0.96f, 1.00f);
            emit_glow_sprite(fc_x,     fc_y - 1, halo_a, 0.85f, 0.96f, 1.00f);
            emit_glow_sprite(fc_x,     fc_y + 1, halo_a, 0.85f, 0.96f, 1.00f);

            // Bright core glow strictly inside the FC gauge shape
            emit_glow_sprite(fc_x, fc_y, pulse * 0.85f, 1.00f, 1.00f, 1.00f);

            call_guest(s_reset_color, 0x0010b780u);
            ctx.set_u32(29, saved_sp);
        }
    }

    ctx.set_u64(31, saved_ra);
}

void hle_notify_vsync(int extra_vsyncs) {
    if (g_hle_cfg.vif) {
        g_hle_cfg.vif->wait_dma_idle();
    }
    g_adv_read_text.tick_vsync();
    g_frame_disp_synced = false;
    ++g_hle_stats.vsync_count;
    if (g_hle_cfg.audio) {
        int steps = 1 + std::max(0, extra_vsyncs);
        for (int i = 0; i < steps; ++i) {
            g_hle_cfg.audio->step_headless_frame();
        }
    }
    if (g_hle_cfg.gs) {
        g_hle_cfg.gs->on_vsync(extra_vsyncs);
        if (!g_hle_cfg.dump_png_dir.empty() && g_hle_cfg.gs->renderer()) {
            bool is_last = (g_hle_cfg.max_vsync > 0 && g_hle_stats.vsync_count == g_hle_cfg.max_vsync);
            bool is_step = (g_hle_cfg.dump_every > 0 && (g_hle_stats.vsync_count % g_hle_cfg.dump_every == 0));
            if (is_last || is_step) {
                std::error_code ec;
                fs::create_directories(g_hle_cfg.dump_png_dir, ec);
                char fname[64];
                std::snprintf(fname, sizeof(fname), "frame_%04llu.png",
                              static_cast<unsigned long long>(g_hle_stats.vsync_count));
                fs::path outp = fs::path(g_hle_cfg.dump_png_dir) / fname;
                if (g_hle_cfg.gs->renderer()->save_png(outp.string())) {
                    std::printf("[GFX] Saved %s (draws=%llu, tris=%llu, tex=%llu)\n",
                                outp.string().c_str(),
                                static_cast<unsigned long long>(g_hle_cfg.gs->stats().draw_calls),
                                static_cast<unsigned long long>(g_hle_cfg.gs->stats().triangles_drawn),
                                static_cast<unsigned long long>(g_hle_cfg.gs->stats().textures_uploaded));
                }
            }
        }
        if (g_hle_cfg.gs->renderer() && !g_hle_cfg.gs->renderer()->pump_events()) {
            hle_print_summary();
            std::exit(0);
        }
    }
    static auto t_start = std::chrono::steady_clock::now();
    if (g_hle_stats.vsync_count <= 20 || (g_hle_stats.vsync_count % 10 == 0)) {
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t_start).count();
        if (g_hle_cfg.gs) {
            const auto& gs = g_hle_cfg.gs->stats();
            RendererPerfStats rperf{};
            if (g_hle_cfg.gs->renderer() && g_hle_cfg.gs->renderer()->consume_perf_stats(rperf)) {
                static uint64_t s_prev_dma_us = 0;
                static uint64_t s_prev_dw_us  = 0;
                static uint64_t s_prev_vsync  = 0;
                static uint64_t s_prev_fl     = 0;
                static uint64_t s_prev_sc     = 0;
                uint64_t cur_dma_us = g_hle_cfg.vif ? g_hle_cfg.vif->stats().time_dma_us : 0;
                uint64_t cur_dw_us  = g_hle_cfg.vif ? g_hle_cfg.vif->stats().time_dma_wait_us : 0;
                uint64_t df = g_hle_stats.vsync_count - s_prev_vsync;
                double avg_dma_ms = (df > 0) ? (static_cast<double>(cur_dma_us - s_prev_dma_us) / (1000.0 * df)) : 0.0;
                double avg_dw_ms  = (df > 0) ? (static_cast<double>(cur_dw_us - s_prev_dw_us) / (1000.0 * df)) : 0.0;
                uint64_t dfl = gs.hwreg_flushes - s_prev_fl;
                uint64_t dsc = gs.tex_vram_scans - s_prev_sc;
                s_prev_dma_us = cur_dma_us;
                s_prev_dw_us  = cur_dw_us;
                s_prev_vsync  = g_hle_stats.vsync_count;
                s_prev_fl     = gs.hwreg_flushes;
                s_prev_sc     = gs.tex_vram_scans;
                std::printf("[HLE] VSync #%llu (+%lldms, draws=%llu, tris=%llu, tex=%llu, dma=%.1fms, dw=%.1fms, wait=%.1fms, ren=%.1fms, cmds=%u, fl=%llu, sc=%llu)\n",
                            static_cast<unsigned long long>(g_hle_stats.vsync_count),
                            static_cast<long long>(ms),
                            static_cast<unsigned long long>(gs.draw_calls),
                            static_cast<unsigned long long>(gs.triangles_drawn),
                            static_cast<unsigned long long>(gs.textures_uploaded),
                            avg_dma_ms,
                            avg_dw_ms,
                            rperf.avg_wait_ms,
                            rperf.avg_render_ms,
                            rperf.avg_cmds,
                            static_cast<unsigned long long>(dfl),
                            static_cast<unsigned long long>(dsc));
            } else {
                std::printf("[HLE] VSync #%llu (+%lldms, draws=%llu, tris=%llu, tex=%llu)\n",
                            static_cast<unsigned long long>(g_hle_stats.vsync_count),
                            static_cast<long long>(ms),
                            static_cast<unsigned long long>(gs.draw_calls),
                            static_cast<unsigned long long>(gs.triangles_drawn),
                            static_cast<unsigned long long>(gs.textures_uploaded));
            }
        } else {
            std::printf("[HLE] VSync #%llu (+%lldms)\n",
                        static_cast<unsigned long long>(g_hle_stats.vsync_count),
                        static_cast<long long>(ms));
        }
    }
    if (g_hle_cfg.max_vsync > 0 && g_hle_stats.vsync_count >= g_hle_cfg.max_vsync) {
        std::printf("[HLE] Reached target VSync count (%llu). Stopping headless run cleanly.\n",
                    static_cast<unsigned long long>(g_hle_cfg.max_vsync));
        if (g_hle_cfg.audio) g_hle_cfg.audio->shutdown();
        hle_print_summary();
        std::exit(0);
    }
}

bool hle_should_stop() {
    return g_hle_cfg.max_vsync > 0 && g_hle_stats.vsync_count >= g_hle_cfg.max_vsync;
}

const HleStats& hle_get_stats() {
    return g_hle_stats;
}

void hle_print_summary() {
    std::printf("\n=== Execution Summary ===\n");
    std::printf("  VSync count   : %llu\n", static_cast<unsigned long long>(g_hle_stats.vsync_count));
    std::printf("  Syscall count : %llu\n", static_cast<unsigned long long>(g_hle_stats.syscall_count));
    std::printf("  HLE calls     : %llu\n", static_cast<unsigned long long>(g_hle_stats.hle_call_count));
    if (g_hle_cfg.vif) {
        const auto& vs = g_hle_cfg.vif->stats();
        std::printf("  DMA VIF1/GIF  : %llu / %llu kicks\n",
                    static_cast<unsigned long long>(vs.dma_vif1_kicks),
                    static_cast<unsigned long long>(vs.dma_gif_kicks));
        std::printf("  VIF1 DIRECT/UNPACK : %llu / %llu\n",
                    static_cast<unsigned long long>(vs.vif_direct_calls),
                    static_cast<unsigned long long>(vs.vif_unpack_calls));
        std::printf("  VU1 MSCAL/XGKICK   : %llu / %llu (fast_clut=%llu, fast_2d=%llu, col_merged=%llu, interp=%llu/%llu steps)\n",
                    static_cast<unsigned long long>(vs.vu1_mscal_calls),
                    static_cast<unsigned long long>(vs.vu1_xgkick_calls),
                    static_cast<unsigned long long>(vs.vu1_fast_clut),
                    static_cast<unsigned long long>(vs.vu1_fast_2d),
                    static_cast<unsigned long long>(vs.vu1_fast_col_merged),
                    static_cast<unsigned long long>(vs.vu1_interp_calls),
                    static_cast<unsigned long long>(vs.vu1_interp_steps));
    }
    if (g_hle_cfg.gs) {
        const auto& gs = g_hle_cfg.gs->stats();
        std::printf("  GS GIF pkts / imgB : %llu / %llu bytes\n",
                    static_cast<unsigned long long>(gs.gif_packets),
                    static_cast<unsigned long long>(gs.gif_image_bytes));
        std::printf("  GS Draws / Tris / Tex : %llu / %llu / %llu (slot_hit=%llu, pend_hit=%llu, vram_scan=%llu, flush=%llu)\n",
                    static_cast<unsigned long long>(gs.draw_calls),
                    static_cast<unsigned long long>(gs.triangles_drawn),
                    static_cast<unsigned long long>(gs.textures_uploaded),
                    static_cast<unsigned long long>(gs.tex_slot_hits),
                    static_cast<unsigned long long>(gs.tex_pending_hits),
                    static_cast<unsigned long long>(gs.tex_vram_scans),
                    static_cast<unsigned long long>(gs.hwreg_flushes));
    }
    if (g_hle_cfg.audio) {
        auto as = g_hle_cfg.audio->stats();
        std::printf("  Audio ADX / SE / VOICE : %llu / %llu / %llu plays\n",
                    static_cast<unsigned long long>(as.adx_starts),
                    static_cast<unsigned long long>(as.se_plays),
                    static_cast<unsigned long long>(as.voice_plays));
        std::printf("  Audio Mixed / NonZero  : %llu frames / %llu samples\n",
                    static_cast<unsigned long long>(as.frames_mixed),
                    static_cast<unsigned long long>(as.nonzero_samples));
    }
    std::printf("  Files opened  : %lu\n", static_cast<unsigned long>(g_hle_stats.files_opened.size()));
    for (const auto& f : g_hle_stats.files_opened) {
        std::printf("    - %s\n", f.c_str());
    }
}

// ---------------------------------------------------------------------------
// Native VFP hardware double/float HLE for PS2 libgcc soft-float helpers
// (R5900 FPU is single-precision only; Cortex-A9 VFPv3-D32 has native double!)
// ---------------------------------------------------------------------------
static inline double u64_to_double(uint64_t u) {
    double d;
    std::memcpy(&d, &u, 8);
    return d;
}

static inline uint64_t double_to_u64(double d) {
    uint64_t u;
    std::memcpy(&u, &d, 8);
    return u;
}

static void hle_extendsfdf2(CpuContext& ctx) {
    double d = static_cast<double>(ctx.f[12].f);
    ctx.set_u64(2, double_to_u64(d));
}

static void hle_fixunssfsi(CpuContext& ctx) {
    float f = ctx.f[12].f;
    uint32_t res = 0u;
    if (!(f > 0.0f)) { // NaN, -0.0f, negative
        res = 0u;
    } else if (f >= 4294967296.0f) { // >= 2^32 or +Inf
        res = 0xFFFFFFFFu;
    } else {
        res = static_cast<uint32_t>(f);
    }
    ctx.set_u32(2, res);
}

static void hle_adddf3(CpuContext& ctx) {
    double r = u64_to_double(ctx.u64(4)) + u64_to_double(ctx.u64(5));
    ctx.set_u64(2, double_to_u64(r));
}

static void hle_subdf3(CpuContext& ctx) {
    double r = u64_to_double(ctx.u64(4)) - u64_to_double(ctx.u64(5));
    ctx.set_u64(2, double_to_u64(r));
}

static void hle_muldf3(CpuContext& ctx) {
    double r = u64_to_double(ctx.u64(4)) * u64_to_double(ctx.u64(5));
    ctx.set_u64(2, double_to_u64(r));
}

static void hle_divdf3(CpuContext& ctx) {
    double r = u64_to_double(ctx.u64(4)) / u64_to_double(ctx.u64(5));
    ctx.set_u64(2, double_to_u64(r));
}

static void hle_floatsidf(CpuContext& ctx) {
    double d = static_cast<double>(ctx.s32(4));
    ctx.set_u64(2, double_to_u64(d));
}

static void hle_fixdfsi(CpuContext& ctx) {
    double d = u64_to_double(ctx.u64(4));
    int32_t res = 0;
    if (d != d) { // NaN
        res = 0;
    } else if (d >= 2147483647.0) {
        res = 0x7FFFFFFF;
    } else if (d <= -2147483648.0) {
        res = static_cast<int32_t>(0x80000000u);
    } else {
        res = static_cast<int32_t>(d);
    }
    ctx.set_s32(2, res);
}

static inline bool is_main_ram_span(uint32_t va, uint32_t n) {
    if ((va & 0xCE000000u) != 0u) return false;
    uint32_t off = va & 0x01FFFFFFu;
    return n <= (EeMemory::MAIN_RAM_SIZE - off);
}

static void hle_memcpy(CpuContext& ctx) {
    uint32_t dst = ctx.u32(4);
    uint32_t src = ctx.u32(5);
    uint32_t n   = ctx.u32(6);
    if (n > 0u) {
        if (is_main_ram_span(dst, n) && is_main_ram_span(src, n)) {
            uint8_t* ram = ctx.mem->main_ram();
            std::memcpy(ram + (dst & 0x01FFFFFFu), ram + (src & 0x01FFFFFFu), n);
        } else {
            for (uint32_t i = 0; i < n; ++i) {
                ctx.mem->write8(dst + i, ctx.mem->read8(src + i));
            }
        }
    }
    ctx.set_u32(2, dst);
}

static void hle_memmove(CpuContext& ctx) {
    uint32_t dst = ctx.u32(4);
    uint32_t src = ctx.u32(5);
    uint32_t n   = ctx.u32(6);
    if (n > 0u) {
        if (is_main_ram_span(dst, n) && is_main_ram_span(src, n)) {
            uint8_t* ram = ctx.mem->main_ram();
            std::memmove(ram + (dst & 0x01FFFFFFu), ram + (src & 0x01FFFFFFu), n);
        } else if (dst > src && dst < src + n) {
            for (uint32_t i = n; i > 0u; --i) {
                ctx.mem->write8(dst + i - 1u, ctx.mem->read8(src + i - 1u));
            }
        } else {
            for (uint32_t i = 0; i < n; ++i) {
                ctx.mem->write8(dst + i, ctx.mem->read8(src + i));
            }
        }
    }
    ctx.set_u32(2, dst);
}

static void hle_memset(CpuContext& ctx) {
    uint32_t dst = ctx.u32(4);
    uint8_t  val = static_cast<uint8_t>(ctx.u32(5) & 0xFFu);
    uint32_t n   = ctx.u32(6);
    if (n > 0u) {
        if (is_main_ram_span(dst, n)) {
            uint8_t* ram = ctx.mem->main_ram();
            std::memset(ram + (dst & 0x01FFFFFFu), val, n);
        } else {
            for (uint32_t i = 0; i < n; ++i) {
                ctx.mem->write8(dst + i, val);
            }
        }
    }
    ctx.set_u32(2, dst);
}

static void hle_sync_dma_idle(CpuContext& ctx) {
    if (g_hle_cfg.vif) {
        g_hle_cfg.vif->wait_dma_idle();
    }
    ctx.set_u32(2, 0);
}

void hle_init(const HleConfig& cfg) {
    g_hle_cfg = cfg;
    g_hle_stats = HleStats{};
    g_open_files.clear();
    g_next_fd = 3;
    g_cdst_cur_lsn = 0;
    g_pending_extra_vsyncs = 0;
    reset_scene_detector_state();
    g_adv_read_text.init(cfg.save_root + "/read_texts.dat");

    clear_hle_hooks();
    hle_reset_kernel_state();
    if (cfg.disc_fs) {
        g_disc_fs = cfg.disc_fs;
    } else {
        g_owned_disc_fs.mount(cfg.disc_root);
        g_disc_fs = &g_owned_disc_fs;
    }

    // 1. Standard output & crt0
    register_hle_hook(0x0023b998u, hle_printf, "printf");
    register_hle_hook(0x0024fa50u, hle_printf, "scePrintf");
    register_hle_hook(0x0024bd28u, hle_ret0, "_InitSys");
    register_hle_hook(0x00254458u, hle_crt_init, "_init");
    register_hle_hook(0x0025447cu, hle_ret0, "_fini");

    // 2. SIF / IOP / IRX & Interrupt control
    register_hle_hook(0x001e6010u, hle_iop_init, "h3d_iop_init");
    register_hle_hook(0x002455e8u, hle_ret0, "sceSifInitCmd");
    register_hle_hook(0x00245d48u, hle_ret0, "sceSifInitRpc");
    register_hle_hook(0x002464e0u, hle_sceSifBindRpc, "sceSifBindRpc");
    register_hle_hook(0x0024b7a0u, hle_ret1, "sceSifResetIop");
    register_hle_hook(0x0024b8f8u, hle_ret1, "sceSifSyncIop");
    register_hle_hook(0x0024ba80u, hle_ret1, "DIntr");
    register_hle_hook(0x0024bad8u, hle_ret1, "EIntr");

    // 3. PS2 File I/O (libkernl / fileio)
    register_hle_hook(0x00247738u, hle_sceOpen, "sceOpen");
    register_hle_hook(0x002479c0u, hle_sceClose, "sceClose");
    register_hle_hook(0x00247b40u, hle_sceLseek, "sceLseek");
    register_hle_hook(0x00247d78u, hle_sceRead, "sceRead");

    // 4. libcdvd
    register_hle_hook(0x001fb8a0u, hle_sceCdInit, "sceCdInit");
    register_hle_hook(0x001fb030u, hle_sceCdSearchFile, "sceCdSearchFile_1");
    register_hle_hook(0x001fb348u, hle_sceCdSearchFile, "sceCdSearchFile");
    register_hle_hook(0x001fbb80u, hle_sceCdDiskReady, "sceCdDiskReady");
    register_hle_hook(0x001fbd78u, hle_sceCdDiskReady, "sceCdDiskReady_2");
    register_hle_hook(0x001fc380u, hle_sceCdMmode, "sceCdMmode");
    register_hle_hook(0x001fc450u, hle_sceCdReadClock, "sceCdReadClock");
    register_hle_hook(0x001fc548u, hle_ret1, "sceCdStInit");
    register_hle_hook(0x001fc578u, hle_sceCdStStart, "sceCdStStart");
    register_hle_hook(0x001fc610u, hle_ret1, "sceCdStStop");
    register_hle_hook(0x001fc648u, hle_sceCdStRead, "sceCdStRead");
    register_hle_hook(0x001fc7d4u, hle_ret1, "sceCdStPause");
    register_hle_hook(0x001fc824u, hle_ret1, "sceCdStResume");
    register_hle_hook(0x001fc87cu, hle_ret0, "sceCdStStat");

    // 5. libgraph / libdma / VSync (let sceGsPutDrawEnv & h3d_upload_vutext run through real DMA!)
    register_hle_hook(0x001f7e78u, hle_vsync, "sceGsSyncV");
    register_hle_hook(0x001f7f10u, hle_sync_dma_idle, "sceGsSyncPath");
    register_hle_hook(0x001f8368u, hle_ret0, "sceGsExecStoreImage");
    register_hle_hook(0x001f8a98u, hle_sync_dma_idle, "sceDmaSync");
    register_hle_hook(0x001f8b08u, hle_sync_dma_idle, "sceDmaSync_2");

    // 6. libpad / libmc / libmpeg / libsdr / CRI ADX stubs
    register_hle_hook(0x001fca28u, hle_ret1, "scePad_dma");
    register_hle_hook(0x001fcb40u, hle_ret1, "scePadInit");
    register_hle_hook(0x001fcda0u, hle_ret1, "scePadPortOpen");
    register_hle_hook(0x001fcf88u, hle_ret1, "scePadPortClose");
    register_hle_hook(0x001fd0f0u, hle_scePadRead, "scePadRead");
    register_hle_hook(0x001fd258u, hle_scePadGetState, "scePadGetState");
    register_hle_hook(0x001fd370u, hle_ret0, "scePadGetReqState");
    register_hle_hook(0x001fd3f8u, hle_ret1, "scePadInfoMode");
    register_hle_hook(0x001fd638u, hle_ret1, "scePadSetMainMode");
    register_hle_hook(0x001fd770u, hle_ret1, "scePadInfoAct");
    register_hle_hook(0x001fd828u, hle_ret1, "scePadSetActAlign");
    register_hle_hook(0x001fd8e8u, hle_ret1, "scePadSetActDirect");
    register_hle_hook(0x001fdb28u, hle_ret1, "scePadInfoPressMode");
    register_hle_hook(0x001fdb88u, hle_ret1, "scePadEnterPressMode");

    // libmc (virtual memory card backed by host saves/ directory)
    hle_mc_init(cfg.save_root);
    hle_mc_register_hooks();

    register_hle_hook(0x001039f8u, hle_game_play_movie, "game_play_movie");
    register_hle_hook(0x00200c10u, hle_mpeg_skip, "sceMpegGetPicture");
    register_hle_hook(0x00207ca8u, hle_ret0, "sceSdRemoteInit");
    register_hle_hook(0x00207d58u, hle_ret0, "sceSdRemote");
    register_hle_hook(0x00208df8u, hle_adxf_load_partition_nw, "ADXF_LoadPartitionNw");
    register_hle_hook(0x00209250u, hle_adxf_get_pt_stat, "ADXF_GetPtStat");
    register_hle_hook(0x0020926cu, hle_adxf_get_pt_stat, "ADXF_GetPtStat_inner");
    register_hle_hook(0x00209750u, hle_adxf_open, "ADXF_Open");
    register_hle_hook(0x00209800u, hle_adxf_open, "ADXF_Open_wrap");
    register_hle_hook(0x00209a88u, hle_adxf_close, "ADXF_Close");
    register_hle_hook(0x00209d48u, hle_adxf_read_nw, "ADXF_ReadNw32");
    register_hle_hook(0x00209ed8u, hle_adxf_read_nw, "ADXF_ReadNw");
    register_hle_hook(0x00209f18u, hle_ret0, "ADXF_Stop");
    register_hle_hook(0x0020a008u, hle_ret0, "ADXF_StopNw");
    register_hle_hook(0x0020a1f8u, hle_adxf_seek, "ADXF_Seek");
    register_hle_hook(0x0020a310u, hle_adxf_tell, "ADXF_Tell");
    register_hle_hook(0x0020a340u, hle_adxf_get_fsize_sct, "ADXF_GetFsizeSct");
    register_hle_hook(0x0020a428u, hle_adxf_get_num_read_sct, "ADXF_GetNumReadSct");
    register_hle_hook(0x0020a458u, hle_adxf_get_stat, "ADXF_GetStat");
    register_hle_hook(0x0020c240u, hle_vsync, "ADXM_WaitVsync");
    register_hle_hook(0x001071c8u, hle_game_wait_vblank, "game_wait_vblank");
    // Preload SE.MSH / SE.MSB bank into AudioMixer for System 2 (VAG ADPCM)
    if (cfg.audio && g_disc_fs) {
        std::vector<uint8_t> msh, msb;
        if (g_disc_fs->read_all("SE.MSH", msh) && g_disc_fs->read_all("SE.MSB", msb)) {
            cfg.audio->load_se_bank_memory(msh, std::move(msb));
        }
    }

    register_hle_hook(0x00119860u, hle_cstream_play_se, "CStream_PlaySe");
    register_hle_hook(0x00119b18u, hle_cstream_stop_se, "CStream_StopSe");
    register_hle_hook(0x0011c3f8u, hle_adv_stop_voice, "adv_stop_voice");
    register_hle_hook(0x00120700u, hle_boot_logo_step, "boot_logo_step");
    register_hle_hook(0x00122550u, hle_mc_wait_loop, "mc_wait_loop");
    register_hle_hook(0x001042a0u, hle_h3d_submit_quad, "h3d_submit_quad");
    register_hle_hook(0x00104aa8u, hle_h3d_submit_quad_zoom, "h3d_submit_quad_zoom");
    register_hle_hook(0x00139d58u, hle_adv_trans_d58, "adv_trans_d58");
    register_hle_hook(0x00139e58u, hle_adv_stand_crossfade_noop, "adv_stand_crossfade_e58");
    register_hle_hook(0x00139f58u, hle_adv_stand_crossfade_noop, "adv_stand_crossfade_f58");
    register_hle_hook(0x0013ae90u, hle_adv_push_backlog, "adv_push_backlog");
    register_hle_hook(0x0013af58u, hle_adv_clear_backlog_1, "adv_clear_backlog_1");
    register_hle_hook(0x0013b150u, hle_adv_clear_backlog_2, "adv_clear_backlog_2");
    register_hle_hook(0x0013c640u, hle_adv_frame_step, "adv_frame_step");
    register_hle_hook(0x0014e500u, hle_adv_transition_draw, "adv_transition_draw");
    register_hle_hook(0x0015fd20u, hle_adv_msg_win_update, "adv_msg_win_update");
    register_hle_hook(0x001601e0u, hle_adv_msg_win_draw, "adv_msg_win_draw");
    register_hle_hook(0x0017e670u, hle_adv_draw_stand, "adv_draw_stand");
    register_hle_hook(0x0017e960u, hle_adv_stand_change, "adv_stand_change");
    register_hle_hook(0x0018a5c0u, hle_voice_msg_draw, "voice_msg_draw");
    register_hle_hook(0x0018a920u, hle_voice_msg_ctrl_init, "voice_msg_ctrl_init");
    register_hle_hook(0x0018af90u, hle_voice_msg_ctrl_draw, "voice_msg_ctrl_draw");
    register_hle_hook(0x0019d238u, hle_event_wait_camera, "event_wait_camera");
    register_hle_hook(0x0019fb30u, hle_battle_set_gauge_pos, "battle_set_gauge_pos");
    register_hle_hook(0x0019fd90u, hle_battle_init_gauge_pos, "battle_init_gauge_pos");
    register_hle_hook(0x0019fea0u, hle_battle_draw_gauge, "battle_draw_gauge");
    register_hle_hook(0x001a2210u, hle_battle_open_combat_create, "battle_open_combat_create");
    register_hle_hook(0x001c2038u, hle_battle_draw_map, "battle_draw_map");
    register_hle_hook(0x0020f0b4u, hle_ret0, "ADXT_Init");
    register_hle_hook(0x0020f580u, hle_adxt_create, "ADXT_Create");
    register_hle_hook(0x0020f960u, hle_adxt_destroy, "ADXT_Destroy");
    register_hle_hook(0x0020fe98u, hle_adxt_stop, "ADXT_Stop");
    register_hle_hook(0x0020ff58u, hle_adxt_get_stat, "ADXT_GetStat");
    register_hle_hook(0x002106a0u, hle_adxt_set_out_pan, "ADXT_SetOutPan");
    register_hle_hook(0x00210820u, hle_adxt_set_out_vol, "ADXT_SetOutVol");
    register_hle_hook(0x00210ad8u, hle_ret0, "ADXT_SetReloadSct");
    register_hle_hook(0x00210f40u, hle_adxt_pause, "ADXT_Pause");
    register_hle_hook(0x002116a8u, hle_adxt_start_afs, "ADXT_StartAfs");
    register_hle_hook(0x002117a0u, hle_adxt_start_fname, "ADXT_StartFname");
    register_hle_hook(0x00211840u, hle_adxt_start_mem, "ADXT_StartMem");
    register_hle_hook(0x00213028u, hle_ret0, "ADXT_ExecServer");
    register_hle_hook(0x00213170u, hle_ret0, "ADXT_Finish");
    register_hle_hook(0x0021aaccu, hle_ret0, "PS2RNA_Init_1");
    register_hle_hook(0x0021b288u, hle_ret0, "PS2RNA_Init_2");
    register_hle_hook(0x0020f1e0u, hle_ret0, "adx_init_1");
    register_hle_hook(0x0020ba00u, hle_ret0, "adx_init_2");

    // 7. H3D VU1 microcode upload now executes through real DMA Ch.1 -> Vif1Vu1!
    // 8. Native VFP hardware double/float & libc memcpy/memmove/memset HLE hooks
    register_hle_hook(0x00235488u, hle_extendsfdf2, "__extendsfdf2");
    register_hle_hook(0x002354c8u, hle_fixunssfsi, "__fixunssfsi");
    register_hle_hook(0x00235788u, hle_adddf3, "__adddf3");
    register_hle_hook(0x002357e0u, hle_subdf3, "__subdf3");
    register_hle_hook(0x00235848u, hle_muldf3, "__muldf3");
    register_hle_hook(0x00235a98u, hle_divdf3, "__divdf3");
    register_hle_hook(0x00235c38u, hle_floatsidf, "__floatsidf");
    register_hle_hook(0x00235ce8u, hle_fixdfsi, "__fixdfsi");
    register_hle_hook(0x0023b564u, hle_memcpy, "memcpy");
    register_hle_hook(0x0023b614u, hle_memmove, "memmove");
    register_hle_hook(0x0023b718u, hle_memset, "memset");

    // 9. Native H3D hot DMA vertex builder & draw-list HLE hooks (battle multi-enemy Core 0 speedup)
    register_hle_hook(0x001ef380u, hle_h3d_pkt_commit, "h3d_pkt_commit");
    register_hle_hook(0x001f2010u, hle_h3d_flush_vtx_pkt, "h3d_flush_vtx_pkt");
    register_hle_hook(0x001f2130u, hle_h3d_emit_vtx_notex, "h3d_emit_vtx_notex");
    register_hle_hook(0x001f22f0u, hle_h3d_emit_vtx_tex, "h3d_emit_vtx_tex");
    register_hle_hook(0x00254270u, hle_h3d_list_push, "h3d_list_push");
    register_hle_hook(0x00254400u, hle_h3d_list_pop, "h3d_list_pop");
}

AdvReadTextManager& hle_adv_read_text_manager() {
    return g_adv_read_text;
}

} // namespace bfe
