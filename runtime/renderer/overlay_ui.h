#pragma once

#include "app_config.h"
#include <cstdint>
#include <vector>

namespace bfe {

// Lightweight RGBA8 software overlay rasterizer for the Vita/Linux settings menu and toast banner.
// Produces a compact RGBA8 texture uploaded once per change so GXM, OpenGL, and SoftwareRenderer
// render identical crisp UI without external font libraries.
class OverlayUiCanvas {
public:
    static constexpr int kMenuW  = 480;
    static constexpr int kMenuH  = 240;
    static constexpr int kToastW = 480;
    static constexpr int kToastH = 36;

    // Render the settings overlay menu into RGBA8 (kMenuW x kMenuH)
    static void render_menu(const DisplayConfig& disp, const AppConfig& cfg, std::vector<uint32_t>& out_rgba);

    // Render the toast banner into RGBA8 (kToastW x kToastH)
    static void render_toast(const std::string& text, std::vector<uint32_t>& out_rgba);

    // Draw ASCII text (5x7 bitmap font, scaled by `scale`) into an RGBA8 buffer
    static void draw_text(uint32_t* rgba, int w, int h, int x, int y, const char* text, uint32_t color, int scale = 2);
};

} // namespace bfe
