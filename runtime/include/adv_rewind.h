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
    constexpr uint32_t kLoadClearFlag   = 0x00255b28u; // 0x00250000 + 23336
    constexpr uint32_t kPostLoadDst     = 0x00299a38u; // 0x002a0000 - 26056 (38 bytes)
    constexpr uint32_t kPostLoadSrc     = 0x00299b40u; // 0x002a0000 - 25792 (38 bytes)
    constexpr uint32_t kSceneMgrPtr     = 0x00299c8cu; // *(0x002a0000 - 25460)
    constexpr uint32_t kSaveObjPtr      = 0x00299cd8u; // *(0x002a0000 - 25384)
    constexpr uint32_t kScriptArgPtr    = 0x00299cdcu; // *(0x002a0000 - 25380)
    constexpr uint32_t kScriptMgrPtr    = 0x00299d10u; // *(0x002a0000 - 25328)
    constexpr uint32_t kMsgWinArray     = 0x002df8e0u; // CMessageWindow*[16] (0x002e0000 - 1824)
    constexpr uint32_t kMsgBoxArray     = 0x002df920u; // CMessageBox*[16]    (0x002e0000 - 1760)
    constexpr uint32_t kMsgCursorPtr    = 0x002df960u; // CMessageCursor*     (0x002e0000 - 1696)
    constexpr uint32_t kStandArray      = 0x002df968u; // Character stand*[5] (0x002e0000 - 1688)
    constexpr uint32_t kMiniCharArray   = 0x002e28b0u; // CMiniCharWindow*[16](0x002e0000 + 10432)
    constexpr uint32_t kBgObjPtr        = 0x002e2900u; // Active background object (0x002e0000 + 10496)
    constexpr uint32_t kTransObjPtr     = 0x002e2904u; // Screen transition/fade overlay object
    constexpr uint32_t kMenuObjPtr      = 0x002e2908u; // ADV menu controller
    constexpr uint32_t kSelObjPtr       = 0x002e2910u; // Choice controller pointer
    constexpr uint32_t kBacklogUiPtr    = 0x002e2914u; // Active backlog UI object (vtable 0x003a6dc8)
    constexpr uint32_t kModalObjPtr     = 0x002e2940u; // Modal dialog pointer
    constexpr uint32_t kBacklogMgrPtr   = 0x002e29a4u; // Backlog linked-list manager
    constexpr uint32_t kMainState       = 0x002e2ba8u; // ADV main_st
    constexpr uint32_t kSubState        = 0x002e2bacu; // ADV sub_st
    constexpr uint32_t kMainStateAux    = 0x002e2bb4u; // 0x002e0000 + 11188
    constexpr uint32_t kSkipToggleFlag  = 0x002e2bc0u; // uint8_t toggle skip flag
    constexpr uint32_t kSkipHoldFlag    = 0x002e2beau; // uint8_t R1 skip flag
    constexpr uint32_t kSkipBtnFlag     = 0x002e2bebu; // uint8_t Square skip flag
    constexpr uint32_t kAutoToggleFlag  = 0x002e2bffu; // uint8_t auto mode flag
    constexpr uint32_t kFadeFlagC08     = 0x002e2c08u; // 0x002e0000 + 11272
    constexpr uint32_t kLoadFlagC09     = 0x002e2c09u; // 0x002e0000 + 11273
    constexpr uint32_t kStandVtable     = 0x003a7c28u; // Stand object vtable (0x003a0000 + 31784)

    // In-memory snapshot / quick-load slot 998 layout (used by func_00183a70 / func_0013b7b8)
    constexpr uint32_t kSaveSlotBuf     = 0x0055ae30u; // 0x00560000 - 20944 (serialization scratch)
    constexpr uint32_t kSlot998AuxSrc   = 0x0055d5a4u; // 0x00560000 - 10844
    constexpr uint32_t kSlot998Main     = 0x00560450u; // 0x00560000 + 1104  (10,136 bytes)
    constexpr uint32_t kSlot998VarDst   = 0x00562be8u; // 0x00560000 + 11240 (51,124 bytes)
    constexpr uint32_t kSlot998BatDst   = 0x0056f3a0u; // 0x00570000 - 3168  (10,668 bytes)

    constexpr uint32_t kVarSrc          = 0x002f3e70u; // 0x002f0000 + 15984 (51,124 bytes)
    constexpr uint32_t kBatSrc          = 0x0025a088u; // 0x00260000 - 24440 (10,668 bytes)

    constexpr uint32_t kMainDataSize    = 10136u;
    constexpr uint32_t kVarDataSize     = 0xc7b4u;     // 51,124 bytes
    constexpr uint32_t kBatDataSize     = 10668u;      // 10,668 bytes

    // save_obj vs serialized main_data field offsets (verified from func_00183308 / func_001837f8)
    constexpr uint32_t kSaveOffScriptName   = 8628u;  // 32 bytes -> main_data + 8624
    constexpr uint32_t kSaveOffLoopSe1      = 8660u;  // 32 bytes -> main_data + 8656
    constexpr uint32_t kSaveOffLoopSe2      = 8692u;  // 32 bytes -> main_data + 8688
    constexpr uint32_t kSaveOffStandDetail  = 8724u;  // 5 * 64 bytes -> main_data + 8758
    constexpr uint32_t kSaveOffFlag9044     = 9044u;  // uint8_t  -> main_data + 9078
    constexpr uint32_t kSaveOffFlag9045     = 9045u;  // uint8_t  -> main_data + 9079
    constexpr uint32_t kSaveOffFlag9046     = 9046u;  // uint8_t  -> main_data + 9080
    constexpr uint32_t kSaveOffColor9050    = 9050u;  // uint16_t -> main_data + 9084
    constexpr uint32_t kSaveOffBgSub        = 9052u;  // int32_t  -> main_data + 9088
    constexpr uint32_t kSaveOffBgId         = 9056u;  // int32_t  -> main_data + 9092
    constexpr uint32_t kSaveOffStandIds     = 9060u;  // 5 * int32_t -> main_data + 9096
    constexpr uint32_t kSaveOffBgmId        = 10016u; // int32_t  -> main_data + 10052
    constexpr uint32_t kSaveOffLogCount     = 10064u; // uint32_t
    constexpr uint32_t kSaveOffLoadFlag     = 10080u; // uint8_t

    constexpr uint32_t kMainOffScriptName   = 8624u;
    constexpr uint32_t kMainOffFlag9044     = 9078u;
    constexpr uint32_t kMainOffFlag9045     = 9079u;
    constexpr uint32_t kMainOffFlag9046     = 9080u;
    constexpr uint32_t kMainOffColor9050    = 9084u;
    constexpr uint32_t kMainOffBgSub        = 9088u;
    constexpr uint32_t kMainOffBgId         = 9092u;

    // Guest functions
    constexpr uint32_t kFuncStopVoice   = 0x0011c3f8u; // void stop_voice()
    constexpr uint32_t kFuncPlayLoopSe  = 0x0011f398u; // void play_loop_se(const char*, int ch, int mode)
    constexpr uint32_t kFuncPlayBatSe   = 0x0012efe0u; // void play_battle_se(int table_idx, int loop_mode)
    constexpr uint32_t kBatSeComboLimit = 5u;          // Battle SE table0[5] -> SE.MSH se_id=12 (BEEP)
    constexpr uint32_t kFuncSyncSaveObj = 0x001398a8u; // void sync_live_scene_to_save_obj()
    constexpr uint32_t kFuncAddSceneObj = 0x00139b30u; // void* add_scene_obj(void* obj, void* args)
    constexpr uint32_t kFuncSnapStands  = 0x0013ac88u; // void snap_stands_to_visible()
    constexpr uint32_t kFuncPushBacklog = 0x0013ae90u; // void push_backlog(uint32_t voice_id, const char* text)
    constexpr uint32_t kFuncPlayBgm     = 0x0013afa0u; // void play_bgm(int bgm_id, int fade)
    constexpr uint32_t kFuncStopBgm     = 0x0013b008u; // void stop_bgm()
    constexpr uint32_t kFuncClearLog1   = 0x0013af58u; // void clear_backlog_1()
    constexpr uint32_t kFuncClearLog2   = 0x0013b150u; // void clear_backlog_2()
    constexpr uint32_t kFuncLoadSlot    = 0x0013b7b8u; // void load_slot(int slot_id)
    constexpr uint32_t kFuncQuickSave   = 0x0013bb28u; // void update_quick_save(int mode)
    constexpr uint32_t kFuncRestoreScr  = 0x0016ab60u; // void restore_script(mgr, arg, name)
    constexpr uint32_t kFuncObjCtor     = 0x0016c800u; // void base_obj_ctor(void* obj)
    constexpr uint32_t kFuncMgrInitObjs = 0x0016d818u; // void scene_mgr_init_new_objs(void* mgr)
    constexpr uint32_t kFuncMgrUpdate   = 0x0016d8a8u; // void scene_mgr_update_lists(void* mgr)
    constexpr uint32_t kFuncSerialize   = 0x00183308u; // void serialize_save_obj(void* save_obj, void* out_buf)
    constexpr uint32_t kFuncDeserialize = 0x001837f8u; // void deserialize_save_obj(void* save_obj, void* in_buf)
    constexpr uint32_t kFuncReadSlot998 = 0x00183a70u; // void read_slot_to_buf(void* save_obj, void* buf, int slot, int)
    constexpr uint32_t kFuncSetBatFlag1 = 0x0019bb90u; // void set_bat_flag_1(int)
    constexpr uint32_t kFuncUpdateBat   = 0x0019cec0u; // void sync_battle_save_data()
    constexpr uint32_t kFuncSyncBatLoad = 0x0019cf48u; // void sync_battle_after_load()
    constexpr uint32_t kFuncSetBatFlag2 = 0x001d12e0u; // void set_bat_flag_2(int)
    constexpr uint32_t kFuncMalloc      = 0x0022eb88u; // void* malloc(size_t)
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
    // When the target snapshot is in the same scene (same BG, script, and screen overlay flags),
    // performs a seamless in-place restore without fade-to-black or VSync stalls.
    // Otherwise falls back to native func_0013b7b8(998) full scene transition.
    bool restore_by_backlog_index(CpuContext& ctx, int backlog_idx);

    // True when `target` shares the exact same ADV scene (BG, script, screen filter flags)
    // as the current live guest state and can be restored without a black screen transition.
    static bool can_seamless_restore(EeMemory* mem, const AdvSnapshot& target);

    // True if the most recent restore_by_backlog_index() used the seamless same-scene path.
    bool last_restore_was_seamless() const { return last_restore_seamless_; }

    // Immediately completes the opening animation (state 0 -> 1) of any CMessageWindow
    // newly created right after a seamless rewind, so text appears without window-reopen delay.
    void snap_open_windows_if_needed(CpuContext& ctx);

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
    bool                    last_restore_seamless_ = false;
    bool                    snap_window_open_pending_ = false;
    bool                    pending_capture_ = false;
    uint32_t                pending_voice_id_ = 0;
    std::string             pending_text_;

    void push_bounded(AdvSnapshot&& snap);
    bool restore_seamless_same_scene(CpuContext& ctx, uint32_t save_obj, uint32_t scene_mgr);
};

} // namespace bfe
