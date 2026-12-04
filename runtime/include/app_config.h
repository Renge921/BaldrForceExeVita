#pragma once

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
    std::string    wallpaper_path;

    bool load(const std::string& path);
    bool save(const std::string& path) const;
};

struct OverlayMenuState {
    bool        open = false;
    int         cursor = 0; // 0: ADV Display, 1: ADV Touch, 2: 4:3 Wallpaper, 3: Close
    std::string toast_text;
    int         toast_frames = 0;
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
    float adv_scroll_y() const { return disp_.adv_scroll_y; }
    void set_adv_scroll_y(float y);

private:
    std::string   config_path_;
    AppConfig     cfg_{};
    DisplayConfig disp_{};

    uint16_t prev_buttons_ = 0;
    int      select_hold_frames_ = 0;
    bool     select_hold_fired_  = false;
    bool     combo_latch_        = false;
    SceneMode prev_scene_        = SceneMode::Other;

    void sync_display_from_config();
    void save_config();
};

} // namespace bfe
