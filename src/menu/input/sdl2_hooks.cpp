// SDL2's part of sdl_input.cpp. The functions come from the SDL2 the game has loaded, which may also be sdl2-compat

#include "menu/input/sdl_input.hpp"

#include <SDL2/SDL.h>

#include <dlfcn.h>
#include <iterator>
#include <mutex>
#include <utility>

namespace ns::sdl
{
namespace
{
// Called, not hooked
#define NS_SDL_FUNCTIONS(X)                                                                                          \
    X(SDL_CreateSystemCursor)                                                                                        \
    X(SDL_FreeCursor)                                                                                                \
    X(SDL_GameControllerClose)                                                                                       \
    X(SDL_GameControllerFromInstanceID)                                                                              \
    X(SDL_GameControllerGetAttached)                                                                                 \
    X(SDL_GameControllerOpen)                                                                                        \
    X(SDL_GetClipboardText)                                                                                          \
    X(SDL_GetCurrentDisplayMode)                                                                                     \
    X(SDL_GetCursor)                                                                                                 \
    X(SDL_GetDefaultCursor)                                                                                          \
    X(SDL_GetKeyboardFocus)                                                                                          \
    X(SDL_GetMouseFocus)                                                                                             \
    X(SDL_GetVersion)                                                                                                \
    X(SDL_GetWindowDisplayIndex)                                                                                     \
    X(SDL_GetWindowFromID)                                                                                           \
    X(SDL_GetWindowID)                                                                                               \
    X(SDL_GetWindowSize)                                                                                             \
    X(SDL_IsGameController)                                                                                          \
    X(SDL_IsTextInputActive)                                                                                         \
    X(SDL_JoystickFromInstanceID)                                                                                    \
    X(SDL_NumJoysticks)                                                                                              \
    X(SDL_PushEvent)                                                                                                 \
    X(SDL_SetClipboardText)                                                                                          \
    X(SDL_StartTextInput)                                                                                            \
    X(SDL_StopTextInput)                                                                                             \
    X(SDL_WasInit)                                                                                                   \
    X(SDL_free)

// Hooked, those that get events come first. The last ones are missing in older versions
#define NS_SDL_EVENT_HOOKS(X) X(PollEvent) X(PeepEvents) X(WaitEvent) X(WaitEventTimeout)
#define NS_SDL_HOOKS(X)                                                                                              \
    X(PumpEvents)                                                                                                    \
    X(SetEventFilter)                                                                                                \
    X(GetEventFilter)                                                                                                \
    X(GetKeyboardState)                                                                                              \
    X(GetModState)                                                                                                   \
    X(GetMouseState)                                                                                                 \
    X(GetRelativeMouseState)                                                                                         \
    X(GetGlobalMouseState)                                                                                           \
    X(WarpMouseInWindow)                                                                                             \
    X(WarpMouseGlobal)                                                                                               \
    X(SetRelativeMouseMode)                                                                                          \
    X(GetRelativeMouseMode)                                                                                          \
    X(ShowCursor)                                                                                                    \
    X(SetCursor)                                                                                                     \
    X(GameControllerGetAxis)                                                                                         \
    X(GameControllerGetButton)                                                                                       \
    X(JoystickGetAxis)                                                                                               \
    X(JoystickGetBall)                                                                                               \
    X(JoystickGetButton)                                                                                             \
    X(JoystickGetHat)
#define NS_SDL_OPTIONAL_HOOKS(X) X(GameControllerGetTouchpadFinger)

#define X(name) decltype(&::name) p_##name = nullptr;
NS_SDL_FUNCTIONS(X)
#undef X
#define X(name) decltype(&::SDL_##name) o_##name = nullptr;
NS_SDL_EVENT_HOOKS(X)
NS_SDL_HOOKS(X)
NS_SDL_OPTIONAL_HOOKS(X)
#undef X

// What the game wants while the menu is open; applied when it closes.
struct
{
    int show_cursor = SDL_ENABLE;
    SDL_Cursor* cursor = nullptr;
    int mouse_x = 0, mouse_y = 0; // global
    int window_x = 0, window_y = 0;
    SDL_bool relative = SDL_FALSE; // the mouse has no position and no cursor in this mode
} g_saved;

struct
{
    std::mutex mutex;
    SDL_EventFilter function = nullptr;
    void* data = nullptr;
} g_game_filter;

SDL_GameController* g_gamepad = nullptr; // the menu's

Event translate(const SDL_Event& e)
{
    using Type = Event::Type;
    const auto device = [](Type type, SDL_JoystickID which, int index, int value = 0) {
        return Event { .type = type, .device = uint32_t(which), .index = index, .value = value };
    };
    switch (e.type)
    {
    case SDL_KEYDOWN:
    case SDL_KEYUP:
        return { .type = e.type == SDL_KEYDOWN ? Type::KeyDown : Type::KeyUp, .keycode = e.key.keysym.sym,
                 .scancode = e.key.keysym.scancode, .mods = e.key.keysym.mod, .repeat = e.key.repeat != 0 };
    case SDL_TEXTINPUT: return { .type = Type::Text, .text = e.text.text };
    case SDL_TEXTEDITING:
    case SDL_TEXTEDITING_EXT: return { .type = Type::TextEditing };
    case SDL_MOUSEMOTION:
        return { .type = Type::MouseMotion, .window = e.motion.windowID, .x = float(e.motion.x), .y = float(e.motion.y) };
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
        return { .type = e.type == SDL_MOUSEBUTTONDOWN ? Type::MouseDown : Type::MouseUp, .window = e.button.windowID,
                 .x = float(e.button.x), .y = float(e.button.y), .button = e.button.button };
    case SDL_MOUSEWHEEL:
    {
        const float sign = e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;
        const bool precise = e.wheel.preciseX != 0.0f || e.wheel.preciseY != 0.0f; // since 2.0.18
        return { .type = Type::MouseWheel, .x = sign * (precise ? e.wheel.preciseX : float(e.wheel.x)),
                 .y = sign * (precise ? e.wheel.preciseY : float(e.wheel.y)) };
    }
    case SDL_WINDOWEVENT:
        return { .type = e.window.event == SDL_WINDOWEVENT_LEAVE          ? Type::MouseLeave
                         : e.window.event == SDL_WINDOWEVENT_FOCUS_GAINED ? Type::FocusGained
                         : e.window.event == SDL_WINDOWEVENT_FOCUS_LOST   ? Type::FocusLost : Type::Other };
    case SDL_JOYAXISMOTION: return device(Type::JoyAxis, e.jaxis.which, e.jaxis.axis, e.jaxis.value);
    case SDL_JOYBALLMOTION: return device(Type::JoyBall, e.jball.which, e.jball.ball);
    case SDL_JOYHATMOTION: return device(Type::JoyHat, e.jhat.which, e.jhat.hat, e.jhat.value);
    case SDL_JOYBUTTONDOWN: return device(Type::JoyDown, e.jbutton.which, e.jbutton.button);
    case SDL_JOYBUTTONUP: return device(Type::JoyUp, e.jbutton.which, e.jbutton.button);
    case SDL_CONTROLLERAXISMOTION: return device(Type::PadAxis, e.caxis.which, e.caxis.axis, e.caxis.value);
    case SDL_CONTROLLERBUTTONDOWN: return device(Type::PadDown, e.cbutton.which, e.cbutton.button);
    case SDL_CONTROLLERBUTTONUP: return device(Type::PadUp, e.cbutton.which, e.cbutton.button);
    case SDL_CONTROLLERTOUCHPADDOWN: return device(Type::TouchDown, e.ctouchpad.which, e.ctouchpad.touchpad * 16 + e.ctouchpad.finger);
    case SDL_CONTROLLERTOUCHPADMOTION: return device(Type::TouchMotion, e.ctouchpad.which, e.ctouchpad.touchpad * 16 + e.ctouchpad.finger);
    case SDL_CONTROLLERTOUCHPADUP: return device(Type::TouchUp, e.ctouchpad.which, e.ctouchpad.touchpad * 16 + e.ctouchpad.finger);
    case SDL_FINGERDOWN:
    case SDL_FINGERMOTION:
    case SDL_FINGERUP: // the bit keeps these apart from the gamepads
        return { .type = e.type == SDL_FINGERDOWN ? Type::TouchDown : e.type == SDL_FINGERUP ? Type::TouchUp : Type::TouchMotion,
                 .device = uint64_t(e.tfinger.touchId) | 1ull << 63, .index = int(e.tfinger.fingerId) };
    default: return {};
    }
}

int SDLCALL filter(void*, SDL_Event* event)
{
    // Someone may have put a filter of his own around this one, see ensure_filter
    static thread_local const SDL_Event* current = nullptr;
    if (current == event)
        return 1;
    if (sdl2().on_event(translate(*event)))
        return 0;
    SDL_EventFilter function;
    void* data;
    {
        std::lock_guard lock(g_game_filter.mutex);
        function = g_game_filter.function;
        data = g_game_filter.data;
    }
    if (!function)
        return 1;
    const Input::Chain chain;
    const auto* outer = std::exchange(current, event);
    const int result = function(data, event);
    current = outer;
    return result;
}

// HOOKS -----------------------------
int SDLCALL hk_PollEvent(SDL_Event* event)
{
    sdl2().begin_events();
    const int result = o_PollEvent(event);
    sdl2().end_events();
    return result;
}

void SDLCALL hk_PumpEvents()
{
    sdl2().begin_events();
    o_PumpEvents();
    sdl2().end_events();
}

int SDLCALL hk_PeepEvents(SDL_Event* events, int count, SDL_eventaction action, Uint32 min_type, Uint32 max_type)
{
    // Allowed on every thread. Whoever adds events, looks at them, or only takes the program's own isn't the event thread
    const bool takes_input = action == SDL_GETEVENT && events && max_type >= SDL_WINDOWEVENT && min_type <= SDL_MOUSEWHEEL;
    if (!takes_input && !sdl2().is_event_thread())
        return o_PeepEvents(events, count, action, min_type, max_type);
    sdl2().begin_events();
    const int result = o_PeepEvents(events, count, action, min_type, max_type);
    sdl2().end_events();
    return result;
}

template <typename F> int wait(F function)
{
    sdl2().begin_events();
    sdl2().waiting = true;
    const int result = function();
    sdl2().waiting = false;
    sdl2().end_events();
    return result;
}
int SDLCALL hk_WaitEvent(SDL_Event* event) { return wait([&] { return o_WaitEvent(event); }); }
int SDLCALL hk_WaitEventTimeout(SDL_Event* event, int timeout) { return wait([&] { return o_WaitEventTimeout(event, timeout); }); }

void SDLCALL hk_SetEventFilter(SDL_EventFilter function, void* data)
{
    SDL_EventFilter set = nullptr;
    void* unused = nullptr;
    o_GetEventFilter(&set, &unused);
    if (set != filter)
        return o_SetEventFilter(function, data);
    {
        std::lock_guard lock(g_game_filter.mutex);
        g_game_filter.function = function;
        g_game_filter.data = data;
    }
    o_SetEventFilter(filter, nullptr); // it also drops what is in the queue
}

SDL_bool SDLCALL hk_GetEventFilter(SDL_EventFilter* function, void** data)
{
    SDL_EventFilter set = nullptr;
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
    return set ? SDL_TRUE : SDL_FALSE;
}

const Uint8* SDLCALL hk_GetKeyboardState(int* count)
{
    if (count)
        *count = kScancodes;
    return sdl2().keyboard();
}

SDL_Keymod SDLCALL hk_GetModState() { return SDL_Keymod(sdl2().modifiers(o_GetModState())); }

Uint32 SDLCALL hk_GetMouseState(int* x, int* y)
{
    const Uint32 buttons = o_GetMouseState(x, y);
    if (sdl2().open())
    {
        if (x)
            *x = g_saved.window_x;
        if (y)
            *y = g_saved.window_y;
    }
    return sdl2().mouse_buttons(buttons);
}

Uint32 SDLCALL hk_GetRelativeMouseState(int* x, int* y)
{
    const Uint32 buttons = o_GetRelativeMouseState(x, y); // also when it isn't used, what has moved is gone then
    if (sdl2().blocks())
    {
        if (x)
            *x = 0;
        if (y)
            *y = 0;
    }
    return sdl2().mouse_buttons(buttons);
}

Uint32 SDLCALL hk_GetGlobalMouseState(int* x, int* y)
{
    const Uint32 buttons = o_GetGlobalMouseState(x, y);
    if (sdl2().open())
    {
        if (x)
            *x = g_saved.mouse_x;
        if (y)
            *y = g_saved.mouse_y;
    }
    return sdl2().mouse_buttons(buttons);
}

void SDLCALL hk_WarpMouseInWindow(SDL_Window* window, int x, int y)
{
    if (!sdl2().open())
        o_WarpMouseInWindow(window, x, y);
}

int SDLCALL hk_WarpMouseGlobal(int x, int y) { return sdl2().open() ? 0 : o_WarpMouseGlobal(x, y); }

int SDLCALL hk_SetRelativeMouseMode(SDL_bool enabled)
{
    if (!sdl2().open())
        return o_SetRelativeMouseMode(enabled);
    g_saved.relative = enabled;
    return 0;
}

SDL_bool SDLCALL hk_GetRelativeMouseMode() { return sdl2().open() ? g_saved.relative : o_GetRelativeMouseMode(); }

int SDLCALL hk_ShowCursor(int toggle)
{
    if (!sdl2().open())
        return o_ShowCursor(toggle);
    if (toggle != SDL_QUERY)
        g_saved.show_cursor = toggle;
    return g_saved.show_cursor;
}

void SDLCALL hk_SetCursor(SDL_Cursor* cursor)
{
    if (!sdl2().open())
        o_SetCursor(cursor);
    else if (cursor) // null only asks for a redraw
        g_saved.cursor = cursor;
}

Sint16 SDLCALL hk_GameControllerGetAxis(SDL_GameController* gamepad, SDL_GameControllerAxis axis)
{
    return Sint16(sdl2().gamepad_axis(o_GameControllerGetAxis(gamepad, axis)));
}

Uint8 SDLCALL hk_GameControllerGetButton(SDL_GameController* gamepad, SDL_GameControllerButton button)
{
    return sdl2().device_button(gamepad, button, o_GameControllerGetButton(gamepad, button));
}

int SDLCALL hk_GameControllerGetTouchpadFinger(SDL_GameController* gamepad, int touchpad, int finger, Uint8* state, float* x,
                                               float* y, float* pressure)
{
    Uint8 down = 0;
    const int result = o_GameControllerGetTouchpadFinger(gamepad, touchpad, finger, &down, x, y, pressure);
    if (result == 0)
        down = sdl2().device_button(gamepad, 64 + touchpad * 16 + finger, down);
    if (state)
        *state = down;
    if (pressure && !down)
        *pressure = 0.0f;
    return result;
}

Sint16 SDLCALL hk_JoystickGetAxis(SDL_Joystick* joystick, int axis)
{
    return Sint16(sdl2().joystick_axis(joystick, axis, o_JoystickGetAxis(joystick, axis)));
}

int SDLCALL hk_JoystickGetBall(SDL_Joystick* joystick, int ball, int* x, int* y)
{
    const int result = o_JoystickGetBall(joystick, ball, x, y);
    if (result == 0 && sdl2().blocks())
    {
        if (x)
            *x = 0;
        if (y)
            *y = 0;
    }
    return result;
}

Uint8 SDLCALL hk_JoystickGetButton(SDL_Joystick* joystick, int button)
{
    return sdl2().device_button(joystick, button, o_JoystickGetButton(joystick, button));
}

Uint8 SDLCALL hk_JoystickGetHat(SDL_Joystick* joystick, int hat)
{
    return sdl2().joystick_hat(joystick, hat, o_JoystickGetHat(joystick, hat));
}

struct Sdl2 final : Backend
{
    Sdl2()
    {
        name = "SDL2";
        files = { "libSDL2-2.0.so", "libSDL2.so" };
        own_symbol = "SDL_GameControllerOpen_REAL";
    }

