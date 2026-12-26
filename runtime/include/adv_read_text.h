#pragma once

#include "disc_fs.h"
#include "memory.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bfe {

namespace adv_read_addr {
    constexpr uint32_t kSysDataBase      = 0x00299d30u; // System data base (0x002a0000 - 25296)
    constexpr uint32_t kSysReadMaxArray  = 0x0029cb44u; // int16_t[583] (kSysDataBase + 11796)
    constexpr uint32_t kSysSkipAllConfig = 0x0029cfe0u; // int16_t (kSysDataBase + 12976): 0 = Skip All, non-0 = Read Only
    constexpr uint32_t kScenarioCount    = 583u;
    constexpr uint32_t kSaveOffScenarioId = 10008u;     // int32_t inside save_obj
    constexpr uint32_t kSaveOffCmdIdx     = 10012u;     // int32_t inside save_obj
    constexpr uint32_t kFuncAdvStep       = 0x0013c640u;
    constexpr uint32_t kFuncMsgWinDraw    = 0x001601e0u;
} // namespace adv_read_addr

struct DialogueEvalResult {
    bool native_read    = false;
    bool cross_read     = false;
    bool effective_read = false;
    bool is_short       = false;
};

// Persistent cross-route read-text database.
//
// The original PS2 game tracks read progress only per scenario ID as max_cmd_index[583].
// When a player enters another route containing identical or nearly identical dialogue lines
// (often differing only by @v voice ID or @f face ID tags), the game treats them as unread.
//
// This manager tracks normalized (speaker_id, text) hashes and consecutive-line pair hashes:
//   - Normal lines (> 16 bytes normalized): matched by single-line hash.
//   - Short lines (<= 16 bytes normalized, e.g. "……", "はい"): matched only when the previous
//     line was effectively read AND the (prev_line, cur_line) pair hash exists in the database,
//     preventing false skips of short generic lines inside unseen scenes.
class AdvReadTextManager {
public:
    static constexpr size_t   kShortTextMaxBytes = 16u;
    static constexpr uint32_t kDbVersion         = 2u;

    void init(const std::string& db_path);
    void reset();

    bool load(const std::string& path);
    bool save(const std::string& path) const;
    void flush_if_dirty();

    // Normalize Shift-JIS dialogue text by removing ASCII @v... (voice) and @f... (face) tags
    // while strictly respecting Shift-JIS 2-byte character boundaries (so 0x81 0x40 etc. are safe).
    static std::string normalize_dialogue_text(const std::string& raw);
    static uint64_t hash_line(uint32_t speaker_id, const std::string& norm_text);
    static uint64_t hash_pair(uint64_t prev_hash, uint64_t cur_hash);

    // Evaluate whether a dialogue line is read (native or cross-route) and optionally record it
    // into the database AFTER evaluation.
    DialogueEvalResult on_dialogue_shown(uint32_t speaker_id,
                                         const std::string& raw_text,
                                         uint32_t scenario_id,
                                         uint32_t cmd_idx,
                                         bool native_read,
                                         bool cross_route_enabled,
                                         bool record_to_db = true);

    // True when the currently displayed line was marked read solely via the cross-route database
    // and we should temporarily satisfy the game's native read-check inside adv_step / MsgWin::Draw.
    bool should_override_native_read(const EeMemory* mem, bool cross_route_enabled) const;

    // Reset per-scene transient flow state and persist any dirty changes.
    void on_scene_reset();

    // Periodically flush dirty entries to disk on VSync.
    void tick_vsync();

    // Automatically import already-read dialogue lines from the game's system save array
    // (0x0029cb44: int16_t[583]) by parsing scenario .BIN bytecodes from DiscFs.
    // Pass the currently playing scenario ID as exclude_sid so live gameplay progress is
    // recorded strictly line-by-line by on_dialogue_shown() and never pre-imported as read.
    // Returns the number of newly inserted line hashes.
    size_t sync_from_system_save(const EeMemory* mem,
                                 const DiscFs* disc,
                                 uint32_t exclude_sid = 0xFFFFFFFFu);

    // Parse a scenario bytecode slice [0, code_sz) and import all cmd_id 83/84 dialogue lines
    // with cmd_idx < max_cmd_limit (strictly less, matching the game's native read check).
    // Returns number of newly inserted line hashes.
    size_t import_scenario_bytecode(const uint8_t* code, size_t code_sz, int32_t max_cmd_limit);

    size_t line_count() const { return line_hashes_.size(); }
    size_t pair_count() const { return pair_hashes_.size(); }
    bool   is_dirty() const { return dirty_; }
    bool   has_line_hash(uint64_t h) const { return line_hashes_.count(h) != 0; }
    bool   has_pair_hash(uint64_t h) const { return pair_hashes_.count(h) != 0; }
    int16_t synced_max_cmd(size_t sid) const {
        return sid < adv_read_addr::kScenarioCount ? synced_max_cmd_[sid] : 0;
    }

private:
    struct ScenarioLoc {
        size_t   nam_index = 0;
        uint32_t start_off = 0;
        uint32_t end_off   = 0;
    };

    bool build_scenario_index(const DiscFs* disc);
    size_t import_scenario_from_disc(const DiscFs* disc, uint32_t sid, int32_t max_cmd_limit);

    std::string db_path_;
    std::unordered_set<uint64_t> line_hashes_;
    std::unordered_set<uint64_t> pair_hashes_;
    std::array<int16_t, adv_read_addr::kScenarioCount> synced_max_cmd_{};

    // Cached checksum of guest kSysReadMaxArray so per-frame checks are O(1) when unchanged.
    uint64_t last_sys_checksum_     = 0;
    uint32_t last_sys_exclude_sid_  = 0xFFFFFFFFu;
    bool     has_last_sys_checksum_ = false;

    // Lazy ALLPAC scenario index for automatic system-save import.
    bool scenario_index_built_ = false;
    std::vector<uint8_t> allpac_hed_;
    std::unordered_map<uint32_t, ScenarioLoc> scenario_locs_;

    // Per-dialogue-flow state.
    uint64_t prev_hash_           = 0;
    bool     has_prev_            = false;
    bool     prev_line_was_read_  = false;
    bool     cur_line_cross_read_ = false;
    uint32_t cur_scenario_id_     = 0xFFFFFFFFu;

    // Persistence throttling.
    bool     dirty_             = false;
    uint32_t dirty_writes_      = 0;
    uint32_t frames_since_save_ = 0;
};

} // namespace bfe
