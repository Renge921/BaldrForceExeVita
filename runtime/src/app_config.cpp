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
            std::printf("[CFG] Loaded config from %s (adv=%s, battle_wide=%d, touch=%d, wp=%d)\n",
                        config_path_.c_str(),
                        cfg_.adv_display_mode == AdvDisplayMode::WIDE_16_9 ? "16:9" : "4:3",
                        cfg_.battle_widescreen ? 1 : 0,
                        cfg_.touch_enabled ? 1 : 0,
                        cfg_.wallpaper_enabled ? 1 : 0);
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
        event_battle_active && (mode == SceneMode::AdvNormal || mode == SceneMode::AdvHideWindow);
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

void AppUiController::set_adv_scroll_y(float y) {
    disp_.adv_scroll_y = std::clamp(y, -1.0f, 1.0f);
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
    if ((raw_buttons & kMenuCombo) == kMenuCombo) {
        if (!combo_latch_) {
            combo_latch_ = true;
            disp_.overlay.open = !disp_.overlay.open;
            select_hold_frames_ = 0;
            select_hold_fired_ = true;
            if (!disp_.overlay.open) {
                save_config();
            }
        }
        return 0; // Suppress combo from reaching the game
    } else {
        combo_latch_ = false;
    }

    // 2. While overlay menu is open, consume all controller input for menu navigation
    if (disp_.overlay.open) {
        constexpr int kMenuItems = 4;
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
                case 3: // Close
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

    // 3. SELECT hold (30 frames = ~0.5s) in ADV toggles 4:3 <-> 16:9 immediately
    bool in_adv_any = (disp_.scene_mode == SceneMode::AdvNormal ||
                       disp_.scene_mode == SceneMode::AdvHideWindow ||
                       disp_.scene_mode == SceneMode::AdvModal);
    if (in_adv_any && (raw_buttons & PS2_BTN_SELECT)) {
        if (!select_hold_fired_) {
            ++select_hold_frames_;
            if (select_hold_frames_ >= 30) {
                select_hold_fired_ = true;
                toggle_adv_display_mode();
            }
        }
    } else {
        select_hold_frames_ = 0;
        select_hold_fired_ = false;
    }

    uint16_t out = raw_buttons;

    // 4. ADV 16:9 mode vertical scroll via D-Pad Up/Down (ONLY during normal text display, not event battle)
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
