#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace bfe {

class DiscFs;
class EeMemory;

constexpr int kForceCrashCount = 21;
constexpr int kForceCrashWazaBase = 192; // TOORU.WAZ entries 192..212

// EE RAM addresses verified in SLPM_659.04 (func_00152f0c / func_0013cf18)
constexpr uint32_t kForceCrashStatusArrayAddr = 0x0025B394u; // 0x0025A088 + 4876; stride = 24 bytes
constexpr uint32_t kForceCrashSysUnlockAddr   = 0x0029ABF5u; // 0x00299D30 + 3781; index 1..20 -> item_id 30..49
constexpr uint32_t kForceCrashDevMgrPtrAddr   = 0x00299CD8u; // *(0x00299CD8) + 10076 == 192 + fc_id when developing

enum class ForceCrashTab : int {
    ALL   = 0,
    MELEE = 1,
    SHOT  = 2,
};

enum class ForceCrashState : uint8_t {
    Locked     = 0, // Unlock condition not yet met
    Available  = 1, // Unlocked (in system save or current save == 2), ready to develop in Setup menu
    Developing = 2, // Currently selected for development (dev_mgr + 10076 == 192 + fc_id)
    Owned      = 3, // Developed / owned (raw state >= 5)
};

struct ForceCrashStaticInfo {
    int         id = 0;         // 0..20
    int         waza_id = 192;  // 192..212 in TOORU.WAZ
    int         item_id = -1;   // -1 for Cannon Breaker (initial), 30..49 in ITEMINFO.DAT
    std::string name_sjis;      // Shift-JIS name from TOORU.WAZ (or fallback "FC00")
    bool        is_shot = false;// false = Melee (0..10), true = Shot (11..20)
    int16_t     heat = 130;     // Heat cost from TOORU.WAZ hdr[42]
    std::string location_utf8;  // Route & chapter where unlock condition occurs
    std::string condition_utf8; // Concrete unlock condition
};

struct ForceCrashRuntimeStatus {
    ForceCrashState state        = ForceCrashState::Locked;
    bool            sys_unlocked = false; // System save unlock flag (0x0029ABF5 + id != 0; always true for id==0)
};

struct ForceCrashSnapshot {
    std::array<ForceCrashRuntimeStatus, kForceCrashCount> status{};
    uint64_t status_hash        = 0;
    int      owned_count        = 0;
    int      available_count    = 0;
    int      sys_unlocked_count = 0;
    int      developing_id      = -1; // 0..20 or -1
};

class ForceCrashListData {
public:
    ForceCrashListData();

    // Load 21 Force Crash names, categories, and heat costs from DiscFs (TOORU.WAZ entries 192..212).
    bool load_from_disc(const DiscFs* disc);

    // Override names/categories/heat directly (for unit tests).
    void set_entry_meta(int id, const std::string& name_sjis, bool is_shot, int16_t heat);

    bool is_loaded() const { return loaded_; }

    const ForceCrashStaticInfo& entry(int id) const {
        if (id < 0 || id >= kForceCrashCount) return entries_[0];
        return entries_[static_cast<size_t>(id)];
    }

    // Filtered list of FC IDs (0..20) for the given tab.
    const std::vector<int>& tab_ids(ForceCrashTab tab) const {
        int idx = static_cast<int>(tab);
        if (idx < 0 || idx > 2) idx = 0;
        return tab_ids_[idx];
    }

    // Read live Force Crash unlock/development/ownership status from guest EeMemory.
    void read_runtime_snapshot(const EeMemory* mem, ForceCrashSnapshot& out) const;

    // Ensure a valid fc_id for the given tab.
    int clamp_selection(ForceCrashTab tab, int current_fc_id) const;

    // 2-column grid navigation (dx = -1/+1 switches column, dy = -1/+1 moves row with wrap).
    int navigate(ForceCrashTab tab, int current_fc_id, int dx, int dy) const;

private:
    bool loaded_ = false;
    std::array<ForceCrashStaticInfo, kForceCrashCount> entries_{};
    std::vector<int> tab_ids_[3];

    void rebuild_tabs();
    bool load_tooru_waz_entries(const DiscFs* disc);
};

ForceCrashListData& global_force_crash_list_data();

} // namespace bfe
