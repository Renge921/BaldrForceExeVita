#include "adv_read_text.h"
#include "adv_rewind.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#if defined(__vita__)
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#else
#include <filesystem>
#include <fstream>
#endif

namespace bfe {

namespace {

constexpr char     kDbMagic[4]    = {'B', 'F', 'R', 'T'};
constexpr uint64_t kFnvOffset     = 14695981039346656037ull;
constexpr uint64_t kFnvPrime      = 1099511628211ull;

inline uint16_t rd16_le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t rd32_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline int32_t rd32s_le(const uint8_t* p) {
    return static_cast<int32_t>(rd32_le(p));
}

inline void append_u32_le(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

inline void append_u64_le(std::vector<uint8_t>& out, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
    }
}

inline uint64_t rd64_le(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<uint64_t>(p[i]) << (i * 8);
    }
    return v;
}

inline bool is_sjis_lead(uint8_t b) {
    return (b >= 0x81u && b <= 0x9Fu) || (b >= 0xE0u && b <= 0xFCu);
}

inline bool is_tag_arg_char(uint8_t b) {
    return (b >= '0' && b <= '9') ||
           (b >= 'A' && b <= 'Z') ||
           (b >= 'a' && b <= 'z') ||
           b == '_' || b == '-';
}

inline uint64_t fnv_mix_bytes(uint64_t h, const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(p[i]);
        h *= kFnvPrime;
    }
    return h;
}

std::string upper_ascii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}

bool ends_with(const std::string& s, const char* suffix) {
    const size_t slen = std::strlen(suffix);
    if (s.size() < slen) return false;
    return s.compare(s.size() - slen, slen, suffix) == 0;
}

} // namespace

void AdvReadTextManager::reset() {
    line_hashes_.clear();
    pair_hashes_.clear();
    synced_max_cmd_.fill(0);
    last_sys_checksum_ = 0;
    last_sys_exclude_sid_ = 0xFFFFFFFFu;
    has_last_sys_checksum_ = false;
    scenario_index_built_ = false;
    allpac_hed_.clear();
    scenario_locs_.clear();
    prev_hash_ = 0;
    has_prev_ = false;
    prev_line_was_read_ = false;
    cur_line_cross_read_ = false;
    cur_scenario_id_ = 0xFFFFFFFFu;
    dirty_ = false;
    dirty_writes_ = 0;
    frames_since_save_ = 0;
}

void AdvReadTextManager::init(const std::string& db_path) {
    reset();
    db_path_ = db_path;
    if (!db_path_.empty()) {
        if (load(db_path_)) {
            std::printf("[READ_DB] Loaded %lu line hashes, %lu pair hashes from %s\n",
                        static_cast<unsigned long>(line_hashes_.size()),
                        static_cast<unsigned long>(pair_hashes_.size()),
                        db_path_.c_str());
        }
    }
}

std::string AdvReadTextManager::normalize_dialogue_text(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());

    size_t i = 0;
    while (i < raw.size()) {
        const uint8_t b = static_cast<uint8_t>(raw[i]);
        if (b == 0u) break;

        if (is_sjis_lead(b)) {
            out.push_back(static_cast<char>(b));
            ++i;
            if (i < raw.size() && raw[i] != '\0') {
                out.push_back(raw[i]);
                ++i;
            }
            continue;
        }

        if (b == '@' && i + 1u < raw.size()) {
            const uint8_t tag = static_cast<uint8_t>(raw[i + 1u]);
            if (tag == 'v' || tag == 'f') {
                // @v and @f tags in SLPM_659.04 carry at most 6 ASCII tag-id characters.
                i += 2u;
                size_t consumed = 0u;
                while (consumed < 6u && i < raw.size() &&
                       is_tag_arg_char(static_cast<uint8_t>(raw[i]))) {
                    ++i;
                    ++consumed;
                }
                continue;
            }
        }

        out.push_back(static_cast<char>(b));
        ++i;
    }

    return out;
}

