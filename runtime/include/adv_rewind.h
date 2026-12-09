#pragma once

#include "cpu_context.h"
#include "memory.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace bfe {

// Guest EE memory constants for BALDR FORCE EXE (SLPM_659.04) ADV state & backlog
namespace adv_addr {
    constexpr uint32_t kSaveObjPtr      = 0x00299cd8u; // *(0x002a0000 - 25384)
    constexpr uint32_t kMsgWinArray     = 0x002df8e0u; // CMessageWindow*[16] (0x002e0000 - 1824)
    constexpr uint32_t kMsgBoxArray     = 0x002df920u; // CMessageBox*[16]    (0x002e0000 - 1760)
    constexpr uint32_t kMsgCursorPtr    = 0x002df960u; // CMessageCursor*     (0x002e0000 - 1696)
    constexpr uint32_t kMiniCharArray   = 0x002e28b0u; // CMiniCharWindow*[16](0x002e0000 + 10432)
    constexpr uint32_t kTransObjPtr     = 0x002e2904u; // Screen transition/fade overlay object
    constexpr uint32_t kMenuObjPtr      = 0x002e2908u; // ADV menu controller
    constexpr uint32_t kSelObjPtr       = 0x002e2910u; // Choice controller pointer
    constexpr uint32_t kBacklogUiPtr    = 0x002e2914u; // Active backlog UI object (vtable 0x003a6dc8)
    constexpr uint32_t kModalObjPtr     = 0x002e2940u; // Modal dialog pointer
    constexpr uint32_t kBacklogMgrPtr   = 0x002e29a4u; // Backlog linked-list manager
    constexpr uint32_t kMainState       = 0x002e2ba8u; // ADV main_st
    constexpr uint32_t kSubState        = 0x002e2bacu; // ADV sub_st
    constexpr uint32_t kSkipToggleFlag  = 0x002e2bc0u; // uint8_t toggle skip flag
    constexpr uint32_t kSkipHoldFlag    = 0x002e2beau; // uint8_t R1 skip flag
    constexpr uint32_t kSkipBtnFlag     = 0x002e2bebu; // uint8_t Square skip flag
    constexpr uint32_t kAutoToggleFlag  = 0x002e2bffu; // uint8_t auto mode flag

    // In-memory snapshot / quick-load slot 998 layout (used by func_00183a70 / func_0013b7b8)
    constexpr uint32_t kSaveSlotBuf     = 0x0055ae30u; // 0x00560000 - 20944 (serialization scratch)
    constexpr uint32_t kSlot998Main     = 0x00560450u; // 0x00560000 + 1104  (10,136 bytes)
    constexpr uint32_t kSlot998VarDst   = 0x00562be8u; // 0x00560000 + 11240 (51,124 bytes)
    constexpr uint32_t kSlot998BatDst   = 0x0056f3a0u; // 0x00570000 - 3168  (10,668 bytes)

    constexpr uint32_t kVarSrc          = 0x002f3e70u; // 0x002f0000 + 15984 (51,124 bytes)
    constexpr uint32_t kBatSrc          = 0x0025a088u; // 0x00260000 - 24440 (10,668 bytes)

    constexpr uint32_t kMainDataSize    = 10136u;
    constexpr uint32_t kVarDataSize     = 0xc7b4u;     // 51,124 bytes
    constexpr uint32_t kBatDataSize     = 10668u;      // 10,668 bytes

    // Guest functions
    constexpr uint32_t kFuncSyncSaveObj = 0x001398a8u; // void sync_live_scene_to_save_obj()
    constexpr uint32_t kFuncPushBacklog = 0x0013ae90u; // void push_backlog(uint32_t voice_id, const char* text)
    constexpr uint32_t kFuncClearLog1   = 0x0013af58u; // void clear_backlog_1()
    constexpr uint32_t kFuncClearLog2   = 0x0013b150u; // void clear_backlog_2()
    constexpr uint32_t kFuncLoadSlot    = 0x0013b7b8u; // void load_slot(int slot_id)
    constexpr uint32_t kFuncSerialize   = 0x00183308u; // void serialize_save_obj(void* save_obj, void* out_buf)
    constexpr uint32_t kFuncUpdateBat   = 0x0019cec0u; // void sync_battle_save_data()
} // namespace adv_addr