    std::span<GotHook> hooks() override
    {
#define X(name) { "SDL_" #name, reinterpret_cast<void*>(hk_##name), reinterpret_cast<void**>(&o_##name) },
        static GotHook list[] = { NS_SDL_EVENT_HOOKS(X) NS_SDL_HOOKS(X) NS_SDL_OPTIONAL_HOOKS(X) };
#undef X
        return list;
    }
    size_t event_hooks() override
    {
#define X(name) +1
        return 0 NS_SDL_EVENT_HOOKS(X);
#undef X
    }
    bool resolve(const std::function<void*(const char*)>& symbol) override
    {
        bool complete = true;
#define X(name) complete &= (p_##name = reinterpret_cast<decltype(p_##name)>(symbol(#name))) != nullptr;
        NS_SDL_FUNCTIONS(X)
#undef X
#define X(name) complete &= o_##name != nullptr;
        NS_SDL_EVENT_HOOKS(X)
        NS_SDL_HOOKS(X)
#undef X
        return complete;
    }
    bool is_wrapper() override
    {
        SDL_version version {};
        p_SDL_GetVersion(&version);
        return version.patch >= 50; // the real one ends before that
    }

    bool has_video() override { return p_SDL_WasInit(SDL_INIT_VIDEO) != 0; }
    void ensure_filter() override
    {
        SDL_EventFilter function = nullptr;
        void* data = nullptr;
        o_GetEventFilter(&function, &data);
        if (function == filter || !p_SDL_WasInit(SDL_INIT_EVENTS))
            return;
        {
            std::lock_guard lock(g_game_filter.mutex);
            g_game_filter.function = function;
            g_game_filter.data = data;
        }
        // SDL2 drops the queue when it gets a filter. Not sdl2-compat, which can't put a text back
        std::vector<SDL_Event> events;
        if (!is_wrapper())
            for (SDL_Event event; o_PeepEvents(&event, 1, SDL_GETEVENT, SDL_FIRSTEVENT, SDL_LASTEVENT) == 1;)
                events.push_back(event);
        o_SetEventFilter(filter, nullptr);
        if (!events.empty())
            o_PeepEvents(events.data(), int(events.size()), SDL_ADDEVENT, 0, 0);
    }
    void wake() override
    {
        SDL_Event event {}; // of type SDL_FIRSTEVENT, which means nothing
        if (o_PeepEvents(&event, 1, SDL_PEEKEVENT, SDL_FIRSTEVENT, SDL_FIRSTEVENT) == 0)
            o_PeepEvents(&event, 1, SDL_ADDEVENT, 0, 0);
    }
    const uint8_t* keyboard_state() override { return o_GetKeyboardState ? o_GetKeyboardState(nullptr) : nullptr; }

