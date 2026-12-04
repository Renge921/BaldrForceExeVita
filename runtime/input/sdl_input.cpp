#include "input.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

#if defined(BFE_ENABLE_GL) && BFE_ENABLE_GL
#include <SDL2/SDL.h>
#endif

namespace bfe {

namespace {

class NullInput final : public IInput {
public:
    const char* backend_name() const override { return "Null (Headless)"; }
    bool init() override { return true; }
    void shutdown() override {}
    void poll() override {}
    PadState get_pad(int /*port*/) const override { return PadState{}; }
};

#if defined(BFE_ENABLE_GL) && BFE_ENABLE_GL
class SdlInput final : public IInput {
public:
    const char* backend_name() const override { return "SDL2 Keyboard + GameController"; }

    bool init() override {
        if ((SDL_WasInit(SDL_INIT_GAMECONTROLLER) & SDL_INIT_GAMECONTROLLER) == 0) {
            SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER);
        }
        open_first_controller();
        return true;
    }

    void shutdown() override {
        if (controller_) {
            SDL_GameControllerClose(controller_);
            controller_ = nullptr;
        }
    }

    void poll() override {
        PadState st{};
        const Uint8* keys = SDL_GetKeyboardState(nullptr);
        if (keys) {
            if (keys[SDL_SCANCODE_UP]     || keys[SDL_SCANCODE_W]) st.buttons |= PS2_BTN_UP;
            if (keys[SDL_SCANCODE_DOWN]   || keys[SDL_SCANCODE_S]) st.buttons |= PS2_BTN_DOWN;
            if (keys[SDL_SCANCODE_LEFT]   || keys[SDL_SCANCODE_A]) st.buttons |= PS2_BTN_LEFT;
            if (keys[SDL_SCANCODE_RIGHT]  || keys[SDL_SCANCODE_D]) st.buttons |= PS2_BTN_RIGHT;
            if (keys[SDL_SCANCODE_Z]      || keys[SDL_SCANCODE_RETURN])    st.buttons |= PS2_BTN_CIRCLE;
            if (keys[SDL_SCANCODE_X]      || keys[SDL_SCANCODE_BACKSPACE]) st.buttons |= PS2_BTN_CROSS;
            if (keys[SDL_SCANCODE_C]      || keys[SDL_SCANCODE_J])         st.buttons |= PS2_BTN_SQUARE;
            if (keys[SDL_SCANCODE_V]      || keys[SDL_SCANCODE_K])         st.buttons |= PS2_BTN_TRIANGLE;
            if (keys[SDL_SCANCODE_Q])                                      st.buttons |= PS2_BTN_L1;
            if (keys[SDL_SCANCODE_E])                                      st.buttons |= PS2_BTN_R1;
            if (keys[SDL_SCANCODE_1])                                      st.buttons |= PS2_BTN_L2;
            if (keys[SDL_SCANCODE_3])                                      st.buttons |= PS2_BTN_R2;
            if (keys[SDL_SCANCODE_SPACE])                                  st.buttons |= PS2_BTN_START;
            if (keys[SDL_SCANCODE_TAB]    || keys[SDL_SCANCODE_RSHIFT])    st.buttons |= PS2_BTN_SELECT;
        }

        if (!controller_) {
            open_first_controller();
        }
        if (controller_ && SDL_GameControllerGetAttached(controller_)) {
            auto btn = [&](SDL_GameControllerButton b) {
                return SDL_GameControllerGetButton(controller_, b) != 0;
            };
            if (btn(SDL_CONTROLLER_BUTTON_DPAD_UP))    st.buttons |= PS2_BTN_UP;
            if (btn(SDL_CONTROLLER_BUTTON_DPAD_DOWN))  st.buttons |= PS2_BTN_DOWN;
            if (btn(SDL_CONTROLLER_BUTTON_DPAD_LEFT))  st.buttons |= PS2_BTN_LEFT;
            if (btn(SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) st.buttons |= PS2_BTN_RIGHT;
            if (btn(SDL_CONTROLLER_BUTTON_B))          st.buttons |= PS2_BTN_CIRCLE;
            if (btn(SDL_CONTROLLER_BUTTON_A))          st.buttons |= PS2_BTN_CROSS;
            if (btn(SDL_CONTROLLER_BUTTON_X))          st.buttons |= PS2_BTN_SQUARE;
            if (btn(SDL_CONTROLLER_BUTTON_Y))          st.buttons |= PS2_BTN_TRIANGLE;
            if (btn(SDL_CONTROLLER_BUTTON_LEFTSHOULDER))  st.buttons |= PS2_BTN_L1;
            if (btn(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)) st.buttons |= PS2_BTN_R1;
            if (btn(SDL_CONTROLLER_BUTTON_START))      st.buttons |= PS2_BTN_START;
            if (btn(SDL_CONTROLLER_BUTTON_BACK))       st.buttons |= PS2_BTN_SELECT;
            if (btn(SDL_CONTROLLER_BUTTON_LEFTSTICK))  st.buttons |= PS2_BTN_L3;
            if (btn(SDL_CONTROLLER_BUTTON_RIGHTSTICK)) st.buttons |= PS2_BTN_R3;

            auto axis_to_u8 = [&](SDL_GameControllerAxis ax) -> uint8_t {
                int v = SDL_GameControllerGetAxis(controller_, ax);
                if (std::abs(v) < 4000) return 0x80;
                int scaled = (v + 32768) >> 8;
                return static_cast<uint8_t>(std::clamp(scaled, 0, 255));
            };
            st.lx = axis_to_u8(SDL_CONTROLLER_AXIS_LEFTX);
            st.ly = axis_to_u8(SDL_CONTROLLER_AXIS_LEFTY);
            st.rx = axis_to_u8(SDL_CONTROLLER_AXIS_RIGHTX);
            st.ry = axis_to_u8(SDL_CONTROLLER_AXIS_RIGHTY);
            if (SDL_GameControllerGetAxis(controller_, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 10000) {
                st.buttons |= PS2_BTN_L2;
            }
            if (SDL_GameControllerGetAxis(controller_, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 10000) {
                st.buttons |= PS2_BTN_R2;
            }
        }
        pad0_ = st;

        // Emulate front touch via SDL mouse (Left button = 1-finger touch, Left+Right = 2-finger touch)
        TouchState ts{};
        int mx = 0, my = 0;
        Uint32 mb = SDL_GetMouseState(&mx, &my);
        SDL_Window* win = SDL_GetMouseFocus();
        if (win && (mb & (SDL_BUTTON_LMASK | SDL_BUTTON_RMASK))) {
            int ww = 960, wh = 544;
            SDL_GetWindowSize(win, &ww, &wh);
            float nx = std::clamp(static_cast<float>(mx) / static_cast<float>(std::max(1, ww)), 0.0f, 1.0f);
            float ny = std::clamp(static_cast<float>(my) / static_cast<float>(std::max(1, wh)), 0.0f, 1.0f);
            if ((mb & SDL_BUTTON_LMASK) && (mb & SDL_BUTTON_RMASK)) {
                ts.count = 2;
                ts.points[0] = { true, nx, ny };
                ts.points[1] = { true, std::clamp(nx + 0.05f, 0.0f, 1.0f), ny };
            } else if (mb & SDL_BUTTON_LMASK) {
                ts.count = 1;
                ts.points[0] = { true, nx, ny };
            }
        }
        touch_ = ts;
    }

    PadState get_pad(int port) const override {
        return (port == 0) ? pad0_ : PadState{};
    }

    TouchState get_touch() const override {
        return touch_;
    }

private:
    SDL_GameController* controller_ = nullptr;
    PadState pad0_{};
    TouchState touch_{};

    void open_first_controller() {
        int n = SDL_NumJoysticks();
        for (int i = 0; i < n; ++i) {
            if (SDL_IsGameController(i)) {
                controller_ = SDL_GameControllerOpen(i);
                if (controller_) {
                    std::printf("[INPUT] Opened controller: %s\n", SDL_GameControllerName(controller_));
                    break;
                }
            }
        }
    }
};
#endif

} // namespace

IInput* create_null_input() {
    return new NullInput();
}

#if defined(BFE_ENABLE_GL) && BFE_ENABLE_GL
IInput* create_sdl_input() {
    return new SdlInput();
}
#endif

} // namespace bfe
