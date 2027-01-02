#pragma once

#include "app_config.h"
#include <cstdint>
#include <vector>

namespace bfe {

class WeaponChartData;
class ForceCrashListData;
class GotfSmallFont;

// Lightweight RGBA8 software overlay rasterizer for the Vita/Linux settings menu, weapon chart, and toast banner.
// Produces a compact RGBA8 texture uploaded once per change so GXM, OpenGL, and SoftwareRenderer
// render identical crisp UI without external font libraries.
class OverlayUiCanvas {
public:
    static constexpr int kMenuW    = 480;
    static constexpr int kMenuH    = 420;
    static constexpr int kConfirmW = 420;
    static constexpr int kConfirmH = 160;
    static constexpr int kChartW   = 920;
    static constexpr int kChartH   = 504;
    static constexpr int kToastW   = 480;
    static constexpr int kToastH   = 36;

    // Render the settings overlay menu into RGBA8 (kMenuW x kMenuH)
    static void render_menu(const DisplayConfig& disp, const AppConfig& cfg, std::vector<uint32_t>& out_rgba);

    // Render the confirmation dialog (OK / CANCEL) into RGBA8 (kConfirmW x kConfirmH)
    static void render_confirm(const OverlayMenuState& ov, std::vector<uint32_t>& out_rgba);

    // Render the scrollable Japanese weapon development chart into RGBA8 (kChartW x kChartH)
    static void render_weapon_chart(const OverlayMenuState& ov, const WeaponChartData& data,
                                    const GotfSmallFont& font, std::vector<uint32_t>& out_rgba);

    // Render the scrollable Japanese Force Crash unlock list into RGBA8 (kChartW x kChartH)
    static void render_force_crash_list(const OverlayMenuState& ov, const ForceCrashListData& data,
                                        const GotfSmallFont& font, std::vector<uint32_t>& out_rgba);

    // Render the toast banner into RGBA8 (kToastW x kToastH)
    static void render_toast(const std::string& text, std::vector<uint32_t>& out_rgba);

    // Draw ASCII text (5x7 bitmap font, scaled by `scale`) into an RGBA8 buffer
    static void draw_text(uint32_t* rgba, int w, int h, int x, int y, const char* text, uint32_t color, int scale = 2);
};

} // namespace bfe