    bool window_size(uint32_t window, int& w, int& h) override
    {
        SDL_Window* found = p_SDL_GetWindowFromID(window);
        if (found)
            p_SDL_GetWindowSize(found, &w, &h);
        return found;
    }
    bool mouse_position(uint32_t& window, float& x, float& y) override
    {
        SDL_Window* focus = p_SDL_GetMouseFocus();
        if (!focus)
            return false;
        window = p_SDL_GetWindowID(focus);
        x = float(g_saved.window_x);
        y = float(g_saved.window_y);
        return true;
    }
    int refresh_rate() override
    {
        SDL_Window* window = p_SDL_GetKeyboardFocus();
        const int display = window ? p_SDL_GetWindowDisplayIndex(window) : 0;
        SDL_DisplayMode mode {};
        return p_SDL_GetCurrentDisplayMode(display < 0 ? 0 : display, &mode) == 0 ? mode.refresh_rate : 0;
    }
    void open_menu() override
    {
        g_saved.relative = o_GetRelativeMouseMode();
        if (g_saved.relative)
            o_SetRelativeMouseMode(SDL_FALSE);
        g_saved.cursor = p_SDL_GetCursor();
        g_saved.show_cursor = o_ShowCursor(SDL_QUERY);
        o_GetGlobalMouseState(&g_saved.mouse_x, &g_saved.mouse_y);
        o_GetMouseState(&g_saved.window_x, &g_saved.window_y);
        o_SetCursor(p_SDL_GetDefaultCursor());
        o_ShowCursor(SDL_ENABLE);
    }
    void set_cursor(int shape) override
    {
        SDL_Cursor* const old = m_cursor;
        m_cursor = shape == SDL_SYSTEM_CURSOR_ARROW ? nullptr : p_SDL_CreateSystemCursor(SDL_SystemCursor(shape));
        o_SetCursor(m_cursor ? m_cursor : p_SDL_GetDefaultCursor());
        if (old)
            p_SDL_FreeCursor(old);
    }
    void close_menu() override
    {
        set_cursor(SDL_SYSTEM_CURSOR_ARROW);
        if (g_saved.cursor)
            o_SetCursor(g_saved.cursor);
        o_ShowCursor(g_saved.show_cursor);
        if (g_saved.relative)
            o_SetRelativeMouseMode(SDL_TRUE);
        o_GetRelativeMouseState(nullptr, nullptr); // how far it went in the menu
    }
    bool start_text_input() override
    {
        if (p_SDL_IsTextInputActive())
            return false;
        p_SDL_StartTextInput();
        return true;
    }
    void stop_text_input() override { p_SDL_StopTextInput(); }
    std::string clipboard() override
    {
        char* text = p_SDL_GetClipboardText();
        std::string copy = text ? text : "";
        p_SDL_free(text);
        return copy;
    }
    void set_clipboard(const char* text) override { p_SDL_SetClipboardText(text); }

