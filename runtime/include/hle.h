#pragma once

#include "cpu_context.h"
#include <cstdint>
#include <string>
#include <vector>

namespace bfe {

class GsState;
class Vif1Vu1;
class IInput;
class AudioMixer;
class DiscFs;
class AppUiController;
class TouchController;
class AdvReadTextManager;
enum class SceneMode : int;

struct HleConfig {
    std::string disc_root = "assets/disc";
    std::string save_root = "saves";
    uint64_t    max_vsync = 10;
    bool        trace_syscalls = false;
    bool        trace_hle = false;
    bool        auto_input = false;
    std::string dump_png_dir;
    uint64_t    dump_every = 30;
    GsState*    gs = nullptr;
    Vif1Vu1*    vif = nullptr;
    IInput*     input = nullptr;
    AudioMixer* audio = nullptr;
    DiscFs*     disc_fs = nullptr;
    AppUiController* ui = nullptr;
    TouchController* touch = nullptr;
};

struct HleStats {
    uint64_t vsync_count = 0;
    uint64_t syscall_count = 0;
    uint64_t hle_call_count = 0;
    std::vector<std::string> files_opened;
};

// Initialize HLE subsystems and register all PS2 SDK / H3D / CRI ADX hooks
void hle_init(const HleConfig& cfg);

// Access HLE runtime stats
const HleStats& hle_get_stats();

// Notify VSync event; captures PNG if configured and stops cleanly at max_vsync
void hle_notify_vsync(int extra_vsyncs = 0);

// Check if headless run reached target VSync count
bool hle_should_stop();

// Print summary of opened files, VSync count, and GS/VIF1 stats
void hle_print_summary();

// Expanded-column (64 tiles / 1024px) battle tilemap renderer replacing func_001c2038
void hle_battle_draw_map(CpuContext& ctx);

// Widescreen-aware event-battle camera-wait completion check replacing func_0019d238 (CMD_198).
// Clamps the script camera target against the active viewport/map bounds (matching func_001c1830)
// so 848px widescreen (half_w=424 vs 320) cannot softlock when a script targets near a map edge.
void clamp_battle_camera_target(EeMemory* mem, uint32_t vp, int32_t& target_x, int32_t& target_y);
void hle_event_wait_camera(CpuContext& ctx);

// Center battle "OPEN COMBAT" start banner & scrolling text bars in 848px widescreen
void hle_battle_open_combat_sprite(CpuContext& ctx);
void hle_battle_open_combat_create(CpuContext& ctx);

// Center ADV/event-battle VoiceMessage effects (LOGIN/LOGOUT/ABORT/FLIP-FLOP/DRAIN/MOVE)
// and widen their horizontal backdrop bar & flash lines in 848px true widescreen.
void hle_voice_msg_draw(CpuContext& ctx);
void hle_voice_msg_ctrl_init(CpuContext& ctx);
void hle_voice_msg_ctrl_draw(CpuContext& ctx);
void hle_voice_msg_bar_rect(CpuContext& ctx);
void hle_voice_msg_ani_draw(CpuContext& ctx);
void hle_voice_msg_flash_line_init(CpuContext& ctx);
void hle_set_battle_wide_active_for_test(bool active);

// Notify runtime that func_001c2038 is rendering a full-height (480px) battle map
// while in_battle == 0 (ADV embedded event battle), immediately engaging true widescreen.
void hle_notify_event_battle_map_drawn(EeMemory* mem);
bool hle_is_event_battle_active();
bool hle_has_active_adv_bg(EeMemory* mem);

// Record the current frame's battle tilemap camera world coordinates (pixels) from hle_battle_draw_map
// so GxmRenderer can interpolate all background tiles with a single coherent scroll vector.
void hle_set_battle_camera(int32_t cam_x, int32_t cam_y);

// Detect current game scene from guest EE memory (tracks ADV story continuity across
// transient script states like fade/wait/window-open/close so 16:9 never flickers to 4:3).
void detect_game_scene(EeMemory* mem, SceneMode& out_mode, bool& out_backlog);
void reset_scene_detector_state();

// Synchronize DisplayConfig & battle widescreen state immediately before the first DMA
// draw kick of a frame so scene transitions (e.g. closing menu/backlog) apply with 0-frame lag.
void hle_sync_display_config_before_draw(EeMemory* mem);

// Voice-continue feature (func_0011c3f8): returns true when a voice-stop call originating from
// ADV message-window text advance/clear should be suppressed so the current voice keeps playing
// until the next voice starts (while still stopping on scene teardown / backlog close).
bool hle_should_suppress_adv_voice_stop(bool voice_continue, uint32_t return_addr);
void hle_adv_stop_voice(CpuContext& ctx);

// Cross-route read-text skip helpers & manager access (for unit tests)
AdvReadTextManager& hle_adv_read_text_manager();
void hle_adv_push_backlog(CpuContext& ctx);
void hle_adv_frame_step(CpuContext& ctx);
void hle_adv_msg_win_draw(CpuContext& ctx);

// Boot company logo skip (func_00120700): skips one logo per CIRCLE/CROSS press
// (CRI ADX -> Alchemist -> GIGA -> Title/OP) via the game's own fade-out transition states.
bool hle_try_skip_boot_logo_state(EeMemory* mem, uint16_t newly_pressed);
void hle_boot_logo_step(CpuContext& ctx);

// Returns true when any save/load screen, standalone save dialog, or boot MC check is active.
bool hle_is_save_screen_active(EeMemory* mem);

// Fast-forward wrapper for MC async wait loop (func_00122550) when fast_save_screen is enabled.
void hle_mc_wait_loop(CpuContext& ctx);

// ADV Turbo Jump (R1 + D-Pad Right): fast-forwards read dialogue until the next choice,
// setup menu, battle start (OPEN COMBAT), movie, scene exit, or any unread text.
enum class AdvJumpStopReason : int {
    None       = 0,
    UnreadText = 1,
    Choice     = 2,
    SetupMenu  = 3,
    SaveScreen = 4,
    Battle     = 5,
    Movie      = 6,
    SceneExit  = 7,
    Stalled    = 8,
};
AdvJumpStopReason hle_check_adv_jump_stop_reason(EeMemory* mem);
const char* hle_adv_jump_stop_toast(AdvJumpStopReason reason);

// Battle UI: pulse glow effect on full (10000) Force Crash gauges (all units)
constexpr int16_t kBattleFcGaugeMax = 10000;
float compute_fc_gauge_glow_pulse(uint64_t frame_index);
bool read_battle_gauge_fc_info(EeMemory* mem, uint32_t gauge_obj,
                               int32_t& out_x, int32_t& out_y, int16_t& out_fc_val);
int16_t read_battle_gauge_tex_id(EeMemory* mem);
void hle_battle_draw_gauge(CpuContext& ctx);

} // namespace bfe
