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

    int32_t read_s32_vec(const std::vector<uint8_t>& buf, uint32_t off) {
        int32_t v = 0;
        std::memcpy(&v, buf.data() + off, sizeof(v));
        return v;
    }

    uint16_t read_u16_vec(const std::vector<uint8_t>& buf, uint32_t off) {
        uint16_t v = 0;
        std::memcpy(&v, buf.data() + off, sizeof(v));
        return v;
    }

    void call_vtable_slot(CpuContext& ctx, uint32_t obj, uint32_t vtable_off) {
        if (!ctx.mem || !is_valid_ram_range(obj, 64u)) return;
        uint32_t vt = ctx.mem->read32(obj);
        if (!is_valid_ram_range(vt, vtable_off + 4u)) return;
        uint32_t fn = ctx.mem->read32(vt + vtable_off);
        if (fn >= 0x00100000u && fn < EeMemory::MAIN_RAM_SIZE) {
            CpuContext sub = ctx;
            sub.set_u32(4, obj);
            sub.set_u32(31, 0u);
            dispatch_indirect_call(sub, fn);
        }
    }

} // namespace

void AdvRewindManager::clear() {
    if (restoring_) return;
    history_.clear();
    suppress_next_capture_ = false;
    snap_window_open_pending_ = false;
    pending_capture_ = false;
    pending_voice_id_ = 0;
    pending_text_.clear();
}

