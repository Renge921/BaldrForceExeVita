#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace bfe {

class DiscFs;
class EeMemory;
class GotfSmallFont;

constexpr int kWeaponChartCount = 63;

// EE RAM addresses verified in SLPM_659.04
constexpr uint32_t kWeaponDevTableAddr    = 0x003BC2A0u; // 63 * 24 bytes (3 prereqs * {int32_t id, int32_t req_base})
constexpr uint32_t kWeaponStatusArrayAddr = 0x0025A194u; // 0x0025A088 + 268; stride = 72 bytes (3 levels * 24B)
constexpr uint32_t kWeaponDevMgrPtrAddr   = 0x00299CD8u; // *(0x00299CD8) + 10076 = currently developing weapon_id * 3
constexpr int32_t  kWeaponReqExpBonus     = 25;          // func_001d7054 checks dev_exp (+8) >= req_base + 25

enum class WeaponChartTab : int {
    ALL   = 0,
    MELEE = 1,
    SHOT  = 2,
};

enum class WeaponDevState : uint8_t {
    Locked     = 0, // Prerequisites not yet satisfied (raw state == 0 or 1)
    Available  = 1, // Prerequisites met, can start development in Equipment menu (raw state == 2)
    Developing = 2, // Currently selected for development (dev_mgr + 10076 == id * 3)
    Owned      = 3, // Developed / owned (raw state >= 5)
};

struct WeaponPrereq {
    int32_t prereq_id = -1; // 0..62, or -1 if unused
    int32_t req_exp   = 0;  // Actual required development EXP (table_val + 25)
};

struct WeaponStaticInfo {
    int              id = 0;
    std::string      name_sjis;        // Shift-JIS name from TOORU.WAZ (or fallback "W00")
    bool             is_shot = false;  // false = Melee, true = Shot (from TOORU.WAZ hdr[41])
    int16_t          heat = 0;         // Base heat cost (from TOORU.WAZ hdr[42])
    int              num_prereqs = 0;  // 0..3
    WeaponPrereq     prereqs[3]{};
    std::vector<int> children;         // Reverse edges: weapons that require this weapon
};

struct WeaponRuntimeStatus {
    WeaponDevState state     = WeaponDevState::Locked;
    int8_t         level     = 0; // 0=Lv1, 1=Lv2, 2=Lv3 (slot + 1)
    int32_t        use_count = 0; // Cumulative usage count (slot + 4; governs EXP decay max(1, 10 - use_count))
    int32_t        dev_exp   = 0; // Cumulative development EXP (slot + 8; checked against req_exp in func_001d7054)
};

struct WeaponChartNodeLayout {
    int  weapon_id          = 0;
    int  col                = 0;
    int  row                = 0;
    int  x                  = 0; // World pixel X inside tree canvas
    int  y                  = 0; // World pixel Y inside tree canvas
    bool is_external_prereq = false; // True when shown in MELEE/SHOT tab solely as a cross-category parent
};

struct WeaponChartLayout {
    std::vector<WeaponChartNodeLayout> nodes;
    int content_w = 0;
    int content_h = 0;
    int max_col   = 0;

    const WeaponChartNodeLayout* find_node(int weapon_id) const;
};

struct WeaponChartSnapshot {
    std::array<WeaponRuntimeStatus, kWeaponChartCount> status{};
    uint64_t status_hash = 0;
    int      owned_count = 0;
    int      available_count = 0;
    int      developing_id = -1;
};

class WeaponChartData {
public:
    static constexpr int kNodeW   = 172;
    static constexpr int kNodeH   = 44;
    static constexpr int kColStep = 224; // kNodeW + 52px routing gutter
    static constexpr int kRowStep = 56;  // kNodeH + 12px vertical gap
    static constexpr int kPadX    = 20;
    static constexpr int kPadY    = 16;

    WeaponChartData();

    // Load 63-weapon development table from EeMemory (0x003BC2A0) and names/categories from DiscFs (TOORU.WAZ).
    bool load_from_disc_and_memory(const DiscFs* disc, const EeMemory* mem);

    // Load directly from raw buffers (for unit tests).
    bool load_from_dev_table(const uint8_t* dev_table_1512, size_t size,
                             const std::vector<std::string>* names_sjis = nullptr,
                             const std::vector<bool>* is_shot = nullptr);

    bool is_loaded() const { return loaded_; }

    const WeaponStaticInfo& weapon(int id) const { return weapons_[static_cast<size_t>(id)]; }
    const WeaponChartLayout& layout(WeaponChartTab tab) const {
        int idx = static_cast<int>(tab);
        if (idx < 0 || idx > 2) idx = 0;
        return layouts_[idx];
    }

    // Read live weapon states and usage counts from guest EeMemory.
    void read_runtime_snapshot(const EeMemory* mem, WeaponChartSnapshot& out) const;

    // Compute remaining development EXP for a specific prerequisite (0 if already satisfied).
    static int remaining_exp(const WeaponPrereq& prereq, const WeaponChartSnapshot& snap);

    // Compute exact remaining uses needed to reach req_exp from (cur_use_count, cur_dev_exp),
    // matching func_001baa38: each use adds max(1, 10 - use_count) EXP and increments use_count.
    static int remaining_uses_for_exp(int32_t cur_use_count, int32_t cur_dev_exp, int32_t req_exp);

    // Compute exact remaining uses needed for a specific prerequisite (0 if already satisfied).
    static int remaining_uses(const WeaponPrereq& prereq, const WeaponChartSnapshot& snap);

    // Compute total remaining EXP across all prerequisites of a weapon (0 if all met or initial).
    int total_remaining_exp(int weapon_id, const WeaponChartSnapshot& snap) const;

    // Spatial D-Pad navigation on the current tab layout.
    int navigate(WeaponChartTab tab, int current_weapon_id, int dx, int dy) const;

    // Ensure a valid weapon_id for the given tab (keeps current_id if present in tab, else first node).
    int clamp_selection(WeaponChartTab tab, int current_weapon_id) const;

private:
    bool loaded_ = false;
    std::array<WeaponStaticInfo, kWeaponChartCount> weapons_{};
    WeaponChartLayout layouts_[3]{};

    void rebuild_children_and_layouts();
    void build_tab_layout(WeaponChartTab tab, WeaponChartLayout& out) const;
    bool load_tooru_waz_names(const DiscFs* disc);
};

// Process-wide instances initialized at boot from DiscFs + EeMemory and read by OverlayUiCanvas / AppUiController.
WeaponChartData& global_weapon_chart_data();
GotfSmallFont&   global_gotf_font();
void             init_weapon_chart_assets(const DiscFs* disc, const EeMemory* mem);

} // namespace bfe
