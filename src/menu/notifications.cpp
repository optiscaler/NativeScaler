#include "menu/notifications.hpp"
#include "core/log.hpp"
#include "menu/menu_theme.hpp"

#ifndef IMGUI_DEFINE_MATH_OPERATORS
#define IMGUI_DEFINE_MATH_OPERATORS
#endif
#include <ImGuiNotify.hpp>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <vector>

namespace ns::notifications
{
namespace
{
struct Notification
{
    Type type;
    int milliseconds;
    std::string content, title;
    bool operator==(const Notification&) const = default;
};

std::mutex g_mutex;
std::vector<Notification> g_waiting; // the toasts themselves belong to the presenting thread
std::atomic<bool> g_any { false };

ImGuiToastType toast_type(Type type)
{
    switch (type)
    {
    case Type::Success: return ImGuiToastType::Success;
    case Type::Warning: return ImGuiToastType::Warning;
    case Type::Error: return ImGuiToastType::Error;
    default: return ImGuiToastType::Info;
    }
}
} // namespace

void insert(Type type, int milliseconds, const std::string& content, const std::string& title)
{
    Notification added { type, milliseconds, content, title };
    std::lock_guard lock(g_mutex);
    if (std::find(g_waiting.begin(), g_waiting.end(), added) != g_waiting.end())
        return;
    LOG_INFO("notification: %s%s%s", title.c_str(), title.empty() ? "" : ": ", content.c_str());
    g_waiting.push_back(std::move(added));
    g_any = true;
}

bool any() { return g_any.load(std::memory_order_relaxed); }

void render(float display_height)
{
    {
        std::lock_guard lock(g_mutex);
        for (const auto& n : g_waiting)
        {
            ImGuiToast toast { toast_type(n.type), n.milliseconds, "%s", n.content.c_str() };
            toast.setTitle("%s", n.title.c_str());
            ImGui::InsertNotification(toast);
        }
        g_waiting.clear();
        g_any = !ImGui::notifications.empty();
    }
    if (ImGui::notifications.empty())
        return;

    // Map resolution height to scale, 0.5 for 480p, 2.0 for 1440p
    constexpr float slope = (2.0f - 0.5f) / (1440.f - 480.f);
    const float notificationScale = std::clamp(0.5f + slope * (display_height - 480.f), 0.5f, 2.0f);

    // No tone mapping, the overlay's shader converts everything for HDR
    // As in OptiScaler the text isn't scaled without the HQ font
    ImGui::PushFont(nullptr, theme::MenuFontSize(theme::UsesHQFont() ? notificationScale : 1.0f));
    ImGui::RenderNotifications(ImGuiToastPos::TopCenter, notificationScale);
    ImGui::PopFont();
}
} // namespace ns::notifications
