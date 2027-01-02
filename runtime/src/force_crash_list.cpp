#include "force_crash_list.h"
#include "disc_fs.h"
#include "memory.h"

#include <algorithm>
#include <cstdio>

namespace bfe {

namespace {

inline uint16_t rd16_le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline int16_t rd16s_le(const uint8_t* p) {
    return static_cast<int16_t>(rd16_le(p));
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

std::string upper_ascii(std::string s) {
    for (char& c : s) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return s;
}

struct StaticFcCondition {
    const char* location_utf8;
    const char* condition_utf8;
};

// Verified directly from PS2 SLPM_659.04 ALLPAC.MRG scenario bytecodes (CMD_32 item_id 30..49)
// and CHAPTERFLOWINFO.DAT. All Japanese characters are verified present in GotfSmallFont (0x003B31B0).
static const StaticFcCondition kFcConditions[kForceCrashCount] = {
    // 0: ｷｬﾉﾝﾌﾞﾚｲｶｰ (waza 192, initial)
    { "初期所持",                     "ゲーム開始時から使用可能" },
    // 1: T・K・O (waza 193, item 30, MINO_AYA07.BIN)
    { "治安維持局編 5章「侵入」",     "八木澤との模擬戦に勝利する" },
    // 2: 月華衝 (waza 194, item 31, RYAN04.BIN)
    { "リャン編 7章「脱走」",         "コロシアムでゲンハに勝利する" },
    // 3: ﾒｶﾞ･ﾌﾞｰｽﾄｱｯﾊﾟｰ (waza 195, item 32, TITLE.BIN)
    { "彩音編 クリア後",              "彩音編をクリアする" },
    // 4: ﾒｶﾞ･ﾌﾞｰｽﾄｷｯｸ (waza 196, item 33, MINORI22.BIN)
    { "みのり編 9章「罠」",           "ゲンハとの戦闘に勝利する" },
    // 5: ｲﾝﾍﾟﾘｱﾙﾌｧｲﾅﾙ (waza 197, item 34, RYAN09.BIN)
    { "リャン編 9章「陰謀」",         "核融合炉のウイルス戦を90秒以内にクリアする" },
    // 6: ｴｸｽｶﾘﾊﾞｰ (waza 198, item 35, BACHELOR10.BIN)
    { "バチェラ編 7章「襲撃」",       "バチェラ戦に勝利する" },
    // 7: 貫壁 (waza 199, item 36, TSUKINA32.BIN)
    { "月菜編 7章「覚醒」",           "ゲンハ戦に勝利する" },
    // 8: ｸﾞﾘｶﾞﾝﾄ･ﾗﾝｽ (waza 200, item 37, MINORI17.BIN)
    { "みのり編 8章「保安中枢」",     "テロリスト戦(後半)を90秒以内にクリアする" },
    // 9: 武幻剛乱舞 (waza 201, item 38, REN18.BIN)
    { "憐編 5章「降魔」",             "バチェラのウイルス戦で20体以上撃破する" },
    // 10: ｷﾞｶﾞﾝﾃｯｸﾌｨｰﾙﾄﾞ (waza 202, item 39, TITLE.BIN)
    { "月菜編 クリア後",              "月菜編をクリアする" },
    // 11: ｼﾞｪﾉｻｲﾄﾞ･ｼｮｯﾄｶﾞﾝ (waza 203, item 40, AYANE07.BIN)
    { "彩音編 7章「戦闘狂」",         "核融合炉のウイルス戦を90秒以内にクリアする" },
    // 12: ｶﾞﾄﾘﾝｸﾞ T-150 (waza 204, item 41, MINORI09.BIN)
    { "みのり編 7章「炉心融解」",     "核融合炉のウイルス戦を90秒以内にクリアする" },
    // 13: ｺﾝﾀｸﾄﾎﾞﾑγ (waza 205, item 42, REN15.BIN)
    { "憐編 5章「降魔」",             "カイラとの模擬戦をクリアする" },
    // 14: ｽﾍﾟｸﾄﾗﾙﾘｻｰﾁﾐｻｲﾙ (waza 206, item 43, MINO_AYA04.BIN)
    { "治安維持局編 4章「掃討」",     "バチェラ戦に勝利する" },
    // 15: 鳳凰落とし (waza 207, item 44, RYAN05.BIN)
    { "リャン編 8章「地下都市」",     "地下都市の戦闘で15体以上撃破する" },
    // 16: ｸﾞﾗﾙﾊﾟﾄﾝ (waza 208, item 45, BACHELOR30.BIN)
    { "バチェラ編 12章「暴走」",      "連続戦闘を合計4分30秒以内にクリアする" },
    // 17: EPX手榴弾 (waza 209, item 46, MINORI17.BIN)
    { "みのり編 8章「保安中枢」",     "テロリスト戦(前半)で6体以上撃破する" },
    // 18: ﾒｶﾞﾏｲﾝ (waza 210, item 47, BACHELOR27.BIN)
    { "バチェラ編 11章「誤解」",      "ウイルス戦を90秒以内にクリアする" },
    // 19: 集束波動砲 (waza 211, item 48, RYAN25.BIN)
    { "リャン編 13章「脱出」",        "ゲンハ戦に勝利する" },
    // 20: ﾏﾙﾁﾌﾟﾙﾐｻｲﾙ (waza 212, item 49, BACHELOR41.BIN)
    { "バチェラ編 13章「ひかる」",    "連続戦闘を合計4分30秒以内にクリアする" },
};

} // namespace

ForceCrashListData::ForceCrashListData() {
    for (int i = 0; i < kForceCrashCount; ++i) {
        auto& e = entries_[static_cast<size_t>(i)];
        e.id             = i;
        e.waza_id        = kForceCrashWazaBase + i;
        e.item_id        = (i == 0) ? -1 : (29 + i); // 30..49
        char buf[16];
        std::snprintf(buf, sizeof(buf), "FC%02d", i);
        e.name_sjis      = buf;
        e.is_shot        = (i >= 11);
        e.heat           = 130;
        e.location_utf8  = kFcConditions[i].location_utf8;
        e.condition_utf8 = kFcConditions[i].condition_utf8;
    }
    rebuild_tabs();
}

void ForceCrashListData::rebuild_tabs() {
    tab_ids_[0].clear();
    tab_ids_[1].clear();
    tab_ids_[2].clear();
    for (int i = 0; i < kForceCrashCount; ++i) {
        tab_ids_[0].push_back(i);
        if (entries_[static_cast<size_t>(i)].is_shot) {
            tab_ids_[2].push_back(i);
        } else {
            tab_ids_[1].push_back(i);
        }
    }
}

void ForceCrashListData::set_entry_meta(int id, const std::string& name_sjis, bool is_shot, int16_t heat) {
    if (id < 0 || id >= kForceCrashCount) return;
    auto& e = entries_[static_cast<size_t>(id)];
    if (!name_sjis.empty()) e.name_sjis = name_sjis;
    e.is_shot = is_shot;
    e.heat    = heat;
    rebuild_tabs();
}

bool ForceCrashListData::load_tooru_waz_entries(const DiscFs* disc) {
    if (!disc) return false;
    std::vector<uint8_t> nam_buf;
    std::vector<uint8_t> hed_buf;
    if (!disc->read_all("ALLPAC.NAM", nam_buf) || !disc->read_all("ALLPAC.HED", hed_buf)) {
        return false;
    }
    const DiscFileEntry* mrg = disc->find("ALLPAC.MRG");
    if (!mrg) return false;

    const size_t n_entries = nam_buf.size() / 32u;
    int tooru_idx = -1;
    for (size_t i = 0; i < n_entries; ++i) {
        const char* raw = reinterpret_cast<const char*>(nam_buf.data() + i * 32u);
        std::string name;
        for (size_t k = 0; k < 32u; ++k) {
            char c = raw[k];
            if (c == '\0' || c == '\r' || c == '\n') break;
            if (c != ' ') name.push_back(c);
        }
        if (upper_ascii(name) == "TOORU.WAZ") {
            tooru_idx = static_cast<int>(i);
            break;
        }
    }
    if (tooru_idx < 0 || static_cast<size_t>(tooru_idx + 1) * 8u > hed_buf.size()) {
        return false;
    }

    const uint32_t off_word  = rd32_le(hed_buf.data() + static_cast<size_t>(tooru_idx) * 8u);
    const uint32_t size_word = rd32_le(hed_buf.data() + static_cast<size_t>(tooru_idx) * 8u + 4u);
    const uint64_t sec       = (static_cast<uint64_t>(off_word >> 28) << 16) | (off_word & 0xFFFFu);
    const uint32_t nsec      = size_word & 0xFFFFu;
    if (nsec == 0 || nsec > 1024u) return false;

    std::vector<uint8_t> waz(static_cast<size_t>(nsec) * 2048u);
    size_t got = 0;
    if (!disc->read_at(*mrg, sec * 2048ull, waz.data(), waz.size(), &got) || got < 2u) {
        return false;
    }

    const uint16_t wcount = rd16_le(waz.data());
    if (wcount < static_cast<uint16_t>(kForceCrashWazaBase + kForceCrashCount)) return false;

    size_t pos = 2u;
    for (int i = 0; i < static_cast<int>(wcount); ++i) {
        if (pos + 108u > got) break;
        const uint8_t* hdr = waz.data() + pos;
        pos += 108u;

        if (i >= kForceCrashWazaBase && i < kForceCrashWazaBase + kForceCrashCount) {
            ForceCrashStaticInfo& dst = entries_[static_cast<size_t>(i - kForceCrashWazaBase)];
            std::string nm;
            for (size_t k = 0; k < 40u && hdr[k] != 0; ++k) {
                nm.push_back(static_cast<char>(hdr[k]));
            }
            if (!nm.empty()) dst.name_sjis = nm;
            dst.is_shot = (hdr[41] != 0);
            dst.heat    = rd16s_le(hdr + 42);
        }

        const int8_t num_sub = static_cast<int8_t>(hdr[106]);
        for (int s = 0; s < num_sub; ++s) {
            if (pos + 396u > got) break;
            const uint8_t* sub = waz.data() + pos;
            pos += 396u;
            const int8_t num_hit = static_cast<int8_t>(sub[392]);
            if (num_hit > 0) {
                pos += static_cast<size_t>(num_hit) * 48u;
            }
        }
    }
    return true;
}

bool ForceCrashListData::load_from_disc(const DiscFs* disc) {
    const bool names_ok = load_tooru_waz_entries(disc);
    rebuild_tabs();
    loaded_ = true;
    std::printf("[FC_LIST] Loaded %d Force Crashes (TOORU.WAZ names=%s, ALL:%lu, MELEE:%lu, SHOT:%lu)\n",
                kForceCrashCount,
                names_ok ? "ok" : "fallback",
                static_cast<unsigned long>(tab_ids_[0].size()),
                static_cast<unsigned long>(tab_ids_[1].size()),
                static_cast<unsigned long>(tab_ids_[2].size()));
    return names_ok;
}

void ForceCrashListData::read_runtime_snapshot(const EeMemory* mem, ForceCrashSnapshot& out) const {
    out = ForceCrashSnapshot{};
    if (!mem || !mem->main_ram()) return;
    const uint8_t* ram = mem->main_ram();

    // Currently developing FC ID: *(uint32_t*)0x00299CD8 -> +10076 == 192 + fc_id
    int dev_id = -1;
    const uint32_t mgr_ptr = rd32_le(ram + kForceCrashDevMgrPtrAddr);
    if (mgr_ptr >= 0x00100000u && mgr_ptr + 10080u < EeMemory::MAIN_RAM_SIZE) {
        const int32_t raw_dev = rd32s_le(ram + mgr_ptr + 10076u);
        if (raw_dev >= kForceCrashWazaBase && raw_dev < kForceCrashWazaBase + kForceCrashCount) {
            dev_id = raw_dev - kForceCrashWazaBase;
        }
    }
    out.developing_id = dev_id;

    uint64_t h = 0xCBF29CE484222325ull;
    for (int i = 0; i < kForceCrashCount; ++i) {
        const uint8_t* slot = ram + kForceCrashStatusArrayAddr + static_cast<size_t>(i) * 24u;
        const int8_t raw_st = static_cast<int8_t>(slot[0]);
        // System save unlock flag: 0x0029ABF5 + i (valid for i=1..20 -> item_id 30..49; i=0 is Cannon Breaker initial)
        const bool sys_unl = (i == 0) ? true
                                      : (static_cast<int8_t>(ram[kForceCrashSysUnlockAddr + static_cast<size_t>(i)]) != 0);

        ForceCrashRuntimeStatus st{};
        st.sys_unlocked = sys_unl;
        if (sys_unl) {
            ++out.sys_unlocked_count;
        }

        if (raw_st >= 5) {
            st.state = ForceCrashState::Owned;
            ++out.owned_count;
        } else if (i == dev_id) {
            st.state = ForceCrashState::Developing;
        } else if (raw_st == 2 || (i > 0 && sys_unl)) {
            st.state = ForceCrashState::Available;
            ++out.available_count;
        } else {
            st.state = ForceCrashState::Locked;
        }
        out.status[static_cast<size_t>(i)] = st;

        h ^= static_cast<uint64_t>(st.state) | (static_cast<uint64_t>(st.sys_unlocked ? 1u : 0u) << 8);
        h *= 0x100000001B3ull;
    }
    out.status_hash = h;
}

int ForceCrashListData::clamp_selection(ForceCrashTab tab, int current_fc_id) const {
    const auto& ids = tab_ids(tab);
    if (ids.empty()) return 0;
    for (int id : ids) {
        if (id == current_fc_id) return current_fc_id;
    }
    return ids.front();
}

int ForceCrashListData::navigate(ForceCrashTab tab, int current_fc_id, int dx, int dy) const {
    const auto& ids = tab_ids(tab);
    if (ids.empty()) return 0;
    const int n = static_cast<int>(ids.size());
    int idx = 0;
    for (int i = 0; i < n; ++i) {
        if (ids[static_cast<size_t>(i)] == current_fc_id) {
            idx = i;
            break;
        }
    }

    // 2-column row-major layout: col = idx % 2, row = idx / 2
    int row = idx / 2;
    int col = idx % 2;
    const int num_rows = (n + 1) / 2;

    if (dx != 0) {
        int next_col = (col == 0) ? 1 : 0;
        int cand = row * 2 + next_col;
        if (cand < n) {
            return ids[static_cast<size_t>(cand)];
        }
        // Last odd row has only col 0 -> move to previous row's col 1 if available
        if (next_col == 1 && row > 0 && (row - 1) * 2 + 1 < n) {
            return ids[static_cast<size_t>((row - 1) * 2 + 1)];
        }
        return ids[static_cast<size_t>(idx)];
    }

    if (dy != 0) {
        int step = (dy > 0) ? 1 : -1;
        for (int tries = 0; tries < num_rows; ++tries) {
            row = (row + step + num_rows) % num_rows;
            int cand = row * 2 + col;
            if (cand < n) {
                return ids[static_cast<size_t>(cand)];
            }
        }
    }

    return ids[static_cast<size_t>(idx)];
}

ForceCrashListData& global_force_crash_list_data() {
    static ForceCrashListData s_data;
    return s_data;
}

} // namespace bfe