void AdvRewindManager::snap_open_windows_if_needed(CpuContext& ctx) {
    if (!snap_window_open_pending_ || !ctx.mem) return;
    bool found_any = false;
    for (uint32_t i = 0; i < 16u; ++i) {
        uint32_t win = ctx.mem->read32(adv_addr::kMsgWinArray + i * 4u);
        if (!is_valid_ram_range(win, 128u)) continue;
        found_any = true;
        uint32_t st = ctx.mem->read32(win + 60u);
        if (st == 0u) {
            // Identical to CMessageWindow::Update (func_0015fd20) L_0015fda0 instant-open completion
            uint32_t target_val = ctx.mem->read32(win + 64u);
            ctx.mem->write32(win + 56u, 0u);
            ctx.mem->write32(win + 52u, target_val);
            call_vtable_slot(ctx, win, 80u);
            ctx.mem->write32(win + 60u, 1u);
        }
    }
    if (found_any) {
        snap_window_open_pending_ = false;
    }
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

bool AdvRewindManager::can_seamless_restore(EeMemory* mem, const AdvSnapshot& target) {
    if (!mem) return false;
    if (target.main_data.size() != adv_addr::kMainDataSize) return false;

    const uint32_t save_obj   = mem->read32(adv_addr::kSaveObjPtr);
    const uint32_t scene_mgr  = mem->read32(adv_addr::kSceneMgrPtr);
    const uint32_t script_mgr = mem->read32(adv_addr::kScriptMgrPtr);
    const uint32_t bg_obj     = mem->read32(adv_addr::kBgObjPtr);
    if (!is_valid_ram_range(save_obj, 10100u) ||
        !is_valid_ram_range(scene_mgr, 64u) ||
        !is_valid_ram_range(script_mgr, 64u) ||
        !is_valid_ram_range(bg_obj, 64u)) {
        return false;
    }

    // Compare scene-defining fields between live save_obj and target snapshot:
    //  - Background ID (>= 0) & sub-ID
    //  - Script file name (32 bytes)
    //  - Screen fade / overlay flags (+9044 == 0, +9045, +9046, +9050)
    const int32_t cur_bg_id = static_cast<int32_t>(mem->read32(save_obj + adv_addr::kSaveOffBgId));
    const int32_t tgt_bg_id = read_s32_vec(target.main_data, adv_addr::kMainOffBgId);
    if (cur_bg_id < 0 || cur_bg_id != tgt_bg_id) return false;

    const int32_t cur_bg_sub = static_cast<int32_t>(mem->read32(save_obj + adv_addr::kSaveOffBgSub));
    const int32_t tgt_bg_sub = read_s32_vec(target.main_data, adv_addr::kMainOffBgSub);
    if (cur_bg_sub != tgt_bg_sub) return false;

    const uint8_t cur_f9044 = mem->read8(save_obj + adv_addr::kSaveOffFlag9044);
    const uint8_t tgt_f9044 = target.main_data[adv_addr::kMainOffFlag9044];
    if (cur_f9044 != 0u || tgt_f9044 != 0u) return false;

    if (mem->read8(save_obj + adv_addr::kSaveOffFlag9045) != target.main_data[adv_addr::kMainOffFlag9045]) {
        return false;
    }
    if (mem->read8(save_obj + adv_addr::kSaveOffFlag9046) != target.main_data[adv_addr::kMainOffFlag9046]) {
        return false;
    }
    if (mem->read16(save_obj + adv_addr::kSaveOffColor9050) != read_u16_vec(target.main_data, adv_addr::kMainOffColor9050)) {
        return false;
    }

    const uint8_t* ram = mem->main_ram();
    if (std::memcmp(ram + save_obj + adv_addr::kSaveOffScriptName,
                    target.main_data.data() + adv_addr::kMainOffScriptName,
                    32u) != 0) {
        return false;
    }

    return true;
}

bool AdvRewindManager::restore_seamless_same_scene(CpuContext& ctx, uint32_t save_obj, uint32_t scene_mgr) {
    uint8_t* ram = ctx.mem->main_ram();

    // Snapshot current stand slots and loop SE names before deserializing target into save_obj
    int32_t old_stand_ids[5];
    uint8_t old_stand_details[5][64];
    for (uint32_t i = 0; i < 5u; ++i) {
        old_stand_ids[i] = static_cast<int32_t>(ctx.mem->read32(save_obj + adv_addr::kSaveOffStandIds + i * 4u));
        std::memcpy(old_stand_details[i], ram + save_obj + adv_addr::kSaveOffStandDetail + i * 64u, 64u);
    }
    char old_loop_se1[32];
    char old_loop_se2[32];
    std::memcpy(old_loop_se1, ram + save_obj + adv_addr::kSaveOffLoopSe1, 32u);
    std::memcpy(old_loop_se2, ram + save_obj + adv_addr::kSaveOffLoopSe2, 32u);

    auto invoke0 = [&](uint32_t fn) {
        CpuContext sub = ctx;
        sub.set_u32(31, 0u);
        dispatch_indirect_call(sub, fn);
    };
    auto invoke1 = [&](uint32_t fn, uint32_t a0) {
        CpuContext sub = ctx;
        sub.set_u32(4, a0);
        sub.set_u32(31, 0u);
        dispatch_indirect_call(sub, fn);
    };
    auto invoke2 = [&](uint32_t fn, uint32_t a0, uint32_t a1) {
        CpuContext sub = ctx;
        sub.set_u32(4, a0);
        sub.set_u32(5, a1);
        sub.set_u32(31, 0u);
        dispatch_indirect_call(sub, fn);
    };
    auto invoke3 = [&](uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2) {
        CpuContext sub = ctx;
        sub.set_u32(4, a0);
        sub.set_u32(5, a1);
        sub.set_u32(6, a2);
        sub.set_u32(31, 0u);
        dispatch_indirect_call(sub, fn);
    };

    // Stop any currently playing character voice (e.g. when rewinding to a silent narration line)
    invoke0(adv_addr::kFuncStopVoice);

    // Mirror func_0013b7b8(998) WITHOUT func_0013bca8 (NOW LOADING + 2 VSyncs),
    // WITHOUT func_0013b220 (BG reload), and WITHOUT func_00139c70(20) (20-frame black fade).
    ctx.mem->write32(adv_addr::kLoadClearFlag, 0u);
    ctx.mem->write8(save_obj + adv_addr::kSaveOffLoadFlag, 0u);

    // 1. Deserialize slot 998 into save_obj, script vars (0x002f3e70), and battle data (0x0025a088)
    {
        CpuContext sub = ctx;
        sub.set_u32(4, save_obj);
        sub.set_u32(5, adv_addr::kSaveSlotBuf);
        sub.set_u32(6, 998u);
        sub.set_u32(7, 0u);
        sub.set_u32(31, 0u);
        dispatch_indirect_call(sub, adv_addr::kFuncReadSlot998);
    }
    invoke2(adv_addr::kFuncDeserialize, save_obj, adv_addr::kSaveSlotBuf);

    // 2. Clear native backlog list (rebuilt by caller for 0..target_pos-1) and restore script state
    ctx.mem->write32(save_obj + adv_addr::kSaveOffLogCount, 0u);
    invoke0(adv_addr::kFuncClearLog2);
    invoke3(adv_addr::kFuncRestoreScr,
            ctx.mem->read32(adv_addr::kScriptMgrPtr),
            ctx.mem->read32(adv_addr::kScriptArgPtr),
            save_obj + adv_addr::kSaveOffScriptName);

    // 3. Synchronize character stands [0..4] differentially (keep unchanged stands untouched,
    //    remove disappeared stands, and recreate only changed/new stands).
    bool stands_created = false;
    for (uint32_t i = 0; i < 5u; ++i) {
        const int32_t  new_id  = static_cast<int32_t>(ctx.mem->read32(save_obj + adv_addr::kSaveOffStandIds + i * 4u));
        const uint32_t cur_obj = ctx.mem->read32(adv_addr::kStandArray + i * 4u);
        const bool same_detail =
            (std::memcmp(old_stand_details[i], ram + save_obj + adv_addr::kSaveOffStandDetail + i * 64u, 64u) == 0);

        if (new_id < 0) {
            if (is_valid_ram_range(cur_obj, 64u)) {
                call_vtable_slot(ctx, cur_obj, 40u); // Immediate destroy
            }
            ctx.mem->write32(adv_addr::kStandArray + i * 4u, 0u);
            continue;
        }

        if (new_id == old_stand_ids[i] && same_detail && is_valid_ram_range(cur_obj, 64u)) {
            continue; // Identical stand already on screen — keep seamlessly
        }

        // Allocate & register new stand object (identical to func_0013b7b8 L_0013b864)
        CpuContext sub_alloc = ctx;
        sub_alloc.set_u32(4, 84u);
        sub_alloc.set_u32(31, 0u);
        dispatch_indirect_call(sub_alloc, adv_addr::kFuncMalloc);
        const uint32_t stand_obj = sub_alloc.u32(2);
        if (!is_valid_ram_range(stand_obj, 84u)) {
            continue;
        }
        invoke1(adv_addr::kFuncObjCtor, stand_obj);
        ctx.mem->write32(stand_obj, adv_addr::kStandVtable);

        // Pass stand creation params on guest stack below current $sp
        const uint32_t param_sp = (ctx.u32(29) - 64u) & ~0xFu;
        if (is_valid_ram_range(param_sp, 64u)) {
            std::memset(ram + param_sp, 0, 64u);
            ctx.mem->write32(param_sp + 4u, i);
            ctx.mem->write32(param_sp + 32u, static_cast<uint32_t>(new_id));
            CpuContext sub_add = ctx;
            sub_add.set_u32(29, param_sp);
            sub_add.set_u32(4, stand_obj);
            sub_add.set_u32(5, param_sp);
            sub_add.set_u32(31, 0u);
            dispatch_indirect_call(sub_add, adv_addr::kFuncAddSceneObj);
            stands_created = true;
        }
    }

    if (stands_created) {
        invoke1(adv_addr::kFuncMgrInitObjs, scene_mgr);
        invoke1(adv_addr::kFuncMgrUpdate, scene_mgr);
        invoke0(adv_addr::kFuncSnapStands);
    }
    ctx.mem->write32(scene_mgr + 60u, 0u); // Never trigger 1-frame offscreen black swap

    // 4. Sync battle data, BGM, and loop SEs
    invoke0(adv_addr::kFuncSyncBatLoad);
    ctx.mem->write8(adv_addr::kFadeFlagC08, 0u);

    const int32_t bgm_id = static_cast<int32_t>(ctx.mem->read32(save_obj + adv_addr::kSaveOffBgmId));
    if (bgm_id >= 0) {
        invoke2(adv_addr::kFuncPlayBgm, static_cast<uint32_t>(bgm_id), 0u); // No-op if same BGM
    } else {
        invoke0(adv_addr::kFuncStopBgm);
    }

    if (ctx.mem->read8(save_obj + adv_addr::kSaveOffLoopSe1) != 0u &&
        std::memcmp(old_loop_se1, ram + save_obj + adv_addr::kSaveOffLoopSe1, 32u) != 0) {
        invoke3(adv_addr::kFuncPlayLoopSe, save_obj + adv_addr::kSaveOffLoopSe1, 1u, 1u);
    }
    if (ctx.mem->read8(save_obj + adv_addr::kSaveOffLoopSe2) != 0u &&
        std::memcmp(old_loop_se2, ram + save_obj + adv_addr::kSaveOffLoopSe2, 32u) != 0) {
        invoke3(adv_addr::kFuncPlayLoopSe, save_obj + adv_addr::kSaveOffLoopSe2, 2u, 1u);
    }

    // 5. Finalize flags and jump directly to main_st = 9 (skipping main_st = 8 fade wait)
    //    so L_0013c144 recreates the message window & text on THIS very frame.
    invoke1(adv_addr::kFuncSetBatFlag1, 0u);
    invoke1(adv_addr::kFuncSetBatFlag2, 0u);
    ctx.mem->write32(adv_addr::kMainStateAux, ctx.mem->read32(adv_addr::kSlot998AuxSrc));
    ctx.mem->write32(adv_addr::kMainState, 9u);
    invoke1(adv_addr::kFuncQuickSave, 0u);
    std::memcpy(ram + adv_addr::kPostLoadDst, ram + adv_addr::kPostLoadSrc, 38u);
    ctx.mem->write8(adv_addr::kLoadFlagC09, 0xFEu);
    ctx.mem->write32(scene_mgr + 60u, 0u);
    snap_window_open_pending_ = true;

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

    const bool use_seamless = can_seamless_restore(ctx.mem, target);
    const uint32_t save_obj = ctx.mem->read32(adv_addr::kSaveObjPtr);
    const uint32_t scene_mgr = ctx.mem->read32(adv_addr::kSceneMgrPtr);

    restoring_ = true;
    last_restore_seamless_ = false;
    snap_window_open_pending_ = false;

    // 1. Copy target snapshot into the native in-memory quick-load slot 998 buffers
    uint8_t* ram = ctx.mem->main_ram();
    std::memcpy(ram + adv_addr::kSlot998Main,   target.main_data.data(), adv_addr::kMainDataSize);
    std::memcpy(ram + adv_addr::kSlot998VarDst, target.var_data.data(),  adv_addr::kVarDataSize);
    std::memcpy(ram + adv_addr::kSlot998BatDst, target.bat_data.data(),  adv_addr::kBatDataSize);

    // 2. Gracefully close active backlog UI / choice UI objects (calling vtable[+20] / [+40]
    // so all child row/scrollbar sprites are removed from the scene manager) before resetting flags.
    uint32_t backlog_obj = ctx.mem->read32(adv_addr::kBacklogUiPtr);
    if (is_valid_ram_range(backlog_obj, 1104u)) {
        call_vtable_slot(ctx, backlog_obj, 20u);
        ctx.mem->write32(backlog_obj + 20u, 0u); // Skip fade-out delay
        call_vtable_slot(ctx, backlog_obj, 40u);
    }
    uint32_t sel_obj = ctx.mem->read32(adv_addr::kSelObjPtr);
    if (is_valid_ram_range(sel_obj, 64u)) {
        call_vtable_slot(ctx, sel_obj, 20u);
    }
    uint32_t trans_obj = ctx.mem->read32(adv_addr::kTransObjPtr);
    if (is_valid_ram_range(trans_obj, 64u)) {
        call_vtable_slot(ctx, trans_obj, 20u);
    }
    ctx.mem->write32(adv_addr::kTransObjPtr, 0u);

    // 2b. Destroy existing ADV message windows (CMessageWindow[16], CMessageBox[16],
    // CMiniCharWindow[16], CMessageCursor) before main_st==9 recreates them.
    // Normal menu load calls func_001398b0() first; without destroying existing CMessageWindow
    // instances here, old instances remain alive in the scene manager after kMsgWinArray[slot] is
    // overwritten, causing a ghost window frame to stay visible when hiding the window (SQUARE).
    {
        uint32_t cursor_obj = ctx.mem->read32(adv_addr::kMsgCursorPtr);
        if (is_valid_ram_range(cursor_obj, 64u)) {
            call_vtable_slot(ctx, cursor_obj, 20u);
            if (use_seamless) call_vtable_slot(ctx, cursor_obj, 40u);
        }
        ctx.mem->write32(adv_addr::kMsgCursorPtr, 0u);

        for (uint32_t i = 0; i < 16u; ++i) {
            uint32_t win_obj = ctx.mem->read32(adv_addr::kMsgWinArray + i * 4u);
            if (is_valid_ram_range(win_obj, 128u)) {
                call_vtable_slot(ctx, win_obj, 20u); // func_00160020: release child decorations (+80/+84)
                call_vtable_slot(ctx, win_obj, 40u); // func_0015fce8: free tex/text, clear array slot, mark dead (+37=1)
            }
            ctx.mem->write32(adv_addr::kMsgWinArray + i * 4u, 0u);

            uint32_t mini_obj = ctx.mem->read32(adv_addr::kMiniCharArray + i * 4u);
            if (is_valid_ram_range(mini_obj, 64u)) {
                call_vtable_slot(ctx, mini_obj, 20u);
                if (use_seamless) call_vtable_slot(ctx, mini_obj, 40u);
            }
            ctx.mem->write32(adv_addr::kMiniCharArray + i * 4u, 0u);

            uint32_t box_obj = ctx.mem->read32(adv_addr::kMsgBoxArray + i * 4u);
            if (is_valid_ram_range(box_obj, 64u)) {
                call_vtable_slot(ctx, box_obj, 20u);
                if (use_seamless) call_vtable_slot(ctx, box_obj, 40u);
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

    // 3. Restore state: seamless in-place path when scene is unchanged, otherwise full native load
    if (use_seamless && restore_seamless_same_scene(ctx, save_obj, scene_mgr)) {
        last_restore_seamless_ = true;
    } else {
        // Clear existing stands before full reload so removed stands do not linger across scenes
        for (uint32_t i = 0; i < 5u; ++i) {
            uint32_t stand_obj = ctx.mem->read32(adv_addr::kStandArray + i * 4u);
            if (is_valid_ram_range(stand_obj, 64u)) {
                call_vtable_slot(ctx, stand_obj, 40u);
            }
            ctx.mem->write32(adv_addr::kStandArray + i * 4u, 0u);
        }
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

    std::printf("[ADV] Restored snapshot backlog_idx=%d (%s, history=%lu/%lu)\n",
                backlog_idx,
                last_restore_seamless_ ? "seamless" : "full-load",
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
