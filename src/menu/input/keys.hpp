#pragma once

#include <string>

// The ini has Windows' virtual key codes, SDL2 reports its own. The numbers here are Windows' ones.
namespace ns::keys
{
constexpr int Unbound = -1; // as in OptiScaler

constexpr int VK_XBUTTON1 = 0x05;
constexpr int VK_XBUTTON2 = 0x06;
constexpr int VK_BACK = 0x08;
constexpr int VK_ESCAPE = 0x1B;
constexpr int VK_PRIOR = 0x21; // Page Up
constexpr int VK_NEXT = 0x22;  // Page Down
constexpr int VK_INSERT = 0x2D;

// From SDL_Keysym's sym and scancode, 0 for a key that Windows has no code for
int from_sdl(int keycode, int scancode);
// From SDL's name for a key, which older configs have as ToggleKey. 0 when there is no such key
int from_sdl_name(const std::string& name);
// What Windows calls the key, for the menu
std::string name(int key);
// Whether the pressed key is the configured one, which may be the code for both Shift, Ctrl or Alt keys
bool matches(int configured, int pressed);
} // namespace ns::keys
