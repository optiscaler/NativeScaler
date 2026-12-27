// SDL3's part of sdl_input.cpp. The functions come from the SDL3 the game has loaded

#include "menu/input/sdl3_types.hpp"
#include "menu/input/sdl_input.hpp"

#include <algorithm>
#include <iterator>
#include <mutex>
#include <utility>

namespace ns::sdl
{
namespace
{
using namespace ns::sdl3;
using Raw = ns::sdl3::Event;
using Event = ns::sdl::Event;

// Called, not hooked
#define NS_SDL_FUNCTIONS(X)                                                                                          \
    X(void, CloseGamepad, (Gamepad*))                                                                                \
    X(Cursor*, CreateSystemCursor, (int))                                                                            \
    X(void, DestroyCursor, (Cursor*))                                                                                \
    X(bool, GamepadConnected, (Gamepad*))                                                                            \
    X(char*, GetClipboardText, ())                                                                                   \
    X(const DisplayMode*, GetCurrentDisplayMode, (uint32_t))                                                         \
    X(Cursor*, GetCursor, ())                                                                                        \
    X(Cursor*, GetDefaultCursor, ())                                                                                 \
    X(uint32_t, GetDisplayForWindow, (Window*))                                                                      \
    X(Gamepad*, GetGamepadFromID, (JoystickID))                                                                      \
    X(JoystickID*, GetGamepads, (int*))                                                                              \
    X(Joystick*, GetJoystickFromID, (JoystickID))                                                                    \
    X(Window*, GetKeyboardFocus, ())                                                                                 \
    X(Window*, GetMouseFocus, ())                                                                                    \
    X(uint32_t, GetPrimaryDisplay, ())                                                                               \
    X(Window*, GetWindowFromID, (WindowID))                                                                          \
    X(WindowID, GetWindowID, (Window*))                                                                              \
    X(bool, GetWindowSize, (Window*, int*, int*))                                                                    \
    X(Window**, GetWindows, (int*))                                                                                  \
    X(Gamepad*, OpenGamepad, (JoystickID))                                                                           \
    X(bool, PushEvent, (Raw*))                                                                                       \
    X(bool, SetClipboardText, (const char*))                                                                         \
    X(bool, StartTextInput, (Window*))                                                                               \
    X(bool, StopTextInput, (Window*))                                                                                \
    X(bool, TextInputActive, (Window*))                                                                              \
    X(uint32_t, WasInit, (uint32_t))                                                                                 \
    X(void, free, (void*))

// Hooked, those that get events come first
#define NS_SDL_EVENT_HOOKS(X)                                                                                        \
    X(bool, PollEvent, (Raw*))                                                                                       \
    X(int, PeepEvents, (Raw*, int, EventAction, uint32_t, uint32_t))                                                 \
    X(bool, WaitEvent, (Raw*))                                                                                       \
    X(bool, WaitEventTimeout, (Raw*, int32_t))
#define NS_SDL_HOOKS(X)                                                                                              \
    X(void, PumpEvents, ())                                                                                          \
    X(void, SetEventFilter, (EventFilter, void*))                                                                    \
    X(bool, GetEventFilter, (EventFilter*, void**))                                                                  \
    X(const bool*, GetKeyboardState, (int*))                                                                         \
    X(uint16_t, GetModState, ())                                                                                     \
    X(uint32_t, GetMouseState, (float*, float*))                                                                     \
    X(uint32_t, GetRelativeMouseState, (float*, float*))                                                             \
    X(uint32_t, GetGlobalMouseState, (float*, float*))                                                               \
    X(void, WarpMouseInWindow, (Window*, float, float))                                                              \
    X(bool, WarpMouseGlobal, (float, float))                                                                         \
    X(bool, SetWindowRelativeMouseMode, (Window*, bool))                                                             \
    X(bool, GetWindowRelativeMouseMode, (Window*))                                                                   \
    X(bool, ShowCursor, ())                                                                                          \
    X(bool, HideCursor, ())                                                                                          \
    X(bool, CursorVisible, ())                                                                                       \
    X(bool, SetCursor, (Cursor*))                                                                                    \
    X(int16_t, GetGamepadAxis, (Gamepad*, int))                                                                      \
    X(bool, GetGamepadButton, (Gamepad*, int))                                                                       \
    X(bool, GetGamepadTouchpadFinger, (Gamepad*, int, int, bool*, float*, float*, float*))                           \
    X(int16_t, GetJoystickAxis, (Joystick*, int))                                                                    \
    X(bool, GetJoystickBall, (Joystick*, int, int*, int*))                                                           \
    X(bool, GetJoystickButton, (Joystick*, int))                                                                     \
    X(uint8_t, GetJoystickHat, (Joystick*, int))

#define X(result, name, args) result(*p_##name) args = nullptr;
NS_SDL_FUNCTIONS(X)
#undef X
#define X(result, name, args) result(*o_##name) args = nullptr;
NS_SDL_EVENT_HOOKS(X)
NS_SDL_HOOKS(X)
#undef X

// What the game wants while the menu is open; applied when it closes.
struct
{
    bool show_cursor = true;
    Cursor* cursor = nullptr;
    float mouse_x = 0, mouse_y = 0; // global
    float window_x = 0, window_y = 0;
    std::mutex mutex;
    std::vector<WindowID> relative; // windows in which the mouse has no position and no cursor
} g_saved;

struct
{
    std::mutex mutex;
    EventFilter function = nullptr;
    void* data = nullptr;
} g_game_filter;

Gamepad* g_gamepad = nullptr;     // the menu's
WindowID g_text_input_window = 0; // where the menu turned it on

Event translate(const Raw& e)
{
    using Type = Event::Type;
    const auto device = [](Type type, uint32_t which, int index, int value = 0) {
        return Event { .type = type, .device = which, .index = index, .value = value };
    };
    switch (e.type)
    {
    case EVENT_KEY_DOWN:
    case EVENT_KEY_UP:
        return { .type = e.type == EVENT_KEY_DOWN ? Type::KeyDown : Type::KeyUp, .keycode = int(e.key.key),
                 .scancode = e.key.scancode, .mods = e.key.mod, .repeat = e.key.repeat };
    case EVENT_TEXT_INPUT: return { .type = Type::Text, .text = e.text.text };
    case EVENT_TEXT_EDITING:
    case EVENT_TEXT_EDITING_CANDIDATES: return { .type = Type::TextEditing };
    case EVENT_MOUSE_MOTION:
        return { .type = Type::MouseMotion, .window = e.motion.windowID, .x = e.motion.x, .y = e.motion.y };
    case EVENT_MOUSE_BUTTON_DOWN:
    case EVENT_MOUSE_BUTTON_UP:
        return { .type = e.type == EVENT_MOUSE_BUTTON_DOWN ? Type::MouseDown : Type::MouseUp, .window = e.button.windowID,
                 .x = e.button.x, .y = e.button.y, .button = e.button.button };
    case EVENT_MOUSE_WHEEL:
    {
        const float sign = e.wheel.direction == MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;
        return { .type = Type::MouseWheel, .x = sign * e.wheel.x, .y = sign * e.wheel.y };
    }
    case EVENT_WINDOW_MOUSE_LEAVE: return { .type = Type::MouseLeave };
    case EVENT_WINDOW_FOCUS_GAINED: return { .type = Type::FocusGained };
    case EVENT_WINDOW_FOCUS_LOST: return { .type = Type::FocusLost };
    case EVENT_JOYSTICK_AXIS_MOTION: return device(Type::JoyAxis, e.axis.which, e.axis.axis, e.axis.value);
    case EVENT_JOYSTICK_BALL_MOTION: return device(Type::JoyBall, e.device_button.which, e.device_button.button);
    case EVENT_JOYSTICK_HAT_MOTION: return device(Type::JoyHat, e.device_button.which, e.device_button.button, e.device_button.value);
    case EVENT_JOYSTICK_BUTTON_DOWN: return device(Type::JoyDown, e.device_button.which, e.device_button.button);
    case EVENT_JOYSTICK_BUTTON_UP: return device(Type::JoyUp, e.device_button.which, e.device_button.button);
    case EVENT_GAMEPAD_AXIS_MOTION: return device(Type::PadAxis, e.axis.which, e.axis.axis, e.axis.value);
    case EVENT_GAMEPAD_BUTTON_DOWN: return device(Type::PadDown, e.device_button.which, e.device_button.button);
    case EVENT_GAMEPAD_BUTTON_UP: return device(Type::PadUp, e.device_button.which, e.device_button.button);
    case EVENT_GAMEPAD_TOUCHPAD_DOWN: return device(Type::TouchDown, e.touchpad.which, e.touchpad.touchpad * 16 + e.touchpad.finger);
    case EVENT_GAMEPAD_TOUCHPAD_MOTION: return device(Type::TouchMotion, e.touchpad.which, e.touchpad.touchpad * 16 + e.touchpad.finger);
    case EVENT_GAMEPAD_TOUCHPAD_UP: return device(Type::TouchUp, e.touchpad.which, e.touchpad.touchpad * 16 + e.touchpad.finger);
    case EVENT_FINGER_DOWN:
    case EVENT_FINGER_MOTION:
    case EVENT_FINGER_UP:
    case EVENT_FINGER_CANCELED: // the bit keeps these apart from the gamepads
        return { .type = e.type == EVENT_FINGER_DOWN ? Type::TouchDown : e.type == EVENT_FINGER_MOTION ? Type::TouchMotion : Type::TouchUp,
                 .device = e.finger.touchID | 1ull << 63, .index = int(e.finger.fingerID) };
    default: return {};
    }
}

bool filter(void*, Raw* event)
{
    // Someone may have put a filter of his own around this one, see ensure_filter
    static thread_local const Raw* current = nullptr;
    if (current == event)
        return true;
    if (sdl3().on_event(translate(*event)))
        return false;
    EventFilter function;
    void* data;
    {
        std::lock_guard lock(g_game_filter.mutex);
        function = g_game_filter.function;
        data = g_game_filter.data;
    }
    if (!function)
        return true;
    const Input::Chain chain;
    const auto* outer = std::exchange(current, event);
    const bool result = function(data, event);
    current = outer;
    return result;
}

// HOOKS -----------------------------
bool hk_PollEvent(Raw* event)
{
    sdl3().begin_events();
    const bool result = o_PollEvent(event);
    sdl3().end_events();
    return result;
}

void hk_PumpEvents()
{
    sdl3().begin_events();
    o_PumpEvents();
    sdl3().end_events();
}

int hk_PeepEvents(Raw* events, int count, EventAction action, uint32_t min_type, uint32_t max_type)
{
    // Allowed on every thread. Whoever adds events, looks at them, or only takes the program's own isn't the event thread
    const bool takes_input = action == GETEVENT && events && max_type >= EVENT_WINDOW_FIRST && min_type <= EVENT_MOUSE_WHEEL;
    if (!takes_input && !sdl3().is_event_thread())
        return o_PeepEvents(events, count, action, min_type, max_type);
    sdl3().begin_events();
    const int result = o_PeepEvents(events, count, action, min_type, max_type);
    sdl3().end_events();
    return result;
}

template <typename F> bool wait(F function)
{
    sdl3().begin_events();
    sdl3().waiting = true;
    const bool result = function();
    sdl3().waiting = false;
    sdl3().end_events();
    return result;
}
bool hk_WaitEvent(Raw* event) { return wait([&] { return o_WaitEvent(event); }); }
bool hk_WaitEventTimeout(Raw* event, int32_t timeout) { return wait([&] { return o_WaitEventTimeout(event, timeout); }); }

void hk_SetEventFilter(EventFilter function, void* data)
{
    EventFilter set = nullptr;
    void* unused = nullptr;
    o_GetEventFilter(&set, &unused);
    if (set != filter)
        return o_SetEventFilter(function, data);
    {
        std::lock_guard lock(g_game_filter.mutex);
        g_game_filter.function = function;
        g_game_filter.data = data;
    }
    o_SetEventFilter(filter, nullptr);
}

bool hk_GetEventFilter(EventFilter* function, void** data)
{
    EventFilter set = nullptr;
    void* set_data = nullptr;
    o_GetEventFilter(&set, &set_data);
    if (set == filter)
    {
        std::lock_guard lock(g_game_filter.mutex);
        set = g_game_filter.function;
        set_data = g_game_filter.data;
    }
    if (function)
        *function = set;
    if (data)
        *data = set_data;
    return set != nullptr;
}

const bool* hk_GetKeyboardState(int* count)
{
    if (count)
        *count = kScancodes;
    return reinterpret_cast<const bool*>(sdl3().keyboard());
}

uint16_t hk_GetModState() { return uint16_t(sdl3().modifiers(o_GetModState())); }

uint32_t hk_GetMouseState(float* x, float* y)
{
    const uint32_t buttons = o_GetMouseState(x, y);
    if (sdl3().open())
    {
        if (x)
            *x = g_saved.window_x;
        if (y)
            *y = g_saved.window_y;
    }
    return sdl3().mouse_buttons(buttons);
}

uint32_t hk_GetRelativeMouseState(float* x, float* y)
{
    const uint32_t buttons = o_GetRelativeMouseState(x, y); // also when it isn't used, what has moved is gone then
    if (sdl3().blocks())
    {
        if (x)
            *x = 0.0f;
        if (y)
            *y = 0.0f;
    }
    return sdl3().mouse_buttons(buttons);
}

uint32_t hk_GetGlobalMouseState(float* x, float* y)
{
    const uint32_t buttons = o_GetGlobalMouseState(x, y);
    if (sdl3().open())
    {
        if (x)
            *x = g_saved.mouse_x;
        if (y)
            *y = g_saved.mouse_y;
    }
    return sdl3().mouse_buttons(buttons);
}

void hk_WarpMouseInWindow(Window* window, float x, float y)
{
    if (!sdl3().open())
        o_WarpMouseInWindow(window, x, y);
}

bool hk_WarpMouseGlobal(float x, float y) { return sdl3().open() ? true : o_WarpMouseGlobal(x, y); }

bool hk_SetWindowRelativeMouseMode(Window* window, bool enabled)
{
    if (!sdl3().open())
        return o_SetWindowRelativeMouseMode(window, enabled);
    const WindowID id = p_GetWindowID(window);
    std::lock_guard lock(g_saved.mutex);
    std::erase(g_saved.relative, id);
    if (enabled && id)
        g_saved.relative.push_back(id);
    return id != 0;
}

bool hk_GetWindowRelativeMouseMode(Window* window)
{
    if (!sdl3().open())
        return o_GetWindowRelativeMouseMode(window);
    const WindowID id = p_GetWindowID(window);
    std::lock_guard lock(g_saved.mutex);
    return std::find(g_saved.relative.begin(), g_saved.relative.end(), id) != g_saved.relative.end();
}

bool hk_ShowCursor()
{
    if (!sdl3().open())
        return o_ShowCursor();
    return g_saved.show_cursor = true;
}

bool hk_HideCursor()
{
    if (!sdl3().open())
        return o_HideCursor();
    g_saved.show_cursor = false;
    return true;
}

bool hk_CursorVisible() { return sdl3().open() ? g_saved.show_cursor : o_CursorVisible(); }

bool hk_SetCursor(Cursor* cursor)
{
    if (!sdl3().open())
        return o_SetCursor(cursor);
    if (cursor) // null only asks for a redraw
        g_saved.cursor = cursor;
    return true;
}

int16_t hk_GetGamepadAxis(Gamepad* gamepad, int axis)
{
    return int16_t(sdl3().gamepad_axis(o_GetGamepadAxis(gamepad, axis)));
}

bool hk_GetGamepadButton(Gamepad* gamepad, int button)
{
    return sdl3().device_button(gamepad, button, o_GetGamepadButton(gamepad, button));
}

bool hk_GetGamepadTouchpadFinger(Gamepad* gamepad, int touchpad, int finger, bool* state, float* x, float* y, float* pressure)
{
    bool down = false;
    const bool result = o_GetGamepadTouchpadFinger(gamepad, touchpad, finger, &down, x, y, pressure);
    if (result)
        down = sdl3().device_button(gamepad, 64 + touchpad * 16 + finger, down);
    if (state)
        *state = down;
    if (pressure && !down)
        *pressure = 0.0f;
    return result;
}

int16_t hk_GetJoystickAxis(Joystick* joystick, int axis)
{
    return int16_t(sdl3().joystick_axis(joystick, axis, o_GetJoystickAxis(joystick, axis)));
}

bool hk_GetJoystickBall(Joystick* joystick, int ball, int* x, int* y)
{
    const bool result = o_GetJoystickBall(joystick, ball, x, y);
    if (result && sdl3().blocks())
    {
        if (x)
            *x = 0;
        if (y)
            *y = 0;
    }
    return result;
}

bool hk_GetJoystickButton(Joystick* joystick, int button)
{
    return sdl3().device_button(joystick, button, o_GetJoystickButton(joystick, button));
}

uint8_t hk_GetJoystickHat(Joystick* joystick, int hat)
{
    return sdl3().joystick_hat(joystick, hat, o_GetJoystickHat(joystick, hat));
}

struct Sdl3 final : Backend
{
    Sdl3()
    {
        name = "SDL3";
        files = { "libSDL3.so", "libSDL3.so" };
        own_symbol = "SDL_OpenGamepad_REAL";
    }

