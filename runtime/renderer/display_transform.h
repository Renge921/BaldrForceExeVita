#pragma once

#include "app_config.h"
#include "renderer.h"
#include <algorithm>
#include <cstddef>

namespace bfe {

struct ScreenTransform2D {
    float sx = 1.0f;
    float sy = 1.0f;
    float ox = 0.0f;
    float oy = 0.0f;
};

// Classify whether a draw batch in ADV 16:9 / ADV event-battle mode belongs to the
// background/event-CG/event-battle layer or the fixed 4:3 character-stand & message-window UI layer.
// Menus, save/load, backlog, and modal dialogs (SceneMode::AdvModal / Other) always stay 4:3.
//
// Because the game renders 2D scenes in painter's order (back-to-front), all background
// strips, event CG lower strips, and ADV event-battle tiles/sprites behind the message
// window (including y >= 290) are drawn BEFORE the message window starts.
// Character stands (drawn via func_0017e670) are explicitly tagged with a negative vertex Z
// sentinel (verts[0].z < 0.0f) so they always stay in 4:3 scale/position even in ADV 16:9
// or ADV hide-window mode, while backgrounds and event CGs expand to 16:9.
inline bool is_adv_wide_bg_layer(const GsVertex* verts, size_t count,
                                 bool textured,
                                 const DisplayConfig& disp,
                                 bool& adv_ui_started) {
    const bool wide_active =
        disp.event_battle_active || (disp.adv_mode == AdvDisplayMode::WIDE_16_9);
    if (!wide_active) return false;
    if (!verts || count == 0) return false;

    // Character stand sprites tagged by hle_adv_draw_stand -> GsState (z == -1.0f) always stay 4:3
    // (including when the message window is hidden in AdvHideWindow mode).
    // Battle background tiles tagged with z == -2.0f are NOT stands and stay in the wide BG layer.
    if (verts[0].z < -0.5f && verts[0].z > -1.5f) {
        return false;
    }

    if (disp.scene_mode == SceneMode::AdvHideWindow) return true;
    if (disp.event_battle_active && disp.scene_mode == SceneMode::Other) {
        return true;
    }
    if (disp.scene_mode != SceneMode::AdvNormal) {
        return false;
    }

    float min_x = verts[0].x, max_x = verts[0].x;
    float min_y = verts[0].y, max_y = verts[0].y;
    for (size_t i = 1; i < count; ++i) {
        if (verts[i].x < min_x) min_x = verts[i].x;
        if (verts[i].x > max_x) max_x = verts[i].x;
        if (verts[i].y < min_y) min_y = verts[i].y;
        if (verts[i].y > max_y) max_y = verts[i].y;
    }

    // Offscreen border mask quads ([-100..0], [virt_w..virt_w+100], [-93..0], [448..541]) and
    // fullscreen clears/fades ([0..640+] x [0..448]) always use the wide transform so
    // they never stamp 4:3 pillarbox bars over the expanded background or event battle.
    const float right_edge = (disp.event_battle_active && disp.battle_virt_w > 640.0f)
                                 ? disp.battle_virt_w
                                 : 640.0f;
    const bool is_offscreen_mask =
        (max_x <= 0.5f || min_x >= right_edge - 0.5f || max_y <= 0.5f || min_y >= 447.5f);
    const bool is_fullscreen_quad =
        (min_x <= 1.0f && max_x >= 639.0f && min_y <= 1.0f && max_y >= 447.0f);
    if (is_offscreen_mask || is_fullscreen_quad) {
        return true;
    }

    if (!adv_ui_started && textured) {
        const float w = max_x - min_x;
        const float h = max_y - min_y;
        // 1. First decorative piece of the ADV message window frame:
        //    x=[31..141] (w=110), y=[317.3..335.1] (h=17.8) — identical in dialogue & narration.
        const bool is_msg_frame_start =
            (min_x >= 27.0f && min_x <= 35.0f &&
             w >= 104.0f && w <= 116.0f &&
             min_y >= 295.0f && max_y <= 355.0f &&
             h >= 14.0f && h <= 22.0f);
        // 2. Fallback: semi-transparent message window backdrop quad:
        //    x=[38..602] (w=564), y=[337.8..438.6] (h=100.8).
        const bool is_msg_backdrop =
            (min_x >= 32.0f && min_x <= 44.0f &&
             max_x >= 596.0f && max_x <= 608.0f &&
             min_y >= 325.0f && max_y <= 446.0f &&
             h >= 85.0f && h <= 115.0f);
        if (is_msg_frame_start || is_msg_backdrop) {
            adv_ui_started = true;
        }
    }

    return !adv_ui_started;
}

// Compute PS2 GS coordinates -> Native screen (out_w x out_h, e.g. 960x544) transform.
inline ScreenTransform2D compute_screen_transform(int out_w, int out_h,
                                                  const DisplayConfig& disp,
                                                  bool is_adv_bg) {
    ScreenTransform2D tr{};
    const float fw = static_cast<float>(out_w);
    const float fh = static_cast<float>(out_h);

    const bool use_battle_wide =
        (disp.battle_virt_w > 640.0f) &&
        (disp.scene_mode == SceneMode::Battle || (disp.event_battle_active && is_adv_bg));

    // Preserve 1:1 passthrough for legacy 640x448 software tests unless battle widescreen is active
    if (out_w == 640 && out_h == 448) {
        if (use_battle_wide) {
            tr.sx = fw / disp.battle_virt_w;
            tr.sy = 1.0f;
            return tr;
        }
        return tr;
    }

    // 1. Battle & ADV Event-Battle true widescreen hack (always active regardless of ADV 16:9 option):
    //    848x448 -> 960x544 keeps the exact 4:3 pixel scale (sx ~= 1.132 vs 1.133, sy = 1.214)
    //    while expanding the horizontal visible field from 640px to 848px (+104px each side).
    if (use_battle_wide) {
        tr.sx = fw / disp.battle_virt_w;
        tr.sy = fh / 448.0f;
        tr.ox = 0.0f;
        tr.oy = 0.0f;
        return tr;
    }

    // 2. ADV 16:9 mode: background/event-CG layer zoomed to full width (960x672), centered + scrollable
    if (is_adv_bg) {
        const float scale = fw / 640.0f; // 1.5 on 960x544 -> 960x672
        const float overflow_y = std::max(0.0f, 448.0f * scale - fh); // 128px on 960x544
        const float scroll = std::clamp(disp.adv_scroll_y, -1.0f, 1.0f);
        tr.sx = scale;
        tr.sy = scale;
        tr.ox = 0.0f;
        tr.oy = -0.5f * overflow_y * (1.0f + scroll);
        return tr;
    }

    // 3. Default / 4:3 fit mode (725.33 x 544 centered on 960x544, wallpaper visible on sides)
    const float content_w = std::min(fw, fh * (4.0f / 3.0f));
    tr.sx = content_w / 640.0f;
    tr.sy = fh / 448.0f;
    tr.ox = (fw - content_w) * 0.5f;
    tr.oy = 0.0f;
    return tr;
}

// Should the 4:3 wallpaper be drawn behind the current frame?
inline bool should_draw_wallpaper(int out_w, int out_h, const DisplayConfig& disp) {
    if (!disp.wallpaper_enabled) return false;
    if (out_w <= out_h * 4 / 3 + 4) return false; // Not widescreen output
    if (disp.scene_mode == SceneMode::Battle) return false;
    if (disp.event_battle_active) return false;
    if (disp.adv_mode == AdvDisplayMode::WIDE_16_9 &&
        (disp.scene_mode == SceneMode::AdvNormal ||
         disp.scene_mode == SceneMode::AdvHideWindow)) {
        return false;
    }
    return true;
}

} // namespace bfe
