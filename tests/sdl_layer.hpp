#pragma once

// testapp.cpp is written for SDL2. This makes the same source work with SDL3 (TESTAPP_SDL3), and with a library that is opened
// with dlopen instead of linked (TESTAPP_SDL_DLOPEN). Everything the test application calls is in the list below.

#ifdef TESTAPP_SDL3
#define SDL_ENABLE_OLD_NAMES // SDL_KEYDOWN and the like
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#define SDL_FIRSTEVENT SDL_EVENT_FIRST
#define SDL_LASTEVENT SDL_EVENT_LAST
#define SDL_USEREVENT SDL_EVENT_USER
#define SDL_FUNCTIONS_OF_VERSION(X)                                                                                  \
    X(GetWindowRelativeMouseMode) X(SetWindowRelativeMouseMode) X(ShowCursor) X(HideCursor) X(CursorVisible)         \
    X(GetGamepadAxis) X(GetGamepadButton) X(GetGamepadJoystick) X(OpenGamepad) X(AttachVirtualJoystick)              \
    X(SetJoystickVirtualAxis) X(SetJoystickVirtualButton) X(SetJoystickVirtualHat) X(GetJoystickAxis)                \
    X(GetJoystickButton) X(GetJoystickHat) X(UpdateGamepads) X(GetJoystickID)
#else
#include <SDL2/SDL.h>
#include <SDL2/SDL_vulkan.h>
#define SDL_FUNCTIONS_OF_VERSION(X)                                                                                  \
    X(GetRelativeMouseMode) X(SetRelativeMouseMode) X(ShowCursor) X(GameControllerGetAxis) X(GameControllerGetButton) \
    X(GameControllerGetJoystick) X(GameControllerOpen) X(JoystickAttachVirtualEx) X(JoystickSetVirtualAxis)          \
    X(JoystickSetVirtualButton) X(JoystickSetVirtualHat) X(JoystickGetAxis) X(JoystickGetButton) X(JoystickGetHat)   \
    X(GameControllerUpdate) X(JoystickInstanceID)
#endif

#define SDL_FUNCTIONS(X)                                                                                             \
    X(AddEventWatch) X(CreateWindow) X(DestroyWindow) X(GetClipboardText) X(SetClipboardText)                        \
    X(GetCurrentVideoDriver) X(GetGlobalMouseState)                                                                  \
    X(GetKeyFromName) X(GetKeyboardState) X(GetMouseState) X(GetScancodeFromKey) X(GetWindowID) X(GetWindowSize)     \
    X(Init) X(PeepEvents) X(PollEvent) X(PumpEvents) X(PushEvent) X(Quit) X(SetEventFilter) X(GetEventFilter)        \
    X(SetHint) X(SetWindowSize) X(Vulkan_CreateSurface) X(Vulkan_GetInstanceExtensions) X(WaitEvent)                 \
    X(WaitEventTimeout) SDL_FUNCTIONS_OF_VERSION(X)

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <string>
#include <type_traits>
#include <vector>

namespace sdlx
{
#ifdef TESTAPP_SDL3
constexpr const char* kLibrary = "libSDL3.so.0";
#else
constexpr const char* kLibrary = "libSDL2-2.0.so.0";
#endif

// Where the functions are. In static storage the layer finds them by their addresses, on the heap it doesn't
struct Functions
{
#define X(name) decltype(&::SDL_##name) name;
    SDL_FUNCTIONS(X)
#undef X
};
template <typename T> T direct(const char* name) // from SDL itself, unless the layer is there already
{
    static void* library = dlopen(kLibrary, RTLD_NOW | RTLD_LOCAL);
    void* symbol = library ? dlsym(library, name) : nullptr;
    if (!symbol)
        std::printf("FAIL no %s\n", name), std::exit(2);
    return reinterpret_cast<T>(symbol);
}
inline void load(Functions& functions)
{
#define X(name) functions.name = direct<decltype(functions.name)>("SDL_" #name);
    SDL_FUNCTIONS(X)
#undef X
}
// Past the layer: looked up before it is there, and on the heap
inline Functions* real = [] {
    auto* functions = new Functions;
    load(*functions);
    return functions;
}();
} // namespace sdlx