    std::span<GotHook> hooks() override
    {
#define X(result, name, args) { "SDL_" #name, reinterpret_cast<void*>(hk_##name), reinterpret_cast<void**>(&o_##name) },
        static GotHook list[] = { NS_SDL_EVENT_HOOKS(X) NS_SDL_HOOKS(X) };
#undef X
        return list;
    }
    size_t event_hooks() override
    {
#define X(result, name, args) +1
        return 0 NS_SDL_EVENT_HOOKS(X);
#undef X
    }
    bool resolve(const std::function<void*(const char*)>& symbol) override
    {
        bool complete = true;
#define X(result, name, args) complete &= (p_##name = reinterpret_cast<decltype(p_##name)>(symbol("SDL_" #name))) != nullptr;
        NS_SDL_FUNCTIONS(X)
#undef X
#define X(result, name, args) complete &= o_##name != nullptr;
        NS_SDL_EVENT_HOOKS(X)
        NS_SDL_HOOKS(X)
#undef X
        return complete;
    }

    bool has_video() override { return p_WasInit(INIT_VIDEO) != 0; }
    void ensure_filter() override
    {
        EventFilter function = nullptr;
        void* data = nullptr;
        o_GetEventFilter(&function, &data);
        if (function == filter)
            return;
        {
            std::lock_guard lock(g_game_filter.mutex);
            g_game_filter.function = function;
            g_game_filter.data = data;
        }
        o_SetEventFilter(filter, nullptr); // unlike SDL2's it leaves the queue alone
    }
    void wake() override
    {
        Raw event {}; // of type EVENT_FIRST, which means nothing
        if (o_PeepEvents(&event, 1, PEEKEVENT, EVENT_FIRST, EVENT_FIRST) == 0)
            o_PeepEvents(&event, 1, ADDEVENT, 0, 0);
    }
    const uint8_t* keyboard_state() override
    {
        return o_GetKeyboardState ? reinterpret_cast<const uint8_t*>(o_GetKeyboardState(nullptr)) : nullptr;
    }

