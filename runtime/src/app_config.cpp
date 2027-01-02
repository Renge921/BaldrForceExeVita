#include "app_config.h"
#include "input.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <sstream>

#if defined(__vita__)
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#else
#include <filesystem>
#include <fstream>
#endif

namespace bfe {

namespace {

std::string trim_str(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    size_t e = s.size();
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

bool parse_bool(const std::string& v, bool def_val) {
    if (v == "1" || v == "true" || v == "TRUE" || v == "on" || v == "ON") return true;
    if (v == "0" || v == "false" || v == "FALSE" || v == "off" || v == "OFF") return false;
    return def_val;
}

} // namespace

bool AppConfig::load(const std::string& path) {
    std::string content;
#if defined(__vita__)
    SceUID fd = sceIoOpen(path.c_str(), SCE_O_RDONLY, 0);
    if (fd < 0) return false;
    char buf[512];
    int n = 0;
    while ((n = sceIoRead(fd, buf, sizeof(buf))) > 0) {
        content.append(buf, static_cast<size_t>(n));
    }
    sceIoClose(fd);
#else
    std::ifstream ifs(path);
    if (!ifs) return false;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    content = oss.str();
#endif

    std::istringstream iss(content);
    std::string line;
    while (std::getline(iss, line)) {
        line = trim_str(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim_str(line.substr(0, eq));
        std::string val = trim_str(line.substr(eq + 1));
        if (key == "adv_display_mode") {
            if (val == "16_9" || val == "1" || val == "wide") {
                adv_display_mode = AdvDisplayMode::WIDE_16_9;
            } else {
                adv_display_mode = AdvDisplayMode::FIT_4_3;
            }
        } else if (key == "touch_enabled") {
            touch_enabled = parse_bool(val, touch_enabled);
        } else if (key == "battle_widescreen") {
            battle_widescreen = parse_bool(val, battle_widescreen);
        } else if (key == "wallpaper_enabled") {
            wallpaper_enabled = parse_bool(val, wallpaper_enabled);
        } else if (key == "voice_continue") {
            voice_continue = parse_bool(val, voice_continue);
        } else if (key == "cross_route_read_skip") {
            cross_route_read_skip = parse_bool(val, cross_route_read_skip);
        } else if (key == "fast_save_screen") {
            fast_save_screen = parse_bool(val, fast_save_screen);
        } else if (key == "wallpaper_path") {
            if (!val.empty()) wallpaper_path = val;
        }
    }
    return true;
}

bool AppConfig::save(const std::string& path) const {
    std::ostringstream oss;
    oss << "# BALDR FORCE EXE Vita Configuration\n";
    oss << "adv_display_mode=" << (adv_display_mode == AdvDisplayMode::WIDE_16_9 ? "16_9" : "4_3") << "\n";
    oss << "touch_enabled=" << (touch_enabled ? 1 : 0) << "\n";
    oss << "battle_widescreen=" << (battle_widescreen ? 1 : 0) << "\n";
    oss << "wallpaper_enabled=" << (wallpaper_enabled ? 1 : 0) << "\n";
    oss << "voice_continue=" << (voice_continue ? 1 : 0) << "\n";
    oss << "cross_route_read_skip=" << (cross_route_read_skip ? 1 : 0) << "\n";
    oss << "fast_save_screen=" << (fast_save_screen ? 1 : 0) << "\n";
    if (!wallpaper_path.empty()) {
        oss << "wallpaper_path=" << wallpaper_path << "\n";
    }
    std::string data = oss.str();

#if defined(__vita__)
    SceUID fd = sceIoOpen(path.c_str(), SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (fd < 0) return false;
    int wrote = sceIoWrite(fd, data.data(), static_cast<SceSize>(data.size()));
    sceIoClose(fd);
    return wrote == static_cast<int>(data.size());
#else
    std::error_code ec;
    std::filesystem::path p(path);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path(), ec);
    }
    std::ofstream ofs(path, std::ios::trunc);
    if (!ofs) return false;
    ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
    return ofs.good();
#endif
}

void AppUiController::init(const std::string& config_path, const std::string& default_wallpaper_path) {
    config_path_ = config_path;
    cfg_ = AppConfig{};
    cfg_.wallpaper_path = default_wallpaper_path;
    if (!config_path_.empty()) {
        if (cfg_.load(config_path_)) {
            std::printf("[CFG] Loaded config from %s (adv=%s, battle_wide=%d, touch=%d, wp=%d, voice_cont=%d, cross_skip=%d, fast_save=%d)\n",
                        config_path_.c_str(),
                        cfg_.adv_display_mode == AdvDisplayMode::WIDE_16_9 ? "16:9" : "4:3",
                        cfg_.battle_widescreen ? 1 : 0,
                        cfg_.touch_enabled ? 1 : 0,
                        cfg_.wallpaper_enabled ? 1 : 0,
                        cfg_.voice_continue ? 1 : 0,
                        cfg_.cross_route_read_skip ? 1 : 0,
                        cfg_.fast_save_screen ? 1 : 0);
        }
    }
    if (cfg_.wallpaper_path.empty()) {
        cfg_.wallpaper_path = default_wallpaper_path;
    }
    disp_ = DisplayConfig{};
    sync_display_from_config();
}

void AppUiController::sync_display_from_config() {
    disp_.adv_mode          = cfg_.adv_display_mode;
    disp_.battle_widescreen = true; // Battle widescreen hack is always active regardless of ADV option
    disp_.wallpaper_enabled = cfg_.wallpaper_enabled;
    disp_.battle_virt_w     = (disp_.scene_mode == SceneMode::Battle || disp_.event_battle_active)
                                  ? kBattleWideVirtW
                                  : 640.0f;
}

void AppUiController::save_config() {
    if (!config_path_.empty()) {
        cfg_.save(config_path_);
    }
}

void AppUiController::set_scene_state(SceneMode mode, bool backlog_open, bool event_battle_active) {
    const bool ev_active =
        event_battle_active && mode != SceneMode::Battle && mode != SceneMode::AdvModal;
    if (mode != prev_scene_ || ev_active != disp_.event_battle_active) {
        if (mode == SceneMode::Battle || mode == SceneMode::Other || ev_active) {
            disp_.adv_scroll_y = 0.0f;
        }
        prev_scene_ = mode;
    }
    disp_.scene_mode = mode;
    disp_.adv_backlog_open = backlog_open;
    disp_.event_battle_active = ev_active;
    disp_.battle_widescreen = true;
    disp_.battle_virt_w = (mode == SceneMode::Battle || ev_active) ? kBattleWideVirtW : 640.0f;
    if (mode != SceneMode::AdvNormal || backlog_open) {
        adv_skip_active_ = false;
    }
    if (mode == SceneMode::Battle) {
        adv_jump_active_ = false;
        jump_init_circle_frames_ = 0;
    }
}

void AppUiController::toggle_adv_display_mode() {
    if (cfg_.adv_display_mode == AdvDisplayMode::FIT_4_3) {
        cfg_.adv_display_mode = AdvDisplayMode::WIDE_16_9;
        disp_.adv_scroll_y = 0.0f; // Centered by default
        show_toast("ADV DISPLAY: 16:9 WIDE (DPAD UP/DOWN: SCROLL)");
    } else {
        cfg_.adv_display_mode = AdvDisplayMode::FIT_4_3;
        disp_.adv_scroll_y = 0.0f;
        show_toast("ADV DISPLAY: 4:3 FIT (WALLPAPER)");
    }
    sync_display_from_config();
    save_config();
}

void AppUiController::show_toast(const std::string& text, int frames) {
    disp_.overlay.toast_text = text;
    disp_.overlay.toast_frames = std::max(1, frames);
}

void AppUiController::open_jump_confirm(int backlog_idx) {
    disp_.overlay.confirm_open = true;
    disp_.overlay.confirm_cursor = 0; // Default to OK
    disp_.overlay.confirm_backlog_idx = backlog_idx;
    disp_.overlay.confirm_title = "BACKLOG JUMP";
    disp_.overlay.confirm_msg = "JUMP TO THIS SCENE?";
    confirm_result_ = ConfirmResult::None;
    confirmed_backlog_idx_ = -1;
}

void AppUiController::close_confirm() {
    disp_.overlay.confirm_open = false;
    disp_.overlay.confirm_backlog_idx = -1;
}

ConfirmResult AppUiController::consume_confirm_result(int* out_backlog_idx) {
    ConfirmResult r = confirm_result_;
    if (out_backlog_idx) {
        *out_backlog_idx = confirmed_backlog_idx_;
    }
    confirm_result_ = ConfirmResult::None;
    confirmed_backlog_idx_ = -1;
    return r;
}

void AppUiController::open_weapon_chart() {
    disp_.overlay.chart_open = true;
    disp_.overlay.chart_selected_id = global_weapon_chart_data().clamp_selection(
        static_cast<WeaponChartTab>(disp_.overlay.chart_tab), disp_.overlay.chart_selected_id);
    chart_repeat_dir_ = 0;
    chart_repeat_frames_ = 0;
}

void AppUiController::close_weapon_chart() {
    disp_.overlay.chart_open = false;
    chart_repeat_dir_ = 0;
    chart_repeat_frames_ = 0;
}

void AppUiController::set_weapon_chart_snapshot(const WeaponChartSnapshot& snap) {
    disp_.overlay.chart_snapshot = snap;
}

void AppUiController::open_fc_list() {
    disp_.overlay.fc_list_open = true;
    disp_.overlay.fc_selected_id = global_force_crash_list_data().clamp_selection(
        static_cast<ForceCrashTab>(disp_.overlay.fc_tab), disp_.overlay.fc_selected_id);
    chart_repeat_dir_ = 0;
    chart_repeat_frames_ = 0;
}

void AppUiController::close_fc_list() {
    disp_.overlay.fc_list_open = false;
    chart_repeat_dir_ = 0;
    chart_repeat_frames_ = 0;
}

void AppUiController::set_fc_list_snapshot(const ForceCrashSnapshot& snap) {
    disp_.overlay.fc_snapshot = snap;
}

void AppUiController::set_adv_scroll_y(float y) {
    disp_.adv_scroll_y = std::clamp(y, -1.0f, 1.0f);
}

void AppUiController::set_adv_skip_active(bool active) {
    if (disp_.scene_mode != SceneMode::AdvNormal || disp_.adv_backlog_open) {
        adv_skip_active_ = false;
    } else {
        adv_skip_active_ = active;
    }
}

void AppUiController::start_adv_jump() {
    adv_jump_active_ = true;
    adv_skip_active_ = false;
    jump_init_circle_frames_ = 3;
    show_toast("JUMPING TO NEXT EVENT...", 120);
}

void AppUiController::cancel_adv_jump(const std::string& toast_msg) {
    adv_jump_active_ = false;
    jump_init_circle_frames_ = 0;
    if (!toast_msg.empty()) {
        show_toast(toast_msg, 75);
    }
}

void AppUiController::tick_frame() {
    if (disp_.overlay.toast_frames > 0) {
        --disp_.overlay.toast_frames;
        if (disp_.overlay.toast_frames == 0) {
            disp_.overlay.toast_text.clear();
        }
    }
}

uint16_t AppUiController::process_pad_input(uint16_t raw_buttons) {
    uint16_t newly_pressed = static_cast<uint16_t>(raw_buttons & ~prev_buttons_);
    prev_buttons_ = raw_buttons;

    // 1. L1 + R1 + SELECT opens/closes the lightweight overlay settings menu
    constexpr uint16_t kMenuCombo = PS2_BTN_L1 | PS2_BTN_R1 | PS2_BTN_SELECT;
    constexpr uint16_t kSkipCombo = PS2_BTN_R1 | PS2_BTN_SELECT;
    constexpr uint16_t kJumpCombo = PS2_BTN_R1 | PS2_BTN_RIGHT;
    if ((raw_buttons & kMenuCombo) == kMenuCombo) {
        if (!combo_latch_) {
            combo_latch_ = true;
            // If R1+SELECT fired just before L1 was pressed in the same chord, undo that toggle
            if (skip_combo_toggled_) {
                adv_skip_active_ = !adv_skip_active_;
                skip_combo_toggled_ = false;
                disp_.overlay.toast_text.clear();
                disp_.overlay.toast_frames = 0;
            }
            if (adv_jump_active_) {
                cancel_adv_jump();
            }
            skip_combo_latch_ = true;
            skip_combo_suppress_r1_ = true;
            jump_combo_latch_ = true;
            jump_combo_suppress_r1_ = true;
            if (disp_.overlay.chart_open) {
                close_weapon_chart();
                disp_.overlay.open = false;
                save_config();
            } else if (disp_.overlay.fc_list_open) {
                close_fc_list();
                disp_.overlay.open = false;
                save_config();
            } else {
                disp_.overlay.open = !disp_.overlay.open;
                if (!disp_.overlay.open) {
                    save_config();
                }
            }
            select_hold_frames_ = 0;
            select_hold_fired_ = true;
        }
        return 0; // Suppress combo from reaching the game
    } else {
        combo_latch_ = false;
    }

    if ((raw_buttons & kSkipCombo) != kSkipCombo) {
        skip_combo_latch_ = false;
        skip_combo_toggled_ = false;
    }
    if ((raw_buttons & kJumpCombo) != kJumpCombo) {
        jump_combo_latch_ = false;
    }
    if (!(raw_buttons & PS2_BTN_R1)) {
        skip_combo_suppress_r1_ = false;
        jump_combo_suppress_r1_ = false;
    }
    if (!(raw_buttons & PS2_BTN_CIRCLE)) {
        suppress_circle_until_release_ = false;
    }
    if (!(raw_buttons & PS2_BTN_CROSS)) {
        suppress_cross_until_release_ = false;
    }

    // 1b. While weapon development chart is open, consume all controller input for tree navigation
    if (disp_.overlay.chart_open) {
        auto& chart = global_weapon_chart_data();
        const auto tab = static_cast<WeaponChartTab>(disp_.overlay.chart_tab);

        // Tab switching: L1 (prev) / R1 (next)
        if (newly_pressed & PS2_BTN_L1) {
            disp_.overlay.chart_tab = (disp_.overlay.chart_tab + 2) % 3;
            disp_.overlay.chart_selected_id = chart.clamp_selection(
                static_cast<WeaponChartTab>(disp_.overlay.chart_tab), disp_.overlay.chart_selected_id);
        } else if (newly_pressed & PS2_BTN_R1) {
            disp_.overlay.chart_tab = (disp_.overlay.chart_tab + 1) % 3;
            disp_.overlay.chart_selected_id = chart.clamp_selection(
                static_cast<WeaponChartTab>(disp_.overlay.chart_tab), disp_.overlay.chart_selected_id);
        }

        // D-Pad navigation with key-repeat (initial delay 18 frames, repeat every 4 frames)
        const uint16_t dir_mask = raw_buttons & (PS2_BTN_UP | PS2_BTN_DOWN | PS2_BTN_LEFT | PS2_BTN_RIGHT);
        uint16_t fire_dir = newly_pressed & (PS2_BTN_UP | PS2_BTN_DOWN | PS2_BTN_LEFT | PS2_BTN_RIGHT);
        if (dir_mask != 0 && dir_mask == chart_repeat_dir_) {
            ++chart_repeat_frames_;
            if (chart_repeat_frames_ >= 18 && ((chart_repeat_frames_ - 18) % 4) == 0) {
                fire_dir = dir_mask;
            }
        } else {
            chart_repeat_dir_ = dir_mask;
            chart_repeat_frames_ = 0;
        }

        if (fire_dir & PS2_BTN_UP) {
            disp_.overlay.chart_selected_id = chart.navigate(tab, disp_.overlay.chart_selected_id, 0, -1);
        } else if (fire_dir & PS2_BTN_DOWN) {
            disp_.overlay.chart_selected_id = chart.navigate(tab, disp_.overlay.chart_selected_id, 0, 1);
        } else if (fire_dir & PS2_BTN_LEFT) {
            disp_.overlay.chart_selected_id = chart.navigate(tab, disp_.overlay.chart_selected_id, -1, 0);
        } else if (fire_dir & PS2_BTN_RIGHT) {
            disp_.overlay.chart_selected_id = chart.navigate(tab, disp_.overlay.chart_selected_id, 1, 0);
        }

        // Close chart back to overlay settings menu on CROSS or START
        if (newly_pressed & (PS2_BTN_CROSS | PS2_BTN_START)) {
            close_weapon_chart();
        }
        return 0;
    }

    // 1c. While Force Crash list is open, consume all controller input for list navigation
    if (disp_.overlay.fc_list_open) {
        auto& fc = global_force_crash_list_data();
        const auto tab = static_cast<ForceCrashTab>(disp_.overlay.fc_tab);

        // Tab switching: L1 (prev) / R1 (next)
        if (newly_pressed & PS2_BTN_L1) {
            disp_.overlay.fc_tab = (disp_.overlay.fc_tab + 2) % 3;
            disp_.overlay.fc_selected_id = fc.clamp_selection(
                static_cast<ForceCrashTab>(disp_.overlay.fc_tab), disp_.overlay.fc_selected_id);
        } else if (newly_pressed & PS2_BTN_R1) {
            disp_.overlay.fc_tab = (disp_.overlay.fc_tab + 1) % 3;
            disp_.overlay.fc_selected_id = fc.clamp_selection(
                static_cast<ForceCrashTab>(disp_.overlay.fc_tab), disp_.overlay.fc_selected_id);
        }

        // D-Pad navigation with key-repeat (initial delay 18 frames, repeat every 4 frames)
        const uint16_t dir_mask = raw_buttons & (PS2_BTN_UP | PS2_BTN_DOWN | PS2_BTN_LEFT | PS2_BTN_RIGHT);
        uint16_t fire_dir = newly_pressed & (PS2_BTN_UP | PS2_BTN_DOWN | PS2_BTN_LEFT | PS2_BTN_RIGHT);
        if (dir_mask != 0 && dir_mask == chart_repeat_dir_) {
            ++chart_repeat_frames_;
            if (chart_repeat_frames_ >= 18 && ((chart_repeat_frames_ - 18) % 4) == 0) {
                fire_dir = dir_mask;
            }
        } else {
            chart_repeat_dir_ = dir_mask;
            chart_repeat_frames_ = 0;
        }

        if (fire_dir & PS2_BTN_UP) {
            disp_.overlay.fc_selected_id = fc.navigate(tab, disp_.overlay.fc_selected_id, 0, -1);
        } else if (fire_dir & PS2_BTN_DOWN) {
            disp_.overlay.fc_selected_id = fc.navigate(tab, disp_.overlay.fc_selected_id, 0, 1);
        } else if (fire_dir & PS2_BTN_LEFT) {
            disp_.overlay.fc_selected_id = fc.navigate(tab, disp_.overlay.fc_selected_id, -1, 0);
        } else if (fire_dir & PS2_BTN_RIGHT) {
            disp_.overlay.fc_selected_id = fc.navigate(tab, disp_.overlay.fc_selected_id, 1, 0);
        }

        // Close list back to overlay settings menu on CROSS or START
        if (newly_pressed & (PS2_BTN_CROSS | PS2_BTN_START)) {
            close_fc_list();
        }
        return 0;
    }

    // 2. While confirmation dialog is open, consume all controller input for OK / CANCEL selection
    if (disp_.overlay.confirm_open) {
        if (newly_pressed & (PS2_BTN_LEFT | PS2_BTN_RIGHT | PS2_BTN_UP | PS2_BTN_DOWN)) {
            disp_.overlay.confirm_cursor = (disp_.overlay.confirm_cursor == 0) ? 1 : 0;
        }
        if (newly_pressed & PS2_BTN_CIRCLE) {
            if (disp_.overlay.confirm_cursor == 0) {
                confirmed_backlog_idx_ = disp_.overlay.confirm_backlog_idx;
                confirm_result_ = ConfirmResult::Confirmed;
            } else {
                confirmed_backlog_idx_ = -1;
                confirm_result_ = ConfirmResult::Cancelled;
            }
            disp_.overlay.confirm_open = false;
            disp_.overlay.confirm_backlog_idx = -1;
        } else if (newly_pressed & (PS2_BTN_CROSS | PS2_BTN_START)) {
            confirmed_backlog_idx_ = -1;
            confirm_result_ = ConfirmResult::Cancelled;
            disp_.overlay.confirm_open = false;
            disp_.overlay.confirm_backlog_idx = -1;
        }
        return 0;
    }

    // 2b. While overlay menu is open, consume all controller input for menu navigation
    if (disp_.overlay.open) {
        constexpr int kMenuItems = 9;
        if (newly_pressed & PS2_BTN_UP) {
            disp_.overlay.cursor = (disp_.overlay.cursor + kMenuItems - 1) % kMenuItems;
        }
        if (newly_pressed & PS2_BTN_DOWN) {
            disp_.overlay.cursor = (disp_.overlay.cursor + 1) % kMenuItems;
        }
        bool act = (newly_pressed & (PS2_BTN_CIRCLE | PS2_BTN_LEFT | PS2_BTN_RIGHT)) != 0;
        if (act) {
            switch (disp_.overlay.cursor) {
                case 0: // ADV Display Mode
                    toggle_adv_display_mode();
                    break;
                case 1: // ADV Touch Controls
                    cfg_.touch_enabled = !cfg_.touch_enabled;
                    save_config();
                    show_toast(cfg_.touch_enabled ? "ADV TOUCH: ON" : "ADV TOUCH: OFF");
                    break;
                case 2: // 4:3 Wallpaper
                    cfg_.wallpaper_enabled = !cfg_.wallpaper_enabled;
                    sync_display_from_config();
                    save_config();
                    show_toast(cfg_.wallpaper_enabled ? "4:3 WALLPAPER: ON" : "4:3 WALLPAPER: OFF");
                    break;
                case 3: // Voice Continue (keep voice playing until next voice)
                    cfg_.voice_continue = !cfg_.voice_continue;
                    save_config();
                    show_toast(cfg_.voice_continue ? "VOICE CONTINUE: ON" : "VOICE CONTINUE: OFF");
                    break;
                case 4: // Cross-Route Read Skip
                    cfg_.cross_route_read_skip = !cfg_.cross_route_read_skip;
                    save_config();
                    show_toast(cfg_.cross_route_read_skip ? "CROSS-ROUTE SKIP: ON" : "CROSS-ROUTE SKIP: OFF");
                    break;
                case 5: // Fast Save Screen (2x speed on save/load screens)
                    cfg_.fast_save_screen = !cfg_.fast_save_screen;
                    save_config();
                    show_toast(cfg_.fast_save_screen ? "FAST SAVE SCREEN: ON (2X)" : "FAST SAVE SCREEN: OFF (1X)");
                    break;
                case 6: // Weapon Development Chart
                    if (newly_pressed & PS2_BTN_CIRCLE) {
                        open_weapon_chart();
                    }
                    break;
                case 7: // Force Crash List
                    if (newly_pressed & PS2_BTN_CIRCLE) {
                        open_fc_list();
                    }
                    break;
                case 8: // Close
                    if (newly_pressed & PS2_BTN_CIRCLE) {
                        disp_.overlay.open = false;
                        save_config();
                    }
                    break;
                default:
                    break;
            }
        }
        if (newly_pressed & (PS2_BTN_CROSS | PS2_BTN_START)) {
            disp_.overlay.open = false;
            save_config();
        }
        return 0;
    }

    const bool in_adv_normal =
        (disp_.scene_mode == SceneMode::AdvNormal && !disp_.adv_backlog_open);
    if (!in_adv_normal) {
        adv_skip_active_ = false;
    }

    // 3. R1 + RIGHT in normal ADV starts/cancels Turbo Jump to next choice/setup/battle/unread text
    if ((in_adv_normal || adv_jump_active_) && (raw_buttons & kJumpCombo) == kJumpCombo) {
        if (!jump_combo_latch_) {
            jump_combo_latch_ = true;
            jump_combo_suppress_r1_ = true;
            if (adv_jump_active_) {
                cancel_adv_jump("JUMP CANCELLED");
            } else if (in_adv_normal) {
                start_adv_jump();
            }
        }
    }

    // 3b. R1 + SELECT in normal ADV toggles Skip Mode (holds R1, same behavior as left swipe)
    if (in_adv_normal && !adv_jump_active_ && (raw_buttons & kSkipCombo) == kSkipCombo) {
        if (!skip_combo_latch_) {
            skip_combo_latch_ = true;
            skip_combo_toggled_ = true;
            skip_combo_suppress_r1_ = true;
            adv_skip_active_ = !adv_skip_active_;
            show_toast(adv_skip_active_ ? "SKIP MODE: ON" : "SKIP MODE: OFF", 60);
        }
        select_hold_frames_ = 0;
        select_hold_fired_ = true;
    }

    // 4. SELECT hold (30 frames = ~0.5s) in ADV toggles 4:3 <-> 16:9 immediately
    bool in_adv_any = (disp_.scene_mode == SceneMode::AdvNormal ||
                       disp_.scene_mode == SceneMode::AdvHideWindow ||
                       disp_.scene_mode == SceneMode::AdvModal);
    if (in_adv_any && !adv_jump_active_ && (raw_buttons & PS2_BTN_SELECT) && !(raw_buttons & PS2_BTN_R1)) {
        if (!select_hold_fired_) {
            ++select_hold_frames_;
            if (select_hold_frames_ >= 30) {
                select_hold_fired_ = true;
                toggle_adv_display_mode();
            }
        }
    } else if (!(raw_buttons & PS2_BTN_SELECT)) {
        select_hold_frames_ = 0;
        select_hold_fired_ = false;
    } else {
        select_hold_frames_ = 0;
    }

    uint16_t out = raw_buttons;

    // Suppress raw R1/SELECT during R1+SELECT combo, and R1/RIGHT during R1+RIGHT jump combo
    if (skip_combo_latch_) {
        out &= static_cast<uint16_t>(~(PS2_BTN_R1 | PS2_BTN_SELECT));
    } else if (skip_combo_suppress_r1_) {
        out &= static_cast<uint16_t>(~PS2_BTN_R1);
    }
    if (jump_combo_latch_) {
        out &= static_cast<uint16_t>(~(PS2_BTN_R1 | PS2_BTN_RIGHT));
    } else if (jump_combo_suppress_r1_) {
        out &= static_cast<uint16_t>(~PS2_BTN_R1);
    }

    // Cancel active turbo jump on CIRCLE or CROSS (and suppress those buttons until release)
    if (adv_jump_active_) {
        if (newly_pressed & PS2_BTN_CIRCLE) {
            cancel_adv_jump("JUMP CANCELLED");
            suppress_circle_until_release_ = true;
        } else if (newly_pressed & PS2_BTN_CROSS) {
            cancel_adv_jump("JUMP CANCELLED");
            suppress_cross_until_release_ = true;
        }
    }

    // Cancel active skip mode on CIRCLE (tap-equivalent: consumes CIRCLE) or TRIANGLE (auto toggle)
    if (adv_skip_active_ && in_adv_normal) {
        if (newly_pressed & PS2_BTN_CIRCLE) {
            adv_skip_active_ = false;
            suppress_circle_until_release_ = true;
            show_toast("SKIP MODE: OFF", 60);
        } else if (newly_pressed & PS2_BTN_TRIANGLE) {
            adv_skip_active_ = false;
            show_toast("SKIP MODE: OFF", 60);
        }
    }

    if (suppress_circle_until_release_) {
        out &= static_cast<uint16_t>(~PS2_BTN_CIRCLE);
    }
    if (suppress_cross_until_release_) {
        out &= static_cast<uint16_t>(~PS2_BTN_CROSS);
    }

    if (adv_jump_active_) {
        // While jumping, drive the game solely via R1 skip (plus initial CIRCLE pulse to advance
        // past the currently displayed line even if it was unread).
        out = PS2_BTN_R1;
        if (jump_init_circle_frames_ > 0) {
            out |= PS2_BTN_CIRCLE;
            --jump_init_circle_frames_;
        }
        return out;
    }

    if (adv_skip_active_ && in_adv_normal) {
        out |= PS2_BTN_R1;
    }

    // 5. ADV 16:9 mode vertical scroll via D-Pad Up/Down (ONLY during normal text display, not event battle)
    if (cfg_.adv_display_mode == AdvDisplayMode::WIDE_16_9 &&
        !disp_.event_battle_active &&
        (disp_.scene_mode == SceneMode::AdvNormal || disp_.scene_mode == SceneMode::AdvHideWindow)) {
        constexpr float kScrollStep = 0.04f; // Full range (-1..+1) in ~50 frames (~0.8s)
        if (raw_buttons & PS2_BTN_UP) {
            disp_.adv_scroll_y = std::clamp(disp_.adv_scroll_y - kScrollStep, -1.0f, 1.0f);
            out &= static_cast<uint16_t>(~PS2_BTN_UP);
        }
        if (raw_buttons & PS2_BTN_DOWN) {
            disp_.adv_scroll_y = std::clamp(disp_.adv_scroll_y + kScrollStep, -1.0f, 1.0f);
            out &= static_cast<uint16_t>(~PS2_BTN_DOWN);
        }
    }

    return out;
}

} // namespace bfe