uint64_t AdvReadTextManager::hash_line(uint32_t speaker_id, const std::string& norm_text) {
    uint64_t h = kFnvOffset;
    h = fnv_mix_bytes(h, &speaker_id, sizeof(speaker_id));
    const uint8_t sep = 0x1Fu;
    h = fnv_mix_bytes(h, &sep, 1u);
    h = fnv_mix_bytes(h, norm_text.data(), norm_text.size());
    return h;
}

uint64_t AdvReadTextManager::hash_pair(uint64_t prev_hash, uint64_t cur_hash) {
    uint64_t h = kFnvOffset;
    h = fnv_mix_bytes(h, &prev_hash, sizeof(prev_hash));
    const uint8_t sep = 0x1Eu;
    h = fnv_mix_bytes(h, &sep, 1u);
    h = fnv_mix_bytes(h, &cur_hash, sizeof(cur_hash));
    return h;
}

bool AdvReadTextManager::load(const std::string& path) {
    std::vector<uint8_t> buf;
#if defined(__vita__)
    SceUID fd = sceIoOpen(path.c_str(), SCE_O_RDONLY, 0);
    if (fd < 0) return false;
    uint8_t tmp[4096];
    int n = 0;
    while ((n = sceIoRead(fd, tmp, sizeof(tmp))) > 0) {
        buf.insert(buf.end(), tmp, tmp + n);
    }
    sceIoClose(fd);
#else
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    ifs.seekg(0, std::ios::end);
    std::streamoff sz = ifs.tellg();
    if (sz <= 0) return false;
    ifs.seekg(0, std::ios::beg);
    buf.resize(static_cast<size_t>(sz));
    ifs.read(reinterpret_cast<char*>(buf.data()), sz);
    if (!ifs) return false;
#endif

    constexpr size_t kHeaderSize = 16u + adv_read_addr::kScenarioCount * 2u;
    if (buf.size() < kHeaderSize) return false;
    if (std::memcmp(buf.data(), kDbMagic, 4u) != 0) return false;
    const uint32_t ver = rd32_le(buf.data() + 4u);
    if (ver != kDbVersion) return false;

    const uint32_t n_lines = rd32_le(buf.data() + 8u);
    const uint32_t n_pairs = rd32_le(buf.data() + 12u);
    const size_t expected = kHeaderSize + (static_cast<size_t>(n_lines) + static_cast<size_t>(n_pairs)) * 8u;
    if (buf.size() < expected) return false;

    line_hashes_.clear();
    pair_hashes_.clear();

    const uint8_t* sync_ptr = buf.data() + 16u;
    for (size_t i = 0; i < adv_read_addr::kScenarioCount; ++i) {
        synced_max_cmd_[i] = static_cast<int16_t>(rd16_le(sync_ptr + i * 2u));
    }

    size_t pos = kHeaderSize;
    line_hashes_.reserve(n_lines);
    for (uint32_t i = 0; i < n_lines; ++i) {
        line_hashes_.insert(rd64_le(buf.data() + pos));
        pos += 8u;
    }
    pair_hashes_.reserve(n_pairs);
    for (uint32_t i = 0; i < n_pairs; ++i) {
        pair_hashes_.insert(rd64_le(buf.data() + pos));
        pos += 8u;
    }

    dirty_ = false;
    dirty_writes_ = 0;
    frames_since_save_ = 0;
    has_last_sys_checksum_ = false;
    return true;
}