    bool window_size(uint32_t window, int& w, int& h) override
    {
        Window* found = p_GetWindowFromID(window);
        return found && p_GetWindowSize(found, &w, &h);
    }
    bool mouse_position(uint32_t& window, float& x, float& y) override
    {
        Window* focus = p_GetMouseFocus();
        if (!focus)
            return false;
        window = p_GetWindowID(focus);
        x = g_saved.window_x;
        y = g_saved.window_y;
        return true;
    }
    int refresh_rate() override
    {
        Window* window = p_GetKeyboardFocus();
        const DisplayMode* mode = p_GetCurrentDisplayMode(window ? p_GetDisplayForWindow(window) : p_GetPrimaryDisplay());
        return mode ? int(mode->refresh_rate + 0.5f) : 0;
    }
    void open_menu() override
    {
        int count = 0;
        if (Window** windows = p_GetWindows(&count))
        {
            std::lock_guard lock(g_saved.mutex);
            g_saved.relative.clear();
            for (int i = 0; i < count; i++)
                if (o_GetWindowRelativeMouseMode(windows[i]))
                {
                    g_saved.relative.push_back(p_GetWindowID(windows[i]));
                    o_SetWindowRelativeMouseMode(windows[i], false);
                }
            p_free(windows);
        }
        g_saved.cursor = p_GetCursor();
        g_saved.show_cursor = o_CursorVisible();
        o_GetGlobalMouseState(&g_saved.mouse_x, &g_saved.mouse_y);
        o_GetMouseState(&g_saved.window_x, &g_saved.window_y);
        o_SetCursor(p_GetDefaultCursor());
        o_ShowCursor();
    }
    void set_cursor(int shape) override
    {
        Cursor* const old = m_cursor;
        m_cursor = shape == 0 ? nullptr : p_CreateSystemCursor(shape); // 0 is the arrow
        o_SetCursor(m_cursor ? m_cursor : p_GetDefaultCursor());
        if (old)
            p_DestroyCursor(old);
    }
    void close_menu() override
    {
        set_cursor(0);
        if (g_saved.cursor)
            o_SetCursor(g_saved.cursor);
        if (!g_saved.show_cursor)
            o_HideCursor();
        std::vector<WindowID> relative;
        {
            std::lock_guard lock(g_saved.mutex);
            relative = std::move(g_saved.relative);
            g_saved.relative.clear();
        }
        for (const WindowID id : relative)
            if (Window* window = p_GetWindowFromID(id))
                o_SetWindowRelativeMouseMode(window, true);
        o_GetRelativeMouseState(nullptr, nullptr); // how far it went in the menu
    }
    bool start_text_input() override
    {
        Window* window = p_GetKeyboardFocus();
        if (!window || p_TextInputActive(window))
            return false;
        g_text_input_window = p_GetWindowID(window);
        return p_StartTextInput(window);
    }
    void stop_text_input() override
    {
        if (Window* window = p_GetWindowFromID(g_text_input_window))
            p_StopTextInput(window);
    }
    std::string clipboard() override
    {
        char* text = p_GetClipboardText();
        std::string copy = text ? text : "";
        p_free(text);
        return copy;
    }
    void set_clipboard(const char* text) override { p_SetClipboardText(text); }

