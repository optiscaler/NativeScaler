#include "menu/input/input.hpp"

#include <cfloat>
#include <imgui.h>
#include <mutex>
#include <vector>

namespace ns::input
{
namespace
{
std::mutex g_mutex;
std::vector<Event> g_events;
} // namespace

void set_shortcuts(int menu, int fg, int fps, int fps_cycle)
{
    shortcut_key = menu;
    fg_shortcut_key = fg;
    fps_shortcut_key = fps;
    fps_cycle_shortcut_key = fps_cycle;
}

void push(const Event& event)
{
    if (event.type == Event::Type::MousePos)
        mouse_position = { event.x, event.y };
    std::lock_guard lock(g_mutex);
    // Nothing drains the queue while no overlay is drawn; the cap only matters then.
    if (g_events.size() < 1024)
        g_events.push_back(event);
}

void drain(ImGuiIO& io)
{
    std::vector<Event> events;
    {
        std::lock_guard lock(g_mutex);
        events.swap(g_events);
    }

    for (const auto& e : events)
    {
        switch (e.type)
        {
        case Event::Type::MousePos: io.AddMousePosEvent(e.x * io.DisplaySize.x, e.y * io.DisplaySize.y); break;
        case Event::Type::MouseLeave: io.AddMousePosEvent(-FLT_MAX, -FLT_MAX); break;
        case Event::Type::MouseButton: io.AddMouseButtonEvent(e.code, e.down); break;
        case Event::Type::MouseWheel: io.AddMouseWheelEvent(e.x, e.y); break;
        case Event::Type::Key:
            for (int mod : { ImGuiMod_Ctrl, ImGuiMod_Shift, ImGuiMod_Alt, ImGuiMod_Super })
                io.AddKeyEvent(ImGuiKey(mod), (e.mods & mod) != 0);
            io.AddKeyEvent(ImGuiKey(e.code), e.down);
            break;
        case Event::Type::Text: io.AddInputCharactersUTF8(e.text); break;
        case Event::Type::Focus: io.AddFocusEvent(e.down); break;
        case Event::Type::Gamepad: io.AddKeyAnalogEvent(ImGuiKey(e.code), e.down, e.x); break;
        }
    }
}
} // namespace ns::input
