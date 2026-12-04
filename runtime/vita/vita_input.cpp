#if defined(__vita__)

#include "input.h"

#include <psp2/ctrl.h>
#include <psp2/touch.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace bfe {

namespace {

class VitaInput final : public IInput {
public:
    const char* backend_name() const override { return "Vita-SceCtrl+FrontTouch"; }

    bool init() override {
        sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE);
        sceCtrlSetSamplingModeExt(SCE_CTRL_MODE_ANALOG_WIDE);
        // Enable front touch for ADV touch gestures; rear touch stays disabled.
        sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
        sceTouchEnableTouchForce(SCE_TOUCH_PORT_FRONT);
        SceTouchPanelInfo panel{};
        if (sceTouchGetPanelInfo(SCE_TOUCH_PORT_FRONT, &panel) >= 0 &&
            panel.maxAaX > panel.minAaX && panel.maxAaY > panel.minAaY) {
            min_x_ = static_cast<float>(panel.minAaX);
            max_x_ = static_cast<float>(panel.maxAaX);
            min_y_ = static_cast<float>(panel.minAaY);
            max_y_ = static_cast<float>(panel.maxAaY);
        }
        pad_ = PadState{};
        touch_ = TouchState{};
        return true;
    }

    void shutdown() override {
        sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_STOP);
    }

    void poll() override {
        SceCtrlData ctrl{};
        int res = sceCtrlPeekBufferPositive2(1, &ctrl, 1);
        if (res < 0) {
            res = sceCtrlPeekBufferPositive2(0, &ctrl, 1);
        }
        if (res < 0) {
            res = sceCtrlPeekBufferPositive(0, &ctrl, 1);
        }

        PadState next{};
        if (res >= 0 && (ctrl.buttons & SCE_CTRL_INTERCEPTED) == 0) {
            uint16_t b = 0;
            if (ctrl.buttons & SCE_CTRL_SELECT)   b |= PS2_BTN_SELECT;
            if (ctrl.buttons & SCE_CTRL_START)    b |= PS2_BTN_START;
            if (ctrl.buttons & SCE_CTRL_UP)       b |= PS2_BTN_UP;
            if (ctrl.buttons & SCE_CTRL_RIGHT)    b |= PS2_BTN_RIGHT;
            if (ctrl.buttons & SCE_CTRL_DOWN)     b |= PS2_BTN_DOWN;
            if (ctrl.buttons & SCE_CTRL_LEFT)     b |= PS2_BTN_LEFT;
            if (ctrl.buttons & SCE_CTRL_L1)       b |= PS2_BTN_L1;
            if (ctrl.buttons & SCE_CTRL_R1)       b |= PS2_BTN_R1;
            if (ctrl.buttons & SCE_CTRL_L2)       b |= PS2_BTN_L2;
            if (ctrl.buttons & SCE_CTRL_R2)       b |= PS2_BTN_R2;
            if (ctrl.buttons & SCE_CTRL_L3)       b |= PS2_BTN_L3;
            if (ctrl.buttons & SCE_CTRL_R3)       b |= PS2_BTN_R3;
            if (ctrl.buttons & SCE_CTRL_TRIANGLE) b |= PS2_BTN_TRIANGLE;
            if (ctrl.buttons & SCE_CTRL_CIRCLE)   b |= PS2_BTN_CIRCLE;
            if (ctrl.buttons & SCE_CTRL_CROSS)    b |= PS2_BTN_CROSS;
            if (ctrl.buttons & SCE_CTRL_SQUARE)   b |= PS2_BTN_SQUARE;

            next.buttons = b;
            next.lx = ctrl.lx;
            next.ly = ctrl.ly;
            next.rx = ctrl.rx;
            next.ry = ctrl.ry;
        }
        pad_ = next;

        // Sample front touch screen (up to 2 fingers)
        TouchState ts{};
        SceTouchData td{};
        if (sceTouchPeek(SCE_TOUCH_PORT_FRONT, &td, 1) >= 0 && td.reportNum > 0) {
            int n = std::min<int>(td.reportNum, 2);
            ts.count = n;
            const float inv_w = 1.0f / std::max(1.0f, max_x_ - min_x_);
            const float inv_h = 1.0f / std::max(1.0f, max_y_ - min_y_);
            for (int i = 0; i < n; ++i) {
                ts.points[i].active = true;
                ts.points[i].x = std::clamp((static_cast<float>(td.report[i].x) - min_x_) * inv_w, 0.0f, 1.0f);
                ts.points[i].y = std::clamp((static_cast<float>(td.report[i].y) - min_y_) * inv_h, 0.0f, 1.0f);
            }
        }
        touch_ = ts;
    }

    PadState get_pad(int port) const override {
        return (port == 0) ? pad_ : PadState{};
    }

    TouchState get_touch() const override {
        return touch_;
    }

private:
    PadState   pad_{};
    TouchState touch_{};
    float min_x_ = 0.0f;
    float max_x_ = 1919.0f;
    float min_y_ = 0.0f;
    float max_y_ = 1087.0f;
};

} // namespace

IInput* create_vita_input() {
    return new VitaInput();
}

} // namespace bfe

#endif // __vita__