bool AdvReadTextManager::save(const std::string& path) const {
    if (path.empty()) return false;

    std::vector<uint8_t> out;
    out.reserve(16u + adv_read_addr::kScenarioCount * 2u +
                (line_hashes_.size() + pair_hashes_.size()) * 8u);
    out.insert(out.end(), kDbMagic, kDbMagic + 4u);
    append_u32_le(out, kDbVersion);
    append_u32_le(out, static_cast<uint32_t>(line_hashes_.size()));
    append_u32_le(out, static_cast<uint32_t>(pair_hashes_.size()));
    for (size_t i = 0; i < adv_read_addr::kScenarioCount; ++i) {
        const uint16_t v = static_cast<uint16_t>(synced_max_cmd_[i]);
        out.push_back(static_cast<uint8_t>(v & 0xFFu));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    }
    for (uint64_t h : line_hashes_) append_u64_le(out, h);
    for (uint64_t h : pair_hashes_) append_u64_le(out, h);

#if defined(__vita__)
    // Ensure parent directory exists
    for (size_t i = 1; i < path.size(); ++i) {
        if (path[i] == '/') {
            std::string dir = path.substr(0, i);
            if (!dir.empty() && dir.back() != ':') {
                sceIoMkdir(dir.c_str(), 0777);
            }
        }
    }
    SceUID fd = sceIoOpen(path.c_str(), SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (fd < 0) return false;
    int wrote = sceIoWrite(fd, out.data(), static_cast<SceSize>(out.size()));
    sceIoClose(fd);
    return wrote == static_cast<int>(out.size());
#else
    std::error_code ec;
    std::filesystem::path p(path);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path(), ec);
    }
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
    return ofs.good();
#endif
}

void AdvReadTextManager::flush_if_dirty() {
    if (!dirty_ || db_path_.empty()) return;
    if (save(db_path_)) {
        dirty_ = false;
        dirty_writes_ = 0;
        frames_since_save_ = 0;
    }
}

DialogueEvalResult AdvReadTextManager::on_dialogue_shown(uint32_t speaker_id,
                                                         const std::string& raw_text,
                                                         uint32_t scenario_id,
                                                         uint32_t /*cmd_idx*/,
                                                         bool native_read,
                                                         bool cross_route_enabled,
                                                         bool record_to_db) {
    const std::string norm = normalize_dialogue_text(raw_text);
    const uint64_t cur_h   = hash_line(speaker_id, norm);
    const bool is_short    = (norm.size() <= kShortTextMaxBytes);

    bool cross_read = false;
    if (!norm.empty()) {
        if (!is_short) {
            cross_read = (line_hashes_.count(cur_h) != 0);
        } else {
            if (has_prev_ && prev_line_was_read_) {
                cross_read = (pair_hashes_.count(hash_pair(prev_hash_, cur_h)) != 0);
            }
        }
    }

    DialogueEvalResult res;
    res.native_read    = native_read;
    res.cross_read     = cross_read;
    res.effective_read = native_read || (cross_route_enabled && cross_read);
    res.is_short       = is_short;

    cur_line_cross_read_ = (!native_read && cross_route_enabled && cross_read);
    cur_scenario_id_     = scenario_id;

    // Record AFTER evaluating so the current line does not match itself.
    if (record_to_db && !norm.empty()) {
        if (line_hashes_.insert(cur_h).second) {
            dirty_ = true;
            ++dirty_writes_;
        }
        if (has_prev_) {
            if (pair_hashes_.insert(hash_pair(prev_hash_, cur_h)).second) {
                dirty_ = true;
                ++dirty_writes_;
            }
        }
    }

    prev_hash_          = cur_h;
    has_prev_           = !norm.empty();
    prev_line_was_read_ = res.effective_read;
    return res;
}

bool AdvReadTextManager::should_override_native_read(const EeMemory* mem,
                                                     bool cross_route_enabled) const {
    if (!cross_route_enabled || !cur_line_cross_read_ || !mem) return false;
    const uint32_t save_obj = mem->read32(adv_addr::kSaveObjPtr);
    if (save_obj == 0u || save_obj + adv_read_addr::kSaveOffCmdIdx + 4u > EeMemory::MAIN_RAM_SIZE) {
        return false;
    }
    const uint32_t sid = mem->read32(save_obj + adv_read_addr::kSaveOffScenarioId);
    if (sid >= adv_read_addr::kScenarioCount || sid != cur_scenario_id_) {
        return false;
    }
    return true;
}

