#include "weapon_chart.h"
#include "force_crash_list.h"
#include "disc_fs.h"
#include "gotf_font.h"
#include "memory.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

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

} // namespace

const WeaponChartNodeLayout* WeaponChartLayout::find_node(int weapon_id) const {
    for (const auto& n : nodes) {
        if (n.weapon_id == weapon_id) return &n;
    }
    return nullptr;
}

WeaponChartData::WeaponChartData() {
    for (int i = 0; i < kWeaponChartCount; ++i) {
        weapons_[static_cast<size_t>(i)].id = i;
        char buf[16];
        std::snprintf(buf, sizeof(buf), "W%02d", i);
        weapons_[static_cast<size_t>(i)].name_sjis = buf;
        weapons_[static_cast<size_t>(i)].is_shot = (i >= 32 && i != 62);
    }
}

bool WeaponChartData::load_tooru_waz_names(const DiscFs* disc) {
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
    if (wcount < static_cast<uint16_t>(kWeaponChartCount * 3)) return false;

    size_t pos = 2u;
    for (int i = 0; i < static_cast<int>(wcount); ++i) {
        if (pos + 108u > got) break;
        const uint8_t* hdr = waz.data() + pos;
        pos += 108u;

        if ((i % 3) == 0 && (i / 3) < kWeaponChartCount) {
            WeaponStaticInfo& dst = weapons_[static_cast<size_t>(i / 3)];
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

bool WeaponChartData::load_from_dev_table(const uint8_t* dev_table_1512, size_t size,
                                          const std::vector<std::string>* names_sjis,
                                          const std::vector<bool>* is_shot) {
    if (!dev_table_1512 || size < static_cast<size_t>(kWeaponChartCount * 24)) {
        return false;
    }

    for (int i = 0; i < kWeaponChartCount; ++i) {
        WeaponStaticInfo& w = weapons_[static_cast<size_t>(i)];
        w.id = i;
        w.num_prereqs = 0;
        w.children.clear();
        if (names_sjis && i < static_cast<int>(names_sjis->size()) && !(*names_sjis)[static_cast<size_t>(i)].empty()) {
            w.name_sjis = (*names_sjis)[static_cast<size_t>(i)];
        }
        if (is_shot && i < static_cast<int>(is_shot->size())) {
            w.is_shot = (*is_shot)[static_cast<size_t>(i)];
        }

        const uint8_t* row = dev_table_1512 + static_cast<size_t>(i) * 24u;
        for (int k = 0; k < 3; ++k) {
            const int32_t pid = rd32s_le(row + static_cast<size_t>(k) * 8u);
            const int32_t req = rd32s_le(row + static_cast<size_t>(k) * 8u + 4u);
            if (pid >= 0 && pid < kWeaponChartCount) {
                w.prereqs[w.num_prereqs].prereq_id = pid;
                w.prereqs[w.num_prereqs].req_exp   = req + kWeaponReqExpBonus;
                ++w.num_prereqs;
            }
        }
    }

    rebuild_children_and_layouts();
    loaded_ = true;
    return true;
}

bool WeaponChartData::load_from_disc_and_memory(const DiscFs* disc, const EeMemory* mem) {
    if (!mem || !mem->main_ram()) return false;
    const bool names_ok = load_tooru_waz_names(disc);
    const uint8_t* ram = mem->main_ram();
    const bool ok = load_from_dev_table(ram + kWeaponDevTableAddr,
                                        static_cast<size_t>(kWeaponChartCount * 24));
    if (ok) {
        std::printf("[CHART] Loaded %d weapons (TOORU.WAZ names=%s, ALL:%lu, MELEE:%lu, SHOT:%lu nodes)\n",
                    kWeaponChartCount,
                    names_ok ? "ok" : "fallback",
                    static_cast<unsigned long>(layouts_[0].nodes.size()),
                    static_cast<unsigned long>(layouts_[1].nodes.size()),
                    static_cast<unsigned long>(layouts_[2].nodes.size()));
    }
    return ok;
}

void WeaponChartData::rebuild_children_and_layouts() {
    for (int i = 0; i < kWeaponChartCount; ++i) {
        weapons_[static_cast<size_t>(i)].children.clear();
    }
    for (int i = 0; i < kWeaponChartCount; ++i) {
        const auto& w = weapons_[static_cast<size_t>(i)];
        for (int k = 0; k < w.num_prereqs; ++k) {
            const int pid = w.prereqs[k].prereq_id;
            if (pid >= 0 && pid < kWeaponChartCount) {
                weapons_[static_cast<size_t>(pid)].children.push_back(i);
            }
        }
    }
    build_tab_layout(WeaponChartTab::ALL,   layouts_[0]);
    build_tab_layout(WeaponChartTab::MELEE, layouts_[1]);
    build_tab_layout(WeaponChartTab::SHOT,  layouts_[2]);
}

void WeaponChartData::build_tab_layout(WeaponChartTab tab, WeaponChartLayout& out) const {
    out.nodes.clear();
    out.content_w = 0;
    out.content_h = 0;
    out.max_col   = 0;

    // 1. Determine which weapons belong to this tab (primary + cross-category direct parents)
    std::array<bool, kWeaponChartCount> included{};
    std::array<bool, kWeaponChartCount> external{};
    for (int i = 0; i < kWeaponChartCount; ++i) {
        bool primary = (tab == WeaponChartTab::ALL) ||
                       (tab == WeaponChartTab::MELEE && !weapons_[static_cast<size_t>(i)].is_shot) ||
                       (tab == WeaponChartTab::SHOT  &&  weapons_[static_cast<size_t>(i)].is_shot);
        if (primary) {
            included[static_cast<size_t>(i)] = true;
        }
    }
    if (tab != WeaponChartTab::ALL) {
        for (int i = 0; i < kWeaponChartCount; ++i) {
            if (!included[static_cast<size_t>(i)]) continue;
            const auto& w = weapons_[static_cast<size_t>(i)];
            for (int k = 0; k < w.num_prereqs; ++k) {
                const int pid = w.prereqs[k].prereq_id;
                if (pid >= 0 && pid < kWeaponChartCount && !included[static_cast<size_t>(pid)]) {
                    included[static_cast<size_t>(pid)] = true;
                    external[static_cast<size_t>(pid)] = true;
                }
            }
        }
    }

    // 2. Topological longest-path depth (column assignment)
    std::array<int, kWeaponChartCount> col{};
    col.fill(0);
    for (int iter = 0; iter < kWeaponChartCount; ++iter) {
        bool changed = false;
        for (int i = 0; i < kWeaponChartCount; ++i) {
            if (!included[static_cast<size_t>(i)]) continue;
            // External prereq nodes stay on col 0 if their own parents aren't included
            const auto& w = weapons_[static_cast<size_t>(i)];
            int best = 0;
            for (int k = 0; k < w.num_prereqs; ++k) {
                const int pid = w.prereqs[k].prereq_id;
                if (pid >= 0 && pid < kWeaponChartCount && included[static_cast<size_t>(pid)]) {
                    best = std::max(best, col[static_cast<size_t>(pid)] + 1);
                }
            }
            if (best != col[static_cast<size_t>(i)]) {
                col[static_cast<size_t>(i)] = best;
                changed = true;
            }
        }
        if (!changed) break;
    }

    int max_c = 0;
    for (int i = 0; i < kWeaponChartCount; ++i) {
        if (included[static_cast<size_t>(i)]) {
            max_c = std::max(max_c, col[static_cast<size_t>(i)]);
        }
    }
    out.max_col = max_c;

    // 3. Bucket nodes by column and order rows via barycenter heuristic to minimize edge crossings
    std::vector<std::vector<int>> cols(static_cast<size_t>(max_c + 1));
    for (int i = 0; i < kWeaponChartCount; ++i) {
        if (included[static_cast<size_t>(i)]) {
            cols[static_cast<size_t>(col[static_cast<size_t>(i)])].push_back(i);
        }
    }

    std::array<float, kWeaponChartCount> row_pos{};
    row_pos.fill(0.0f);

    // Column 0: group melee before shot, primary before external, then by id
    std::sort(cols[0].begin(), cols[0].end(), [&](int a, int b) {
        if (external[static_cast<size_t>(a)] != external[static_cast<size_t>(b)]) {
            return !external[static_cast<size_t>(a)];
        }
        if (weapons_[static_cast<size_t>(a)].is_shot != weapons_[static_cast<size_t>(b)].is_shot) {
            return !weapons_[static_cast<size_t>(a)].is_shot;
        }
        return a < b;
    });
    for (size_t r = 0; r < cols[0].size(); ++r) {
        row_pos[static_cast<size_t>(cols[0][r])] = static_cast<float>(r);
    }

    // Forward pass: sort col c by average parent row
    for (int c = 1; c <= max_c; ++c) {
        auto& vec = cols[static_cast<size_t>(c)];
        auto bary = [&](int id) -> float {
            const auto& w = weapons_[static_cast<size_t>(id)];
            float sum = 0.0f;
            int cnt = 0;
            for (int k = 0; k < w.num_prereqs; ++k) {
                int pid = w.prereqs[k].prereq_id;
                if (pid >= 0 && pid < kWeaponChartCount && included[static_cast<size_t>(pid)]) {
                    sum += row_pos[static_cast<size_t>(pid)];
                    ++cnt;
                }
            }
            return (cnt > 0) ? (sum / static_cast<float>(cnt)) : static_cast<float>(id);
        };
        std::sort(vec.begin(), vec.end(), [&](int a, int b) {
            float ba = bary(a);
            float bb = bary(b);
            if (std::fabs(ba - bb) > 0.01f) return ba < bb;
            return a < b;
        });
        for (size_t r = 0; r < vec.size(); ++r) {
            row_pos[static_cast<size_t>(vec[r])] = static_cast<float>(r);
        }
    }

    // Emit final layout coordinates
    int max_rows = 0;
    for (int c = 0; c <= max_c; ++c) {
        const auto& vec = cols[static_cast<size_t>(c)];
        max_rows = std::max(max_rows, static_cast<int>(vec.size()));
        for (int r = 0; r < static_cast<int>(vec.size()); ++r) {
            WeaponChartNodeLayout n{};
            n.weapon_id          = vec[static_cast<size_t>(r)];
            n.col                = c;
            n.row                = r;
            n.x                  = kPadX + c * kColStep;
            n.y                  = kPadY + r * kRowStep;
            n.is_external_prereq = external[static_cast<size_t>(n.weapon_id)];
            out.nodes.push_back(n);
        }
    }

    out.content_w = kPadX * 2 + (max_c + 1) * kColStep - (kColStep - kNodeW);
    out.content_h = kPadY * 2 + std::max(1, max_rows) * kRowStep;
}

void WeaponChartData::read_runtime_snapshot(const EeMemory* mem, WeaponChartSnapshot& out) const {
    out = WeaponChartSnapshot{};
    if (!mem || !mem->main_ram()) return;
    const uint8_t* ram = mem->main_ram();

    // Check currently developing weapon ID: *(uint32_t*)0x00299CD8 -> +10076 == weapon_id * 3
    int dev_id = -1;
    const uint32_t mgr_ptr = rd32_le(ram + kWeaponDevMgrPtrAddr);
    if (mgr_ptr >= 0x00100000u && mgr_ptr + 10080u < 0x02000000u) {
        const int32_t raw_dev = rd32s_le(ram + mgr_ptr + 10076u);
        if (raw_dev >= 0 && raw_dev < kWeaponChartCount * 3 && (raw_dev % 3) == 0) {
            dev_id = raw_dev / 3;
        }
    }
    out.developing_id = dev_id;

    uint64_t h = 0xCBF29CE484222325ull;
    for (int i = 0; i < kWeaponChartCount; ++i) {
        const uint8_t* slot = ram + kWeaponStatusArrayAddr + static_cast<size_t>(i) * 72u;
        const int8_t  raw_st   = static_cast<int8_t>(slot[0]);
        const int8_t  lvl      = std::clamp<int8_t>(static_cast<int8_t>(slot[1]), 0, 2);
        const int32_t use_cnt  = std::max<int32_t>(0, rd32s_le(slot + 4u));
        const int32_t dev_exp  = std::max<int32_t>(0, rd32s_le(slot + 8u));

        WeaponRuntimeStatus st{};
        st.level     = lvl;
        st.use_count = use_cnt;
        st.dev_exp   = dev_exp;
        if (raw_st >= 5) {
            st.state = WeaponDevState::Owned;
            ++out.owned_count;
        } else if (i == dev_id) {
            st.state = WeaponDevState::Developing;
        } else if (raw_st == 2) {
            st.state = WeaponDevState::Available;
            ++out.available_count;
        } else {
            st.state = WeaponDevState::Locked;
        }
        out.status[static_cast<size_t>(i)] = st;

        h ^= (static_cast<uint64_t>(st.state) |
              (static_cast<uint64_t>(static_cast<uint8_t>(st.level)) << 8) |
              (static_cast<uint64_t>(static_cast<uint32_t>(st.dev_exp)) << 16)) ^
             (static_cast<uint64_t>(static_cast<uint32_t>(st.use_count)) << 40);
        h *= 0x100000001B3ull;
    }
    out.status_hash = h;
}

int WeaponChartData::remaining_exp(const WeaponPrereq& prereq, const WeaponChartSnapshot& snap) {
    if (prereq.prereq_id < 0 || prereq.prereq_id >= kWeaponChartCount) return 0;
    const auto& pst = snap.status[static_cast<size_t>(prereq.prereq_id)];
    const int rem = prereq.req_exp - pst.dev_exp;
    return rem > 0 ? rem : 0;
}

int WeaponChartData::remaining_uses_for_exp(int32_t cur_use_count, int32_t cur_dev_exp, int32_t req_exp) {
    int32_t exp = cur_dev_exp;
    if (exp >= req_exp) return 0;
    int32_t u = std::max<int32_t>(0, cur_use_count);
    int32_t uses = 0;
    while (exp < req_exp && u < 9) {
        exp += (10 - u);
        ++u;
        ++uses;
    }
    if (exp < req_exp) {
        uses += (req_exp - exp);
    }
    return static_cast<int>(uses);
}

int WeaponChartData::remaining_uses(const WeaponPrereq& prereq, const WeaponChartSnapshot& snap) {
    if (prereq.prereq_id < 0 || prereq.prereq_id >= kWeaponChartCount) return 0;
    const auto& pst = snap.status[static_cast<size_t>(prereq.prereq_id)];
    return remaining_uses_for_exp(pst.use_count, pst.dev_exp, prereq.req_exp);
}

int WeaponChartData::total_remaining_exp(int weapon_id, const WeaponChartSnapshot& snap) const {
    if (weapon_id < 0 || weapon_id >= kWeaponChartCount) return 0;
    const auto& w = weapons_[static_cast<size_t>(weapon_id)];
    int sum = 0;
    for (int k = 0; k < w.num_prereqs; ++k) {
        sum += remaining_exp(w.prereqs[k], snap);
    }
    return sum;
}

int WeaponChartData::clamp_selection(WeaponChartTab tab, int current_weapon_id) const {
    const auto& lay = layout(tab);
    if (lay.nodes.empty()) return 0;
    if (lay.find_node(current_weapon_id)) return current_weapon_id;
    return lay.nodes.front().weapon_id;
}

int WeaponChartData::navigate(WeaponChartTab tab, int current_weapon_id, int dx, int dy) const {
    const auto& lay = layout(tab);
    if (lay.nodes.empty()) return 0;
    const WeaponChartNodeLayout* cur = lay.find_node(current_weapon_id);
    if (!cur) return lay.nodes.front().weapon_id;

    // Vertical movement: stay in the same column, wrap around at ends
    if (dy != 0 && dx == 0) {
        std::vector<const WeaponChartNodeLayout*> same_col;
        for (const auto& n : lay.nodes) {
            if (n.col == cur->col) same_col.push_back(&n);
        }
        std::sort(same_col.begin(), same_col.end(),
                  [](const WeaponChartNodeLayout* a, const WeaponChartNodeLayout* b) { return a->row < b->row; });
        int idx = 0;
        for (int i = 0; i < static_cast<int>(same_col.size()); ++i) {
            if (same_col[static_cast<size_t>(i)]->weapon_id == cur->weapon_id) {
                idx = i;
                break;
            }
        }
        const int sz = static_cast<int>(same_col.size());
        if (sz > 1) {
            int next = (idx + (dy > 0 ? 1 : -1) + sz) % sz;
            return same_col[static_cast<size_t>(next)]->weapon_id;
        }
        return cur->weapon_id;
    }

    // Horizontal movement: move to adjacent column in dx direction; prefer directly connected nodes,
    // otherwise pick vertically closest node.
    if (dx != 0) {
        const int target_col = cur->col + (dx > 0 ? 1 : -1);
        if (target_col < 0 || target_col > lay.max_col) return cur->weapon_id;

        const auto& cw = weapons_[static_cast<size_t>(cur->weapon_id)];
        auto is_connected = [&](int other_id) -> bool {
            if (dx > 0) {
                for (int cid : cw.children) if (cid == other_id) return true;
            } else {
                for (int k = 0; k < cw.num_prereqs; ++k) if (cw.prereqs[k].prereq_id == other_id) return true;
            }
            return false;
        };

        int best_id = cur->weapon_id;
        int best_score = 1 << 30;
        for (const auto& n : lay.nodes) {
            if (n.col != target_col) continue;
            int dy_abs = std::abs(n.y - cur->y);
            // Strongly prefer directly connected parent/child in the adjacent column
            int score = is_connected(n.weapon_id) ? dy_abs : (dy_abs + 10000);
            if (score < best_score) {
                best_score = score;
                best_id = n.weapon_id;
            }
        }
        return best_id;
    }

    return cur->weapon_id;
}

WeaponChartData& global_weapon_chart_data() {
    static WeaponChartData s_data;
    return s_data;
}

GotfSmallFont& global_gotf_font() {
    static GotfSmallFont s_font;
    return s_font;
}

void init_weapon_chart_assets(const DiscFs* disc, const EeMemory* mem) {
    global_gotf_font().load(disc, mem);
    global_weapon_chart_data().load_from_disc_and_memory(disc, mem);
    global_force_crash_list_data().load_from_disc(disc);
}

} // namespace bfe
