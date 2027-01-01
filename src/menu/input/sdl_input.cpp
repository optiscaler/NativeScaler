// Keyboard, mouse and gamepads for games that use SDL as a shared library: linked, or opened with dlopen.

#include "menu/input/sdl_input.hpp"
#include "core/log.hpp"
#include "menu/input/input.hpp"
#include "menu/input/keys.hpp"

#include <SDL2/SDL.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <dlfcn.h>
#include <imgui.h>
#include <iterator>
#include <link.h>
#include <string_view>
#include <utility>

namespace ns::sdl
{
namespace
{
std::atomic<Input*> g_clipboard_input { nullptr }; // the SDL that has the game's window
thread_local bool t_chained = false;               // in a filter that ours has called

ImGuiKey to_imgui_key(int key)
{
    if (key >= SDLK_a && key <= SDLK_z)
        return ImGuiKey(ImGuiKey_A + (key - SDLK_a));
    if (key >= SDLK_0 && key <= SDLK_9)
        return ImGuiKey(ImGuiKey_0 + (key - SDLK_0));
    if (key >= SDLK_F1 && key <= SDLK_F12)
        return ImGuiKey(ImGuiKey_F1 + (key - SDLK_F1));
    if (key >= SDLK_KP_1 && key <= SDLK_KP_9)
        return ImGuiKey(ImGuiKey_Keypad1 + (key - SDLK_KP_1));

    switch (key)
    {
    case SDLK_TAB: return ImGuiKey_Tab;
    case SDLK_LEFT: return ImGuiKey_LeftArrow;
    case SDLK_RIGHT: return ImGuiKey_RightArrow;
    case SDLK_UP: return ImGuiKey_UpArrow;
    case SDLK_DOWN: return ImGuiKey_DownArrow;
    case SDLK_PAGEUP: return ImGuiKey_PageUp;
    case SDLK_PAGEDOWN: return ImGuiKey_PageDown;
    case SDLK_HOME: return ImGuiKey_Home;
    case SDLK_END: return ImGuiKey_End;
    case SDLK_INSERT: return ImGuiKey_Insert;
    case SDLK_DELETE: return ImGuiKey_Delete;
    case SDLK_BACKSPACE: return ImGuiKey_Backspace;
    case SDLK_SPACE: return ImGuiKey_Space;
    case SDLK_RETURN: return ImGuiKey_Enter;
    case SDLK_ESCAPE: return ImGuiKey_Escape;
    case SDLK_QUOTE: return ImGuiKey_Apostrophe;
    case SDLK_COMMA: return ImGuiKey_Comma;
    case SDLK_MINUS: return ImGuiKey_Minus;
    case SDLK_PERIOD: return ImGuiKey_Period;
    case SDLK_SLASH: return ImGuiKey_Slash;
    case SDLK_SEMICOLON: return ImGuiKey_Semicolon;
    case SDLK_EQUALS: return ImGuiKey_Equal;
    case SDLK_LEFTBRACKET: return ImGuiKey_LeftBracket;
    case SDLK_RIGHTBRACKET: return ImGuiKey_RightBracket;
    case SDLK_BACKSLASH: return ImGuiKey_Backslash;
    case SDLK_BACKQUOTE: return ImGuiKey_GraveAccent;
    case SDLK_KP_0: return ImGuiKey_Keypad0;
    case SDLK_KP_PERIOD: return ImGuiKey_KeypadDecimal;
    case SDLK_KP_DIVIDE: return ImGuiKey_KeypadDivide;
    case SDLK_KP_MULTIPLY: return ImGuiKey_KeypadMultiply;
    case SDLK_KP_MINUS: return ImGuiKey_KeypadSubtract;
    case SDLK_KP_PLUS: return ImGuiKey_KeypadAdd;
    case SDLK_KP_ENTER: return ImGuiKey_KeypadEnter;
    case SDLK_LCTRL: return ImGuiKey_LeftCtrl;
    case SDLK_LSHIFT: return ImGuiKey_LeftShift;
    case SDLK_LALT: return ImGuiKey_LeftAlt;
    case SDLK_LGUI: return ImGuiKey_LeftSuper;
    case SDLK_RCTRL: return ImGuiKey_RightCtrl;
    case SDLK_RSHIFT: return ImGuiKey_RightShift;
    case SDLK_RALT: return ImGuiKey_RightAlt;
    case SDLK_RGUI: return ImGuiKey_RightSuper;
    default: return ImGuiKey_None;
    }
}

int to_imgui_mods(int mod)
{
    return ((mod & KMOD_CTRL) ? int(ImGuiMod_Ctrl) : 0) | ((mod & KMOD_SHIFT) ? int(ImGuiMod_Shift) : 0) |
           ((mod & KMOD_ALT) ? int(ImGuiMod_Alt) : 0) | ((mod & KMOD_GUI) ? int(ImGuiMod_Super) : 0);
}

int to_imgui_button(int button)
{
    switch (button)
    {
    case SDL_BUTTON_LEFT: return ImGuiMouseButton_Left;
    case SDL_BUTTON_RIGHT: return ImGuiMouseButton_Right;
    case SDL_BUTTON_MIDDLE: return ImGuiMouseButton_Middle;
    case SDL_BUTTON_X1: return 3;
    case SDL_BUTTON_X2: return 4;
    default: return -1;
    }
}

int to_system_cursor(int cursor)
{
    switch (cursor)
    {
    case ImGuiMouseCursor_TextInput: return SDL_SYSTEM_CURSOR_IBEAM;
    case ImGuiMouseCursor_ResizeAll: return SDL_SYSTEM_CURSOR_SIZEALL;
    case ImGuiMouseCursor_ResizeNS: return SDL_SYSTEM_CURSOR_SIZENS;
    case ImGuiMouseCursor_ResizeEW: return SDL_SYSTEM_CURSOR_SIZEWE;
    case ImGuiMouseCursor_ResizeNESW: return SDL_SYSTEM_CURSOR_SIZENESW;
    case ImGuiMouseCursor_ResizeNWSE: return SDL_SYSTEM_CURSOR_SIZENWSE;
    case ImGuiMouseCursor_Hand: return SDL_SYSTEM_CURSOR_HAND;
    case ImGuiMouseCursor_Wait: return SDL_SYSTEM_CURSOR_WAIT;
    case ImGuiMouseCursor_Progress: return SDL_SYSTEM_CURSOR_WAITARROW;
    case ImGuiMouseCursor_NotAllowed: return SDL_SYSTEM_CURSOR_NO;
    default: return SDL_SYSTEM_CURSOR_ARROW;
    }
}

int to_vk(int button)
{
    return button == SDL_BUTTON_X1 ? keys::VK_XBUTTON1 : button == SDL_BUTTON_X2 ? keys::VK_XBUTTON2 : 0;
}

uint32_t button_bit(int button) { return button >= 1 && button <= 32 ? 1u << (button - 1) : 0; }

// They act when the key is released, as in OptiScaler, where the game gets these keys as well while the menu is closed.
void use_shortcut(int key, bool open)
{
    if (keys::matches(input::fg_shortcut_key, key))
        input::fg_pressed = true;
    if (keys::matches(input::fps_shortcut_key, key))
        input::fps_pressed = true;
    if (keys::matches(input::fps_cycle_shortcut_key, key))
        input::fps_cycle_pressed = true;
    if (keys::matches(input::shortcut_key, key))
        input::menu_visible = !open;
}

void capture_key(int key)
{
    if (key == keys::VK_ESCAPE)
        input::capturing_key = false;
    else if (key != 0)
    {
        input::captured_key = key == keys::VK_BACK ? keys::Unbound : key;
        input::capturing_key = false;
    }
}

// SDL3's text has any length, the queue's events don't
void push_text(const char* text)
{
    std::string_view rest = text ? text : "";
    while (!rest.empty())
    {
        input::Event event { .type = input::Event::Type::Text };
        size_t size = std::min(rest.size(), sizeof(event.text) - 1);
        while (size < rest.size() && size > 0 && (rest[size] & 0xC0) == 0x80) // not in the middle of a character
            size--;
        if (size == 0)
            return; // not UTF-8
        std::memcpy(event.text, rest.data(), size);
        input::push(event);
        rest.remove_prefix(size);
    }
}

int64_t milliseconds()
{
    using namespace std::chrono;
    return duration_cast<std::chrono::milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string_view file_name(std::string_view path) { return path.substr(path.rfind('/') + 1); }

bool is_sdl(std::string_view path)
{
    const auto file = file_name(path);
    return file.starts_with("libSDL2-2.0.so") || file.starts_with("libSDL2.so") || file.starts_with("libSDL3.so");
}

struct Module
{
    std::string path;
    uintptr_t address = 0; // somewhere in it
    std::string needed;    // the SDL it is linked to
};

const void* module_base(const void* address)
{
    Dl_info info {};
    return address && dladdr(address, &info) ? info.dli_fbase : nullptr;
}

std::string_view module_path(const void* address)
{
    Dl_info info {};
    return address && dladdr(address, &info) && info.dli_fname ? info.dli_fname : "";
}

std::vector<Module> loaded_modules()
{
    std::vector<Module> modules;
    dl_iterate_phdr([](dl_phdr_info* info, size_t, void* user) {
        Module module { info->dlpi_name };
        const ElfW(Dyn)* dynamic = nullptr;
        for (int i = 0; i < info->dlpi_phnum; i++)
        {
            const auto& ph = info->dlpi_phdr[i];
            if (ph.p_type == PT_LOAD && !module.address)
                module.address = info->dlpi_addr + ph.p_vaddr;
            if (ph.p_type == PT_DYNAMIC)
                dynamic = reinterpret_cast<const ElfW(Dyn)*>(info->dlpi_addr + ph.p_vaddr);
        }
        const char* strings = nullptr;
        for (auto* d = dynamic; d && d->d_tag != DT_NULL; d++)
            if (d->d_tag == DT_STRTAB) // see got_hook.cpp for the vDSO's
                strings = reinterpret_cast<const char*>(d->d_un.d_ptr < info->dlpi_addr ? d->d_un.d_ptr + info->dlpi_addr : d->d_un.d_ptr);
        for (auto* d = dynamic; strings && d->d_tag != DT_NULL; d++)
            if (d->d_tag == DT_NEEDED && is_sdl(strings + d->d_un.d_val))
                module.needed = file_name(strings + d->d_un.d_val);
        if (module.address)
            static_cast<std::vector<Module>*>(user)->push_back(std::move(module));
        return 0;
    }, &modules);
    return modules;
}
} // namespace

// EVENTS -----------------------------
bool Input::blocks() const { return m_open || input::menu_visible; }

// The mouse is reported in window units, which differ from pixels with HiDPI and when the game renders at a
// resolution other than the window's.
std::optional<Input::Position> Input::to_position(uint32_t window, float x, float y)
{
    int w = 0, h = 0;
    if (!m_backend.window_size(window, w, h) || w <= 0 || h <= 0)
        return std::nullopt;
    return Position { x / float(w), y / float(h) };
}

bool Input::take(const Event& event, std::optional<Position> mouse)
{
    using Type = Event::Type;
    using Menu = input::Event::Type;
    const bool open = blocks();
    const auto scancode = size_t(event.scancode) % kScancodes;
    const Pressed press { event.type == Type::JoyUp ? Type::JoyDown
                          : event.type == Type::PadUp ? Type::PadDown
                          : event.type == Type::TouchUp || event.type == Type::TouchMotion ? Type::TouchDown : event.type,
                          event.device, event.index };
    const auto pressed = std::find(m_menu_presses.begin(), m_menu_presses.end(), press);
    const bool pressed_in_menu = pressed != m_menu_presses.end();

    switch (event.type)
    {
    case Type::KeyDown:
        if (open && input::capturing_key && !event.repeat)
        {
            m_menu_keys.set(scancode);
            m_captured_keys.set(scancode);
            capture_key(keys::from_sdl(event.keycode, event.scancode));
            return true;
        }
        if (!event.repeat)
            m_menu_keys.set(scancode, open);
        if (!open)
            return m_menu_keys.test(scancode); // key repeat of a press the menu took
        if (const auto key = to_imgui_key(event.keycode); m_menu_keys.test(scancode) && key != ImGuiKey_None &&
            !keys::matches(input::shortcut_key, keys::from_sdl(event.keycode, event.scancode)))
            input::push({ .type = Menu::Key, .code = key, .down = true, .mods = to_imgui_mods(event.mods) });
        return true;
    case Type::KeyUp:
    {
        const bool taken = m_menu_keys.test(scancode), captured = m_captured_keys.test(scancode);
        m_menu_keys.reset(scancode);
        m_captured_keys.reset(scancode);
        if (const auto key = to_imgui_key(event.keycode); taken && key != ImGuiKey_None)
            input::push({ .type = Menu::Key, .code = key, .down = false, .mods = to_imgui_mods(event.mods) });
        if (!captured && !input::capturing_key)
            use_shortcut(keys::from_sdl(event.keycode, event.scancode), open);
        return taken;
    }
    case Type::Text:
        if (open)
            push_text(event.text);
        return open;
    case Type::TextEditing: return open;

    case Type::MouseMotion:
        if (open && mouse)
            input::push({ .type = Menu::MousePos, .x = mouse->x, .y = mouse->y });
        return open;
    case Type::MouseDown:
        if (!open)
        {
            m_menu_buttons &= ~button_bit(event.button);
            return false;
        }
        m_menu_buttons |= button_bit(event.button);
        if (const int key = to_vk(event.button); key != 0 && input::capturing_key)
        {
            m_captured_buttons |= button_bit(event.button);
            capture_key(key);
            return true;
        }
        if (mouse)
            input::push({ .type = Menu::MousePos, .x = mouse->x, .y = mouse->y });
        if (const int button = to_imgui_button(event.button); button >= 0)
            input::push({ .type = Menu::MouseButton, .code = button, .down = true });
        return true;
    case Type::MouseUp:
    {
        const uint32_t bit = button_bit(event.button);
        const bool taken = m_menu_buttons & bit, captured = m_captured_buttons & bit;
        m_menu_buttons &= ~bit;
        m_captured_buttons &= ~bit;
        if (const int button = to_imgui_button(event.button); taken && !captured && button >= 0)
            input::push({ .type = Menu::MouseButton, .code = button, .down = false });
        if (!captured && !input::capturing_key)
            use_shortcut(to_vk(event.button), open);
        return taken;
    }
    case Type::MouseWheel:
        if (open)
            input::push({ .type = Menu::MouseWheel, .x = -event.x, .y = event.y });
        return open;
    case Type::MouseLeave: input::push({ .type = Menu::MouseLeave }); return false;
    case Type::FocusGained:
    case Type::FocusLost: input::push({ .type = Menu::Focus, .down = event.type == Type::FocusGained }); return false;

    // The menu reads the gamepad itself, see update_gamepad. Here it is only kept from the game
    case Type::JoyDown:
    case Type::PadDown:
    case Type::TouchDown:
        if (open && !pressed_in_menu)
            m_menu_presses.push_back(press);
        else if (!open && pressed_in_menu)
            m_menu_presses.erase(pressed);
        return open;
    case Type::JoyUp:
    case Type::PadUp:
    case Type::TouchUp:
        if (pressed_in_menu)
            m_menu_presses.erase(pressed);
        return pressed_in_menu;
    case Type::TouchMotion: return open || pressed_in_menu;
    case Type::JoyBall: return open;
    case Type::JoyHat: // one event for four buttons
    {
        auto& hat = axis(false, event.device, 256 + event.index);
        if (event.value == 0)
        {
            if (pressed_in_menu)
                m_menu_presses.erase(pressed);
            return std::exchange(hat.seen, 0).value_or(0) == 0 && (open || pressed_in_menu);
        }
        if (open && !pressed_in_menu)
            m_menu_presses.push_back(press);
        if (open || pressed_in_menu)
            return true;
        hat.seen = event.value;
        return false;
    }
    case Type::JoyAxis:
    case Type::PadAxis:
    {
        // A gamepad comes to rest for the game when the menu opens, see release_axes. The axes of other devices stay where they
        // are, like throttles and pedals in OptiScaler
        auto& known = axis(event.type == Type::PadAxis, event.device, event.index);
        if (open && !(known.gamepad && event.value == 0 && known.seen.value_or(0) != 0))
            return true;
        known.seen = event.value;
        return false;
    }
    case Type::Other: break;
    }
    return false;
}

Input::Axis& Input::axis(bool gamepad, uint64_t device, int index)
{
    for (auto& known : m_axes)
        if (known.gamepad == gamepad && known.device == device && known.index == index)
            return known;
    if (m_axes.size() >= 256) // of devices that are long gone
        m_axes.erase(m_axes.begin());
    return m_axes.emplace_back(Axis { gamepad, uint32_t(device), index, std::nullopt });
}

Input::Chain::Chain() : outer(std::exchange(t_chained, true)) {}
Input::Chain::~Chain() { t_chained = outer; }

bool Input::on_event(const Event& event)
{
    if (t_chained) // sdl2-compat's filter comes after SDL3's, with the same event
        return false;
    if (!m_hooks_used)
        sync(); // the menu's close button may have closed it since the last event
    std::optional<Position> mouse;
    if ((event.type == Event::Type::MouseMotion || event.type == Event::Type::MouseDown) && blocks())
        mouse = to_position(event.window, event.x, event.y);

    bool taken;
    {
        std::lock_guard lock(m_mutex);
        taken = take(event, mouse);
    }
    // The menu's events aren't in the queue, but a wait for one has to end: a game that waits for events and draws on the
    // same thread would never draw again, and the menu with it
    if (taken && (waiting || !m_hooks_used))
        m_backend.wake();
    if (!m_hooks_used) // the game gets its events in a way we don't see, so this has to do for begin_events
    {
        m_event_thread.store(std::this_thread::get_id(), std::memory_order_relaxed);
        sync();
        refresh_keyboard();
        update_gamepad();
    }
    return taken;
}

void Input::begin_events()
{
    m_event_thread.store(std::this_thread::get_id(), std::memory_order_relaxed);
    m_hooks_used = true;
    m_backend.ensure_filter();
    sync();
}

void Input::end_events()
{
    sync();
    update_gamepad();
    // sdl2-compat has the keyboard of the SDL3 below it, and a program may use both
    sdl2().refresh_keyboard();
    sdl3().refresh_keyboard();
}

// Follows input::menu_visible, which the menu's close button changes from the render thread.
void Input::sync()
{
    if (m_syncing.test_and_set())
        return; // from an event that is sent below
    const bool video = m_backend.has_video();
    if (video)
    {
        g_clipboard_input = this;
        if (m_clipboard.pending)
            serve_clipboard();
    }

    const bool visible = input::menu_visible;
    if (visible != m_open)
    {
        if (visible)
        {
            m_menu_count++;
            // With sdl2-compat and a program that also uses the SDL3 below it, there is one cursor for both
            m_has_mouse = video && !(sdl2().wraps_another() && (this == &sdl2() ? sdl3() : sdl2()).open());
            if (m_has_mouse)
            {
                m_backend.open_menu();
                m_cursor = ImGuiMouseCursor_Arrow;
                input::refresh_rate = m_backend.refresh_rate();
                // The magnifier is there at once, not when the mouse has moved
                uint32_t window = 0;
                float x = 0, y = 0;
                if (m_backend.mouse_position(window, x, y))
                    if (const auto mouse = to_position(window, x, y))
                        input::push({ .type = input::Event::Type::MousePos, .x = mouse->x, .y = mouse->y });
            }
            m_open = true;
            release_axes();
        }
        else
        {
            if (std::exchange(m_started_text_input, false))
                m_backend.stop_text_input();
            input::capturing_key = false;
            if (std::exchange(m_has_mouse, false) && video)
                m_backend.close_menu();
            m_open = false;
            refresh_axes();
        }
        LOG_INFO("input: menu %s (%s)", visible ? "opened" : "closed", m_backend.name);
    }

    if (const int cursor = input::cursor; visible && video && m_has_mouse && cursor != m_cursor)
    {
        LOG_DEBUG("input: cursor %d", cursor);
        m_backend.set_cursor(to_system_cursor(cursor));
        m_cursor = cursor;
    }
    if (visible && video && input::want_text && m_backend.start_text_input())
        m_started_text_input = true;
    m_syncing.clear();
}

// A stick that is held when the menu opens would stay there for a game that only knows it from events
void Input::release_axes()
{
    std::vector<Axis> held;
    {
        std::lock_guard lock(m_mutex);
        for (const auto& known : m_axes)
            if (known.gamepad && known.seen.value_or(0) != 0)
                held.push_back(known);
    }
    for (const auto& known : held)
        m_backend.push_axis(true, known.device, known.index, 0);
}

// What moved while the menu was open, there is no other event for an axis that is where it was
void Input::refresh_axes()
{
    std::vector<Axis> axes;
    {
        std::lock_guard lock(m_mutex);
        axes = m_axes;
    }
    for (const auto& known : axes)
    {
        int value = 0;
        if (known.index >= 256 || !m_backend.axis_value(known.gamepad, known.device, known.index, value))
            continue;
        bool changed;
        {
            std::lock_guard lock(m_mutex); // the event of a joystick's axis also makes one for the gamepad's
            changed = axis(known.gamepad, known.device, known.index).seen != value;
        }
        if (changed)
            m_backend.push_axis(known.gamepad, known.device, known.index, value);
    }
}

// STATE -----------------------------
void Input::refresh_keyboard()
{
    if (!m_keyboard_used)
        return;
    if (blocks())
    {
        std::memset(m_keyboard, 0, sizeof(m_keyboard));
        return;
    }
    const uint8_t* real = m_backend.keyboard_state();
    if (!real)
        return;
    std::bitset<kScancodes> menu;
    for (Input* input : { &sdl2(), &sdl3() })
    {
        std::lock_guard lock(input->m_mutex);
        menu |= input->m_menu_keys;
    }
    if (menu.none())
        std::memcpy(m_keyboard, real, sizeof(m_keyboard));
    else
        for (size_t i = 0; i < kScancodes; i++)
            m_keyboard[i] = menu.test(i) ? 0 : real[i];
}

const uint8_t* Input::keyboard()
{
    m_keyboard_used = true;
    refresh_keyboard();
    return m_keyboard;
}

Input::Device& Input::device(const void* handle)
{
    auto it = std::find_if(m_devices.begin(), m_devices.end(), [&](const Device& d) { return d.handle == handle; });
    if (it == m_devices.end())
    {
        it = m_devices.begin() + ptrdiff_t(m_next_device++ % m_devices.size());
        *it = { .handle = handle, .menu = m_menu_count };
    }
    if (it->menu != m_menu_count)
    {
        it->menu = m_menu_count;
        it->old.set();
    }
    return *it;
}

bool Input::device_button(const void* handle, int button, bool down)
{
    if (!handle || button < 0 || button >= 256)
        return down && !blocks();
    const auto i = size_t(button);
    std::lock_guard lock(m_devices_mutex);
    auto& d = device(handle);
    if (!down)
    {
        d.seen.reset(i), d.menus.reset(i), d.old.reset(i);
        return false;
    }
    // Also when the game didn't ask while the menu was open, and does now
    if ((blocks() || d.old.test(i)) && !d.seen.test(i))
        d.menus.set(i);
    d.old.reset(i);
    if (blocks() || d.menus.test(i))
        return false;
    d.seen.set(i);
    return true;
}

uint8_t Input::joystick_hat(const void* handle, int hat, uint8_t value)
{
    uint8_t seen = 0;
    for (int i = 0; i < 4; i++)
        if (device_button(handle, hat < 16 ? 192 + hat * 4 + i : -1, value >> i & 1))
            seen |= uint8_t(1 << i);
    return seen;
}

int Input::joystick_axis(const void* handle, int axis, int value)
{
    if (!handle || axis < 0 || axis >= 32)
        return value;
    std::lock_guard lock(m_devices_mutex);
    auto& last = device(handle).axes[size_t(axis)];
    if (!blocks() || !last)
        last = int16_t(value);
    return *last;
}

// GAMEPAD -----------------------------
// It controls the menu as in OptiScaler, where ImGui reads the first one: the same keys, thresholds and dead zones
void Input::update_gamepad()
{
    if (!m_open)
    {
        if (std::exchange(m_gamepad_open, false))
        {
            m_backend.close_gamepad();
            m_gamepad_held = {};
            send_gamepad({}, false);
            input::has_gamepad = false;
        }
        m_gamepad_time = 0;
        return;
    }
    const auto now = milliseconds();
    if (now - m_gamepad_time < (m_gamepad_open ? 2 : 1000)) // looking for one takes longer
        return;
    m_gamepad_time = now;

    const bool start = !m_gamepad_open;
    if (start)
    {
        m_gamepad_open = m_backend.open_gamepad();
        if (!m_gamepad_open)
            return;
    }
    GamepadState state;
    if (!m_backend.read_gamepad(state))
    {
        m_backend.close_gamepad();
        m_gamepad_open = false;
        state = {};
    }
    input::has_gamepad = m_gamepad_open;
    send_gamepad(state, start);
}

void Input::send_gamepad(const GamepadState& state, bool start)
{
    static constexpr struct { ImGuiKey key; int button; } kButtons[] = {
        { ImGuiKey_GamepadStart, SDL_CONTROLLER_BUTTON_START },
        { ImGuiKey_GamepadBack, SDL_CONTROLLER_BUTTON_BACK },
        { ImGuiKey_GamepadFaceLeft, SDL_CONTROLLER_BUTTON_X },
        { ImGuiKey_GamepadFaceRight, SDL_CONTROLLER_BUTTON_B },
        { ImGuiKey_GamepadFaceUp, SDL_CONTROLLER_BUTTON_Y },
        { ImGuiKey_GamepadFaceDown, SDL_CONTROLLER_BUTTON_A },
        { ImGuiKey_GamepadDpadLeft, SDL_CONTROLLER_BUTTON_DPAD_LEFT },
        { ImGuiKey_GamepadDpadRight, SDL_CONTROLLER_BUTTON_DPAD_RIGHT },
        { ImGuiKey_GamepadDpadUp, SDL_CONTROLLER_BUTTON_DPAD_UP },
        { ImGuiKey_GamepadDpadDown, SDL_CONTROLLER_BUTTON_DPAD_DOWN },
        { ImGuiKey_GamepadL1, SDL_CONTROLLER_BUTTON_LEFTSHOULDER },
        { ImGuiKey_GamepadR1, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER },
        { ImGuiKey_GamepadL3, SDL_CONTROLLER_BUTTON_LEFTSTICK },
        { ImGuiKey_GamepadR3, SDL_CONTROLLER_BUTTON_RIGHTSTICK },
    };
    constexpr float kDeadZone = 7849, kTrigger = 30.0f * 32767.0f / 255.0f; // XInput's
    static constexpr struct { ImGuiKey key; int axis; float from, to; } kAxes[] = {
        { ImGuiKey_GamepadL2, SDL_CONTROLLER_AXIS_TRIGGERLEFT, kTrigger, 32767 },
        { ImGuiKey_GamepadR2, SDL_CONTROLLER_AXIS_TRIGGERRIGHT, kTrigger, 32767 },
        { ImGuiKey_GamepadLStickLeft, SDL_CONTROLLER_AXIS_LEFTX, -kDeadZone, -32768 },
        { ImGuiKey_GamepadLStickRight, SDL_CONTROLLER_AXIS_LEFTX, kDeadZone, 32767 },
        { ImGuiKey_GamepadLStickUp, SDL_CONTROLLER_AXIS_LEFTY, -kDeadZone, -32768 }, // SDL's Y points down
        { ImGuiKey_GamepadLStickDown, SDL_CONTROLLER_AXIS_LEFTY, kDeadZone, 32767 },
        { ImGuiKey_GamepadRStickLeft, SDL_CONTROLLER_AXIS_RIGHTX, -kDeadZone, -32768 },
        { ImGuiKey_GamepadRStickRight, SDL_CONTROLLER_AXIS_RIGHTX, kDeadZone, 32767 },
        { ImGuiKey_GamepadRStickUp, SDL_CONTROLLER_AXIS_RIGHTY, -kDeadZone, -32768 },
        { ImGuiKey_GamepadRStickDown, SDL_CONTROLLER_AXIS_RIGHTY, kDeadZone, 32767 },
    };

    // What is held since before the menu opened was meant for the game
    if (start)
        m_gamepad_held = state;
    GamepadState now = state;
    m_gamepad_held.buttons &= state.buttons;
    now.buttons &= ~m_gamepad_held.buttons;
    for (size_t i = 0; i < std::size(now.axes); i++)
    {
        if (std::abs(int(state.axes[i])) < int(kTrigger))
            m_gamepad_held.axes[i] = 0;
        if (m_gamepad_held.axes[i])
            now.axes[i] = 0;
    }

    for (const auto& [key, button] : kButtons)
        if ((now.buttons ^ m_gamepad.buttons) >> button & 1)
            input::push({ .type = input::Event::Type::Gamepad, .x = float(now.buttons >> button & 1), .code = key,
                          .down = (now.buttons >> button & 1) != 0 });
    for (const auto& [key, axis, from, to] : kAxes)
        if (now.axes[axis] != m_gamepad.axes[axis])
        {
            const float value = (float(now.axes[axis]) - from) / (to - from);
            input::push({ .type = input::Event::Type::Gamepad, .x = std::clamp(value, 0.0f, 1.0f), .code = key,
                          .down = value > 0.1f });
        }
    m_gamepad = now;
}

// CLIPBOARD -----------------------------
void Input::serve_clipboard()
{
    std::lock_guard lock(m_clipboard.mutex);
    m_clipboard.pending = false;
    if (m_clipboard.set)
        m_backend.set_clipboard(m_clipboard.set->c_str());
    m_clipboard.set.reset();
    if (std::exchange(m_clipboard.wanted, false))
    {
        m_clipboard.text = m_backend.clipboard();
        m_clipboard.answered.notify_all();
    }
}

std::string Input::clipboard_text()
{
    if (is_event_thread())
    {
        serve_clipboard(); // what was copied in this frame
        return m_backend.clipboard();
    }

    std::unique_lock lock(m_clipboard.mutex);
    m_clipboard.wanted = true;
    m_clipboard.pending = true;
    // Not for long: the event thread may be waiting for this frame
    const bool answered =
        m_clipboard.answered.wait_for(lock, std::chrono::milliseconds(250), [&] { return !m_clipboard.wanted; });
    m_clipboard.wanted = false;
    return answered ? m_clipboard.text : std::string();
}

void Input::set_clipboard_text(const std::string& text)
{
    std::lock_guard lock(m_clipboard.mutex);
    m_clipboard.set = text;
    m_clipboard.pending = true;
}

// INSTALLATION -----------------------------
// Another library in the process may bring its own copy of SDL. The game's is the one with a window
bool Input::find_library()
{
    if (m_handle)
        return true;
    struct Copy
    {
        std::string path;
        void* handle;
        bool video, global, built_in = false;
    };
    std::vector<Copy> copies;
    const void* global = module_base(dlsym(RTLD_DEFAULT, "SDL_WasInit"));
    for (const auto& module : loaded_modules())
    {
        const auto file = file_name(module.path);
        if (!file.starts_with(m_backend.files[0]) && !file.starts_with(m_backend.files[1]))
            continue;
        void* handle = dlopen(module.path.c_str(), RTLD_NOW | RTLD_NOLOAD); // also finds one opened with RTLD_LOCAL
        const auto was_init = handle ? reinterpret_cast<uint32_t (*)(uint32_t)>(dlsym(handle, "SDL_WasInit")) : nullptr;
        if (was_init)
            copies.push_back({ module.path, handle, was_init(SDL_INIT_VIDEO) != 0,
                               module_base(reinterpret_cast<void*>(was_init)) == global });
    }
    // Linked into the game (BeamNG.drive). Its calls go through SDL's table of functions, which lets SDL be replaced by a newer
    // library. When the game exports its symbols, there are the functions that call through the table and SDL's own, which are in
    // it. Those are the originals here, and the table is found like any other saved pointers to them.
    if (void* program = dlopen(nullptr, RTLD_NOW))
    {
        const auto was_init = dlsym(program, m_backend.own_symbol)
                                  ? reinterpret_cast<uint32_t (*)(uint32_t)>(dlsym(program, "SDL_WasInit_REAL")) : nullptr;
        if (was_init)
            copies.push_back({ "built into the game", program, was_init(SDL_INIT_VIDEO) != 0,
                               module_base(reinterpret_cast<void*>(was_init)) == global, true });
        else
            dlclose(program);
    }
    if (copies.empty())
        return false;
    auto chosen = std::find_if(copies.begin(), copies.end(), [](const Copy& copy) { return copy.video; });
    if (chosen == copies.end())
        chosen = std::find_if(copies.begin(), copies.end(), [](const Copy& copy) { return copy.global; });
    if (chosen == copies.end())
        chosen = copies.begin();
    m_handle = chosen->handle;
    m_built_in = chosen->built_in;
    for (const auto& copy : copies)
        if (copy.handle != m_handle)
            dlclose(copy.handle);
    LOG_INFO("input: %s is %s%s", m_backend.name, chosen->path.c_str(),
             copies.size() > 1 ? ", there are others in the process" : "");
    return true;
}

void* Input::symbol(const char* name) const
{
    if (m_built_in)
        return dlsym(m_handle, (std::string(name) + "_REAL").c_str());
    void* own = dlsym(m_handle, name);
    // An interposer's, if there is one. SDL2 and SDL3 have the same names, so ours has to be the one that would be found
    if (module_base(dlsym(RTLD_DEFAULT, "SDL_WasInit")) == module_base(dlsym(m_handle, "SDL_WasInit")))
        if (void* global = own ? dlsym(RTLD_DEFAULT, name) : nullptr)
            return global;
    return own;
}

// SDL itself, which includes sdl2-compat's table of SDL3's functions: the game's calls come to the outer library, and would
// come by a second time. And whoever has the other version or another copy: the names are the same
std::vector<uintptr_t> Input::modules_to_skip() const
{
    const auto base_of = [](void* handle) { return module_base(dlsym(handle, "SDL_WasInit")); };
    const void* own = base_of(m_handle);
    const void* global = base_of(RTLD_DEFAULT);
    std::vector<uintptr_t> skip;
    for (const auto& module : loaded_modules())
    {
        bool ours = !is_sdl(module.path) && (module.needed.empty() || module.needed.starts_with(m_backend.files[0]) ||
                                             module.needed.starts_with(m_backend.files[1]));
        if (ours && global)
            ours = global == own; // it comes before a module's own libraries
        else if (ours && !module.needed.empty())
            if (void* handle = dlopen(module.path.c_str(), RTLD_LAZY | RTLD_NOLOAD))
            {
                ours = base_of(handle) == own;
                dlclose(handle);
            }
        if (!ours)
            skip.push_back(module.address);
    }
    for (const auto& hook : m_hooks) // an interposer's call to the original would come back to it
        skip.push_back(reinterpret_cast<uintptr_t>(*hook.original));
    return skip;
}

void Input::install(bool search_pointers, bool below_wrapper)
{
    const bool first = !m_resolved;
    if (!find_library())
        return;
    if (first)
    {
        for (const auto& hook : m_backend.hooks())
            if ((*hook.original = symbol(hook.symbol)))
                m_hooks.push_back(hook);
        if (!m_backend.resolve([this](const char* name) { return symbol(name); }))
        {
            LOG_WARN("input: this %s doesn't have all functions, it is not hooked", m_backend.name);
            m_hooks.clear();
            return;
        }
        m_resolved = true;
    }

    const auto skip = modules_to_skip();
    const auto hooks = std::span<const GotHook>(m_hooks);
    const auto event_hooks = hooks.first(m_backend.event_hooks());
    m_scan.excluded = m_event_scan.excluded = skip;
    install_got_hooks(hooks, m_scan);
    install_got_hooks(event_hooks, m_event_scan);

    // Engines open SDL themselves and keep its functions in a table, which is filled before they create an instance
    if (first || search_pointers)
    {
        // A pointer says itself whose it is
        std::vector<uintptr_t> excluded;
        for (const auto& module : loaded_modules())
            if (is_sdl(module.path))
                excluded.push_back(module.address);
        if (!m_built_in) // else its table of functions is what we are looking for
            for (const auto& hook : hooks)
                excluded.push_back(reinterpret_cast<uintptr_t>(*hook.original));

        const auto search = [&](std::span<const GotHook> some) {
            std::vector<SavedPointer> pointers;
            for (const auto& hook : some)
            {
                // The game has SDL's own function or an interposer's, depending on how it looked it up
                void* own = dlsym(m_handle, hook.symbol);
                pointers.push_back({ hook.symbol, *hook.original, hook.replacement });
                if (own != *hook.original)
                    pointers.push_back({ hook.symbol, own, hook.replacement });
            }
            return replace_saved_pointers(pointers, excluded);
        };
        const int found = search(event_hooks);
        m_saved_event_pointers += found;
        m_saved_pointers += found + search(hooks.subspan(event_hooks.size()));

        // The array of keys is asked for once and then read all the time
        const uint8_t* real = m_backend.keyboard_state();
        const SavedPointer array[] = { { "the state of the keyboard", real, m_keyboard } };
        if (real && !(below_wrapper && real == sdl2().m_backend.keyboard_state()))
            if (const int found_arrays = replace_saved_pointers(array, excluded); found_arrays > 0)
            {
                m_saved_pointers += found_arrays;
                keyboard();
            }
        LOG_INFO("input: %s hooked, %d import slots, %d saved pointers", m_backend.name, m_scan.slots, m_saved_pointers);
    }
    m_installed = true;

    m_below_wrapper = below_wrapper;
    if (m_event_scan.slots + m_saved_event_pointers == 0)
        use_filter_only();
    else if (m_backend.has_video())
        input::source = m_backend.name;
}

// SDL3's main callbacks get their events inside of SDL, and pointers on the heap aren't found
void Input::use_filter_only()
{
    if (m_hooks_used || m_below_wrapper || !m_backend.has_video())
        return;
    if (!std::exchange(m_filter_only, true))
        LOG_INFO("input: how the game gets %s's events wasn't found, only the event filter is used", m_backend.name);
    m_backend.ensure_filter();
    input::source = m_backend.name;
}

void Input::on_present()
{
    // What was found may belong to a library that never gets events, while the game itself does it in another way
    if (m_installed && !m_hooks_used && !m_filter_only && ++m_idle_presents >= 100)
    {
        m_idle_presents = 0;
        use_filter_only();
    }
}

void* Input::replacement(void* handle, const char* name)
{
    if (!m_installed)
        return nullptr;
    for (const auto& hook : m_hooks)
        if (std::strcmp(hook.symbol, name) == 0)
        {
            void* real = dlsym(handle, name);
            return real && (real == *hook.original || real == dlsym(m_handle, name)) ? hook.replacement : nullptr;
        }
    return nullptr;
}
} // namespace ns::sdl

namespace ns::input
{
namespace
{
std::mutex g_install_mutex;
GotScan g_modules; // only its counters are used

void install_locked(bool search_pointers)
{
    dl_iterate_phdr([](dl_phdr_info* info, size_t, void*) {
        g_modules.adds = info->dlpi_adds;
        g_modules.subs = info->dlpi_subs;
        return 1;
    }, nullptr);
    sdl::sdl2().install(search_pointers, false);
    sdl::sdl3().install(search_pointers, sdl::sdl2().wraps_another());
}
} // namespace

void install_hooks()
{
    std::lock_guard lock(g_install_mutex);
    install_locked(true);
    if (!source)
        LOG_WARN("input: the game has no SDL that can be hooked, the menu can't be opened");
}

void follow_modules()
{
    // Never wait here: this may run in a constructor, with the dynamic linker's lock held
    const std::unique_lock lock(g_install_mutex, std::try_to_lock);
    if (lock && modules_changed(g_modules))
        install_locked(false);
}

void on_present()
{
    follow_modules();
    const std::unique_lock lock(g_install_mutex, std::try_to_lock);
    if (!lock)
        return;
    sdl::sdl2().on_present();
    sdl::sdl3().on_present();
}

void* sdl_symbol(void* handle, const char* name, const void* caller)
{
    if (!name || std::strncmp(name, "SDL_", 4) != 0 || handle == RTLD_NEXT || sdl::is_sdl(sdl::module_path(caller)))
        return nullptr;
    follow_modules(); // it may have been loaded a moment ago
    void* ours = sdl::sdl2().replacement(handle, name);
    return ours ? ours : sdl::sdl3().replacement(handle, name);
}

std::string clipboard_text()
{
    auto* sdl = sdl::g_clipboard_input.load();
    return sdl ? sdl->clipboard_text() : std::string();
}

void set_clipboard_text(const std::string& text)
{
    if (auto* sdl = sdl::g_clipboard_input.load())
        sdl->set_clipboard_text(text);
}
} // namespace ns::input
