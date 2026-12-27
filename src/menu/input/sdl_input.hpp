#pragma once

#include "hooks/got_hook.hpp"

#include <array>
#include <atomic>
#include <bitset>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

// What SDL2 and SDL3 have in common. An event filter in the game's SDL feeds the menu and keeps the menu's events from the game,
// however it gets them. The hooks around it do what SDL only allows on the event thread, and answer for the state the
// game asks for. sdl2_hooks.cpp and sdl3_hooks.cpp have the functions and structs of their version.
namespace ns::sdl
{
struct Event
{
    enum class Type
    {
        Other,
        KeyDown, KeyUp, Text, TextEditing,
        MouseMotion, MouseDown, MouseUp, MouseWheel, MouseLeave, FocusGained, FocusLost,
        JoyAxis, JoyBall, JoyHat, JoyDown, JoyUp,
        PadAxis, PadDown, PadUp,
        TouchDown, TouchMotion, TouchUp, // a gamepad's touchpad or a touchscreen
    } type = Type::Other;
    int keycode = 0, scancode = 0, mods = 0; // keys. The numbers are the same in both versions
    bool repeat = false;
    uint32_t window = 0; // mouse
    float x = 0, y = 0;  // mouse: position in window units, or steps of the wheel
    int button = 0;      // mouse
    const char* text = nullptr;
    uint64_t device = 0; // joystick, gamepad or touch device
    int index = 0;       // its axis, hat, button or finger
    int value = 0;       // axis, hat
};

struct GamepadState // with SDL's numbers for buttons and axes, again the same in both
{
    uint32_t buttons = 0;
    int16_t axes[6] = {};
};

// The calls into one version of SDL
struct Backend
{
    const char* name;
    std::array<const char*, 2> files; // how the library's file name starts
    const char* own_symbol;           // SDL's own name of a function that only this version has

    virtual std::span<GotHook> hooks() = 0;
    virtual size_t event_hooks() = 0;              // so many of them, the first ones, are ways to get events
    virtual bool resolve(const std::function<void*(const char*)>& symbol) = 0; // everything else that is called. False when something is missing
    virtual bool is_wrapper() { return false; }    // sdl2-compat, which has SDL3 below it

    virtual bool has_video() = 0;
    virtual void ensure_filter() = 0; // sets the filter that calls Input::on_event, unless it is there
    virtual void wake() = 0;          // ends a wait for events with one that means nothing
    virtual const uint8_t* keyboard_state() = 0;

    virtual bool window_size(uint32_t window, int& w, int& h) = 0;
    virtual bool mouse_position(uint32_t& window, float& x, float& y) = 0;
    virtual int refresh_rate() = 0;
    virtual void open_menu() = 0;  // remembers what the game did with the mouse, and gives it to the menu
    virtual void close_menu() = 0; // and back
    virtual void set_cursor(int shape) = 0; // while the menu is open, one of SDL's system cursors. They have the same numbers
    virtual bool start_text_input() = 0; // false when it was on already
    virtual void stop_text_input() = 0;
    virtual std::string clipboard() = 0;
    virtual void set_clipboard(const char* text) = 0;

    virtual void push_axis(bool gamepad, uint32_t device, int axis, int value) = 0;
    virtual bool axis_value(bool gamepad, uint32_t device, int axis, int& value) = 0;
    virtual bool open_gamepad() = 0; // the first one, for the menu
    virtual void close_gamepad() = 0;
    virtual bool read_gamepad(GamepadState& state) = 0; // false when it is gone

protected:
    ~Backend() = default;
};

constexpr int kScancodes = 512; // in both versions

class Input
{
public:
    explicit Input(Backend& backend) : m_backend(backend) {}

    // For the hooks, on the thread that takes the events
    void begin_events();
    void end_events();
    bool is_event_thread() const { return m_event_thread.load(std::memory_order_relaxed) == std::this_thread::get_id(); }
    std::atomic<bool> waiting { false }; // in one of SDL's functions that wait for an event

    // For the filter, on any thread. True when the event is the menu's
    bool on_event(const Event& event);
    struct Chain // while the filter calls the game's one
    {
        Chain();
        ~Chain();
        bool outer;
    };