#ifdef TESTAPP_SDL_DLOPEN
inline sdlx::Functions sdl_static;
inline sdlx::Functions* sdl_functions = &sdl_static;
#undef SDL_CreateWindow
#define SDL_AddEventWatch sdl_functions->AddEventWatch
#define SDL_CreateWindow sdl_functions->CreateWindow
#define SDL_DestroyWindow sdl_functions->DestroyWindow
#define SDL_GetCurrentVideoDriver sdl_functions->GetCurrentVideoDriver
#define SDL_GetGlobalMouseState sdl_functions->GetGlobalMouseState
#define SDL_GetKeyFromName sdl_functions->GetKeyFromName
#define SDL_GetKeyboardState sdl_functions->GetKeyboardState
#define SDL_GetMouseState sdl_functions->GetMouseState
#define SDL_GetScancodeFromKey sdl_functions->GetScancodeFromKey
#define SDL_GetWindowID sdl_functions->GetWindowID
#define SDL_GetWindowSize sdl_functions->GetWindowSize
#define SDL_Init sdl_functions->Init
#define SDL_PeepEvents sdl_functions->PeepEvents
#define SDL_PollEvent sdl_functions->PollEvent
#define SDL_PumpEvents sdl_functions->PumpEvents
#define SDL_PushEvent sdl_functions->PushEvent
#define SDL_Quit sdl_functions->Quit
#define SDL_SetEventFilter sdl_functions->SetEventFilter
#define SDL_GetEventFilter sdl_functions->GetEventFilter
#define SDL_SetHint sdl_functions->SetHint
#define SDL_SetWindowSize sdl_functions->SetWindowSize
#define SDL_Vulkan_CreateSurface sdl_functions->Vulkan_CreateSurface
#define SDL_Vulkan_GetInstanceExtensions sdl_functions->Vulkan_GetInstanceExtensions
#define SDL_WaitEvent sdl_functions->WaitEvent
#define SDL_WaitEventTimeout sdl_functions->WaitEventTimeout
#define SDL_ShowCursor sdl_functions->ShowCursor
#ifdef TESTAPP_SDL3
#define SDL_GetWindowRelativeMouseMode sdl_functions->GetWindowRelativeMouseMode
#define SDL_SetWindowRelativeMouseMode sdl_functions->SetWindowRelativeMouseMode
#define SDL_HideCursor sdl_functions->HideCursor
#define SDL_CursorVisible sdl_functions->CursorVisible
#define SDL_GetGamepadAxis sdl_functions->GetGamepadAxis
#define SDL_GetGamepadButton sdl_functions->GetGamepadButton
#define SDL_GetGamepadJoystick sdl_functions->GetGamepadJoystick
#define SDL_OpenGamepad sdl_functions->OpenGamepad
#define SDL_AttachVirtualJoystick sdl_functions->AttachVirtualJoystick
#define SDL_SetJoystickVirtualAxis sdl_functions->SetJoystickVirtualAxis
#define SDL_SetJoystickVirtualButton sdl_functions->SetJoystickVirtualButton
#define SDL_SetJoystickVirtualHat sdl_functions->SetJoystickVirtualHat
#define SDL_GetJoystickAxis sdl_functions->GetJoystickAxis
#define SDL_GetJoystickButton sdl_functions->GetJoystickButton
#define SDL_GetJoystickHat sdl_functions->GetJoystickHat
#define SDL_UpdateGamepads sdl_functions->UpdateGamepads
#define SDL_GetJoystickID sdl_functions->GetJoystickID
#else
#define SDL_GetRelativeMouseMode sdl_functions->GetRelativeMouseMode
#define SDL_SetRelativeMouseMode sdl_functions->SetRelativeMouseMode
#define SDL_GameControllerGetAxis sdl_functions->GameControllerGetAxis
#define SDL_GameControllerGetButton sdl_functions->GameControllerGetButton
#define SDL_GameControllerGetJoystick sdl_functions->GameControllerGetJoystick
#define SDL_GameControllerOpen sdl_functions->GameControllerOpen
#define SDL_JoystickAttachVirtualEx sdl_functions->JoystickAttachVirtualEx
#define SDL_JoystickSetVirtualAxis sdl_functions->JoystickSetVirtualAxis
#define SDL_JoystickSetVirtualButton sdl_functions->JoystickSetVirtualButton
#define SDL_JoystickSetVirtualHat sdl_functions->JoystickSetVirtualHat
#define SDL_JoystickGetAxis sdl_functions->JoystickGetAxis
#define SDL_JoystickGetButton sdl_functions->JoystickGetButton
#define SDL_JoystickGetHat sdl_functions->JoystickGetHat
#define SDL_GameControllerUpdate sdl_functions->GameControllerUpdate
#define SDL_JoystickInstanceID sdl_functions->JoystickInstanceID
#endif
#endif

