#include "overlay_ui.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace bfe {

namespace {

// Compact 5x7 uppercase + digit + symbol bitmap font (each byte = 5-bit row, MSB on left)
struct Glyph5x7 {
    char ch;
    uint8_t rows[7];
};

static const Glyph5x7 kFont5x7[] = {
    { ' ', { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 } },
    { '0', { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E } },
    { '1', { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E } },
    { '2', { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F } },
    { '3', { 0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E } },
    { '4', { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 } },
    { '5', { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E } },
    { '6', { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E } },
    { '7', { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 } },
    { '8', { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E } },
    { '9', { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C } },
    { 'A', { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
    { 'B', { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E } },
    { 'C', { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E } },
    { 'D', { 0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C } },
    { 'E', { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F } },
    { 'F', { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10 } },
    { 'G', { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F } },
    { 'H', { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
    { 'I', { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E } },
    { 'J', { 0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C } },
    { 'K', { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 } },
    { 'L', { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F } },
    { 'M', { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11 } },
    { 'N', { 0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11 } },
    { 'O', { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E } },
    { 'P', { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 } },
    { 'Q', { 0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D } },
    { 'R', { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 } },
    { 'S', { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E } },
    { 'T', { 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 } },
    { 'U', { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E } },
    { 'V', { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 } },
    { 'W', { 0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11 } },
    { 'X', { 0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11 } },
    { 'Y', { 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04 } },
    { 'Z', { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F } },
    { ':', { 0x00, 0x04, 0x04, 0x00, 0x04, 0x04, 0x00 } },
    { '/', { 0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10 } },
    { '-', { 0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00 } },
    { '+', { 0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00 } },
    { '(', { 0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02 } },
    { ')', { 0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08 } },
    { '[', { 0x0E, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0E } },
    { ']', { 0x0E, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0E } },
    { '>', { 0x10, 0x08, 0x04, 0x02, 0x04, 0x08, 0x10 } },
    { '<', { 0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02 } },
    { '.', { 0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C } },
    { ',', { 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x08 } },
    { '!', { 0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04 } },
    { '=', { 0x00, 0x00, 0x1F, 0x00, 0x1F, 0x00, 0x00 } },
};

const uint8_t* find_glyph(char c) {
    char uc = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    for (const auto& g : kFont5x7) {
        if (g.ch == uc) return g.rows;
    }
    return kFont5x7[0].rows;
}

inline uint32_t rgba_u32(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return static_cast<uint32_t>(r) |
           (static_cast<uint32_t>(g) << 8) |
           (static_cast<uint32_t>(b) << 16) |
           (static_cast<uint32_t>(a) << 24);
}

void fill_rect(uint32_t* buf, int bw, int bh, int x0, int y0, int x1, int y1, uint32_t col) {
    x0 = std::clamp(x0, 0, bw);
    x1 = std::clamp(x1, 0, bw);
    y0 = std::clamp(y0, 0, bh);
    y1 = std::clamp(y1, 0, bh);
    for (int y = y0; y < y1; ++y) {
        uint32_t* row = buf + static_cast<size_t>(y) * static_cast<size_t>(bw);
        for (int x = x0; x < x1; ++x) row[x] = col;
    }
}

void draw_border(uint32_t* buf, int bw, int bh, int x0, int y0, int x1, int y1, int thick, uint32_t col) {
    fill_rect(buf, bw, bh, x0, y0, x1, y0 + thick, col);
    fill_rect(buf, bw, bh, x0, y1 - thick, x1, y1, col);
    fill_rect(buf, bw, bh, x0, y0, x0 + thick, y1, col);
    fill_rect(buf, bw, bh, x1 - thick, y0, x1, y1, col);
}

} // namespace

void OverlayUiCanvas::draw_text(uint32_t* rgba, int w, int h, int x, int y,
                                const char* text, uint32_t color, int scale) {
    if (!rgba || !text || scale <= 0) return;
    int cx = x;
    for (const char* p = text; *p; ++p) {
        const uint8_t* rows = find_glyph(*p);
        for (int ry = 0; ry < 7; ++ry) {
            uint8_t bits = rows[ry];
            for (int rx = 0; rx < 5; ++rx) {
                if (bits & (1u << (4 - rx))) {
                    fill_rect(rgba, w, h,
                              cx + rx * scale, y + ry * scale,
                              cx + (rx + 1) * scale, y + (ry + 1) * scale,
                              color);
                }
            }
        }
        cx += 6 * scale;
    }
}

void OverlayUiCanvas::render_menu(const DisplayConfig& disp, const AppConfig& cfg, std::vector<uint32_t>& out_rgba) {
    out_rgba.assign(static_cast<size_t>(kMenuW) * static_cast<size_t>(kMenuH), rgba_u32(8, 16, 28, 224));
    uint32_t* buf = out_rgba.data();

    const uint32_t kCyan     = rgba_u32(64, 216, 255, 255);
    const uint32_t kCyanDim  = rgba_u32(32, 110, 150, 220);
    const uint32_t kSelBg    = rgba_u32(24, 82, 128, 235);
    const uint32_t kWhite    = rgba_u32(240, 248, 255, 255);
    const uint32_t kMuted    = rgba_u32(150, 185, 210, 255);
    const uint32_t kAccent   = rgba_u32(120, 255, 210, 255);

    draw_border(buf, kMenuW, kMenuH, 0, 0, kMenuW, kMenuH, 2, kCyan);
    fill_rect(buf, kMenuW, kMenuH, 2, 2, kMenuW - 2, 34, rgba_u32(14, 38, 64, 240));
    fill_rect(buf, kMenuW, kMenuH, 2, 34, kMenuW - 2, 36, kCyanDim);
    draw_text(buf, kMenuW, kMenuH, 16, 11, "BALDR FORCE VITA SETTINGS", kCyan, 2);

    const char* labels[4] = {
        "ADV DISPLAY MODE",
        "ADV TOUCH CONTROLS",
        "4:3 WALLPAPER",
        "CLOSE MENU"
    };
    std::string vals[4] = {
        cfg.adv_display_mode == AdvDisplayMode::WIDE_16_9 ? "< 16:9 WIDE >" : "< 4:3 FIT >",
        cfg.touch_enabled ? "< ON >" : "< OFF >",
        cfg.wallpaper_enabled ? "< ON >" : "< OFF >",
        ""
    };

    for (int i = 0; i < 4; ++i) {
        int ry = 54 + i * 36;
        bool sel = (disp.overlay.cursor == i);
        if (sel) {
            fill_rect(buf, kMenuW, kMenuH, 12, ry - 4, kMenuW - 12, ry + 22, kSelBg);
            draw_border(buf, kMenuW, kMenuH, 12, ry - 4, kMenuW - 12, ry + 22, 1, kCyan);
        }
        draw_text(buf, kMenuW, kMenuH, 20, ry + 2, sel ? ">" : " ", kCyan, 2);
        draw_text(buf, kMenuW, kMenuH, 36, ry + 2, labels[i], sel ? kWhite : kMuted, 2);
        if (!vals[i].empty()) {
            draw_text(buf, kMenuW, kMenuH, 290, ry + 2, vals[i].c_str(), sel ? kAccent : kWhite, 2);
        }
    }

    fill_rect(buf, kMenuW, kMenuH, 2, kMenuH - 26, kMenuW - 2, kMenuH - 2, rgba_u32(10, 24, 42, 235));
    draw_text(buf, kMenuW, kMenuH, 14, kMenuH - 18, "L+R+SEL:MENU  SEL HOLD/2-FINGER:ADV MODE", kMuted, 1);
}

void OverlayUiCanvas::render_toast(const std::string& text, std::vector<uint32_t>& out_rgba) {
    out_rgba.assign(static_cast<size_t>(kToastW) * static_cast<size_t>(kToastH), rgba_u32(8, 18, 32, 215));
    uint32_t* buf = out_rgba.data();
    const uint32_t kCyan  = rgba_u32(64, 216, 255, 255);
    const uint32_t kWhite = rgba_u32(240, 250, 255, 255);
    draw_border(buf, kToastW, kToastH, 0, 0, kToastW, kToastH, 2, kCyan);
    draw_text(buf, kToastW, kToastH, 12, 11, text.c_str(), kWhite, 1);
}

} // namespace bfe