    void push_axis(bool gamepad, uint32_t device, int axis, int value) override
    {
        Raw event {};
        event.type = gamepad ? EVENT_GAMEPAD_AXIS_MOTION : EVENT_JOYSTICK_AXIS_MOTION;
        event.axis.which = device;
        event.axis.axis = uint8_t(axis);
        event.axis.value = int16_t(value);
        p_PushEvent(&event);
    }
    bool axis_value(bool gamepad, uint32_t device, int axis, int& value) override
    {
        if (Gamepad* pad = gamepad ? p_GetGamepadFromID(device) : nullptr)
            return value = o_GetGamepadAxis(pad, axis), true;
        if (Joystick* joystick = gamepad ? nullptr : p_GetJoystickFromID(device))
            return value = o_GetJoystickAxis(joystick, axis), true;
        return false;
    }
    bool open_gamepad() override
    {
        int count = 0;
        JoystickID* pads = p_WasInit(INIT_GAMEPAD) ? p_GetGamepads(&count) : nullptr;
        for (int i = 0; pads && i < count && !g_gamepad; i++)
            g_gamepad = p_OpenGamepad(pads[i]);
        p_free(pads);
        return g_gamepad;
    }
    void close_gamepad() override
    {
        if (g_gamepad && p_WasInit(INIT_GAMEPAD)) // else SDL has closed it
            p_CloseGamepad(g_gamepad);
        g_gamepad = nullptr;
    }
    bool read_gamepad(GamepadState& state) override
    {
        if (!p_WasInit(INIT_GAMEPAD) || !p_GamepadConnected(g_gamepad))
            return false;
        for (int i = 0; i < 15; i++) // up to the directional pad
            state.buttons |= uint32_t(o_GetGamepadButton(g_gamepad, i)) << i;
        for (int i = 0; i < int(std::size(state.axes)); i++)
            state.axes[i] = o_GetGamepadAxis(g_gamepad, i);
        return true;
    }

private:
    Cursor* m_cursor = nullptr; // the menu's, null for the arrow
};
} // namespace

Input& sdl3()
{
    static Input& input = *new Input(*new Sdl3); // never destroyed, the game may still call while it exits
    return input;
}
} // namespace ns::sdl
