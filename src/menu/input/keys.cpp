#include "menu/input/keys.hpp"

#include <SDL2/SDL_scancode.h>

#include <strings.h>

namespace ns::keys
{
namespace
{
struct Key
{
    int vk;
    int scancode;
    const char* name;     // GetKeyNameText with an English layout, what OptiScaler shows
    const char* sdl_name; // when it is another one
};

// Letters and digits are their own codes, F keys and the keypad's digits follow each other: see below
constexpr Key kKeys[] = {
    { 0x08, SDL_SCANCODE_BACKSPACE, "Backspace", nullptr },
    { 0x09, SDL_SCANCODE_TAB, "Tab", nullptr },
    { 0x0D, SDL_SCANCODE_RETURN, "Enter", "Return" },
    { 0x0D, SDL_SCANCODE_KP_ENTER, "Enter", "Keypad Enter" },
    { 0x13, SDL_SCANCODE_PAUSE, "Pause", nullptr },
    { 0x14, SDL_SCANCODE_CAPSLOCK, "Caps Lock", "CapsLock" },
    { 0x1B, SDL_SCANCODE_ESCAPE, "Esc", "Escape" },
    { 0x20, SDL_SCANCODE_SPACE, "Space", nullptr },
    { 0x21, SDL_SCANCODE_PAGEUP, "Page Up", "PageUp" },
    { 0x22, SDL_SCANCODE_PAGEDOWN, "Page Down", "PageDown" },
    { 0x23, SDL_SCANCODE_END, "End", nullptr },
    { 0x24, SDL_SCANCODE_HOME, "Home", nullptr },
    { 0x25, SDL_SCANCODE_LEFT, "Left", nullptr },
    { 0x26, SDL_SCANCODE_UP, "Up", nullptr },
    { 0x27, SDL_SCANCODE_RIGHT, "Right", nullptr },
    { 0x28, SDL_SCANCODE_DOWN, "Down", nullptr },
    { 0x2C, SDL_SCANCODE_PRINTSCREEN, "Prnt Scrn", "PrintScreen" },
    { 0x2D, SDL_SCANCODE_INSERT, "Insert", nullptr },
    { 0x2E, SDL_SCANCODE_DELETE, "Delete", nullptr },
    { 0x5B, SDL_SCANCODE_LGUI, "Left Windows", "Left GUI" },
    { 0x5C, SDL_SCANCODE_RGUI, "Right Windows", "Right GUI" },
    { 0x5D, SDL_SCANCODE_APPLICATION, "Application", nullptr },
    { 0x60, SDL_SCANCODE_KP_0, "Num 0", "Keypad 0" },
    { 0x6A, SDL_SCANCODE_KP_MULTIPLY, "Num *", "Keypad *" },
    { 0x6B, SDL_SCANCODE_KP_PLUS, "Num +", "Keypad +" },
    { 0x6D, SDL_SCANCODE_KP_MINUS, "Num -", "Keypad -" },
    { 0x6E, SDL_SCANCODE_KP_PERIOD, "Num Del", "Keypad ." },
    { 0x6F, SDL_SCANCODE_KP_DIVIDE, "Num /", "Keypad /" },
    { 0x90, SDL_SCANCODE_NUMLOCKCLEAR, "Num Lock", "Numlock" },
    { 0x91, SDL_SCANCODE_SCROLLLOCK, "Scroll Lock", "ScrollLock" },
    // The first three are never reported by themselves, a config may have them
    { 0x10, SDL_SCANCODE_UNKNOWN, "Shift", nullptr },
    { 0x11, SDL_SCANCODE_UNKNOWN, "Ctrl", nullptr },
    { 0x12, SDL_SCANCODE_UNKNOWN, "Alt", nullptr },
    { 0xA0, SDL_SCANCODE_LSHIFT, "Shift", "Left Shift" },
    { 0xA1, SDL_SCANCODE_RSHIFT, "Right Shift", nullptr },
    { 0xA2, SDL_SCANCODE_LCTRL, "Ctrl", "Left Ctrl" },
    { 0xA3, SDL_SCANCODE_RCTRL, "Right Ctrl", nullptr },
    { 0xA4, SDL_SCANCODE_LALT, "Alt", "Left Alt" },
    { 0xA5, SDL_SCANCODE_RALT, "Right Alt", nullptr },
    // Windows moves these around with the layout, here they stay where a US keyboard has them
    { 0xBA, SDL_SCANCODE_SEMICOLON, ";", nullptr },
    { 0xBB, SDL_SCANCODE_EQUALS, "=", nullptr },
    { 0xBC, SDL_SCANCODE_COMMA, ",", nullptr },
    { 0xBD, SDL_SCANCODE_MINUS, "-", nullptr },
    { 0xBE, SDL_SCANCODE_PERIOD, ".", nullptr },
    { 0xBF, SDL_SCANCODE_SLASH, "/", nullptr },
    { 0xC0, SDL_SCANCODE_GRAVE, "`", nullptr },
    { 0xDB, SDL_SCANCODE_LEFTBRACKET, "[", nullptr },
    { 0xDC, SDL_SCANCODE_BACKSLASH, "\\", nullptr },
    { 0xDD, SDL_SCANCODE_RIGHTBRACKET, "]", nullptr },
    { 0xDE, SDL_SCANCODE_APOSTROPHE, "'", nullptr },
    { 0xE2, SDL_SCANCODE_NONUSBACKSLASH, "\\", nullptr },
};
} // namespace

int from_sdl(int keycode, int scancode)
{
    // Letters follow the layout, unless it has none of the Latin ones
    if (keycode >= 'a' && keycode <= 'z')
        return keycode - 'a' + 'A';
    if (scancode >= SDL_SCANCODE_A && scancode <= SDL_SCANCODE_Z)
        return scancode - SDL_SCANCODE_A + 'A';
    if (scancode == SDL_SCANCODE_0)
        return '0';
    if (scancode >= SDL_SCANCODE_1 && scancode <= SDL_SCANCODE_9)
        return scancode - SDL_SCANCODE_1 + '1';
    if (scancode >= SDL_SCANCODE_F1 && scancode <= SDL_SCANCODE_F12)
        return scancode - SDL_SCANCODE_F1 + 0x70;
    if (scancode >= SDL_SCANCODE_F13 && scancode <= SDL_SCANCODE_F24)
        return scancode - SDL_SCANCODE_F13 + 0x7C;
    if (scancode >= SDL_SCANCODE_KP_1 && scancode <= SDL_SCANCODE_KP_9)
        return scancode - SDL_SCANCODE_KP_1 + 0x61;
    for (const auto& key : kKeys)
        if (key.scancode == scancode && scancode != SDL_SCANCODE_UNKNOWN)
            return key.vk;
    return 0;
}

int from_sdl_name(const std::string& name)
{
    if (name.size() == 1 && ((name[0] >= '0' && name[0] <= '9') || (name[0] >= 'A' && name[0] <= 'Z')))
        return name[0];
    if (name.size() == 1 && name[0] >= 'a' && name[0] <= 'z')
        return name[0] - 'a' + 'A';
    for (int i = 1; i <= 24; i++)
        if (strcasecmp(name.c_str(), ("F" + std::to_string(i)).c_str()) == 0)
            return 0x70 + i - 1;
    for (int i = 1; i <= 9; i++)
        if (strcasecmp(name.c_str(), ("Keypad " + std::to_string(i)).c_str()) == 0)
            return 0x60 + i;
    for (const auto& key : kKeys)
        if (key.scancode != SDL_SCANCODE_UNKNOWN &&
            strcasecmp(name.c_str(), key.sdl_name ? key.sdl_name : key.name) == 0)
            return key.vk;
    return 0;
}

std::string name(int key)
{
    if (key == Unbound)
        return "Unbound";
    if ((key >= '0' && key <= '9') || (key >= 'A' && key <= 'Z'))
        return std::string(1, char(key));
    if (key >= 0x70 && key <= 0x87)
        return "F" + std::to_string(key - 0x70 + 1);
    if (key >= 0x61 && key <= 0x69)
        return "Num " + std::to_string(key - 0x60);
    for (const auto& entry : kKeys)
        if (entry.vk == key)
            return entry.name;
    return "Unknown"; // the mouse buttons too, as on Windows
}

bool matches(int configured, int pressed)
{
    if (configured <= 0 || pressed <= 0)
        return false;
    if (configured >= 0x10 && configured <= 0x12)
        return pressed == 0xA0 + (configured - 0x10) * 2 || pressed == 0xA1 + (configured - 0x10) * 2;
    return configured == pressed;
}
} // namespace ns::keys
