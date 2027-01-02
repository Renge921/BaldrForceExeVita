#include "overlay_ui.h"
#include "force_crash_list.h"
#include "gotf_font.h"
#include "weapon_chart.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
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
    { '?', { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04 } },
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

    const char* labels[9] = {
        "ADV DISPLAY MODE",
        "ADV TOUCH CONTROLS",
        "4:3 WALLPAPER",
        "VOICE CONTINUE",
        "CROSS-ROUTE SKIP",
        "FAST SAVE SCREEN",
        "WEAPON DEV CHART",
        "FORCE CRASH LIST",
        "CLOSE MENU"
    };
    std::string vals[9] = {
        cfg.adv_display_mode == AdvDisplayMode::WIDE_16_9 ? "< 16:9 WIDE >" : "< 4:3 FIT >",
        cfg.touch_enabled ? "< ON >" : "< OFF >",
        cfg.wallpaper_enabled ? "< ON >" : "< OFF >",
        cfg.voice_continue ? "< ON >" : "< OFF >",
        cfg.cross_route_read_skip ? "< ON >" : "< OFF >",
        cfg.fast_save_screen ? "< ON (2X) >" : "< OFF >",
        "[ OPEN ]",
        "[ OPEN ]",
        ""
    };

    for (int i = 0; i < 9; ++i) {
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

void OverlayUiCanvas::render_confirm(const OverlayMenuState& ov, std::vector<uint32_t>& out_rgba) {
    out_rgba.assign(static_cast<size_t>(kConfirmW) * static_cast<size_t>(kConfirmH), rgba_u32(8, 16, 28, 236));
    uint32_t* buf = out_rgba.data();

    const uint32_t kCyan     = rgba_u32(64, 216, 255, 255);
    const uint32_t kCyanDim  = rgba_u32(32, 110, 150, 220);
    const uint32_t kSelBg    = rgba_u32(24, 96, 148, 245);
    const uint32_t kUnselBg  = rgba_u32(14, 30, 50, 225);
    const uint32_t kWhite    = rgba_u32(240, 248, 255, 255);
    const uint32_t kMuted    = rgba_u32(150, 185, 210, 255);
    const uint32_t kAccent   = rgba_u32(120, 255, 210, 255);

    draw_border(buf, kConfirmW, kConfirmH, 0, 0, kConfirmW, kConfirmH, 2, kCyan);
    fill_rect(buf, kConfirmW, kConfirmH, 2, 2, kConfirmW - 2, 32, rgba_u32(14, 38, 64, 240));
    fill_rect(buf, kConfirmW, kConfirmH, 2, 32, kConfirmW - 2, 34, kCyanDim);

    const char* title = ov.confirm_title.empty() ? "BACKLOG JUMP" : ov.confirm_title.c_str();
    const char* msg   = ov.confirm_msg.empty()   ? "JUMP TO THIS SCENE?" : ov.confirm_msg.c_str();
    draw_text(buf, kConfirmW, kConfirmH, 16, 10, title, kCyan, 2);

    // Center the prompt message
    int msg_w = static_cast<int>(std::strlen(msg)) * 12;
    int msg_x = std::max(16, (kConfirmW - msg_w) / 2);
    draw_text(buf, kConfirmW, kConfirmH, msg_x, 52, msg, kWhite, 2);

    // Two buttons side-by-side: [ OK ] and [ CANCEL ]
    const int btn_y0 = 86;
    const int btn_y1 = 118;
    const bool ok_sel = (ov.confirm_cursor == 0);
    const bool cn_sel = (ov.confirm_cursor != 0);

    // OK button
    fill_rect(buf, kConfirmW, kConfirmH, 44, btn_y0, 192, btn_y1, ok_sel ? kSelBg : kUnselBg);
    draw_border(buf, kConfirmW, kConfirmH, 44, btn_y0, 192, btn_y1, ok_sel ? 2 : 1, ok_sel ? kCyan : kCyanDim);
    draw_text(buf, kConfirmW, kConfirmH, 76, btn_y0 + 9, ok_sel ? "> OK" : "  OK", ok_sel ? kAccent : kMuted, 2);

    // CANCEL button
    fill_rect(buf, kConfirmW, kConfirmH, 228, btn_y0, 376, btn_y1, cn_sel ? kSelBg : kUnselBg);
    draw_border(buf, kConfirmW, kConfirmH, 228, btn_y0, 376, btn_y1, cn_sel ? 2 : 1, cn_sel ? kCyan : kCyanDim);
    draw_text(buf, kConfirmW, kConfirmH, 244, btn_y0 + 9, cn_sel ? "> CANCEL" : "  CANCEL", cn_sel ? kAccent : kMuted, 2);

    fill_rect(buf, kConfirmW, kConfirmH, 2, kConfirmH - 24, kConfirmW - 2, kConfirmH - 2, rgba_u32(10, 24, 42, 235));
    draw_text(buf, kConfirmW, kConfirmH, 44, kConfirmH - 16, "DPAD:SELECT   O:CONFIRM   X:CANCEL", kMuted, 1);
}

void OverlayUiCanvas::render_toast(const std::string& text, std::vector<uint32_t>& out_rgba) {
    out_rgba.assign(static_cast<size_t>(kToastW) * static_cast<size_t>(kToastH), rgba_u32(8, 18, 32, 215));
    uint32_t* buf = out_rgba.data();
    const uint32_t kCyan  = rgba_u32(64, 216, 255, 255);
    const uint32_t kWhite = rgba_u32(240, 250, 255, 255);
    draw_border(buf, kToastW, kToastH, 0, 0, kToastW, kToastH, 2, kCyan);
    draw_text(buf, kToastW, kToastH, 12, 11, text.c_str(), kWhite, 1);
}

namespace {

void fill_rect_clipped(uint32_t* buf, int bw, int bh,
                       int x0, int y0, int x1, int y1,
                       int cx0, int cy0, int cx1, int cy1, uint32_t col) {
    x0 = std::max(x0, std::max(0, cx0));
    x1 = std::min(x1, std::min(bw, cx1));
    y0 = std::max(y0, std::max(0, cy0));
    y1 = std::min(y1, std::min(bh, cy1));
    if (x0 >= x1 || y0 >= y1) return;
    for (int y = y0; y < y1; ++y) {
        uint32_t* row = buf + static_cast<size_t>(y) * static_cast<size_t>(bw);
        for (int x = x0; x < x1; ++x) row[x] = col;
    }
}

void draw_border_clipped(uint32_t* buf, int bw, int bh,
                         int x0, int y0, int x1, int y1, int thick,
                         int cx0, int cy0, int cx1, int cy1, uint32_t col) {
    fill_rect_clipped(buf, bw, bh, x0, y0, x1, y0 + thick, cx0, cy0, cx1, cy1, col);
    fill_rect_clipped(buf, bw, bh, x0, y1 - thick, x1, y1, cx0, cy0, cx1, cy1, col);
    fill_rect_clipped(buf, bw, bh, x0, y0, x0 + thick, y1, cx0, cy0, cx1, cy1, col);
    fill_rect_clipped(buf, bw, bh, x1 - thick, y0, x1, y1, cx0, cy0, cx1, cy1, col);
}

void draw_hline_clipped(uint32_t* buf, int bw, int bh,
                        int x0, int x1, int y, int thick,
                        int cx0, int cy0, int cx1, int cy1, uint32_t col) {
    if (x0 > x1) std::swap(x0, x1);
    fill_rect_clipped(buf, bw, bh, x0, y - thick / 2, x1 + 1, y - thick / 2 + thick, cx0, cy0, cx1, cy1, col);
}

void draw_vline_clipped(uint32_t* buf, int bw, int bh,
                        int x, int y0, int y1, int thick,
                        int cx0, int cy0, int cx1, int cy1, uint32_t col) {
    if (y0 > y1) std::swap(y0, y1);
    fill_rect_clipped(buf, bw, bh, x - thick / 2, y0, x - thick / 2 + thick, y1 + 1, cx0, cy0, cx1, cy1, col);
}

// Draw orthogonal connector from parent right edge (sx, sy) to child left edge (dx, dy) with arrowhead.
void draw_edge_ortho(uint32_t* buf, int bw, int bh,
                     int sx, int sy, int dx, int dy, int lane_offset, int thick,
                     int cx0, int cy0, int cx1, int cy1, uint32_t col) {
    int mid_x = sx + (dx - sx) / 2 + lane_offset;
    if (dx <= sx + 8) {
        // Fallback when parent is in same or later column: route cleanly around
        mid_x = sx + 14 + lane_offset;
    }
    draw_hline_clipped(buf, bw, bh, sx, mid_x, sy, thick, cx0, cy0, cx1, cy1, col);
    draw_vline_clipped(buf, bw, bh, mid_x, sy, dy, thick, cx0, cy0, cx1, cy1, col);
    draw_hline_clipped(buf, bw, bh, mid_x, dx - 3, dy, thick, cx0, cy0, cx1, cy1, col);

    // Arrowhead pointing right at (dx, dy)
    for (int k = 0; k < 4; ++k) {
        fill_rect_clipped(buf, bw, bh, dx - 1 - k, dy - k, dx - k, dy + k + 1, cx0, cy0, cx1, cy1, col);
    }
}

} // namespace

void OverlayUiCanvas::render_weapon_chart(const OverlayMenuState& ov, const WeaponChartData& data,
                                          const GotfSmallFont& font, std::vector<uint32_t>& out_rgba) {
    out_rgba.assign(static_cast<size_t>(kChartW) * static_cast<size_t>(kChartH), rgba_u32(7, 14, 26, 240));
    uint32_t* buf = out_rgba.data();

    const uint32_t kCyan       = rgba_u32(64, 216, 255, 255);
    const uint32_t kCyanDim    = rgba_u32(32, 110, 150, 230);
    const uint32_t kWhite      = rgba_u32(242, 248, 255, 255);
    const uint32_t kMuted      = rgba_u32(150, 185, 210, 255);
    const uint32_t kGreen      = rgba_u32(92, 240, 152, 255);
    const uint32_t kGreenBg    = rgba_u32(16, 56, 40, 235);
    const uint32_t kGreenDim   = rgba_u32(42, 140, 88, 220);
    const uint32_t kGold       = rgba_u32(255, 214, 72, 255);
    const uint32_t kGoldBg     = rgba_u32(66, 50, 14, 235);
    const uint32_t kAvailBg    = rgba_u32(18, 66, 98, 240);
    const uint32_t kOrange     = rgba_u32(255, 162, 64, 255);
    const uint32_t kLockBg     = rgba_u32(16, 24, 38, 230);
    const uint32_t kLockBdr    = rgba_u32(68, 92, 118, 220);
    const uint32_t kExtBg      = rgba_u32(22, 24, 42, 225);
    const uint32_t kEdgeDim    = rgba_u32(58, 90, 118, 210);
    const uint32_t kEdgeMetDim = rgba_u32(48, 128, 86, 220);
    const uint32_t kSelOuter   = rgba_u32(255, 255, 255, 255);

    const auto tab = static_cast<WeaponChartTab>(std::clamp(ov.chart_tab, 0, 2));
    const auto& lay = data.layout(tab);
    const int sel_id = data.clamp_selection(tab, ov.chart_selected_id);
    const auto& snap = ov.chart_snapshot;

    // Outer border & header bar
    draw_border(buf, kChartW, kChartH, 0, 0, kChartW, kChartH, 2, kCyan);
    fill_rect(buf, kChartW, kChartH, 2, 2, kChartW - 2, 36, rgba_u32(12, 34, 58, 245));
    fill_rect(buf, kChartW, kChartH, 2, 36, kChartW - 2, 38, kCyanDim);

    font.draw_ui_utf8(buf, kChartW, kChartH, 14, 11, "兵装開発チャート", kCyan);

    // Tabs: [全体] [近接] [射撃]
    const char* tab_names[3] = { "全体", "近接", "射撃" };
    for (int t = 0; t < 3; ++t) {
        int tx0 = 230 + t * 88;
        int tx1 = tx0 + 78;
        bool active = (t == static_cast<int>(tab));
        fill_rect(buf, kChartW, kChartH, tx0, 7, tx1, 31,
                  active ? rgba_u32(24, 96, 148, 250) : rgba_u32(10, 24, 40, 220));
        draw_border(buf, kChartW, kChartH, tx0, 7, tx1, 31, active ? 2 : 1, active ? kCyan : kCyanDim);
        int tw = font.measure_ui_utf8(tab_names[t]);
        font.draw_ui_utf8(buf, kChartW, kChartH, tx0 + std::max(4, (78 - tw) / 2), 11,
                          tab_names[t], active ? kWhite : kMuted);
    }

    // Progress summary on top-right
    char prog_buf[96];
    std::snprintf(prog_buf, sizeof(prog_buf), "所持 %d/%d  開発可能 %d",
                  snap.owned_count, kWeaponChartCount, snap.available_count);
    int pw = font.measure_ui_utf8(prog_buf);
    font.draw_ui_utf8(buf, kChartW, kChartH, kChartW - pw - 16, 11, prog_buf, kWhite);

    // Tree viewport bounds
    const int kViewX0 = 4;
    const int kViewY0 = 40;
    const int kViewX1 = kChartW - 10;
    const int kViewY1 = 384;
    const int kViewW  = kViewX1 - kViewX0;
    const int kViewH  = kViewY1 - kViewY0;

    // Subtle background grid inside tree viewport
    fill_rect(buf, kChartW, kChartH, kViewX0, kViewY0, kViewX1, kViewY1, rgba_u32(6, 12, 22, 235));

    // Camera centering on selected node
    int cam_x = 0;
    int cam_y = 0;
    const WeaponChartNodeLayout* sel_node = lay.find_node(sel_id);
    if (sel_node) {
        const int target_cx = sel_node->x + WeaponChartData::kNodeW / 2;
        const int target_cy = sel_node->y + WeaponChartData::kNodeH / 2;
        cam_x = target_cx - kViewW / 2;
        cam_y = target_cy - kViewH / 2;
    }
    const int max_cam_x = std::max(0, lay.content_w - kViewW);
    const int max_cam_y = std::max(0, lay.content_h - kViewH);
    cam_x = std::clamp(cam_x, 0, max_cam_x);
    cam_y = std::clamp(cam_y, 0, max_cam_y);
    if (lay.content_w < kViewW) cam_x = -(kViewW - lay.content_w) / 2;
    if (lay.content_h < kViewH) cam_y = -(kViewH - lay.content_h) / 2;

    // Build quick lookup from weapon_id -> node pointer in current tab
    const WeaponChartNodeLayout* node_by_id[kWeaponChartCount];
    std::memset(node_by_id, 0, sizeof(node_by_id));
    for (const auto& n : lay.nodes) {
        if (n.weapon_id >= 0 && n.weapon_id < kWeaponChartCount) {
            node_by_id[n.weapon_id] = &n;
        }
    }

    // Pass 1: draw non-highlighted edges (parent -> child)
    for (const auto& child_node : lay.nodes) {
        const auto& cw = data.weapon(child_node.weapon_id);
        for (int k = 0; k < cw.num_prereqs; ++k) {
            const int pid = cw.prereqs[k].prereq_id;
            if (pid < 0 || pid >= kWeaponChartCount || !node_by_id[pid]) continue;
            if (child_node.weapon_id == sel_id || pid == sel_id) continue; // drawn in pass 2

            const auto* pnode = node_by_id[pid];
            const int sx = kViewX0 + (pnode->x + WeaponChartData::kNodeW) - cam_x;
            const int sy = kViewY0 + (pnode->y + WeaponChartData::kNodeH / 2) - cam_y;
            const int dx = kViewX0 + child_node.x - cam_x;
            const int dy = kViewY0 + (child_node.y + WeaponChartData::kNodeH / 2) - cam_y;

            const bool met = (snap.status[static_cast<size_t>(pid)].state == WeaponDevState::Owned) &&
                             (WeaponChartData::remaining_exp(cw.prereqs[k], snap) == 0);
            const int lane = (k - 1) * 5;
            draw_edge_ortho(buf, kChartW, kChartH, sx, sy, dx, dy, lane, 1,
                            kViewX0, kViewY0, kViewX1, kViewY1, met ? kEdgeMetDim : kEdgeDim);
        }
    }

    // Pass 2: draw highlighted edges connected to the selected node (2px thick)
    for (const auto& child_node : lay.nodes) {
        const auto& cw = data.weapon(child_node.weapon_id);
        for (int k = 0; k < cw.num_prereqs; ++k) {
            const int pid = cw.prereqs[k].prereq_id;
            if (pid < 0 || pid >= kWeaponChartCount || !node_by_id[pid]) continue;
            const bool is_in_edge  = (child_node.weapon_id == sel_id);
            const bool is_out_edge = (pid == sel_id);
            if (!is_in_edge && !is_out_edge) continue;

            const auto* pnode = node_by_id[pid];
            const int sx = kViewX0 + (pnode->x + WeaponChartData::kNodeW) - cam_x;
            const int sy = kViewY0 + (pnode->y + WeaponChartData::kNodeH / 2) - cam_y;
            const int dx = kViewX0 + child_node.x - cam_x;
            const int dy = kViewY0 + (child_node.y + WeaponChartData::kNodeH / 2) - cam_y;

            const bool met = (snap.status[static_cast<size_t>(pid)].state == WeaponDevState::Owned) &&
                             (WeaponChartData::remaining_exp(cw.prereqs[k], snap) == 0);
            uint32_t ecol = kCyan;
            if (is_in_edge) {
                ecol = met ? kGreen : kOrange;
            }
            const int lane = (k - 1) * 6;
            draw_edge_ortho(buf, kChartW, kChartH, sx, sy, dx, dy, lane, 2,
                            kViewX0, kViewY0, kViewX1, kViewY1, ecol);
        }
    }

    // Pass 3: draw visible weapon nodes
    const auto& sel_w = data.weapon(sel_id);
    for (const auto& n : lay.nodes) {
        const int nx0 = kViewX0 + n.x - cam_x;
        const int ny0 = kViewY0 + n.y - cam_y;
        const int nx1 = nx0 + WeaponChartData::kNodeW;
        const int ny1 = ny0 + WeaponChartData::kNodeH;
        if (nx1 <= kViewX0 || nx0 >= kViewX1 || ny1 <= kViewY0 || ny0 >= kViewY1) continue;

        const auto& w  = data.weapon(n.weapon_id);
        const auto& st = snap.status[static_cast<size_t>(n.weapon_id)];
        const bool is_sel = (n.weapon_id == sel_id);

        bool is_related = false;
        for (int k = 0; k < sel_w.num_prereqs; ++k) {
            if (sel_w.prereqs[k].prereq_id == n.weapon_id) is_related = true;
        }
        for (int cid : sel_w.children) {
            if (cid == n.weapon_id) is_related = true;
        }

        uint32_t bg  = kLockBg;
        uint32_t bdr = kLockBdr;
        uint32_t txt = kMuted;
        if (st.state == WeaponDevState::Owned) {
            bg  = kGreenBg;
            bdr = kGreenDim;
            txt = kWhite;
        } else if (st.state == WeaponDevState::Developing) {
            bg  = kGoldBg;
            bdr = kGold;
            txt = kWhite;
        } else if (st.state == WeaponDevState::Available) {
            bg  = kAvailBg;
            bdr = kCyan;
            txt = kWhite;
        } else if (n.is_external_prereq) {
            bg  = kExtBg;
            bdr = kLockBdr;
            txt = kMuted;
        }
        if (is_related && !is_sel) {
            bdr = (st.state == WeaponDevState::Owned) ? kGreen : kOrange;
            txt = kWhite;
        }

        fill_rect_clipped(buf, kChartW, kChartH, nx0, ny0, nx1, ny1, kViewX0, kViewY0, kViewX1, kViewY1, bg);
        draw_border_clipped(buf, kChartW, kChartH, nx0, ny0, nx1, ny1, is_sel ? 2 : 1,
                            kViewX0, kViewY0, kViewX1, kViewY1, is_sel ? kSelOuter : bdr);
        if (is_sel) {
            draw_border_clipped(buf, kChartW, kChartH, nx0 - 2, ny0 - 2, nx1 + 2, ny1 + 2, 1,
                                kViewX0, kViewY0, kViewX1, kViewY1, kCyan);
        }

        // Only draw text when the node text lines sit within the viewport vertically
        if (ny0 + 4 >= kViewY0 && ny0 + 19 <= kViewY1) {
            int tx = nx0 + 6;
            const int clip_r = std::min(nx1 - 4, kViewX1);
            if (n.is_external_prereq) {
                const char* tag = w.is_shot ? "[射]" : "[近]";
                font.draw_ui_utf8(buf, kChartW, kChartH, tx, ny0 + 4, tag, kMuted, clip_r);
                tx += font.measure_ui_utf8(tag) + 2;
            }
            font.draw_sjis(buf, kChartW, kChartH, tx, ny0 + 4, w.name_sjis.c_str(),
                           is_sel ? kSelOuter : txt, clip_r);
        }

        // Second line: status / level / remaining dev EXP & uses
        if (ny0 + 23 >= kViewY0 && ny0 + 38 <= kViewY1) {
            const int clip_r = std::min(nx1 - 4, kViewX1);
            char sub[64];
            uint32_t sub_col = kMuted;
            if (st.state == WeaponDevState::Owned) {
                std::snprintf(sub, sizeof(sub), "Lv%d  EXP:%d", static_cast<int>(st.level) + 1, st.dev_exp);
                sub_col = kGreen;
            } else if (st.state == WeaponDevState::Developing) {
                std::snprintf(sub, sizeof(sub), "開発中");
                sub_col = kGold;
            } else if (st.state == WeaponDevState::Available) {
                std::snprintf(sub, sizeof(sub), "開発可能!");
                sub_col = kCyan;
            } else if (w.num_prereqs == 0) {
                std::snprintf(sub, sizeof(sub), "初期装備");
                sub_col = kMuted;
            } else {
                // Find the bottleneck prerequisite (largest remaining dev EXP)
                int max_rem_exp = 0;
                int max_rem_uses = 0;
                int unmet_cnt = 0;
                for (int k = 0; k < w.num_prereqs; ++k) {
                    const int pid = w.prereqs[k].prereq_id;
                    const int rem_exp = WeaponChartData::remaining_exp(w.prereqs[k], snap);
                    const int rem_uses = WeaponChartData::remaining_uses(w.prereqs[k], snap);
                    const bool p_owned = (pid >= 0 && snap.status[static_cast<size_t>(pid)].state == WeaponDevState::Owned);
                    if (rem_exp > 0 || !p_owned) {
                        ++unmet_cnt;
                        if (rem_exp > max_rem_exp) {
                            max_rem_exp = rem_exp;
                            max_rem_uses = rem_uses;
                        }
                    }
                }
                if (unmet_cnt == 0) {
                    std::snprintf(sub, sizeof(sub), "開発可能");
                    sub_col = kCyan;
                } else if (max_rem_exp > 0 && unmet_cnt > 1) {
                    std::snprintf(sub, sizeof(sub), "あと%dEXP 他%d", max_rem_exp, unmet_cnt - 1);
                    sub_col = kOrange;
                } else if (max_rem_exp > 0) {
                    std::snprintf(sub, sizeof(sub), "あと%dEXP(%d回)", max_rem_exp, max_rem_uses);
                    sub_col = kOrange;
                } else {
                    std::snprintf(sub, sizeof(sub), "開発元未所持");
                    sub_col = kOrange;
                }
            }
            font.draw_ui_utf8(buf, kChartW, kChartH, nx0 + 6, ny0 + 23, sub, sub_col, clip_r);
        }
    }

    // Scrollbar indicators (right & bottom)
    if (max_cam_y > 0) {
        const int track_h = kViewH - 8;
        const int thumb_h = std::max(24, track_h * kViewH / std::max(1, lay.content_h));
        const int thumb_y = kViewY0 + 4 + (track_h - thumb_h) * cam_y / max_cam_y;
        fill_rect(buf, kChartW, kChartH, kChartW - 8, kViewY0 + 4, kChartW - 4, kViewY1 - 4, rgba_u32(18, 36, 56, 200));
        fill_rect(buf, kChartW, kChartH, kChartW - 8, thumb_y, kChartW - 4, thumb_y + thumb_h, kCyan);
    }
    if (max_cam_x > 0) {
        const int track_w = kViewW - 8;
        const int thumb_w = std::max(36, track_w * kViewW / std::max(1, lay.content_w));
        const int thumb_x = kViewX0 + 4 + (track_w - thumb_w) * cam_x / max_cam_x;
        fill_rect(buf, kChartW, kChartH, kViewX0 + 4, kViewY1 - 4, kViewX1 - 4, kViewY1, rgba_u32(18, 36, 56, 200));
        fill_rect(buf, kChartW, kChartH, thumb_x, kViewY1 - 4, thumb_x + thumb_w, kViewY1, kCyan);
    }

    // Bottom detail panel (y = 386..480)
    fill_rect(buf, kChartW, kChartH, 2, 385, kChartW - 2, 387, kCyanDim);
    fill_rect(buf, kChartW, kChartH, 2, 387, kChartW - 2, 480, rgba_u32(10, 24, 42, 245));

    // Left block: selected weapon summary (x = 12..294)
    {
        const auto& st = snap.status[static_cast<size_t>(sel_id)];
        const char* cat = sel_w.is_shot ? "[射撃]" : "[近接]";
        font.draw_ui_utf8(buf, kChartW, kChartH, 12, 394, cat, sel_w.is_shot ? kCyan : kOrange);
        font.draw_sjis(buf, kChartW, kChartH, 66, 394, sel_w.name_sjis.c_str(), kWhite, 294);

        char st_line[64];
        uint32_t st_col = kMuted;
        if (st.state == WeaponDevState::Owned) {
            std::snprintf(st_line, sizeof(st_line), "所持済 Lv%d", static_cast<int>(st.level) + 1);
            st_col = kGreen;
        } else if (st.state == WeaponDevState::Developing) {
            std::snprintf(st_line, sizeof(st_line), "開発中");
            st_col = kGold;
        } else if (st.state == WeaponDevState::Available) {
            std::snprintf(st_line, sizeof(st_line), "開発可能");
            st_col = kCyan;
        } else {
            std::snprintf(st_line, sizeof(st_line), "未解放");
            st_col = kOrange;
        }
        font.draw_ui_utf8(buf, kChartW, kChartH, 14, 418, st_line, st_col);

        char use_line[64];
        std::snprintf(use_line, sizeof(use_line), "開発EXP:%d  使用:%d回", st.dev_exp, st.use_count);
        font.draw_ui_utf8(buf, kChartW, kChartH, 14, 442, use_line, kWhite, 294);
    }

    // Vertical divider 1
    fill_rect(buf, kChartW, kChartH, 298, 392, 300, 474, kCyanDim);

    // Center block: prerequisites with exact remaining dev EXP and required uses (x = 308..668)
    {
        font.draw_ui_utf8(buf, kChartW, kChartH, 308, 392, "開発元 (必要EXP)", kCyan);
        if (sel_w.num_prereqs == 0) {
            font.draw_ui_utf8(buf, kChartW, kChartH, 314, 416, "初期装備 (開発元なし)", kMuted);
        } else {
            for (int k = 0; k < sel_w.num_prereqs; ++k) {
                const int ry = 414 + k * 21;
                const int pid = sel_w.prereqs[k].prereq_id;
                const int req = sel_w.prereqs[k].req_exp;
                const auto& pw = data.weapon(pid);
                const auto& pst = snap.status[static_cast<size_t>(pid)];
                const int rem_exp = WeaponChartData::remaining_exp(sel_w.prereqs[k], snap);
                const int rem_uses = WeaponChartData::remaining_uses(sel_w.prereqs[k], snap);
                const bool p_owned = (pst.state == WeaponDevState::Owned);
                const bool met = p_owned && (rem_exp == 0);

                font.draw_sjis(buf, kChartW, kChartH, 312, ry, pw.name_sjis.c_str(), kWhite, 460);

                char cnt_buf[64];
                if (met) {
                    std::snprintf(cnt_buf, sizeof(cnt_buf), "%d/%dEXP 達成", pst.dev_exp, req);
                } else if (!p_owned) {
                    std::snprintf(cnt_buf, sizeof(cnt_buf), "%d/%d 残%dEXP(%d回)未", pst.dev_exp, req, rem_exp, rem_uses);
                } else {
                    std::snprintf(cnt_buf, sizeof(cnt_buf), "%d/%d 残%dEXP(%d回)", pst.dev_exp, req, rem_exp, rem_uses);
                }
                font.draw_ui_utf8(buf, kChartW, kChartH, 464, ry, cnt_buf, met ? kGreen : kOrange, 668);
            }
        }
    }

    // Vertical divider 2
    fill_rect(buf, kChartW, kChartH, 672, 392, 674, 474, kCyanDim);

    // Right block: outgoing developments (children) (x = 682..910)
    {
        font.draw_ui_utf8(buf, kChartW, kChartH, 682, 392, "開発先", kCyan);
        if (sel_w.children.empty()) {
            font.draw_ui_utf8(buf, kChartW, kChartH, 688, 416, "なし", kMuted);
        } else {
            const int show_n = std::min<int>(3, static_cast<int>(sel_w.children.size()));
            for (int i = 0; i < show_n; ++i) {
                const int ry = 414 + i * 21;
                const int cid = sel_w.children[static_cast<size_t>(i)];
                const auto& cw = data.weapon(cid);
                const auto& cst = snap.status[static_cast<size_t>(cid)];

                int req_for_this = 0;
                for (int k = 0; k < cw.num_prereqs; ++k) {
                    if (cw.prereqs[k].prereq_id == sel_id) {
                        req_for_this = cw.prereqs[k].req_exp;
                        break;
                    }
                }
                const auto& cur_st = snap.status[static_cast<size_t>(sel_id)];
                const int rem_exp = std::max(0, req_for_this - cur_st.dev_exp);
                const int rem_uses = WeaponChartData::remaining_uses_for_exp(cur_st.use_count, cur_st.dev_exp, req_for_this);

                font.draw_sjis(buf, kChartW, kChartH, 686, ry, cw.name_sjis.c_str(),
                               cst.state == WeaponDevState::Owned ? kGreen : kWhite, 810);

                char rbuf[32];
                if (cst.state == WeaponDevState::Owned) {
                    std::snprintf(rbuf, sizeof(rbuf), "済");
                } else if (rem_exp == 0) {
                    std::snprintf(rbuf, sizeof(rbuf), "達成");
                } else {
                    std::snprintf(rbuf, sizeof(rbuf), "残%d(%d回)", rem_exp, rem_uses);
                }
                font.draw_ui_utf8(buf, kChartW, kChartH, 814, ry, rbuf,
                                  (cst.state == WeaponDevState::Owned || rem_exp == 0) ? kGreen : kCyan, 916);
            }
            if (sel_w.children.size() > 3) {
                char more[24];
                std::snprintf(more, sizeof(more), "他%d", static_cast<int>(sel_w.children.size() - 3));
                font.draw_ui_utf8(buf, kChartW, kChartH, 742, 392, more, kMuted);
            }
        }
    }

    // Footer bar (y = 481..502)
    fill_rect(buf, kChartW, kChartH, 2, 480, kChartW - 2, 482, kCyanDim);
    fill_rect(buf, kChartW, kChartH, 2, 482, kChartW - 2, kChartH - 2, rgba_u32(8, 18, 32, 245));
    font.draw_ui_utf8(buf, kChartW, kChartH, 16, 484,
                      "十字キー:移動   L1/R1:切替   ×:戻る   L1+R1+SELECT:全閉", kMuted);
}

void OverlayUiCanvas::render_force_crash_list(const OverlayMenuState& ov, const ForceCrashListData& data,
                                              const GotfSmallFont& font, std::vector<uint32_t>& out_rgba) {
    out_rgba.assign(static_cast<size_t>(kChartW) * static_cast<size_t>(kChartH), rgba_u32(7, 14, 26, 240));
    uint32_t* buf = out_rgba.data();

    const uint32_t kCyan     = rgba_u32(64, 216, 255, 255);
    const uint32_t kCyanDim  = rgba_u32(32, 110, 150, 230);
    const uint32_t kWhite    = rgba_u32(242, 248, 255, 255);
    const uint32_t kMuted    = rgba_u32(150, 185, 210, 255);
    const uint32_t kGreen    = rgba_u32(92, 240, 152, 255);
    const uint32_t kGreenBg  = rgba_u32(16, 56, 40, 235);
    const uint32_t kGold     = rgba_u32(255, 214, 72, 255);
    const uint32_t kGoldBg   = rgba_u32(66, 50, 14, 235);
    const uint32_t kAvailBg  = rgba_u32(18, 66, 98, 240);
    const uint32_t kOrange   = rgba_u32(255, 162, 64, 255);
    const uint32_t kLockBg   = rgba_u32(16, 24, 38, 230);
    const uint32_t kLockBdr  = rgba_u32(68, 92, 118, 220);
    const uint32_t kSelOuter = rgba_u32(255, 255, 255, 255);

    const auto tab = static_cast<ForceCrashTab>(std::clamp(ov.fc_tab, 0, 2));
    const auto& ids = data.tab_ids(tab);
    const int sel_id = data.clamp_selection(tab, ov.fc_selected_id);
    const auto& snap = ov.fc_snapshot;

    // Outer border & header bar
    draw_border(buf, kChartW, kChartH, 0, 0, kChartW, kChartH, 2, kCyan);
    fill_rect(buf, kChartW, kChartH, 2, 2, kChartW - 2, 36, rgba_u32(12, 34, 58, 245));
    fill_rect(buf, kChartW, kChartH, 2, 36, kChartW - 2, 38, kCyanDim);

    font.draw_ui_utf8(buf, kChartW, kChartH, 14, 11, "フォースクラッシュ一覧", kCyan);

    // Tabs: [全体] [近接] [射撃]
    const char* tab_names[3] = { "全体", "近接", "射撃" };
    for (int t = 0; t < 3; ++t) {
        int tx0 = 264 + t * 88;
        int tx1 = tx0 + 78;
        bool active = (t == static_cast<int>(tab));
        fill_rect(buf, kChartW, kChartH, tx0, 7, tx1, 31,
                  active ? rgba_u32(24, 96, 148, 250) : rgba_u32(10, 24, 40, 220));
        draw_border(buf, kChartW, kChartH, tx0, 7, tx1, 31, active ? 2 : 1, active ? kCyan : kCyanDim);
        int tw = font.measure_ui_utf8(tab_names[t]);
        font.draw_ui_utf8(buf, kChartW, kChartH, tx0 + std::max(4, (78 - tw) / 2), 11,
                          tab_names[t], active ? kWhite : kMuted);
    }

    // Progress summary on top-right
    char prog_buf[96];
    std::snprintf(prog_buf, sizeof(prog_buf), "取得済 %d/%d",
                  snap.owned_count, kForceCrashCount);
    int pw = font.measure_ui_utf8(prog_buf);
    font.draw_ui_utf8(buf, kChartW, kChartH, kChartW - pw - 16, 11, prog_buf, kWhite);

    // Scrollable 2-column card viewport (y = 40..380)
    const int kViewX0   = 4;
    const int kViewY0   = 40;
    const int kViewY1   = 380;
    const int kViewH    = kViewY1 - kViewY0;
    const int kCardW    = 434;
    const int kCardH    = 48;
    const int kColStep  = 448;
    const int kRowStep  = 54;
    const int kPadX     = 14;
    const int kPadY     = 10;

    fill_rect(buf, kChartW, kChartH, kViewX0, kViewY0, kChartW - 4, kViewY1, rgba_u32(6, 12, 22, 235));

    const int n_items  = static_cast<int>(ids.size());
    const int num_rows = std::max(1, (n_items + 1) / 2);
    const int content_h = kPadY * 2 + num_rows * kRowStep - (kRowStep - kCardH);

    // Locate selected row for vertical scrolling
    int sel_row = 0;
    for (int i = 0; i < n_items; ++i) {
        if (ids[static_cast<size_t>(i)] == sel_id) {
            sel_row = i / 2;
            break;
        }
    }
    const int target_cy = kPadY + sel_row * kRowStep + kCardH / 2;
    const int max_cam_y = std::max(0, content_h - kViewH);
    const int cam_y = std::clamp(target_cy - kViewH / 2, 0, max_cam_y);

    // Draw cards clipped to viewport
    for (int i = 0; i < n_items; ++i) {
        const int fc_id = ids[static_cast<size_t>(i)];
        const int row = i / 2;
        const int col = i % 2;
        const int x0 = kViewX0 + kPadX + col * kColStep;
        const int y0 = kViewY0 + kPadY + row * kRowStep - cam_y;
        const int x1 = x0 + kCardW;
        const int y1 = y0 + kCardH;

        if (y1 <= kViewY0 || y0 >= kViewY1) continue;

        const auto& info = data.entry(fc_id);
        const auto& st   = snap.status[static_cast<size_t>(fc_id)];
        const bool is_sel = (fc_id == sel_id);

        uint32_t bg = kLockBg;
        uint32_t bdr = kLockBdr;
        uint32_t st_col = kMuted;
        const char* st_label = "未解禁";
        switch (st.state) {
            case ForceCrashState::Owned:
                bg = kGreenBg; bdr = kGreen; st_col = kGreen;
                st_label = (fc_id == 0) ? "初期所持" : "取得済";
                break;
            case ForceCrashState::Developing:
                bg = kGoldBg; bdr = kGold; st_col = kGold;
                st_label = "開発中";
                break;
            case ForceCrashState::Available:
                bg = kAvailBg; bdr = kCyan; st_col = kCyan;
                st_label = "開発可能";
                break;
            case ForceCrashState::Locked:
            default:
                break;
        }

        // Clip card rectangle to viewport vertically
        const int cy0 = std::max(y0, kViewY0);
        const int cy1 = std::min(y1, kViewY1);
        fill_rect(buf, kChartW, kChartH, x0, cy0, x1, cy1, bg);
        if (y0 >= kViewY0 && y1 <= kViewY1) {
            draw_border(buf, kChartW, kChartH, x0, y0, x1, y1, is_sel ? 2 : 1, is_sel ? kSelOuter : bdr);
            if (is_sel) {
                draw_border(buf, kChartW, kChartH, x0 - 2, y0 - 2, x1 + 2, y1 + 2, 1, kCyan);
            }
        } else {
            draw_border(buf, kChartW, kChartH, x0, cy0, x1, cy1, 1, is_sel ? kSelOuter : bdr);
        }

        // Draw upper row (category badge + FC name + status badge) if fully inside viewport
        if (y0 + 5 >= kViewY0 && y0 + 21 <= kViewY1) {
            const char* cat_tag = info.is_shot ? "[射]" : "[近]";
            const uint32_t cat_col = info.is_shot ? kCyan : kOrange;
            font.draw_ui_utf8(buf, kChartW, kChartH, x0 + 8, y0 + 5, cat_tag, cat_col, x0 + 48);

            const int st_w = font.measure_ui_utf8(st_label);
            const int st_x = x1 - st_w - 10;
            font.draw_sjis(buf, kChartW, kChartH, x0 + 46, y0 + 5, info.name_sjis.c_str(),
                           (st.state == ForceCrashState::Locked && !is_sel) ? kMuted : kWhite, st_x - 8);
            font.draw_ui_utf8(buf, kChartW, kChartH, st_x, y0 + 5, st_label, st_col, x1 - 4);
        }

        // Draw lower row (route & chapter location) if fully inside viewport
        if (y0 + 26 >= kViewY0 && y0 + 42 <= kViewY1) {
            font.draw_ui_utf8(buf, kChartW, kChartH, x0 + 12, y0 + 26,
                              info.location_utf8.c_str(),
                              is_sel ? kWhite : kMuted, x1 - 10);
        }
    }

    // Vertical scrollbar on right edge of viewport
    if (max_cam_y > 0) {
        const int sb_x0 = kChartW - 10;
        const int sb_x1 = kChartW - 5;
        const int sb_y0 = kViewY0 + 4;
        const int sb_y1 = kViewY1 - 4;
        const int sb_h  = sb_y1 - sb_y0;
        fill_rect(buf, kChartW, kChartH, sb_x0, sb_y0, sb_x1, sb_y1, rgba_u32(20, 38, 58, 220));
        const int thumb_h = std::max(24, (sb_h * kViewH) / std::max(1, content_h));
        const int thumb_y = sb_y0 + ((sb_h - thumb_h) * cam_y) / std::max(1, max_cam_y);
        fill_rect(buf, kChartW, kChartH, sb_x0, thumb_y, sb_x1, thumb_y + thumb_h, kCyan);
    }

    // Bottom details panel (y = 382..479)
    fill_rect(buf, kChartW, kChartH, 2, 381, kChartW - 2, 383, kCyanDim);
    fill_rect(buf, kChartW, kChartH, 2, 383, kChartW - 2, 480, rgba_u32(10, 24, 42, 245));

    const auto& sel_info = data.entry(sel_id);
    const auto& sel_st   = snap.status[static_cast<size_t>(sel_id)];

    // Row 1 (y = 390): Name + Category + Heat + Status
    font.draw_sjis(buf, kChartW, kChartH, 16, 390, sel_info.name_sjis.c_str(), kWhite, 340);

    char meta_buf[96];
    std::snprintf(meta_buf, sizeof(meta_buf), "系統:%s   ヒート:%d",
                  sel_info.is_shot ? "射撃" : "近接", static_cast<int>(sel_info.heat));
    font.draw_ui_utf8(buf, kChartW, kChartH, 356, 390, meta_buf, kMuted, 590);

    const char* detail_st = "状態:未解禁";
    uint32_t detail_st_col = kMuted;
    switch (sel_st.state) {
        case ForceCrashState::Owned:
            detail_st = (sel_id == 0) ? "状態:初期所持" : "状態:取得済";
            detail_st_col = kGreen;
            break;
        case ForceCrashState::Developing:
            detail_st = "状態:開発中";
            detail_st_col = kGold;
            break;
        case ForceCrashState::Available:
            detail_st = "状態:開発可能 (セットアップで開発可能)";
            detail_st_col = kCyan;
            break;
        case ForceCrashState::Locked:
        default:
            break;
    }
    font.draw_ui_utf8(buf, kChartW, kChartH, 600, 390, detail_st, detail_st_col, kChartW - 12);

    // Row 2 (y = 418): Location (Route & Chapter)
    font.draw_ui_utf8(buf, kChartW, kChartH, 16, 418, "発生場所:", kCyan, 120);
    font.draw_ui_utf8(buf, kChartW, kChartH, 108, 418, sel_info.location_utf8.c_str(), kWhite, kChartW - 16);

    // Row 3 (y = 446): Concrete Unlock Condition
    font.draw_ui_utf8(buf, kChartW, kChartH, 16, 446, "解禁方法:", kCyan, 120);
    font.draw_ui_utf8(buf, kChartW, kChartH, 108, 446, sel_info.condition_utf8.c_str(),
                      (sel_st.state == ForceCrashState::Owned) ? kGreen : kGold, kChartW - 16);

    // Footer bar (y = 481..502)
    fill_rect(buf, kChartW, kChartH, 2, 480, kChartW - 2, 482, kCyanDim);
    fill_rect(buf, kChartW, kChartH, 2, 482, kChartW - 2, kChartH - 2, rgba_u32(8, 18, 32, 245));
    font.draw_ui_utf8(buf, kChartW, kChartH, 16, 484,
                      "十字キー:移動   L1/R1:切替   ×:戻る   L1+R1+SELECT:全閉", kMuted);
}

} // namespace bfe
