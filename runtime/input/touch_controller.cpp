#include "touch_controller.h"

#include <cmath>

namespace bfe {

void TouchController::reset() {
    tracking_ = false;
    two_finger_seen_ = false;
    gesture_fired_ = false;
    start_x_ = start_y_ = last_x_ = last_y_ = max_dist_ = 0.0f;
    pulse_button_ = 0;
    pulse_frames_ = 0;
    skip_active_ = false;
}

TouchAction TouchController::update(const TouchState& touch, SceneMode scene,
                                    bool backlog_open, bool touch_enabled) {
    TouchAction act{};

    // Auto-cancel touch skip when leaving normal ADV text mode
    if (scene != SceneMode::AdvNormal || !touch_enabled) {
        skip_active_ = false;
    }

    // Emit any active multi-frame button pulse (3 frames ensures 30Hz game logic catches it)
    if (pulse_frames_ > 0) {
        act.injected_buttons |= pulse_button_;
        --pulse_frames_;
        if (pulse_frames_ == 0) {
            pulse_button_ = 0;
        }
    }

    if (!touch_enabled) {
        tracking_ = false;
        two_finger_seen_ = false;
        gesture_fired_ = false;
        return act;
    }

    const bool in_adv_any = (scene == SceneMode::AdvNormal ||
                             scene == SceneMode::AdvHideWindow ||
                             scene == SceneMode::AdvModal);
    if (!in_adv_any) {
        tracking_ = false;
        two_finger_seen_ = false;
        gesture_fired_ = false;
        return act;
    }

    auto trigger_pulse = [&](uint16_t btn) {
        pulse_button_ = btn;
        pulse_frames_ = 3;
        act.injected_buttons |= btn;
    };

    constexpr float kSwipeThreshX = 0.09f; // ~86 px on 960px Vita screen
    constexpr float kSwipeThreshY = 0.11f; // ~60 px on 544px Vita screen
    constexpr float kTapMaxMove   = 0.06f;

    if (touch.count >= 2) {
        if (!tracking_) {
            tracking_ = true;
            start_x_ = touch.points[0].x;
            start_y_ = touch.points[0].y;
            max_dist_ = 0.0f;
            gesture_fired_ = false;
        }
        two_finger_seen_ = true;
    } else if (touch.count == 1 && touch.points[0].active) {
        float cx = touch.points[0].x;
        float cy = touch.points[0].y;
        if (!tracking_) {
            tracking_ = true;
            two_finger_seen_ = false;
            gesture_fired_ = false;
            start_x_ = last_x_ = cx;
            start_y_ = last_y_ = cy;
            max_dist_ = 0.0f;
        } else if (!two_finger_seen_ && !gesture_fired_) {
            last_x_ = cx;
            last_y_ = cy;
            float dx = cx - start_x_;
            float dy = cy - start_y_;
            float dist = std::sqrt(dx * dx + dy * dy);
            if (dist > max_dist_) max_dist_ = dist;

            // Only trigger 4-direction swipes in normal ADV dialogue mode
            if (scene == SceneMode::AdvNormal && !backlog_open) {
                float adx = std::fabs(dx);
                float ady = std::fabs(dy);
                if (ady >= kSwipeThreshY && ady > adx * 1.2f) {
                    gesture_fired_ = true;
                    skip_active_ = false;
                    if (dy < 0.0f) {
                        // Swipe Up -> Open Backlog (native menu item id=3)
                        act.request_open_backlog = true;
                    } else {
                        // Swipe Down -> Hide Message Window (native menu item id=8)
                        act.request_hide_window = true;
                    }
                } else if (adx >= kSwipeThreshX && adx > ady * 1.2f) {
                    gesture_fired_ = true;
                    if (dx > 0.0f) {
                        // Swipe Right -> Toggle Auto Mode (TRIANGLE)
                        skip_active_ = false;
                        trigger_pulse(PS2_BTN_TRIANGLE);
                        act.toast_msg = "AUTO MODE TOGGLE";
                    } else {
                        // Swipe Left -> Toggle Skip Mode (holds R1)
                        skip_active_ = !skip_active_;
                        act.toast_msg = skip_active_ ? "SKIP MODE: ON" : "SKIP MODE: OFF";
                    }
                }
            }
        }
    } else {
        // Finger(s) released
        if (tracking_ && !gesture_fired_) {
            if (two_finger_seen_) {
                // 2-Finger Tap -> Toggle ADV Display Mode (4:3 <-> 16:9)
                act.request_toggle_adv_display = true;
            } else if (max_dist_ < kTapMaxMove) {
                // Single-Finger Tap
                if (scene == SceneMode::AdvHideWindow) {
                    act.request_show_window = true;
                } else if (backlog_open) {
                    trigger_pulse(PS2_BTN_CROSS);
                } else if (scene == SceneMode::AdvNormal) {
                    if (skip_active_) {
                        skip_active_ = false;
                        act.toast_msg = "SKIP MODE: OFF";
                    } else {
                        trigger_pulse(PS2_BTN_CIRCLE);
                    }
                }
            }
        }
        tracking_ = false;
        two_finger_seen_ = false;
        gesture_fired_ = false;
    }

    if (skip_active_ && scene == SceneMode::AdvNormal) {
        act.injected_buttons |= PS2_BTN_R1;
    }

    return act;
}

} // namespace bfe
