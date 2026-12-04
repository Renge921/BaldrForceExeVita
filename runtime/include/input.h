#pragma once

#include <cstdint>
#include <string>

namespace bfe {

// PS2 DualShock 2 button bit masks (active-high internally; inverted to active-low in scePadRead)
enum Ps2Button : uint16_t {
    PS2_BTN_SELECT   = 1u << 0,
    PS2_BTN_L3       = 1u << 1,
    PS2_BTN_R3       = 1u << 2,
    PS2_BTN_START    = 1u << 3,
    PS2_BTN_UP       = 1u << 4,
    PS2_BTN_RIGHT    = 1u << 5,
    PS2_BTN_DOWN     = 1u << 6,
    PS2_BTN_LEFT     = 1u << 7,
    PS2_BTN_L2       = 1u << 8,
    PS2_BTN_R2       = 1u << 9,
    PS2_BTN_L1       = 1u << 10,
    PS2_BTN_R1       = 1u << 11,
    PS2_BTN_TRIANGLE = 1u << 12,
    PS2_BTN_CIRCLE   = 1u << 13,
    PS2_BTN_CROSS    = 1u << 14,
    PS2_BTN_SQUARE   = 1u << 15,
};

struct PadState {
    uint16_t buttons = 0;    // active-high Ps2Button bitmask
    uint8_t  rx = 0x80;      // right stick X (0x00..0xFF, center=0x80)
    uint8_t  ry = 0x80;      // right stick Y
    uint8_t  lx = 0x80;      // left stick X
    uint8_t  ly = 0x80;      // left stick Y
};

struct TouchPoint {
    bool  active = false;
    float x = 0.0f; // Normalized 0.0..1.0 (left..right)
    float y = 0.0f; // Normalized 0.0..1.0 (top..bottom)
};

struct TouchState {
    int        count = 0;
    TouchPoint points[2]{};
};

// Abstract input interface (Linux SDL2 keyboard/gamepad/mouse; PS Vita sceCtrl + Front Touch)
class IInput {
public:
    virtual ~IInput() = default;
    virtual const char* backend_name() const = 0;
    virtual bool init() = 0;
    virtual void shutdown() = 0;
    virtual void poll() = 0;
    virtual PadState get_pad(int port) const = 0;
    virtual TouchState get_touch() const { return TouchState{}; }
};

IInput* create_null_input();
#if defined(BFE_ENABLE_GL) && BFE_ENABLE_GL
IInput* create_sdl_input();
#endif
#if defined(__vita__)
IInput* create_vita_input();
#endif

} // namespace bfe