void AdvReadTextManager::on_scene_reset() {
    cur_line_cross_read_ = false;
    has_prev_ = false;
    prev_line_was_read_ = false;
    cur_scenario_id_ = 0xFFFFFFFFu;
    flush_if_dirty();
}

void AdvReadTextManager::tick_vsync() {
    if (!dirty_) return;
    ++frames_since_save_;
    if (dirty_writes_ >= 10u || frames_since_save_ >= 300u) {
        flush_if_dirty();
    }
}

size_t AdvReadTextManager::import_scenario_bytecode(const uint8_t* code,
                                                    size_t code_sz,
                                                    int32_t max_cmd_limit) {
    if (!code || code_sz < 6u || max_cmd_limit <= 0) return 0;

    struct StackItem {
        uint16_t type = 0; // 11=str, 12=int, 13=var, 0=other
        uint32_t int_val = 0;
        const uint8_t* str_ptr = nullptr;
        uint32_t str_len = 0;
    };

    std::vector<StackItem> stack;
    stack.reserve(32u);

    size_t pos = 0;
    int32_t cmd_idx = 0;
    uint64_t prev_h = 0;
    bool has_prev = false;
    size_t added_lines = 0;

    while (pos + 6u <= code_sz) {
        const uint16_t op    = rd16_le(code + pos);
        const uint32_t param = rd32_le(code + pos + 2u);
        pos += 6u;

        if (op == 11u) { // Push string literal
            if (pos + param > code_sz) break;
            StackItem it;
            it.type = 11u;
            it.str_ptr = code + pos;
            it.str_len = param;
            stack.push_back(it);
            pos += param;
        } else if (op == 9u) { // Embedded literal (6-byte subheader + sublen bytes)
            if (pos + 6u > code_sz) break;
            const uint32_t sub_len = rd32_le(code + pos + 2u);
            pos += 6u;
            if (pos + sub_len > code_sz) break;
            pos += sub_len;
        } else if (op == 12u || op == 13u) { // Push int / var
            StackItem it;
            it.type = op;
            it.int_val = param;
            stack.push_back(it);
        } else if (op == 8u) { // Pop
            if (!stack.empty()) stack.pop_back();
        } else if (op >= 1024u) { // Command invocation
            const uint32_t cmd_id = op - 1024u;
            const size_t n_args = std::min<size_t>(param, stack.size());
            const size_t base = stack.size() - n_args;

            ++cmd_idx;
            if (cmd_idx >= max_cmd_limit) {
                break;
            }

            if ((cmd_id == 83u || cmd_id == 84u) && n_args >= 3u) {
                const StackItem& spk_it = stack[base + 1u];
                const StackItem& txt_it = stack[base + 2u];
                if (txt_it.type == 11u && txt_it.str_ptr && txt_it.str_len > 0u) {
                    const uint32_t spk = (spk_it.type == 12u) ? spk_it.int_val : 0u;
                    size_t cslen = 0;
                    while (cslen < txt_it.str_len && txt_it.str_ptr[cslen] != 0u) ++cslen;
                    std::string raw(reinterpret_cast<const char*>(txt_it.str_ptr), cslen);
                    std::string norm = normalize_dialogue_text(raw);
                    if (!norm.empty()) {
                        const uint64_t cur_h = hash_line(spk, norm);
                        if (line_hashes_.insert(cur_h).second) {
                            ++added_lines;
                            dirty_ = true;
                            ++dirty_writes_;
                        }
                        if (has_prev) {
                            if (pair_hashes_.insert(hash_pair(prev_h, cur_h)).second) {
                                dirty_ = true;
                                ++dirty_writes_;
                            }
                        }
                        prev_h = cur_h;
                        has_prev = true;
                    }
                }
            }

            stack.resize(base);
            StackItem ret;
            ret.type = 0u;
            stack.push_back(ret);
        }
    }

    return added_lines;
}