struct AdvSnapshot {
    std::vector<uint8_t> main_data; // 10,136 bytes
    std::vector<uint8_t> var_data;  // 51,124 bytes
    std::vector<uint8_t> bat_data;  // 10,668 bytes
    uint32_t             backlog_voice_id = 0;
    std::string          backlog_text;
};

// Manages a bounded ring buffer (default max 100 entries, ~7 MiB) of per-dialogue ADV
// game state snapshots aligned 1-to-1 with the native backlog entries.
// Supports:
//  - Rewind (step back 1 dialogue line via CROSS button)
//  - Backlog Jump (jump to any selected backlog line within snapshot history via SQUARE + confirm)
class AdvRewindManager {
public:
    static constexpr size_t kDefaultMaxSnapshots = 100u;

    explicit AdvRewindManager(size_t max_snapshots = kDefaultMaxSnapshots)
        : max_snapshots_(max_snapshots > 0 ? max_snapshots : 1u) {}

    void clear();

    size_t count() const { return history_.size(); }
    size_t max_snapshots() const { return max_snapshots_; }

    // True when at least one previous dialogue line exists to rewind to.
    bool can_rewind() const { return history_.size() >= 2u; }

    // backlog_idx: 0 = newest (current line), 1 = 1 line back, ..., count-1 = oldest.
    bool can_jump_to_backlog_index(int backlog_idx) const;

    // Called from HLE hook on func_0013ae90 (push_backlog).
    // Schedules snapshot capture for the top-level frame boundary (after func_00160d68 and
    // the ADV script handler have finished updating active window ID & save_obj fields).
    void schedule_capture(uint32_t voice_id, const std::string& text);

    // Captures any scheduled snapshot at top-level frame boundary (identical timing to manual SAVE).
    bool flush_pending_capture(CpuContext& ctx);

    // Direct capture (used internally by flush_pending_capture and tests).
    bool capture_from_guest(CpuContext& ctx, uint32_t voice_id, const std::string& text);

    // Push a synthetic snapshot directly (used by unit tests).
    void push_snapshot_for_test(AdvSnapshot snap);

    // Restore guest state to the dialogue at `backlog_idx` (0=current, 1=previous, ...).
    // Writes snapshot into in-memory slot 998, invokes func_0013b7b8(998), rebuilds backlog
    // entries up to the restored line, and truncates history_ to that point.
    bool restore_by_backlog_index(CpuContext& ctx, int backlog_idx);

    // Query currently highlighted backlog entry index from the native backlog UI object.
    // Returns 0..(n_entries-1) if a dialogue line is selected, or -1 if "Back" button / invalid.
    static int get_selected_backlog_index(EeMemory* mem);

    // True if the game is currently in an ADV choice prompt (sel_ptr != 0 or sub_st == 9).
    static bool is_adv_choice_active(EeMemory* mem);

    bool is_restoring() const { return restoring_; }
    bool is_suppress_next_capture() const { return suppress_next_capture_; }
    void clear_suppress_next_capture() { suppress_next_capture_ = false; }

    const AdvSnapshot& at(size_t pos) const { return history_.at(pos); }

private:
    size_t                  max_snapshots_ = kDefaultMaxSnapshots;
    std::deque<AdvSnapshot> history_;
    bool                    restoring_ = false;
    bool                    suppress_next_capture_ = false;
    bool                    pending_capture_ = false;
    uint32_t                pending_voice_id_ = 0;
    std::string             pending_text_;

    void push_bounded(AdvSnapshot&& snap);
};

} // namespace bfe