    // The game's view. While the menu is open nothing is pressed, and what was pressed in the menu isn't until it is released
    bool blocks() const;
    bool open() const { return m_open; } // the cursor and the relative mode are the menu's
    const uint8_t* keyboard();
    uint32_t mouse_buttons(uint32_t buttons) const { return blocks() ? 0 : buttons & ~m_menu_buttons; }
    int modifiers(int mods) const { return blocks() ? mods & 0xF000 : mods; } // Num, Caps and Scroll Lock stay
    bool device_button(const void* device, int button, bool down);
    int joystick_axis(const void* device, int axis, int value);
    int gamepad_axis(int value) const { return blocks() ? 0 : value; }
    uint8_t joystick_hat(const void* device, int hat, uint8_t value);

    // Finds the functions of the game's SDL and redirects them. Nothing happens when it has none (yet)
    void install(bool search_pointers, bool below_wrapper);
    void on_present();
    void* replacement(void* handle, const char* symbol); // for a dlsym of the game
    Backend& backend() { return m_backend; }
    bool wraps_another() { return m_resolved && m_backend.is_wrapper(); }

    std::string clipboard_text();
    void set_clipboard_text(const std::string& text);

private:
    struct Axis // as the game knows it from events
    {
        bool gamepad;
        uint32_t device;
        int index;
        std::optional<int> seen;
    };
    struct Pressed
    {
        Event::Type type; // of the press
        uint64_t device;
        int index;
        bool operator==(const Pressed&) const = default;
    };
    struct Device // as the game knows it from asking
    {
        const void* handle = nullptr;
        unsigned menu = 0;                 // m_menu_count when it was last asked for
        std::bitset<256> seen, menus, old; // down for the game, pressed in the menu, not asked for since the menu opened
        std::array<std::optional<int16_t>, 32> axes;
    };

    struct Position // as a fraction of the window
    {
        float x, y;
    };
    std::optional<Position> to_position(uint32_t window, float x, float y);
    bool take(const Event& event, std::optional<Position> mouse);
    void sync();
    void release_axes();
    void refresh_axes();
    void refresh_keyboard();
    void update_gamepad();
    void send_gamepad(const GamepadState& state, bool start);
    void serve_clipboard();
    Device& device(const void* handle);
    Axis& axis(bool gamepad, uint64_t device, int index);
    void use_filter_only();
    bool find_library();
    std::vector<uintptr_t> modules_to_skip() const;
    void* symbol(const char* name) const;

    Backend& m_backend;
    std::atomic<bool> m_open { false }; // what the event thread made of input::menu_visible
    std::atomic<bool> m_hooks_used { false };
    std::atomic<std::thread::id> m_event_thread {};
    std::atomic_flag m_syncing {};
    bool m_started_text_input = false, m_has_mouse = false;
    int m_cursor = 0; // as input::cursor
    std::atomic<unsigned> m_menu_count { 0 };

    // Presses the menu took: their releases belong to the menu too, even if it was closed in between. Every other
    // release goes to the game, so nothing it saw going down stays stuck.
    std::mutex m_mutex;
    std::bitset<kScancodes> m_menu_keys;
    std::bitset<kScancodes> m_captured_keys; // became a shortcut with this press, so its release isn't one yet
    std::atomic<uint32_t> m_menu_buttons { 0 };
    uint32_t m_captured_buttons = 0;
    std::vector<Pressed> m_menu_presses; // of gamepads, joysticks and touch
    std::vector<Axis> m_axes;

    std::mutex m_devices_mutex;
    std::array<Device, 32> m_devices;
    size_t m_next_device = 0;

    alignas(8) uint8_t m_keyboard[kScancodes] = {}; // what the game gets for SDL_GetKeyboardState, it keeps the pointer
    std::atomic<bool> m_keyboard_used { false };

    bool m_gamepad_open = false;
    int64_t m_gamepad_time = 0;
    GamepadState m_gamepad, m_gamepad_held; // sent to the menu, down since before it opened

    struct // What the presenting thread wants from the clipboard
    {
        std::mutex mutex;
        std::condition_variable answered;
        std::atomic<bool> pending { false }; // either of the two below
        bool wanted = false;
        std::optional<std::string> set;
        std::string text;
    } m_clipboard;

    void* m_handle = nullptr; // of the library
    bool m_built_in = false;  // the game has it linked statically, the handle is the program's
    bool m_resolved = false, m_filter_only = false, m_below_wrapper = false;
    int m_idle_presents = 0;
    std::atomic<bool> m_installed { false };
    std::vector<GotHook> m_hooks; // those that this version has
    GotScan m_scan, m_event_scan; // of all hooks, and of those that get events
    int m_saved_pointers = 0, m_saved_event_pointers = 0;
};

Input& sdl2();
Input& sdl3();
} // namespace ns::sdl