bool AdvReadTextManager::build_scenario_index(const DiscFs* disc) {
    if (scenario_index_built_) return !scenario_locs_.empty();
    scenario_index_built_ = true;
    if (!disc) return false;

    std::vector<uint8_t> nam_buf;
    if (!disc->read_all("ALLPAC.NAM", nam_buf) || !disc->read_all("ALLPAC.HED", allpac_hed_)) {
        return false;
    }
    const DiscFileEntry* mrg = disc->find("ALLPAC.MRG");
    if (!mrg) return false;

    const size_t n_entries = nam_buf.size() / 32u;
    std::vector<uint8_t> bin_buf;

    for (size_t i = 0; i < n_entries; ++i) {
        if ((i + 1u) * 8u > allpac_hed_.size()) break;
        const char* raw = reinterpret_cast<const char*>(nam_buf.data() + i * 32u);
        std::string name;
        for (size_t k = 0; k < 32u; ++k) {
            char c = raw[k];
            if (c == '\0' || c == '\r' || c == '\n') break;
            if (c != ' ') name.push_back(c);
        }
        std::string up = upper_ascii(name);
        if (!ends_with(up, ".BIN")) continue;
        if (up.find("INFO") != std::string::npos) continue;
        if (up == "TITLE.BIN") continue;
        if (up.compare(0, 6, "REPLAY") == 0) continue;

        const uint32_t off_word  = rd32_le(allpac_hed_.data() + i * 8u);
        const uint32_t size_word = rd32_le(allpac_hed_.data() + i * 8u + 4u);
        const uint64_t sec       = (static_cast<uint64_t>(off_word >> 28) << 16) | (off_word & 0xFFFFu);
        const uint32_t nsec      = size_word & 0xFFFFu;
        if (nsec == 0u || nsec > 2048u) continue;

        // Only need header (first 2048 bytes usually covers num_ent <= 508)
        bin_buf.resize(2048u);
        size_t got = 0;
        if (!disc->read_at(*mrg, sec * 2048ull, bin_buf.data(), bin_buf.size(), &got) || got < 16u) {
            continue;
        }
        const uint32_t num_ent = rd32_le(bin_buf.data() + 8u);
        const uint32_t code_sz = rd32_le(bin_buf.data() + 12u);
        if (num_ent == 0u || num_ent > 1000u) continue;
        const size_t hdr_bytes = 16u + static_cast<size_t>(num_ent) * 4u;
        if (hdr_bytes > got) {
            bin_buf.resize(static_cast<size_t>(nsec) * 2048u);
            if (!disc->read_at(*mrg, sec * 2048ull, bin_buf.data(), bin_buf.size(), &got) || got < hdr_bytes) {
                continue;
            }
        }
        const size_t max_code_sz = static_cast<size_t>(nsec) * 2048u;
        if (hdr_bytes + code_sz > max_code_sz) continue;

        std::vector<std::pair<uint32_t, uint32_t>> valid;
        for (uint32_t sid = 0; sid < num_ent && sid < adv_read_addr::kScenarioCount; ++sid) {
            int32_t off = rd32s_le(bin_buf.data() + 16u + sid * 4u);
            if (off >= 0 && static_cast<uint32_t>(off) < code_sz) {
                valid.emplace_back(static_cast<uint32_t>(off), sid);
            }
        }
        std::sort(valid.begin(), valid.end());
        for (size_t vi = 0; vi < valid.size(); ++vi) {
            ScenarioLoc loc;
            loc.nam_index = i;
            loc.start_off = valid[vi].first;
            loc.end_off   = (vi + 1u < valid.size()) ? valid[vi + 1u].first : code_sz;
            scenario_locs_[valid[vi].second] = loc;
        }
    }

    return !scenario_locs_.empty();
}

