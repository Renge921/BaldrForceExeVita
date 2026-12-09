#include "adv_rewind.h"
#include "recomp_runtime.h"

#include <cstdio>
#include <cstring>

namespace bfe {

namespace {

bool is_valid_ram_range(uint32_t addr, uint32_t size) {
    if (addr < 0x00100000u) return false;
    if (size > EeMemory::MAIN_RAM_SIZE) return false;
    return addr <= EeMemory::MAIN_RAM_SIZE - size;
}

} // namespace

void AdvRewindManager::clear() {
    if (restoring_) return;
    history_.clear();
    suppress_next_capture_ = false;
    pending_capture_ = false;
    pending_voice_id_ = 0;
    pending_text_.clear();
}

void AdvRewindManager::schedule_capture(uint32_t voice_id, const std::string& text) {
    if (restoring_) {
        return;
    }
    if (suppress_next_capture_) {
        // After func_0013b7b8(998), main_st==9 invokes func_00160d68(..., 1) -> func_0013ae90
        // once to re-display the restored line. We already keep that snapshot at history_.back(),
        // so skip duplicating it.
        suppress_next_capture_ = false;
        return;
    }
    pending_capture_ = true;
    pending_voice_id_ = voice_id;
    pending_text_ = text;
}

bool AdvRewindManager::flush_pending_capture(CpuContext& ctx) {
    if (!pending_capture_) return false;
    pending_capture_ = false;
    uint32_t vid = pending_voice_id_;
    std::string txt = std::move(pending_text_);
    pending_voice_id_ = 0;
    pending_text_.clear();
    return capture_from_guest(ctx, vid, txt);
}

bool AdvRewindManager::can_jump_to_backlog_index(int backlog_idx) const {
    if (backlog_idx < 0) return false;
    return static_cast<size_t>(backlog_idx) < history_.size();
}

void AdvRewindManager::push_bounded(AdvSnapshot&& snap) {
    history_.push_back(std::move(snap));
    while (history_.size() > max_snapshots_) {
        history_.pop_front();
    }
}

void AdvRewindManager::push_snapshot_for_test(AdvSnapshot snap) {
    push_bounded(std::move(snap));
}

bool AdvRewindManager::capture_from_guest(CpuContext& ctx, uint32_t voice_id, const std::string& text) {
    if (restoring_) {
        return false;
    }
    if (suppress_next_capture_) {
        // After func_0013b7b8(998), main_st==9 invokes func_00160d68(..., 1) -> func_0013ae90
        // once to re-display the restored line. We already keep that snapshot at history_.back(),
        // so skip duplicating it.
        suppress_next_capture_ = false;
        return false;
    }
    if (!ctx.mem) return false;

    uint32_t save_obj = ctx.mem->read32(adv_addr::kSaveObjPtr);
    if (!is_valid_ram_range(save_obj, 1024u)) {
        return false;
    }

    // Sync live message windows / stands / BG into save_obj via native func_001398a8,
    // serialize into scratch buffer 0x0055ae30 via func_00183308, and sync battle/status
    // fields via func_0019cec0 (identical to func_0013bb28 quick-save).
    {
        CpuContext sub0 = ctx;
        sub0.set_u32(31, 0u);
        dispatch_indirect_call(sub0, adv_addr::kFuncSyncSaveObj);

        CpuContext sub = ctx;
        sub.set_u32(4, save_obj);
        sub.set_u32(5, adv_addr::kSaveSlotBuf);
        sub.set_u32(31, 0u);
        dispatch_indirect_call(sub, adv_addr::kFuncSerialize);

        CpuContext sub2 = ctx;
        sub2.set_u32(31, 0u);
        dispatch_indirect_call(sub2, adv_addr::kFuncUpdateBat);
    }

    // Mirror func_0013bb28's +1 adjustment on offset 10048 when sub_st==37 or save_obj+9344!=0
    uint32_t sub_st = ctx.mem->read32(adv_addr::kSubState);
    if (sub_st == 37u) {
        uint32_t v = ctx.mem->read32(adv_addr::kSaveSlotBuf + 10048u);
        ctx.mem->write32(adv_addr::kSaveSlotBuf + 10048u, v + 1u);
    }
    if (ctx.mem->read32(save_obj + 9344u) != 0u) {
        uint32_t v = ctx.mem->read32(adv_addr::kSaveSlotBuf + 10048u);
        ctx.mem->write32(adv_addr::kSaveSlotBuf + 10048u, v + 1u);
    }

    AdvSnapshot snap{};
    snap.main_data.resize(adv_addr::kMainDataSize);
    snap.var_data.resize(adv_addr::kVarDataSize);
    snap.bat_data.resize(adv_addr::kBatDataSize);

    const uint8_t* ram = ctx.mem->main_ram();
    std::memcpy(snap.main_data.data(), ram + adv_addr::kSaveSlotBuf, adv_addr::kMainDataSize);
    std::memcpy(snap.var_data.data(),  ram + adv_addr::kVarSrc,      adv_addr::kVarDataSize);
    std::memcpy(snap.bat_data.data(),  ram + adv_addr::kBatSrc,      adv_addr::kBatDataSize);
    snap.backlog_voice_id = voice_id;
    snap.backlog_text     = text;

    push_bounded(std::move(snap));
    return true;
}

bool AdvRewindManager::restore_by_backlog_index(CpuContext& ctx, int backlog_idx) {
    if (!ctx.mem) return false;
    if (!can_jump_to_backlog_index(backlog_idx)) {
        return false;
    }

    const size_t target_pos = history_.size() - 1u - static_cast<size_t>(backlog_idx);
    const AdvSnapshot& target = history_[target_pos];
    if (target.main_data.size() != adv_addr::kMainDataSize ||
        target.var_data.size() != adv_addr::kVarDataSize ||
        target.bat_data.size() != adv_addr::kBatDataSize) {
        return false;
    }

    restoring_ = true;

    // 1. Copy target snapshot into the native in-memory quick-load slot 998 buffers
    uint8_t* ram = ctx.mem->main_ram();
    std::memcpy(ram + adv_addr::kSlot998Main,   target.main_data.data(), adv_addr::kMainDataSize);
    std::memcpy(ram + adv_addr::kSlot998VarDst, target.var_data.data(),  adv_addr::kVarDataSize);
    std::memcpy(ram + adv_addr::kSlot998BatDst, target.bat_data.data(),  adv_addr::kBatDataSize);

    // 2. Gracefully close active backlog UI / choice UI objects (calling vtable[+20] / [+40]
    // so all child row/scrollbar sprites are removed from the scene manager) before resetting flags.
    uint32_t backlog_obj = ctx.mem->read32(adv_addr::kBacklogUiPtr);
    if (is_valid_ram_range(backlog_obj, 1104u)) {
        uint32_t vt = ctx.mem->read32(backlog_obj);
        if (is_valid_ram_range(vt, 64u)) {
            uint32_t fn_close = ctx.mem->read32(vt + 20u);
            if (fn_close >= 0x00100000u && fn_close < EeMemory::MAIN_RAM_SIZE) {
                CpuContext sub = ctx;
                sub.set_u32(4, backlog_obj);
                sub.set_u32(31, 0u);
                dispatch_indirect_call(sub, fn_close);
            }
            ctx.mem->write32(backlog_obj + 20u, 0u); // Skip fade-out delay
            uint32_t fn_destroy = ctx.mem->read32(vt + 40u);
            if (fn_destroy >= 0x00100000u && fn_destroy < EeMemory::MAIN_RAM_SIZE) {
                CpuContext sub = ctx;
                sub.set_u32(4, backlog_obj);
                sub.set_u32(31, 0u);
                dispatch_indirect_call(sub, fn_destroy);
            }
        }
    }
    uint32_t sel_obj = ctx.mem->read32(adv_addr::kSelObjPtr);
    if (is_valid_ram_range(sel_obj, 64u)) {
        uint32_t vt = ctx.mem->read32(sel_obj);
        if (is_valid_ram_range(vt, 64u)) {
            uint32_t fn_close = ctx.mem->read32(vt + 20u);
            if (fn_close >= 0x00100000u && fn_close < EeMemory::MAIN_RAM_SIZE) {
                CpuContext sub = ctx;
                sub.set_u32(4, sel_obj);
                sub.set_u32(31, 0u);
                dispatch_indirect_call(sub, fn_close);
            }
        }
    }
    uint32_t trans_obj = ctx.mem->read32(adv_addr::kTransObjPtr);
    if (is_valid_ram_range(trans_obj, 64u)) {
        uint32_t vt = ctx.mem->read32(trans_obj);
        if (is_valid_ram_range(vt, 64u)) {
            uint32_t fn_close = ctx.mem->read32(vt + 20u);
            if (fn_close >= 0x00100000u && fn_close < EeMemory::MAIN_RAM_SIZE) {
                CpuContext sub = ctx;
                sub.set_u32(4, trans_obj);
                sub.set_u32(31, 0u);
                dispatch_indirect_call(sub, fn_close);
            }
        }
    }
    ctx.mem->write32(adv_addr::kTransObjPtr, 0u);

    // 2b. Destroy existing ADV message windows (CMessageWindow[16], CMessageBox[16],
    // CMiniCharWindow[16], CMessageCursor) before func_0013b7b8(998) -> main_st==9 recreates them.
    // Normal menu load calls func_001398b0() first; without destroying existing CMessageWindow
    // instances here, old instances remain alive in the scene manager after kMsgWinArray[slot] is
    // overwritten, causing a ghost window frame to stay visible when hiding the window (SQUARE).
    {
        auto call_vtable_slot = [&](uint32_t obj, uint32_t vtable_off) {
            if (!is_valid_ram_range(obj, 64u)) return;
            uint32_t vt = ctx.mem->read32(obj);
            if (!is_valid_ram_range(vt, vtable_off + 4u)) return;
            uint32_t fn = ctx.mem->read32(vt + vtable_off);
            if (fn >= 0x00100000u && fn < EeMemory::MAIN_RAM_SIZE) {
                CpuContext sub = ctx;
                sub.set_u32(4, obj);
                sub.set_u32(31, 0u);
                dispatch_indirect_call(sub, fn);
            }
        };

        uint32_t cursor_obj = ctx.mem->read32(adv_addr::kMsgCursorPtr);
        if (is_valid_ram_range(cursor_obj, 64u)) {
            call_vtable_slot(cursor_obj, 20u);
        }
        ctx.mem->write32(adv_addr::kMsgCursorPtr, 0u);

        for (uint32_t i = 0; i < 16u; ++i) {
            uint32_t win_obj = ctx.mem->read32(adv_addr::kMsgWinArray + i * 4u);
            if (is_valid_ram_range(win_obj, 128u)) {
                call_vtable_slot(win_obj, 20u); // func_00160020: release child decorations (+80/+84)
                call_vtable_slot(win_obj, 40u); // func_0015fce8: free tex/text, clear array slot, mark dead (+37=1)
            }
            ctx.mem->write32(adv_addr::kMsgWinArray + i * 4u, 0u);

            uint32_t mini_obj = ctx.mem->read32(adv_addr::kMiniCharArray + i * 4u);
            if (is_valid_ram_range(mini_obj, 64u)) {
                call_vtable_slot(mini_obj, 20u);
            }
            ctx.mem->write32(adv_addr::kMiniCharArray + i * 4u, 0u);

            uint32_t box_obj = ctx.mem->read32(adv_addr::kMsgBoxArray + i * 4u);
            if (is_valid_ram_range(box_obj, 64u)) {
                call_vtable_slot(box_obj, 20u);
            }
            ctx.mem->write32(adv_addr::kMsgBoxArray + i * 4u, 0u);
        }
    }

    uint32_t menu_obj = ctx.mem->read32(adv_addr::kMenuObjPtr);
    if (is_valid_ram_range(menu_obj, 256u)) {
        ctx.mem->write16(menu_obj + 34u, 0u);  // menu_st = closed
        ctx.mem->write8(menu_obj + 108u, 0u);  // direct launch flag = 0
    }
    ctx.mem->write32(adv_addr::kSelObjPtr, 0u);
    ctx.mem->write32(adv_addr::kBacklogUiPtr, 0u);
    ctx.mem->write8(adv_addr::kSkipToggleFlag, 0u);
    ctx.mem->write8(adv_addr::kSkipHoldFlag, 0u);
    ctx.mem->write8(adv_addr::kSkipBtnFlag, 0u);
    ctx.mem->write8(adv_addr::kAutoToggleFlag, 0u);

    // 3. Invoke native in-memory loader func_0013b7b8(998) and set sub_st = 2
    {
        CpuContext sub = ctx;
        sub.set_u32(4, 998u);
        sub.set_u32(31, 0u);
        dispatch_indirect_call(sub, adv_addr::kFuncLoadSlot);
    }
    ctx.mem->write32(adv_addr::kSubState, 2u);

    // 4. Rebuild native backlog entries for 0 .. target_pos - 1.
    // The restored dialogue at target_pos itself will be re-added by main_st==9 -> func_00160d68
    // on the next frame, resulting in an exact 1-to-1 match with history_[0..target_pos].
    for (size_t i = 0; i < target_pos; ++i) {
        const AdvSnapshot& entry = history_[i];
        // Use scratch buffer kSaveSlotBuf to pass the Shift-JIS string to func_0013ae90
        constexpr size_t kMaxStrBytes = 1023u;
        size_t len = entry.backlog_text.size();
        if (len > kMaxStrBytes) len = kMaxStrBytes;
        if (len > 0) {
            std::memcpy(ram + adv_addr::kSaveSlotBuf, entry.backlog_text.data(), len);
        }
        ram[adv_addr::kSaveSlotBuf + len] = 0u;

        CpuContext sub = ctx;
        sub.set_u32(4, entry.backlog_voice_id);
        sub.set_u32(5, adv_addr::kSaveSlotBuf);
        sub.set_u32(31, 0u);
        dispatch_indirect_call(sub, adv_addr::kFuncPushBacklog);
    }

    // 5. Truncate snapshot history to include up to target_pos, and suppress the duplicate
    // capture that will occur when main_st==9 re-displays target_pos.
    history_.resize(target_pos + 1u);
    pending_capture_ = false;
    pending_voice_id_ = 0;
    pending_text_.clear();
    restoring_ = false;
    suppress_next_capture_ = true;

    std::printf("[ADV] Restored snapshot backlog_idx=%d (history=%lu/%lu)\n",
                backlog_idx,
                static_cast<unsigned long>(history_.size()),
                static_cast<unsigned long>(max_snapshots_));
    return true;
}

int AdvRewindManager::get_selected_backlog_index(EeMemory* mem) {
    if (!mem) return -1;
    uint32_t backlog_obj = mem->read32(adv_addr::kBacklogUiPtr);
    if (!is_valid_ram_range(backlog_obj, 1104u)) return -1;

    int16_t n_entries = static_cast<int16_t>(mem->read16(backlog_obj + 1092u));
    if (n_entries <= 0 || n_entries > 256) return -1;

    uint32_t cur_item = mem->read32(backlog_obj + 1072u);
    if (!is_valid_ram_range(cur_item, 64u)) return -1;

    int16_t idx = static_cast<int16_t>(mem->read16(cur_item + 28u));
    if (idx < 0 || idx >= n_entries) {
        return -1; // e.g. idx == 256 is the "BACK" button
    }
    return static_cast<int>(idx);
}

bool AdvRewindManager::is_adv_choice_active(EeMemory* mem) {
    if (!mem) return false;
    uint32_t in_battle = mem->read32(0x00299c44u);
    if (in_battle != 0u) return false;
    uint32_t menu_obj = mem->read32(adv_addr::kMenuObjPtr);
    if (is_valid_ram_range(menu_obj, 256u)) {
        int16_t menu_st = static_cast<int16_t>(mem->read16(menu_obj + 34u));
        if (menu_st != 0) return false;
    }
    uint32_t main_st = mem->read32(adv_addr::kMainState);
    uint32_t sub_st  = mem->read32(adv_addr::kSubState);
    uint32_t sel_ptr = mem->read32(adv_addr::kSelObjPtr);
    uint32_t mod_ptr = mem->read32(adv_addr::kModalObjPtr);
    if (main_st != 0u || mod_ptr != 0u) return false;
    return (sel_ptr != 0u || sub_st == 9u);
}

} // namespace bfe
