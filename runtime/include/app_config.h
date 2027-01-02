#pragma once

#include "force_crash_list.h"
#include "weapon_chart.h"
#include <cstdint>
#include <string>

namespace bfe {

enum class AdvDisplayMode : int {
    FIT_4_3   = 0, // 4:3 fit on 960x544 (~725x544) with wallpaper
    WIDE_16_9 = 1, // 16:9 cropped background (960x672 centered, D-Pad Up/Down scroll) + fixed message window
};

enum class SceneMode : int {
    Other         = 0, // Title, logos, loading, etc.
    AdvNormal     = 1, // ADV normal dialogue (touch gestures + 16:9 scroll active)
    AdvModal      = 2, // ADV modal (backlog, choices, in-game menu: D-Pad goes to game)
    AdvHideWindow = 3, // ADV message window hidden (tap restores window)
    Battle        = 4, // 2D action battle part (16:9 expanded viewport when enabled)
};

struct AppConfig {
    AdvDisplayMode adv_display_mode  = AdvDisplayMode::FIT_4_3;
    bool           touch_enabled     = true;
    bool           battle_widescreen = true;
    bool           wallpaper_enabled = true;
    bool           voice_continue        = false;
    bool           cross_route_read_skip = true;
    bool           fast_save_screen      = true;
    std::string    wallpaper_path;

    bool load(const std::string& path);
    bool save(const std::string& path) const;
};

struct OverlayMenuState {
    bool        open = false;
    int         cursor = 0; // 0: ADV Display, 1: ADV Touch, 2: 4:3 Wallpaper, 3: Voice Continue, 4: Cross-Route Skip, 5: Fast Save Screen, 6: Weapon Chart, 7: Force Crash List, 8: Close
    bool        confirm_open = false;
    int         confirm_cursor = 0; // 0: OK, 1: CANCEL
    int         confirm_backlog_idx = -1;
    std::string confirm_title;
    std::string confirm_msg;
    bool        chart_open = false;
    int         chart_tab = 0;         // 0: ALL, 1: MELEE, 2: SHOT
    int         chart_selected_id = 0; // 0..62
    WeaponChartSnapshot chart_snapshot{};
    bool        fc_list_open = false;
    int         fc_tab = 0;            // 0: ALL, 1: MELEE, 2: SHOT
    int         fc_selected_id = 0;    // 0..20
    ForceCrashSnapshot fc_snapshot{};
    std::string toast_text;
    int         toast_frames = 0;
};

enum class ConfirmResult : int {
    None      = 0,
    Confirmed = 1,
    Cancelled = 2,
};

// Battle true widescreen virtual width: 640 * (960/544) / (4/3) = 847.06 -> 848 (53 tiles of 16px)
constexpr float    kBattleWideVirtW = 848.0f;
constexpr uint32_t kBattleWideVirtWU32 = 848u;

struct DisplayConfig {
    AdvDisplayMode   adv_mode            = AdvDisplayMode::FIT_4_3;
    SceneMode        scene_mode          = SceneMode::Other;
    bool             adv_backlog_open    = false;
    bool             event_battle_active = false;  // ADV embedded event battle (always true widescreen)
    float            adv_scroll_y        = 0.0f;   // -1.0 (top) .. 0.0 (center) .. +1.0 (bottom)
    bool             battle_widescreen   = true;   // Always true: battle always expands horizontally
    bool             wallpaper_enabled   = true;
    float            battle_virt_w       = 640.0f; // 848.0 when in Battle or EventBattle, else 640.0
    bool             battle_cam_valid    = false;  // True on frames where hle_battle_draw_map drew 480p map
    int32_t          battle_cam_x        = 0;      // World camera X (pixels, including shake offset)
    int32_t          battle_cam_y        = 0;      // World camera Y (pixels, including shake offset)
    float            adv_ui_z_thresh     = 0.5f;   // Z threshold separating background/stand from message UI
    OverlayMenuState overlay{};
};

// Runtime controller for config persistence, overlay menu input, shortcuts (SELECT hold / L+R+SELECT),
// and ADV 16:9 vertical scrolling.
class AppUiController {
public:
    void init(const std::string& config_path, const std::string& default_wallpaper_path);

    const AppConfig& config() const { return cfg_; }
    AppConfig& mutable_config() { return cfg_; }
    const DisplayConfig& display_config() const { return disp_; }

    // Update scene state from guest EE memory (or manual override in tests)
    void set_scene_state(SceneMode mode, bool backlog_open, bool event_battle_active = false);

    // Toggle ADV display mode (4:3 <-> 16:9), show toast, and save config
    void toggle_adv_display_mode();

    // Show a brief toast notification on screen
    void show_toast(const std::string& text, int frames = 90);

    // Process raw physical pad buttons (active-high Ps2Button mask).
    // Returns filtered button mask to pass to the game (e.g., suppresses buttons while overlay menu is open
    // or consumes D-Pad Up/Down for ADV 16:9 background scrolling).
    uint16_t process_pad_input(uint16_t raw_buttons);

    // Advance per-frame timers (toast fade, etc.)
    void tick_frame();

    bool is_menu_open() const { return disp_.overlay.open; }
    bool is_confirm_open() const { return disp_.overlay.confirm_open; }
    bool is_chart_open() const { return disp_.overlay.chart_open; }
    bool is_fc_list_open() const { return disp_.overlay.fc_list_open; }
    bool is_any_overlay_open() const {
        return disp_.overlay.open || disp_.overlay.confirm_open || disp_.overlay.chart_open || disp_.overlay.fc_list_open;
    }
    int  confirm_backlog_idx() const { return disp_.overlay.confirm_backlog_idx; }

    void open_weapon_chart();
    void close_weapon_chart();
    void set_weapon_chart_snapshot(const WeaponChartSnapshot& snap);

    void open_fc_list();
    void close_fc_list();
    void set_fc_list_snapshot(const ForceCrashSnapshot& snap);

    void open_jump_confirm(int backlog_idx);
    void close_confirm();
    ConfirmResult consume_confirm_result(int* out_backlog_idx = nullptr);

    float adv_scroll_y() const { return disp_.adv_scroll_y; }
    void set_adv_scroll_y(float y);

    bool is_adv_skip_active() const { return adv_skip_active_; }
    void set_adv_skip_active(bool active);
    void cancel_adv_skip() { adv_skip_active_ = false; }

    bool is_adv_jump_active() const { return adv_jump_active_; }
    void start_adv_jump();
    void cancel_adv_jump(const std::string& toast_msg = {});

private:
    std::string   config_path_;
    AppConfig     cfg_{};
    DisplayConfig disp_{};

    uint16_t      prev_buttons_ = 0;
    int           select_hold_frames_ = 0;
    bool          select_hold_fired_  = false;
    bool          combo_latch_        = false;
    bool          adv_skip_active_    = false;
    bool          skip_combo_latch_   = false;
    bool          skip_combo_toggled_ = false;
    bool          skip_combo_suppress_r1_ = false;
    bool          adv_jump_active_        = false;
    bool          jump_combo_latch_       = false;
    bool          jump_combo_suppress_r1_ = false;
    int           jump_init_circle_frames_ = 0;
    bool          suppress_circle_until_release_ = false;
    bool          suppress_cross_until_release_  = false;
    SceneMode     prev_scene_        = SceneMode::Other;
    ConfirmResult confirm_result_    = ConfirmResult::None;
    int           confirmed_backlog_idx_ = -1;
    uint16_t      chart_repeat_dir_   = 0;
    int           chart_repeat_frames_ = 0;

    void sync_display_from_config();
    void save_config();
};

} // namespace bfe