size_t AdvReadTextManager::import_scenario_from_disc(const DiscFs* disc,
                                                     uint32_t sid,
                                                     int32_t max_cmd_limit) {
    auto it = scenario_locs_.find(sid);
    if (it == scenario_locs_.end() || !disc) return 0;
    const DiscFileEntry* mrg = disc->find("ALLPAC.MRG");
    if (!mrg) return 0;

    const ScenarioLoc& loc = it->second;
    if ((loc.nam_index + 1u) * 8u > allpac_hed_.size()) return 0;
    if (loc.end_off <= loc.start_off) return 0;

    const uint32_t off_word  = rd32_le(allpac_hed_.data() + loc.nam_index * 8u);
    const uint32_t size_word = rd32_le(allpac_hed_.data() + loc.nam_index * 8u + 4u);
    const uint64_t sec       = (static_cast<uint64_t>(off_word >> 28) << 16) | (off_word & 0xFFFFu);
    const uint32_t nsec      = size_word & 0xFFFFu;
    if (nsec == 0u || nsec > 2048u) return 0;

    std::vector<uint8_t> bin_buf(static_cast<size_t>(nsec) * 2048u);
    size_t got = 0;
    if (!disc->read_at(*mrg, sec * 2048ull, bin_buf.data(), bin_buf.size(), &got) || got < 16u) {
        return 0;
    }
    const uint32_t num_ent = rd32_le(bin_buf.data() + 8u);
    const uint32_t code_sz = rd32_le(bin_buf.data() + 12u);
    const size_t code_base = 16u + static_cast<size_t>(num_ent) * 4u;
    if (code_base + code_sz > got) return 0;
    if (loc.start_off >= code_sz || loc.end_off > code_sz) return 0;

    return import_scenario_bytecode(bin_buf.data() + code_base + loc.start_off,
                                    loc.end_off - loc.start_off,
                                    max_cmd_limit);
}

size_t AdvReadTextManager::sync_from_system_save(const EeMemory* mem,
                                                 const DiscFs* disc,
                                                 uint32_t exclude_sid) {
    if (!mem || !disc) return 0;
    if (adv_read_addr::kSysReadMaxArray + adv_read_addr::kScenarioCount * 2u > EeMemory::MAIN_RAM_SIZE) {
        return 0;
    }

    const uint8_t* raw_arr = mem->main_ram() + adv_read_addr::kSysReadMaxArray;
    const uint64_t checksum = fnv_mix_bytes(kFnvOffset, raw_arr, adv_read_addr::kScenarioCount * 2u);
    if (has_last_sys_checksum_ && checksum == last_sys_checksum_ && exclude_sid == last_sys_exclude_sid_) {
        return 0;
    }
    last_sys_checksum_ = checksum;
    last_sys_exclude_sid_ = exclude_sid;
    has_last_sys_checksum_ = true;

    std::vector<std::pair<uint32_t, int16_t>> pending;
    for (uint32_t sid = 0; sid < adv_read_addr::kScenarioCount; ++sid) {
        if (sid == exclude_sid) continue;
        const int16_t max_cmd = static_cast<int16_t>(rd16_le(raw_arr + sid * 2u));
        if (max_cmd > synced_max_cmd_[sid]) {
            pending.emplace_back(sid, max_cmd);
        }
    }
    if (pending.empty()) return 0;

    if (!build_scenario_index(disc)) return 0;

    size_t total_added = 0;
    for (const auto& [sid, max_cmd] : pending) {
        total_added += import_scenario_from_disc(disc, sid, static_cast<int32_t>(max_cmd));
        synced_max_cmd_[sid] = max_cmd;
        dirty_ = true;
    }

    std::printf("[READ_DB] Imported %lu new line hashes from %lu scenario(s) (total: %lu lines, %lu pairs)\n",
                static_cast<unsigned long>(total_added),
                static_cast<unsigned long>(pending.size()),
                static_cast<unsigned long>(line_hashes_.size()),
                static_cast<unsigned long>(pair_hashes_.size()));
    flush_if_dirty();
    return total_added;
}

} // namespace bfe
