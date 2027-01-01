#pragma once

#include <atomic>
#include <string>

struct ImGuiIO;

// State shared between the game's event thread (SDL hooks) and the thread that presents (overlay).
namespace ns::input
{
struct Event
{
    enum class Type { MousePos, MouseLeave, MouseButton, MouseWheel, Key, Text, Focus, Gamepad } type;
    float x = 0, y = 0; // MousePos: fraction of the window; MouseWheel: steps; Gamepad: how far it is pressed
    int code = 0;       // MouseButton: ImGui button; Key, Gamepad: ImGuiKey
    bool down = false;  // MouseButton, Key, Focus, Gamepad
    int mods = 0;       // Key: ImGuiMod_*
    char text[32] = {};
};

inline std::atomic<bool> menu_visible { false };
// The last known position as a fraction of the window, for the magnifier. Any thread may read it
struct MousePosition
{
    float x = 0.0f, y = 0.0f;
};
inline std::atomic<MousePosition> mouse_position {};
inline std::atomic<bool> want_text { false }; // a text field of the menu has focus
inline std::atomic<int> cursor { 0 };         // the ImGuiMouseCursor the menu wants, the event thread sets it
inline std::atomic<const char*> source { nullptr }; // what feeds the queue, for display
inline std::atomic<bool> has_gamepad { false };       // there is one that controls the menu
inline std::atomic<int> refresh_rate { -1 }; // of the window's display, set when the menu opens. The menu takes it

// Shortcuts as Windows virtual key codes, see keys.hpp. The event thread compares with them.
void set_shortcuts(int menu, int fg, int fps, int fps_cycle);
inline std::atomic<int> shortcut_key { 0 }, fg_shortcut_key { 0 }, fps_shortcut_key { 0 }, fps_cycle_shortcut_key { 0 };
// Set when the shortcut was used, the presenting thread takes them
inline std::atomic<bool> fg_pressed { false }, fps_pressed { false }, fps_cycle_pressed { false };

// While capturing, the next key press is stored instead of being used. Escape cancels, Backspace stores "unbound".
inline std::atomic<bool> capturing_key { false };
inline std::atomic<int> captured_key { 0 }; // 0 when there is nothing new

void push(const Event& event);
void drain(ImGuiIO& io); // call before ImGui::NewFrame, with io.DisplaySize set

// Below, for SDL2 and SDL3: sdl_input.cpp

// Hooks the game's SDL, at best when it has its window
void install_hooks();
// Looks at what was loaded since. Costs next to nothing when that is nothing
void follow_modules();
void on_present(); // the same, and notices when the hooks aren't used
// For a dlsym of the module that contains the address caller: our function in place of SDL's, or null
void* sdl_symbol(void* handle, const char* name, const void* caller);

// The system's clipboard, for the presenting thread. SDL only allows it on the event thread, which gets asked and has a
// moment to answer; empty when it doesn't.
std::string clipboard_text();
void set_clipboard_text(const std::string& text);
} // namespace ns::input
