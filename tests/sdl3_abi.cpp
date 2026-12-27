// src/menu/input/sdl3_types.hpp has the part of SDL3 the layer needs, this compares it with the real headers. Nothing runs

#include "../src/menu/input/sdl3_types.hpp"

#include <SDL3/SDL.h>
#include <cstddef>

namespace ours = ns::sdl3;
#pragma GCC diagnostic ignored "-Winvalid-offsetof" // ours inherit from CommonEvent

#define SAME(name) static_assert(uint32_t(ours::name) == uint32_t(SDL_##name))
SAME(EVENT_FIRST); SAME(EVENT_WINDOW_FIRST); SAME(EVENT_WINDOW_MOUSE_LEAVE); SAME(EVENT_WINDOW_FOCUS_GAINED);
SAME(EVENT_WINDOW_FOCUS_LOST); SAME(EVENT_KEY_DOWN); SAME(EVENT_KEY_UP); SAME(EVENT_TEXT_EDITING); SAME(EVENT_TEXT_INPUT);
SAME(EVENT_TEXT_EDITING_CANDIDATES); SAME(EVENT_MOUSE_MOTION); SAME(EVENT_MOUSE_BUTTON_DOWN); SAME(EVENT_MOUSE_BUTTON_UP);
SAME(EVENT_MOUSE_WHEEL); SAME(EVENT_JOYSTICK_AXIS_MOTION); SAME(EVENT_JOYSTICK_BALL_MOTION); SAME(EVENT_JOYSTICK_HAT_MOTION);
SAME(EVENT_JOYSTICK_BUTTON_DOWN); SAME(EVENT_JOYSTICK_BUTTON_UP); SAME(EVENT_GAMEPAD_AXIS_MOTION); SAME(EVENT_GAMEPAD_BUTTON_DOWN);
SAME(EVENT_GAMEPAD_BUTTON_UP); SAME(EVENT_GAMEPAD_TOUCHPAD_DOWN); SAME(EVENT_GAMEPAD_TOUCHPAD_MOTION);
SAME(EVENT_GAMEPAD_TOUCHPAD_UP); SAME(EVENT_FINGER_DOWN); SAME(EVENT_FINGER_UP); SAME(EVENT_FINGER_MOTION);
SAME(EVENT_FINGER_CANCELED); SAME(EVENT_LAST); SAME(ADDEVENT); SAME(PEEKEVENT); SAME(GETEVENT); SAME(INIT_VIDEO); SAME(INIT_GAMEPAD);
SAME(MOUSEWHEEL_FLIPPED);

#define FIELD(member, field, theirs) \
    static_assert(offsetof(ours::Event, member.field) == offsetof(SDL_Event, theirs) && \
                  sizeof(ours::Event::member.field) == sizeof(SDL_Event::theirs))
static_assert(sizeof(ours::Event) == sizeof(SDL_Event));
FIELD(key, windowID, key.windowID); FIELD(key, scancode, key.scancode); FIELD(key, key, key.key); FIELD(key, mod, key.mod);
FIELD(key, down, key.down); FIELD(key, repeat, key.repeat); FIELD(text, text, text.text);
FIELD(motion, windowID, motion.windowID); FIELD(motion, x, motion.x); FIELD(motion, y, motion.y);
FIELD(button, windowID, button.windowID); FIELD(button, button, button.button); FIELD(button, x, button.x); FIELD(button, y, button.y);
FIELD(wheel, x, wheel.x); FIELD(wheel, y, wheel.y); FIELD(wheel, direction, wheel.direction);
FIELD(axis, which, jaxis.which); FIELD(axis, axis, jaxis.axis); FIELD(axis, value, jaxis.value);
FIELD(axis, which, gaxis.which); FIELD(axis, axis, gaxis.axis); FIELD(axis, value, gaxis.value);
FIELD(device_button, which, jbutton.which); FIELD(device_button, button, jbutton.button);
FIELD(device_button, which, gbutton.which); FIELD(device_button, button, gbutton.button);
FIELD(device_button, which, jhat.which); FIELD(device_button, button, jhat.hat); FIELD(device_button, value, jhat.value);
FIELD(device_button, which, jball.which); FIELD(device_button, button, jball.ball);
FIELD(touchpad, which, gtouchpad.which); FIELD(touchpad, touchpad, gtouchpad.touchpad); FIELD(touchpad, finger, gtouchpad.finger);
FIELD(finger, touchID, tfinger.touchID); FIELD(finger, fingerID, tfinger.fingerID);

// sdl_input.cpp has SDL2's names for both
static_assert(SDL_SYSTEM_CURSOR_DEFAULT == 0 && SDL_SYSTEM_CURSOR_TEXT == 1 && SDL_SYSTEM_CURSOR_WAIT == 2 && SDL_SYSTEM_CURSOR_PROGRESS == 4 &&
              SDL_SYSTEM_CURSOR_NWSE_RESIZE == 5 && SDL_SYSTEM_CURSOR_NESW_RESIZE == 6 && SDL_SYSTEM_CURSOR_EW_RESIZE == 7 &&
              SDL_SYSTEM_CURSOR_NS_RESIZE == 8 && SDL_SYSTEM_CURSOR_MOVE == 9 && SDL_SYSTEM_CURSOR_NOT_ALLOWED == 10 &&
              SDL_SYSTEM_CURSOR_POINTER == 11);
static_assert(offsetof(ours::DisplayMode, refresh_rate) == offsetof(SDL_DisplayMode, refresh_rate));
static_assert(SDL_GAMEPAD_BUTTON_SOUTH == 0 && SDL_GAMEPAD_BUTTON_DPAD_RIGHT == 14 && SDL_GAMEPAD_AXIS_RIGHT_TRIGGER == 5);
static_assert(SDL_KMOD_NUM == 0x1000 && SDL_KMOD_SCROLL == 0x8000 && SDL_KMOD_GUI == 0xC00 && SDL_SCANCODE_COUNT == 512);
