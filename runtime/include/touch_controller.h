#pragma once

#include "app_config.h"
#include "input.h"
#include <cstdint>
#include <string>

namespace bfe {

struct TouchAction {
    uint16_t    injected_buttons = 0;
    bool        request_open_backlog = false;
    bool        request_hide_window = false;
    bool        request_show_window = false;
    bool        request_toggle_adv_display = false;
    std::string toast_msg;
};

// Platform-independent ADV touch gesture recognizer:
// - Tap: Advance text (CIRCLE), or restore hidden window, or close backlog (CROSS)
// - Swipe Up: Open backlog (native ADV menu item id=3)
// - Swipe Down: Hide message window (native ADV menu item id=8)
// - Swipe Right: Toggle Auto mode (TRIANGLE)
// - Swipe Left: Toggle Skip mode (holds R1 while active)
// - 2-Finger Tap: Immediately toggle ADV display mode (4:3 <-> 16:9)
class TouchController {
public:
    void reset();

    TouchAction update(const TouchState& touch, SceneMode scene, bool backlog_open, bool touch_enabled);

    bool is_skip_active() const { return skip_active_; }
    void set_skip_active(bool active) { skip_active_ = active; }
    void cancel_skip() { skip_active_ = false; }

private:
    bool  tracking_ = false;
    bool  two_finger_seen_ = false;
    bool  gesture_fired_ = false;
    float start_x_ = 0.0f;
    float start_y_ = 0.0f;
    float last_x_  = 0.0f;
    float last_y_  = 0.0f;
    float max_dist_ = 0.0f;

    uint16_t pulse_button_ = 0;
    int      pulse_frames_ = 0;
    bool     skip_active_  = false;
};

} // namespace bfe
