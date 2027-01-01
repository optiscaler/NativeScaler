#include "menu/menu_latency.hpp"
#include "core/config.hpp"
#include "layer/present_mode.hpp"
#include "menu/input/input.hpp"
#include "menu/menu_theme.hpp"
#include "menu/menu_widgets.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

namespace ns::menu
{
namespace
{
float _limitFps = std::numeric_limits<float>::infinity();
int refreshRate = 0;
} // namespace

void RenderFramerateSettings(const FrameInfo&)
{
    auto config = &ns::config();

    // The display's, whenever the menu opens
    if (const int rate = input::refresh_rate.exchange(-1); rate >= 0)
        refreshRate = rate;

    // Framerate ---------------------
    SectionTitle("Framerate");
    ShowTooltip("Uses Reflex when possible\nOn AMD/Intel cards, you can use Fakenvapi to substitute Reflex");

    // Nothing here has a low latency mode
    ImGui::Text("Current method: %s", "Fallback");

    // set initial value
    if (std::isinf(_limitFps))
        _limitFps = config->FramerateLimit.value_or_default();

    float fpsSliderMax = (float) std::max(200, refreshRate);
    ImGui::SliderFloat("FPS Limit", &_limitFps, 0, fpsSliderMax, "%.0f");
    ShowTooltip("Limits what is shown, generated frames count too:\n120 with 2X frame generation is 60 from the game");

    if (ImGui::Button("Apply Limit"))
    {
        config->FramerateLimit = _limitFps;
    }

    ImGui::SameLine(0.0f, 16.0f);

    if (ImGui::Button("Reset Limit"))
    {
        _limitFps = 0.0f;
        config->FramerateLimit = _limitFps;
    }

    ImGui::Spacing();
    if (auto ch = ScopedCollapsingHeader("VRR Frame Cap Calculator"); ch.IsHeaderOpen())
    {
        ScopedIndent indent {};
        ImGui::Spacing();

        ImGui::PushItemWidth(105.0f * theme::Scale());
        ImGui::InputInt("Refresh Rate", &refreshRate, 1, 1, ImGuiInputTextFlags_None);
        ImGui::PopItemWidth();

        float refreshRateF = static_cast<float>(refreshRate);
        constexpr float margin = 0.3f; // in ms
        float frameCap = std::round(10000.f / (1000.f / refreshRateF + margin)) / 10.f;

        ImGui::Text("Calculated Cap: %.1f", frameCap);

        ImGui::SameLine(0.0f, 16.0f);

        if (ImGui::Button("Set as FPS Limit"))
        {
            _limitFps = frameCap;
            config->FramerateLimit = _limitFps;
        }
    }
}

void RenderVsyncSettings(const FrameInfo&)
{
    using namespace present_mode;
    auto config = &ns::config();

    SectionTitle("V-Sync Settings");
    ScopedID sectionId { "V-Sync Settings" };

    const auto status = present_mode::status();
    const auto& forced = config->VulkanPresentMode;
    const char* preview = forced.has_value() ? PresentModeName(forced.value()) : "Game's";

    if (ImGui::BeginCombo("Present Mode", preview))
    {
        if (ImGui::Selectable("Game's", !forced.has_value()))
            config->VulkanPresentMode.reset();

        for (uint32_t i = 0; i < std::size(PresentModes); i++)
        {
            const auto& entry = PresentModes[i];

            if ((status.supported & (1u << i)) == 0)
                continue;

            if (ImGui::Selectable(entry.name, forced.has_value() && forced.value() == entry.mode))
                config->VulkanPresentMode = (int) entry.mode;
        }

        ImGui::EndCombo();
    }

    ShowTooltip("Overrides the Vulkan swapchain's present mode, the swapchain is recreated to apply it.\n\n"
                "Immediate: no V-Sync, tears.\n"
                "Mailbox: no tearing, newest frame replaces the queued one.\n"
                "FIFO: V-Sync.\n"
                "FIFO Relaxed: V-Sync, tears when below the refresh rate.\n"
                "FIFO Latest Ready: V-Sync, shows the newest ready frame at each refresh.\n\n"
                "Mailbox and FIFO Latest Ready can drop generated frames above the refresh rate.\n"
                "Only modes the display supports are listed.");

    if (status.game_mode >= 0)
        ImGui::Text("Game's present mode: %s", PresentModeName(status.game_mode));
}
} // namespace ns::menu