namespace sdlx
{
// Before anything else. The game's own table is only there with TESTAPP_SDL_DLOPEN
inline void load_library([[maybe_unused]] bool on_heap)
{
#ifdef TESTAPP_SDL_DLOPEN
    if (on_heap)
        sdl_functions = new Functions;
    load(*sdl_functions);
#endif
}

#ifdef TESTAPP_SDL3
inline bool init() { return SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD); }
inline SDL_Window* create_window(int width, int height, bool resizable, bool hidden)
{
    return SDL_CreateWindow("NativeScaler test", width, height,
                            SDL_WINDOW_VULKAN | (resizable ? SDL_WINDOW_RESIZABLE : 0) | (hidden ? SDL_WINDOW_HIDDEN : 0));
}
inline std::vector<const char*> vulkan_extensions(SDL_Window*)
{
    Uint32 count = 0;
    const char* const* names = SDL_Vulkan_GetInstanceExtensions(&count);
    return { names, names + count };
}
inline bool create_surface(SDL_Window* window, VkInstance instance, VkSurfaceKHR* surface)
{
    return SDL_Vulkan_CreateSurface(window, instance, nullptr, surface);
}
inline SDL_Event key(const std::string& name, bool down)
{
    SDL_Event e {};
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    e.key.windowID = 77;
    e.key.down = down;
    e.key.key = SDL_GetKeyFromName(name.c_str());
    e.key.scancode = SDL_GetScancodeFromKey(e.key.key, nullptr);
    return e;
}
inline int scancode(const SDL_Event& e) { return e.key.scancode; }
inline void set_ctrl(SDL_Event& e) { e.key.mod = SDL_KMOD_LCTRL; }
inline void set_down(SDL_Event& e, bool down) { e.button.down = down; }
inline void set_text(SDL_Event& e, const char* text) { e.text.text = text; }
inline void set_relative(SDL_Window* window, bool on) { SDL_SetWindowRelativeMouseMode(window, on); }
inline bool really_relative(SDL_Window* window)
{
    return real->GetWindowRelativeMouseMode(window);
}
inline bool game_relative(SDL_Window* window) { return SDL_GetWindowRelativeMouseMode(window); }
inline void show_cursor(bool show) { show ? SDL_ShowCursor() : SDL_HideCursor(); }
inline bool really_visible() { return real->CursorVisible(); }
inline bool game_visible() { return SDL_CursorVisible(); }

