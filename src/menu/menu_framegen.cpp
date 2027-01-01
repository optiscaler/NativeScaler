#include "menu/menu_framegen.hpp"
#include "core/config.hpp"
#include "core/log.hpp"
#include "framegen/framegen.hpp"
#include "menu/input/input.hpp"
#include "menu/menu_theme.hpp"
#include "menu/menu_widgets.hpp"

#include <imgui_modern_theme.h>

#include <algorithm>
#include <iterator>
#include <strings.h>

namespace ns::menu
{
namespace
{
struct MenuOption
{
    const char* value; // in the ini
    const char* label;
    const char* tooltip;
};

constexpr MenuOption inputOptions[] = {
    { "nofg", "None", nullptr },
    { "upscaler", "OptiFG (Upscaler)", "Upscaler must be enabled\n\nCan be used with any FG Output" },
};
constexpr MenuOption outputOptions[] = {
    { "nofg", "None", nullptr },
    { "flipmeter", "Flip Meter (WIP)",
      "Frames of a FG Nvngx Replacement, each shown at its time\n\n"
      "The compositor holds the frames when it can, otherwise NativeScaler does\n"
      "Works best with VRR and in fullscreen" },
};

bool Is(const std::string& value, const char* name) { return strcasecmp(value.c_str(), name) == 0; }

// The first one is None, which is also shown for those of OptiScaler's that aren't here
template <size_t N> void PopulateCombo(const char* label, Option<std::string>& option, const MenuOption (&options)[N])
{
    const auto& current = option.value_or_default();
    const auto* selected = std::find_if(std::begin(options), std::end(options), [&](const MenuOption& o) { return Is(current, o.value); });

    if (selected == std::end(options))
        selected = std::begin(options);

    if (!ImGui::BeginCombo(label, selected->label))
        return;

    for (const auto& entry : options)
    {
        if (ImGui::Selectable(entry.label, &entry == selected))
            option = std::string(entry.value);

        if (entry.tooltip != nullptr)
            ShowTooltip(entry.tooltip);
    }

    ImGui::EndCombo();
}

void RenderFGStatus(const framegen::Status& status)
{
    ImGui::Text("Status:");
    ImGui::SameLine();

    if (status.generated > 0)
    {
        ImGui::TextColored(StatusOk(), "ON %ux", status.generated + 1);
        return;
    }

    ImGui::TextColored(StatusError(), "OFF");

    if (status.starting)
        ImGui::TextColored(StatusWarn(), "Starting...");
    else if (!status.problem.empty())
        ImGui::TextWrapped("%s", status.problem.c_str());
}

// Replaces the Active checkbox + MFG combo of FG outputs with a single slider
void RenderFGModeSlider(const char* label, int maxInterpolationCount, Option<int>& countConfig)
{
    auto config = &ns::config();

    // 0 = Off, >0 = interpolated frame count
    const int current =
        config->FGEnabled.value_or_default() ? std::clamp(countConfig.value_or_default(), 1, maxInterpolationCount) : 0;
    int mode = current;
    auto stepName = [](int step) -> std::string { return step == 0 ? "Off" : StrFmt("%dX", step + 1); };

    ImGui::PushItemWidth(150.0f * theme::Scale());

    if (ModernTheme::StepSlider(label, mode, maxInterpolationCount + 1, stepName) && mode != current)
    {
        config->FGEnabled = mode > 0;

        if (mode > 0)
            countConfig = mode;
    }

    ImGui::PopItemWidth();
    ShowTooltip("Frame Generation mode");
}
} // namespace

void HandleFrameGenerationShortcut()
{
    if (!input::fg_pressed.exchange(false) || !framegen::status().swapchain)
        return;

    auto config = &ns::config();
    config->FGEnabled = !config->FGEnabled.value_or_default();
    LOG_INFO("framegen: turned %s with the shortcut", config->FGEnabled.value_or_default() ? "on" : "off");
    framegen::apply_config();
}

void RenderFrameGenerationSelection(const FrameInfo&)
{
    auto config = &ns::config();

    SectionTitle("Frame Generation");
    ShowTooltip("Which copium do you choose?");

    const bool flipMeter = Is(config->FGOutput.value_or_default(), "flipmeter");

    if (ImGui::BeginTable("fgSelection", 1, ImGuiTableFlags_SizingStretchSame))
    {
        ImGui::TableNextColumn();

        PopulateCombo("FG Input", config->FGInput, inputOptions);
        ShowTooltip("The data source to be used for FG\n"
                    "The native FG which the game supports");

        ImGui::TableNextColumn();

        PopulateCombo("FG Output", config->FGOutput, outputOptions);
        ShowTooltip("The FG that you will actually be using");

        if (flipMeter)
        {
            ImGui::TableNextColumn();

            const auto* selected = framegen::find_generator(config->FGNvngxReplacement.value_or_default());

            if (const auto list = framegen::generators(); selected == nullptr && !list.empty())
                selected = list[0];

            if (ImGui::BeginCombo("FG Nvngx Replacement", selected != nullptr ? selected->name.c_str() : "None"))
            {
                for (const auto* entry : framegen::generators())
                {
                    const auto problem = framegen::problem(*entry);

                    ImGui::BeginDisabled(!problem.empty());

                    if (ImGui::Selectable(entry->name.c_str(), entry == selected))
                        config->FGNvngxReplacement = entry->name;

                    ShowTooltip(problem.empty() ? entry->tooltip.c_str() : problem.c_str());
                    ImGui::EndDisabled();
                }

                ImGui::EndCombo();
            }

            ShowTooltip(framegen::active() ? "What backend generates the frames\n\nApplies immediately" : "What backend generates the frames");
        }

        ImGui::EndTable();
    }

    const bool upscalerInput = Is(config->FGInput.value_or_default(), "upscaler");

    // Without both there is no frame generation at all, whichever it is
    if ((upscalerInput && flipMeter) != framegen::active())
    {
        ImGui::Spacing();
        ImGui::TextColored(StatusError(), "Save Settings and restart to apply the changes");
        ImGui::Spacing();
    }

    if (!framegen::active())
        return;

    RenderFGStatus(framegen::status());

    ImGui::Spacing();
    if (auto ch = ScopedCollapsingHeader("Advanced FG Settings"); ch.IsHeaderOpen())
    {
        ScopedIndent indent {};
        ImGui::Spacing();

        if (bool skipReset = config->FGSkipReset.value_or_default(); ImGui::Checkbox("Skip Reset", &skipReset))
            config->FGSkipReset = skipReset;

        ShowTooltip("Don't use reset signals from FG Inputs");
    }
}

static void RenderFlipMeterSettings()
{
    const auto status = framegen::status();

    if (!ScopedCard::Shows("fg_flipmeter") || !status.swapchain)
        return;

    auto config = &ns::config();
    ScopedCard card { "Flip Meter Settings" };

    const auto* generator = framegen::find_generator(framegen::settings().generator);
    RenderFGModeSlider("Frame Gen##flipmeter", generator != nullptr ? (int) generator->max_generated() : 1,
                       config->FGFlipMeterInterpolationCount);

    if (status.generated == 0)
        return;

    ImGui::TextColored(StatusOk(), "NativeScaler pacing: smoothed frame time, %s",
                       status.timed ? "held by the compositor" : "held by NativeScaler");
    ShowTooltip(status.timed ? "The frames are sent at once with the time each is for (VK_EXT_present_timing)"
                             : StrFmt("NativeScaler waits before each frame.\nVK_EXT_present_timing: %s", status.timing_problem.c_str()).c_str());

    if (status.gpu_time > 0.0f)
    {
        ImGui::Text("GPU time: %.2f ms", status.gpu_time);
        ShowTooltip("What generating costs the GPU for each of the game's frames,\nall generated ones together");
    }

    if (status.uneven > 0.0f)
    {
        ImGui::Text("Uneven by %.2f ms", status.uneven);
        ShowTooltip("How much the time between two shown frames differs\n"
                    "from the usual one on average, as the display reports it\n\n"
                    "Several milliseconds usually mean that VRR is off: the display then\n"
                    "only shows a frame at its next refresh");
    }

    if (status.capped)
    {
        ImGui::TextColored(StatusWarn(), "V-Sync is on and the output is at the display's refresh rate,\nit slows the game down");
        ShowTooltip("Generate fewer frames, or turn V-Sync off in the game\nor under Latency > V-Sync Settings");
    }

    if (status.vsync)
    {
        ImGui::TextColored(StatusWarn(), "V-Sync is on, the display paces the frames instead of NativeScaler");
        ShowTooltip("The swapchain's present mode is FIFO, turn V-Sync off in the game");
    }
}
// The settings of what generates the frames, each has its own
static void RenderGeneratorSettings()
{
    const auto* generator = framegen::find_generator(framegen::settings().generator);

    if (!ScopedCard::Shows("fg_nvngx") || !framegen::active() || generator == nullptr || generator->options.empty())
        return;

    ScopedCard card { generator->name.c_str() };

    for (const auto& entry : generator->options)
    {
        if (bool on = framegen::option(*generator, entry); ImGui::Checkbox(entry.label, &on))
            framegen::set_option(*generator, entry, on);

        ShowTooltip(entry.tooltip);
    }
}

void RenderFrameGenerationRuntimeSettings(const FrameInfo&)
{
    RenderFlipMeterSettings();
    RenderGeneratorSettings();
}
} // namespace ns::menu