    void push_axis(bool gamepad, uint32_t device, int axis, int value) override
    {
        SDL_Event event {};
        if (gamepad)
        {
            event.type = SDL_CONTROLLERAXISMOTION;
            event.caxis.which = SDL_JoystickID(device);
            event.caxis.axis = Uint8(axis);
            event.caxis.value = Sint16(value);
        }
        else
        {
            event.type = SDL_JOYAXISMOTION;
            event.jaxis.which = SDL_JoystickID(device);
            event.jaxis.axis = Uint8(axis);
            event.jaxis.value = Sint16(value);
        }
        p_SDL_PushEvent(&event);
    }
    bool axis_value(bool gamepad, uint32_t device, int axis, int& value) override
    {
        if (SDL_GameController* pad = gamepad ? p_SDL_GameControllerFromInstanceID(SDL_JoystickID(device)) : nullptr)
            return value = o_GameControllerGetAxis(pad, SDL_GameControllerAxis(axis)), true;
        if (SDL_Joystick* joystick = gamepad ? nullptr : p_SDL_JoystickFromInstanceID(SDL_JoystickID(device)))
            return value = o_JoystickGetAxis(joystick, axis), true;
        return false;
    }
    bool open_gamepad() override
    {
        if (!p_SDL_WasInit(SDL_INIT_GAMECONTROLLER))
            return false;
        for (int i = 0; i < p_SDL_NumJoysticks() && !g_gamepad; i++)
            if (p_SDL_IsGameController(i))
                g_gamepad = p_SDL_GameControllerOpen(i);
        return g_gamepad;
    }
    void close_gamepad() override
    {
        if (g_gamepad && p_SDL_WasInit(SDL_INIT_GAMECONTROLLER)) // else SDL has closed it
            p_SDL_GameControllerClose(g_gamepad);
        g_gamepad = nullptr;
    }
    bool read_gamepad(GamepadState& state) override
    {
        if (!p_SDL_WasInit(SDL_INIT_GAMECONTROLLER) || !p_SDL_GameControllerGetAttached(g_gamepad))
            return false;
        for (int i = 0; i <= SDL_CONTROLLER_BUTTON_DPAD_RIGHT; i++)
            state.buttons |= uint32_t(o_GameControllerGetButton(g_gamepad, SDL_GameControllerButton(i)) != 0) << i;
        for (int i = 0; i < int(std::size(state.axes)); i++)
            state.axes[i] = o_GameControllerGetAxis(g_gamepad, SDL_GameControllerAxis(i));
        return true;
    }

private:
    SDL_Cursor* m_cursor = nullptr; // the menu's, null for the arrow
};
} // namespace

Input& sdl2()
{
    static Input& input = *new Input(*new Sdl2); // never destroyed, the game may still call while it exits
    return input;
}
} // namespace ns::sdl