using Pad = SDL_Gamepad;
using Stick = SDL_Joystick;
inline Pad* attach_pad()
{
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.nhats = 1;
    const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    return id ? SDL_OpenGamepad(id) : nullptr;
}
inline Stick* stick_of(Pad* pad) { return SDL_GetGamepadJoystick(pad); }
inline void set_button(Stick* s, int button, bool down) { SDL_SetJoystickVirtualButton(s, button, down); }
inline void set_axis(Stick* s, int axis, int value) { SDL_SetJoystickVirtualAxis(s, axis, Sint16(value)); }
inline void set_hat(Stick* s, int value) { SDL_SetJoystickVirtualHat(s, 0, Uint8(value)); }
inline bool pad_button(Pad* p, int button) { return SDL_GetGamepadButton(p, SDL_GamepadButton(button)); }
inline int pad_axis(Pad* p, int axis) { return SDL_GetGamepadAxis(p, SDL_GamepadAxis(axis)); }
inline bool stick_button(Stick* s, int button) { return SDL_GetJoystickButton(s, button); }
inline int stick_axis(Stick* s, int axis) { return SDL_GetJoystickAxis(s, axis); }
inline int stick_hat(Stick* s) { return SDL_GetJoystickHat(s, 0); }
#define SDLX_PAD_AXIS(e) (e).gaxis
#define SDLX_PAD_BUTTON(e) (e).gbutton
#define SDLX_FILTER_RESULT bool
#else
inline bool init() { return SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) == 0; }
inline SDL_Window* create_window(int width, int height, bool resizable, bool hidden)
{
    return SDL_CreateWindow("NativeScaler test", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, width, height,
                            SDL_WINDOW_VULKAN | (resizable ? SDL_WINDOW_RESIZABLE : 0) | (hidden ? SDL_WINDOW_HIDDEN : 0));
}
inline std::vector<const char*> vulkan_extensions(SDL_Window* window)
{
    unsigned count = 0;
    SDL_Vulkan_GetInstanceExtensions(window, &count, nullptr);
    std::vector<const char*> names(count);
    SDL_Vulkan_GetInstanceExtensions(window, &count, names.data());
    return names;
}
inline bool create_surface(SDL_Window* window, VkInstance instance, VkSurfaceKHR* surface)
{
    return SDL_Vulkan_CreateSurface(window, instance, surface);
}
inline SDL_Event key(const std::string& name, bool down)
{
    SDL_Event e {};
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.windowID = 77;
    e.key.state = down ? SDL_PRESSED : SDL_RELEASED;
    e.key.keysym.sym = SDL_GetKeyFromName(name.c_str());
    e.key.keysym.scancode = SDL_GetScancodeFromKey(e.key.keysym.sym);
    return e;
}
inline int scancode(const SDL_Event& e) { return e.key.keysym.scancode; }
inline void set_ctrl(SDL_Event& e) { e.key.keysym.mod = KMOD_LCTRL; }
inline void set_down(SDL_Event& e, bool down) { e.button.state = down ? SDL_PRESSED : SDL_RELEASED; }
inline void set_text(SDL_Event& e, const char* text) { std::snprintf(e.text.text, sizeof(e.text.text), "%s", text); }
inline void set_relative(SDL_Window*, bool on) { SDL_SetRelativeMouseMode(on ? SDL_TRUE : SDL_FALSE); }
inline bool really_relative(SDL_Window*) { return real->GetRelativeMouseMode(); }
inline bool game_relative(SDL_Window*) { return SDL_GetRelativeMouseMode(); }
inline void show_cursor(bool show) { SDL_ShowCursor(show ? SDL_ENABLE : SDL_DISABLE); }
inline bool really_visible() { return real->ShowCursor(SDL_QUERY) == SDL_ENABLE; }
inline bool game_visible() { return SDL_ShowCursor(SDL_QUERY) == SDL_ENABLE; }

using Pad = SDL_GameController;
using Stick = SDL_Joystick;
inline Pad* attach_pad()
{
    SDL_VirtualJoystickDesc desc {};
    desc.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
    desc.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
    desc.naxes = SDL_CONTROLLER_AXIS_MAX;
    desc.nbuttons = SDL_CONTROLLER_BUTTON_MAX;
    desc.nhats = 1;
    const int index = SDL_JoystickAttachVirtualEx(&desc);
    return index >= 0 ? SDL_GameControllerOpen(index) : nullptr;
}
inline Stick* stick_of(Pad* pad) { return SDL_GameControllerGetJoystick(pad); }
inline void set_button(Stick* s, int button, bool down) { SDL_JoystickSetVirtualButton(s, button, down); }
inline void set_axis(Stick* s, int axis, int value) { SDL_JoystickSetVirtualAxis(s, axis, Sint16(value)); }
inline void set_hat(Stick* s, int value) { SDL_JoystickSetVirtualHat(s, 0, Uint8(value)); }
inline bool pad_button(Pad* p, int button) { return SDL_GameControllerGetButton(p, SDL_GameControllerButton(button)); }
inline int pad_axis(Pad* p, int axis) { return SDL_GameControllerGetAxis(p, SDL_GameControllerAxis(axis)); }
inline bool stick_button(Stick* s, int button) { return SDL_JoystickGetButton(s, button); }
inline int stick_axis(Stick* s, int axis) { return SDL_JoystickGetAxis(s, axis); }
inline int stick_hat(Stick* s) { return SDL_JoystickGetHat(s, 0); }
#define SDLX_PAD_AXIS(e) (e).caxis
#define SDLX_PAD_BUTTON(e) (e).cbutton
#define SDLX_FILTER_RESULT int
#endif
} // namespace sdlx
