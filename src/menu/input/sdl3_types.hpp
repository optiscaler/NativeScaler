#pragma once

#include <cstdint>

// The part of SDL3 that sdl3_hooks.cpp needs, so that the build doesn't need its headers: the Steam runtimes have none.
// The ABI is fixed since 3.2.0. tests/sdl3_abi.cpp compares this with the real headers where there are some.
namespace ns::sdl3
{
struct Window;
struct Cursor;
struct Joystick;
struct Gamepad;
using WindowID = uint32_t;
using JoystickID = uint32_t;

enum : uint32_t
{
    EVENT_FIRST = 0,
    EVENT_WINDOW_FIRST = 0x202,
    EVENT_WINDOW_MOUSE_LEAVE = 0x20D,
    EVENT_WINDOW_FOCUS_GAINED = 0x20E,
    EVENT_WINDOW_FOCUS_LOST = 0x20F,
    EVENT_KEY_DOWN = 0x300,
    EVENT_KEY_UP = 0x301,
    EVENT_TEXT_EDITING = 0x302,
    EVENT_TEXT_INPUT = 0x303,
    EVENT_TEXT_EDITING_CANDIDATES = 0x307,
    EVENT_MOUSE_MOTION = 0x400,
    EVENT_MOUSE_BUTTON_DOWN = 0x401,
    EVENT_MOUSE_BUTTON_UP = 0x402,
    EVENT_MOUSE_WHEEL = 0x403,
    EVENT_JOYSTICK_AXIS_MOTION = 0x600,
    EVENT_JOYSTICK_BALL_MOTION = 0x601,
    EVENT_JOYSTICK_HAT_MOTION = 0x602,
    EVENT_JOYSTICK_BUTTON_DOWN = 0x603,
    EVENT_JOYSTICK_BUTTON_UP = 0x604,
    EVENT_GAMEPAD_AXIS_MOTION = 0x650,
    EVENT_GAMEPAD_BUTTON_DOWN = 0x651,
    EVENT_GAMEPAD_BUTTON_UP = 0x652,
    EVENT_GAMEPAD_TOUCHPAD_DOWN = 0x656,
    EVENT_GAMEPAD_TOUCHPAD_MOTION = 0x657,
    EVENT_GAMEPAD_TOUCHPAD_UP = 0x658,
    EVENT_FINGER_DOWN = 0x700,
    EVENT_FINGER_UP = 0x701,
    EVENT_FINGER_MOTION = 0x702,
    EVENT_FINGER_CANCELED = 0x703,
    EVENT_LAST = 0xFFFF,
};
enum EventAction : int { ADDEVENT, PEEKEVENT, GETEVENT };
constexpr uint32_t INIT_VIDEO = 0x20, INIT_GAMEPAD = 0x2000;
constexpr int MOUSEWHEEL_FLIPPED = 1;

struct CommonEvent
{
    uint32_t type;
    uint32_t reserved;
    uint64_t timestamp;
};
struct KeyboardEvent : CommonEvent
{
    WindowID windowID;
    uint32_t which;
    int scancode;
    uint32_t key;
    uint16_t mod;
    uint16_t raw;
    bool down;
    bool repeat;
};
struct TextInputEvent : CommonEvent
{
    WindowID windowID;
    const char* text;
};
struct MouseMotionEvent : CommonEvent
{
    WindowID windowID;
    uint32_t which;
    uint32_t state;
    float x, y, xrel, yrel;
};
struct MouseButtonEvent : CommonEvent
{
    WindowID windowID;
    uint32_t which;
    uint8_t button;
    bool down;
    uint8_t clicks;
    uint8_t padding;
    float x, y;
};
struct MouseWheelEvent : CommonEvent
{
    WindowID windowID;
    uint32_t which;
    float x, y;
    int direction;
};
struct AxisEvent : CommonEvent // of a joystick or gamepad
{
    JoystickID which;
    uint8_t axis;
    uint8_t padding[3];
    int16_t value;
    uint16_t padding4;
};
struct ButtonEvent : CommonEvent // of a joystick or gamepad, and the hat's
{
    JoystickID which;
    uint8_t button;
    uint8_t value; // down, or the hat's position
};
struct TouchpadEvent : CommonEvent
{
    JoystickID which;
    int32_t touchpad;
    int32_t finger;
};
struct FingerEvent : CommonEvent
{
    uint64_t touchID;
    uint64_t fingerID;
};
union Event
{
    uint32_t type;
    CommonEvent common;
    KeyboardEvent key;
    TextInputEvent text;
    MouseMotionEvent motion;
    MouseButtonEvent button;
    MouseWheelEvent wheel;
    AxisEvent axis;
    ButtonEvent device_button;
    TouchpadEvent touchpad;
    FingerEvent finger;
    uint8_t padding[128];
};
static_assert(sizeof(Event) == 128);

struct DisplayMode
{
    uint32_t displayID;
    uint32_t format;
    int w, h;
    float pixel_density;
    float refresh_rate;
};

using EventFilter = bool (*)(void*, Event*);
} // namespace ns::sdl3
