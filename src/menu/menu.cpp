// The menu. Layout and most of the code come from OptiScaler (menu/menu_common.cpp), names kept so code can move
// between the projects. Boxes are only here when what they control exists in NativeScaler.

#include "menu/menu.hpp"
#include "core/config.hpp"
#include "core/log.hpp"
#include "core/plugins.hpp"
#include "framegen/framegen.hpp"
#include "inputs/ffx_input.hpp"
#include "inputs/ngx.hpp"
#include "layer/frame_limit.hpp"
#include "layer/present_mode.hpp"
#include "layer/sampler_overrides.hpp"
#include "menu/fps_overlay.hpp"
#include "menu/input/input.hpp"
#include "menu/input/keys.hpp"
#include "menu/menu_framegen.hpp"
#include "menu/menu_latency.hpp"
#include "menu/menu_post.hpp"
#include "menu/menu_textures.hpp"
#include "menu/menu_theme.hpp"
#include "menu/menu_widgets.hpp"
#include "menu/notifications.hpp"
#include "upscalers/ffx_provider.hpp"
#include "upscalers/upscaler.hpp"

#include <imgui_modern_theme.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iterator>
#include <link.h>
#include <numeric>
#include <strings.h>
#include <random>
#include <string_view>
#include <tuple>
#include <vector>

namespace ns::menu
{
namespace
{
bool inited = false;

RingBuffer<float, plotWidth> gFrameTimes;     // of what is shown, with frame generation more than the game's
RingBuffer<float, plotWidth> gGameFrameTimes;
RingBuffer<float, plotWidth> gUpscalerTimes;
upscaler::Status currentFeature; // refreshed before the menu is drawn
double lastTime = 0.0;

int selectedMenuTab = 0;
const char* requestedMenuTab = nullptr; // Label of a tab to switch to on the next frame
ImVec2 lastPosition(-1000.0f, -1000.0f);

constexpr double splashTime = 7000.0;
double splashStart = 0.0;
double splashLimit = 0.0;
ImVec2 splashPosition(-1000.0f, -1000.0f);
float splashHeight = 0.0f; // 0 when it isn't shown
const char* splashMessage = "";
constexpr const char* splashText[] = {
    "Cope smarter, not harder",
    "Coping is strong with this one...",
    "This is where the fun begins...",
    "Got any more of them scalers?...",
    "Fake pixels and even faker frames...",
    "Fake frames, get your fake frames...",
    "I'm here to kick pixels and chew frames...",
    "I find your lack of supersampling disturbing...",
    "Frame by frame, I scale-up!",
    "Resistance is futile. Your pixels will be upscaled.",
    "I've got 99 problems, but low-res ain't one.",
    "It's over, DLSS, I have the higher ground!",
    "This isn't the resolution you're looking for",
    "To infinity and beyond... with ray tracing off",
    "I have a bad feeling about this frame pacing",
    "It's Dangerous to Go Alone-Take This Upscaler",
    "Upscaled beyond recognition.",
    "Trust the process. Ignore the shimmer.",
    "Real fake frames. Certified.",
    "The illusion of performance",
    "This upscaler belongs in a museum!",
    "Because native rendering is overrated.",
    "The more you upscaler, the more you save",
    "It's never too late to buy a better GPU",
    "We don't need real pixels where we're going",
    "Did you know that Intel released XeFG for everyone?",
    "MFG totally works with Nukem's 100% no scam",
    "Some of those pixels might even be real!",
    "Just don't look too closely at the image",
    "Even supports \"software\" XeSS!",
    "It's too blurry to go alone, take RCAS with you",
    "Thanks nitec, back to you nitec",
    "Tested and approved by By-U",
    "0.8 was an inside job",
    "FSR4 DP4a wenETA, AMD plz",
    "OptiCopers, assemble!",
    "The Way It's Meant To Be Upscaled",
    "Your game may not even crash today",
    "Expanded and Enhanced",
    "It's only my 5th crash today",
    "Latency with FG? But I have good internet",
    "Console peasants can't do that",
    "Hope you don't have a good eyesight",
    "Such an aggressive upscaling? A bold move",
    "I almost don't feel the input lag",
    "And that's how you get to 60 FPS",
    "Together We Upscale",
    "For upscalers, by upscalers",
    "Opti Sports, it's in the sampling",
    "Render in your world. Upscale in ours",
    "All your pixels are belong to us",
    "Upscaling for the masses, not the classes",
    "Generating discord since 2023",
    "Enabling DLSS since 2023",
    "[REDACTED] never looked better",
    "Free and always free",
    "Getting unshackled from green chains in progress...",
    "Who's Nukem anyway?",
    "Compiling shaders... ETA: 05h:49m",
    "Did you really just pay 70 EUR for this game?!",
    "Guess who forgot about a nullptr check again",
    "AI can't outslop this",
    "Guess we're pre-alpha build demos now",
    "New app on the block - TH",
    "One more stutter and I might lose it",
    "Mostly stable, unlike the driver",
    "Vul... what? ~AMD",
    "My 8 points are floating",
    "No floating here - I'm strictly between -128 and 127",
    "Fake it til you bake it",
    "Worst case just turn it off and on",
    "*On a generative damage control mode at geometry level*",
    "Deep Learning Slop Sampling 5",
    "2D AI filters, now powered by just 2x 5090s",
    "Neural Slop Sampling with DLSS5",
    "DLSS 5 - the way it's meant to be slopped",
    "Just when I think I'm out, they scale me back in",
    "Like going in the first gear on the highway",
    "Nitec's Bizarre Upscaling",
    "\"Framegen really attracts some strange clientelle\"",
    "How to remove those corny messages?!",
    "I don't even know what I'm doing here",
    "Stop tweaking settings and play already",
    "Oh great, another potato PC",
    "XeFG is King but who's the Queen?",
    "Native resolution? You must be joking",
    "Enjoy your fake frames",
    "Don't read this",
    "You know I can see your GPU?",
    "Frame gen will be working overtime in this one",
    "Hi",
    "Good to see you",
    "How are you doing?",
    "If the game crashes then it's NOT our fault",
    "<Your funny text goes here>"
};

double MillisecondsNow()
{
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

void CloseMenu() { input::menu_visible = false; }

void SaveSettings()
{
    if (!config().SaveIni())
        notifications::insert(notifications::Type::Error, 10000, "Can't write to " + config_path().string(),
                              "Settings weren't saved");
}

// NAMES -----------------------------
const char* FormatName(VkFormat format)
{
    switch (format)
    {
    case VK_FORMAT_B8G8R8A8_UNORM: return "B8G8R8A8_UNORM";
    case VK_FORMAT_B8G8R8A8_SRGB: return "B8G8R8A8_SRGB";
    case VK_FORMAT_R8G8B8A8_UNORM: return "R8G8B8A8_UNORM";
    case VK_FORMAT_R8G8B8A8_SRGB: return "R8G8B8A8_SRGB";
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return "A2B10G10R10_UNORM";
    case VK_FORMAT_A2R10G10B10_UNORM_PACK32: return "A2R10G10B10_UNORM";
    case VK_FORMAT_R16G16B16A16_SFLOAT: return "R16G16B16A16_SFLOAT";
    default: return "Other";
    }
}

const char* ColorSpaceName(VkColorSpaceKHR space)
{
    switch (space)
    {
    case VK_COLOR_SPACE_SRGB_NONLINEAR_KHR: return "SDR";
    case VK_COLOR_SPACE_HDR10_ST2084_EXT: return "HDR10";
    case VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT: return "scRGB";
    default: return "Other";
    }
}

const char* PresentModeName(VkPresentModeKHR mode)
{
    switch (mode)
    {
    case VK_PRESENT_MODE_IMMEDIATE_KHR: return "Immediate";
    case VK_PRESENT_MODE_MAILBOX_KHR: return "Mailbox";
    case VK_PRESENT_MODE_FIFO_KHR: return "FIFO";
    case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "FIFO Relaxed";
    case VK_PRESENT_MODE_FIFO_LATEST_READY_KHR: return "FIFO Latest Ready";
    default: return "Other";
    }
}

// UPSCALER -----------------------------
bool IsUpscalerActive() { return currentFeature.active && !currentFeature.frozen; }

float UpscaleRatio()
{
    return currentFeature.render.width > 0 ? (float) currentFeature.output.width / (float) currentFeature.render.width : 0.0f;
}

std::string UpscalerListTooltip()
{
    std::string text = "The game runs multiple upscalers at the same time:";

    for (size_t i = 0; i < currentFeature.instances.size(); i++)
    {
        const auto& upscaler = currentFeature.instances[i];
        text += StrFmt("\n#%zu %s, %ux%u -> %ux%u", i + 1, upscaler.name.c_str(), upscaler.render.width,
                       upscaler.render.height, upscaler.output.width, upscaler.output.height);

        if (upscaler.gpu_time > 0.0f)
            text += StrFmt(", %.2f ms", upscaler.gpu_time);
    }

    return text;
}

// Indices into the list of upscalers, newest first
std::vector<int> FfxVersionsNewestFirst(const std::vector<ffx::Upscaler>& versions)
{
    std::vector<int> order(versions.size());
    std::iota(order.begin(), order.end(), 0);

    const auto number = [&versions](int n)
    { return std::tie(versions[n].version->major, versions[n].version->minor, versions[n].version->patch); };
    std::stable_sort(order.begin(), order.end(), [&number](int a, int b) { return number(b) < number(a); });

    return order;
}

bool VersionAtLeast(int major, int minor, int patch)
{
    const auto& version = currentFeature.version;
    return std::tie(version.major, version.minor, version.patch) >= std::tie(major, minor, patch);
}

// STATUS -----------------------------
struct CompactStatus
{
    const char* label;
    std::string text;
    ImVec4 color;
};

// State of the upscaler and the input in a few words, visible on every tab
std::vector<CompactStatus> GetCompactStatus()
{
    const char* source = input::source;
    CompactStatus sr { "SR", "None", ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled) };
    if (!currentFeature.error.empty())
        sr = { "SR", "Error", StatusWarn() };
    else if (currentFeature.active && currentFeature.frozen)
        sr = { "SR", "Idle", StatusWarn() };
    else if (currentFeature.active)
        sr = { "SR", StrFmt("%s%s (%.2f)", currentFeature.short_name.c_str(),
                             fps_overlay::ExtraUpscalers(currentFeature.instances).c_str(), UpscaleRatio()),
               StatusOk() }; // Ratio is the last one, narrow panes cut the end

    // As in OptiScaler only while there is a frame generation
    CompactStatus fg { "FG", "Off", ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled) };
    if (const auto status = framegen::status(); status.generated > 0)
        fg = { "FG", StrFmt("%s %ux", framegen::settings().generator.c_str(), status.generated + 1), StatusOk() };

    const bool vkSpoofing = config().VulkanSpoofing.value_or_default();
    const bool vkExtSpoofing = config().VulkanExtensionSpoofing.value_or_default();
    const char* spoofing = vkSpoofing && vkExtSpoofing ? "VLK + Ext" : vkSpoofing ? "VLK" : vkExtSpoofing ? "VLK Ext" : nullptr;

    return {
        sr,
        fg,
        { "Input", source ? source : "None", source ? StatusOk() : StatusWarn() },
        { "Spoof", spoofing ? spoofing : "No", spoofing ? StatusOk() : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled) },
    };
}

struct Library
{
    const char* name;
    const char* prefix; // of the file name
    bool loaded = false;
};

// Looks through the loaded modules once a second, games load some of these late
const auto& DetectedLibraries()
{
    static Library libraries[] = {
        { "NGX SDK", "libnvsdk_ngx.so" },
        { "NGX core", "libnvidia-ngx.so" },
        { "DLSS", "libnvidia-ngx-dlss.so" },
        { "FFX Vk upscaler", "amd_fidelityfx_upscaler_vk.so" },
        { "SDL2", "libSDL2" },
        { "SDL3", "libSDL3" },
        { "Steam overlay", "gameoverlayrenderer.so" },
    };
    static double lastCheck = -1000.0;

    if (const double now = MillisecondsNow(); now - lastCheck >= 1000.0)
    {
        lastCheck = now;
        for (auto& library : libraries)
            library.loaded = false;

        dl_iterate_phdr(
            [](dl_phdr_info* info, size_t, void*)
            {
                const std::string_view path = info->dlpi_name;
                const auto file = path.substr(path.rfind('/') + 1);
                for (auto& library : libraries)
                    library.loaded |= file.starts_with(library.prefix);
                return 0;
            },
            nullptr);
    }

    return libraries;
}

void RenderDetectedInfo()
{
    if (!ScopedCard::Shows("status_detected"))
        return;

    ScopedCard card { "Detected" };

    if (ImGui::BeginTable("statusDetected", 3, ImGuiTableFlags_SizingStretchSame))
    {
        for (const auto& library : DetectedLibraries())
            StatusFlag(library.name, library.loaded);

        ImGui::EndTable();
    }
}

// What the game could use but doesn't at the moment, null when there is nothing
const char* IdleInputs(const char* ffx)
{
    const bool dlss = ngx::emulating() && ngx::seen();
    static std::string both;
    both = std::string("DLSS or ") + ffx;
    return dlss && ffx_input::seen() ? both.c_str() : dlss ? "DLSS" : ffx_input::seen() ? ffx : nullptr;
}

void RenderUpscalerStateMessage(const FrameInfo&)
{
    ImGui::Spacing();
    ImGui::PushFont(nullptr, theme::MenuFontSize(theme::IsModern() ? theme::Scale() : theme::Scale() * 2.0f));
    ImGui::PushTextWrapPos(0.0f);

    if (currentFeature.active)
        ImGui::Text("%s active, but currently not used by the game\nPlease load into the game",
                    currentFeature.name.c_str());
    else if (const char* idle = IdleInputs("FSR"))
        ImGui::Text("Please select %s as upscaler from game options and load a save game to enable the "
                    "upscaler settings.\nUpscalers don't always work in menus.", idle);
    else if (ngx::emulating() || ffx_input::enabled())
        ImGui::TextUnformatted("Can't find DLSS or FSR inputs in this game\nUpscaling support will NOT work.");
    else
        ImGui::TextUnformatted("The game's own DLSS is used, VulkanUpscaler in the config changes that.");

    ImGui::PopTextWrapPos();
    ImGui::PopFont();

    if (const auto& error = currentFeature.error; !error.empty())
    {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, StatusWarn());
        ImGui::TextWrapped("%s", error.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Spacing();
}

// Every upscaler of the providers. Picking one recreates the upscaler with the next frame, like every change below that is
// part of its creation
void RenderFfxVersions(const char* label)
{
    if (currentFeature.upscalers == nullptr || currentFeature.selected >= currentFeature.upscalers->size())
        return;

    const auto& versions = *currentFeature.upscalers;
    const int current = (int) currentFeature.selected;
    if (ImGui::BeginCombo(label, StrFmt("FSR %s", versions[current].version->name.c_str()).c_str()))
    {
        for (int n : FfxVersionsNewestFirst(versions))
        {
            if (ImGui::Selectable(StrFmt("FSR %s##%d", versions[n].version->name.c_str(), n).c_str(), current == n))
            {
                if (const auto custom = upscaler::custom_upscaler(config()); custom.empty())
                    config().FfxUpscalerIndex = n;
                else
                    ini::set(custom, "UpscalerIndex", n == 0 ? "auto" : std::to_string(n));
            }
        }

        ImGui::EndCombo();
    }
}

void TextTag(const char* tag)
{
    if (ModernTheme::IsItemHighlighted())
        ImGui::TextUnformatted(tag);
    else
        ImGui::TextDisabled("%s", tag);
}

// What amd_fidelityfx_upscaler_vk.so has is one entry with its selected version, as in OptiScaler, the rest of it is in the FFX
// Upscaler combo. Then our own ones, where OptiScaler has FSR 2.2, and the custom ones. FSR 4 is also there when it can't
// be used, with the reason
void RenderUpscalerCombo()
{
    using upscaler::Choice;
    const auto selectedCustom = upscaler::custom_upscaler(config());
    // The one that runs is shown, picking the other one again gives it another try
    const bool fellBack = !currentFeature.fallback.empty() && currentFeature.version.major == 2;
    auto selected = fellBack ? Choice::Fsr2 : upscaler::choice(config());

    std::string ffx;
    if (const auto* versions = currentFeature.library; versions != nullptr && !versions->empty())
    {
        const int index = config().FfxUpscalerIndex.value_or_default();
        ffx = StrFmt("FSR %s", (*versions)[index >= 0 && index < (int) versions->size() ? index : 0].version->name.c_str());
    }
    else if (selected == Choice::Ffx)
    {
        selected = Choice::Fsr31;
    }

    const auto builtIn = [](int major) -> std::string
    {
        const auto* found = currentFeature.built_in != nullptr ? ffx::find(*currentFeature.built_in, major) : nullptr;
        return found != nullptr ? StrFmt("FSR %s", found->version->name.c_str()) : "";
    };
    const auto fsr31 = builtIn(3), fsr2 = builtIn(2);

    const auto& preview = selected == Choice::Ffx ? ffx : selected == Choice::Fsr31 ? fsr31 : selected == Choice::Fsr2 ? fsr2 : selectedCustom;
    if (!ImGui::BeginCombo("##UpscalerCombo", preview.c_str(), ImGuiComboFlags_HeightLargest))
        return;

    auto entry = [&](const std::string& name, bool isSelected, const char* value, const char* tag, const std::string& problem = {})
    {
        if (name.empty())
            return;

        ScopedID id { value };
        ImGui::BeginDisabled(!problem.empty());
        const bool clicked = ImGui::Selectable(name.c_str(), isSelected);

        if (!problem.empty())
            ShowTooltip(problem.c_str());

        if (tag != nullptr)
        {
            // Dimmed tags aligned to the right
            auto& style = ImGui::GetStyle();

            ImGui::SameLine();
            ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(),
                                          ImGui::GetWindowWidth() - style.WindowPadding.x - ImGui::CalcTextSize(tag).x));
            TextTag(tag);
        }

        ImGui::EndDisabled();

        if (clicked && !isSelected)
        {
            config().VulkanUpscaler = value;
            if (fellBack)
                upscaler::reinit();
        }
    };

    entry(ffx.empty() ? "FSR 4" : ffx, selected == Choice::Ffx, "ffx", "FFX", currentFeature.fsr4_problem);
    entry(fsr31, selected == Choice::Fsr31, "fsr31", nullptr);
    entry(fsr2, selected == Choice::Fsr2, "fsr22", nullptr);

    // Folder names in VulkanUpscaler aren't case sensitive
    for (const auto& name : ffx::custom_names())
        entry(name, selected == Choice::Custom && strcasecmp(name.c_str(), selectedCustom.c_str()) == 0, name.c_str(), "FFX");

    ImGui::EndCombo();
}

void RenderFsr4Settings()
{
    auto config = &ns::config();

    ImGui::Spacing();

    // Colorspaces
    const char* colorSpaces[] = { "Linear (Default)", "Non-Linear", "Non-Linear sRGB", "Non-Linear PQ" };
    int currentColorSpace = 0;
    if (config->FsrNonLinearPQ.value_or_default())
        currentColorSpace = 3;
    else if (config->FsrNonLinearSRGB.value_or_default())
        currentColorSpace = 2;
    else if (config->FsrNonLinearColorSpace.value_or_default())
        currentColorSpace = 1;

    ImGui::SetNextItemWidth(150.0f * theme::Scale());
    if (ImGui::Combo("Input Color Space", &currentColorSpace, colorSpaces, (int) std::size(colorSpaces)))
    {
        config->FsrNonLinearSRGB = currentColorSpace == 2;
        config->FsrNonLinearPQ = currentColorSpace == 3;
        if (currentColorSpace >= 2)
            config->FsrNonLinearColorSpace.set_volatile_value(true);
        else
            config->FsrNonLinearColorSpace = currentColorSpace == 1;
    }
    ShowTooltip("Select the input color space that the game uses.\n"
                "Non-Linear / sRGB: Might improve FSR4 upscaling quality, might increase ghosting.\n"
                "PQ: Rarest, might increase ghosting and break lights.");
}

void RenderFsr31Tuning()
{
    auto config = &ns::config();

    ImGui::Spacing();

    ImGui::Text("FSR 3.1 Presets:");

    ImGui::SameLine(0.0f, 6.0f);

    // This will be applied by default
    if (ImGui::Button("Stability"))
    {
        config->FsrVelocity = 0.5f;
        config->FsrReactiveScale = 0.333f;
        config->FsrShadingScale = 0.5f;
        config->FsrAccAddPerFrame = 0.333f;
        config->FsrMinDisOccAcc = 0.0f;
    }

    ImGui::SameLine(0.0f, 6.0f);

    if (ImGui::Button("Motion"))
    {
        config->FsrVelocity = 1.0f;
        config->FsrReactiveScale = 0.666f;
        config->FsrShadingScale = 1.0f;
        config->FsrAccAddPerFrame = 0.166f;
        config->FsrMinDisOccAcc = 0.0f;
    }

    ImGui::SameLine(0.0f, 6.0f);

    if (ImGui::Button("Default"))
    {
        config->FsrVelocity = 1.0f;
        config->FsrReactiveScale = 1.0f;
        config->FsrShadingScale = 1.0f;
        config->FsrAccAddPerFrame = 0.333f;
        config->FsrMinDisOccAcc = -0.333f;
    }

    ImGui::Spacing();

    if (auto ch = ScopedCollapsingHeader("FSR 3 Upscaler Manual Tuning"); ch.IsHeaderOpen())
    {
        ScopedIndent indent {};
        ImGui::Spacing();
        ImGui::Spacing();

        ImGui::PushItemWidth(220.0f * theme::Scale());

        float velocity = config->FsrVelocity.value_or_default();
        if (ImGui::SliderFloat("Velocity Factor", &velocity, 0.00f, 1.0f, "%.2f"))
            config->FsrVelocity = velocity;

        ShowTooltip("Value of 0.0f can improve temporal stability of bright pixels\n"
                    "Lower values are more stable with ghosting\n"
                    "Higher values are more pixelly, but less ghosting");

        if (VersionAtLeast(3, 1, 4))
        {
            // Reactive Scale
            float reactiveScale = config->FsrReactiveScale.value_or_default();
            if (ImGui::SliderFloat("Reactive Scale", &reactiveScale, 0.0f, 1.0f, "%.3f"))
                config->FsrReactiveScale = reactiveScale;

            ShowTooltip("Meant for development purpose to test if\n"
                        "writing a larger value to reactive mask, reduces ghosting.");

            // Shading Scale
            float shadingScale = config->FsrShadingScale.value_or_default();
            if (ImGui::SliderFloat("Shading Scale", &shadingScale, 0.0f, 1.0f, "%.3f"))
                config->FsrShadingScale = shadingScale;

            ShowTooltip("Increasing this scales FSR3.1 computed shading\n"
                        "change value at read to have higher reactiveness.");

            // Accumulation Added Per Frame
            float accAddPerFrame = config->FsrAccAddPerFrame.value_or_default();
            if (ImGui::SliderFloat("Acc. Added Per Frame", &accAddPerFrame, 0.0f, 1.0f, "%.3f"))
                config->FsrAccAddPerFrame = accAddPerFrame;

            ShowTooltip("Corresponds to amount of accumulation added per frame\n"
                        "at pixel coordinate where disocclusion occured or when\n"
                        "reactive mask value is > 0.0f. Decreasing this and \n"
                        "drawing the ghosting object (IE no mv) to reactive mask \n"
                        "with value close to 1.0f can decrease temporal ghosting.\n"
                        "Decreasing this could result in more thin feature pixels flickering.");

            // Min Disocclusion Accumulation
            float minDisOccAcc = config->FsrMinDisOccAcc.value_or_default();
            if (ImGui::SliderFloat("Min. Disocclusion Acc.", &minDisOccAcc, -1.0f, 1.0f, "%.3f"))
                config->FsrMinDisOccAcc = minDisOccAcc;

            ShowTooltip("Increasing this value may reduce white pixel temporal\n"
                        "flickering around swaying thin objects that are disoccluding \n"
                        "one another often. Too high value may increase ghosting.");
        }

        ImGui::PopItemWidth();

        ImGui::Spacing();
        ImGui::Spacing();
    }
}

void RenderActiveUpscalerSettings(const FrameInfo&)
{
    auto config = &ns::config();

    // UPSCALERS -----------------------------
    SectionTitle("Upscalers");

    // OptiScaler has 150, too narrow for fsr4-vk's names
    ImGui::PushItemWidth(200.0f * theme::Scale());
    RenderUpscalerCombo();
    ImGui::PopItemWidth();

    ImGui::SameLine();
    ImGui::TextDisabled("%ux%u -> %ux%u (%.2fx)", currentFeature.render.width, currentFeature.render.height,
                        currentFeature.output.width, currentFeature.output.height, UpscaleRatio());

    if (!currentFeature.error.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, StatusWarn());
        ImGui::TextWrapped("%s", currentFeature.error.c_str());
        ImGui::PopStyleColor();
    }
    else if (!currentFeature.fallback.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, StatusWarn());
        ImGui::TextWrapped("%s\nFalling back to %s", currentFeature.fallback.c_str(), currentFeature.name.c_str());
        ImGui::PopStyleColor();
    }

    // FFX -----------------
    if (currentFeature.upscalers != currentFeature.built_in)
    {
        ImGui::Spacing();
        ImGui::PushItemWidth(200.0f * theme::Scale());
        RenderFfxVersions("FFX Upscaler");
        ImGui::PopItemWidth();
        ShowTooltip("List of upscalers reported by FFX SDK\n\n"
                    "FP8 needs an RDNA4 GPU, INT8 runs on others too.\nAuto picks the best one the GPU supports.");
    }

    if (currentFeature.version.major >= 4)
        RenderFsr4Settings();

    if (currentFeature.version.major >= 3)
    {
        ImGui::Spacing();

        if (bool debugView = config->FsrDebugView.value_or_default(); ImGui::Checkbox("Upscaler Debug View", &debugView))
            config->FsrDebugView = debugView;

        if (currentFeature.version.major > 3)
        {
            ShowTooltip("Input color, depth, motion vectors and how much of the history is used");

            ImGui::SameLine(0.0f, 20.0f * theme::Scale());
            if (bool fsr4wm = config->Fsr4EnableWatermark.value_or_default(); ImGui::Checkbox("Watermark", &fsr4wm))
                config->Fsr4EnableWatermark = fsr4wm;
        }
        else
        {
            ShowTooltip("Top left: Dilated Motion Vectors\n"
                        "Top middle: Protected Areas\n"
                        "Top right: Dilated Depth\n"
                        "Middle: Upscaled frame\n"
                        "Bottom left: Disocclusion mask\n"
                        "Bottom middle: Reactiveness\n"
                        "Bottom right: Detail Protection Takedown");
        }
    }

    if (VersionAtLeast(3, 1, 1) && !VersionAtLeast(4, 0, 0))
        RenderFsr31Tuning();
}

void RenderUpscaleRatioSettings(const FrameInfo&)
{
    auto config = &ns::config();

    const float minSliderLimit = config->ExtendedLimits.value_or_default() ? 0.1f : 1.0f;
    const float maxSliderLimit = config->ExtendedLimits.value_or_default() ? 6.0f : 3.0f;

    // UPSCALE RATIO OVERRIDE -----------------
    SectionTitle("Upscale Ratio Override");

    if (ImGui::BeginTable("ratioOverride", 2, ImGuiTableFlags_SizingFixedFit))
    {
        ImGui::TableNextColumn();

        if (bool upOverride = config->UpscaleRatioOverrideEnabled.value_or_default();
            ImGui::Checkbox("Override all", &upOverride))
        {
            config->UpscaleRatioOverrideEnabled = upOverride;

            if (upOverride)
                config->QualityRatioOverrideEnabled = false;
        }
        ShowTooltip("Overrides every upscaler preset with the set value\n\n"
                    "1.5x on a 1080p screen means an internal res of 720p\n"
                    "1080 / 1.5 = 720\n\n"
                    "Used the next time the game asks for a resolution,\nchange its upscaler preset to make it ask");

        ImGui::TableNextColumn();

        if (bool qOverride = config->QualityRatioOverrideEnabled.value_or_default();
            ImGui::Checkbox("Override per quality preset", &qOverride))
        {
            config->QualityRatioOverrideEnabled = qOverride;

            if (qOverride)
                config->UpscaleRatioOverrideEnabled = false;
        }

        ShowTooltip("Lets you override each preset's ratio individually\n"
                    "Note that not every game supports every quality preset\n\n"
                    "1.5x on a 1080p screen means internal resolution of 720p\n"
                    "1080 / 1.5 = 720\n\n"
                    "Used the next time the game asks for a resolution,\nchange its upscaler preset to make it ask");

        ImGui::EndTable();
    }

    auto slider = [&](const char* label, Option<float>& option)
    {
        float value = option.value_or_default();
        if (ImGui::SliderFloat(label, &value, minSliderLimit, maxSliderLimit, "%.3f", ImGuiSliderFlags_AlwaysClamp))
            option = value;
    };

    if (config->UpscaleRatioOverrideEnabled.value_or_default())
        slider("All Ratios", config->UpscaleRatioOverrideValue);

    if (config->QualityRatioOverrideEnabled.value_or_default())
    {
        slider("DLAA", config->QualityRatio_DLAA);
        slider("Ultra Quality", config->QualityRatio_UltraQuality);
        slider("Quality", config->QualityRatio_Quality);
        slider("Balanced", config->QualityRatio_Balanced);
        slider("Performance", config->QualityRatio_Performance);
        slider("Ultra Performance", config->QualityRatio_UltraPerformance);
    }
}

void RenderFsrCommonSettings(const FrameInfo&)
{
    auto config = &ns::config();

    // FSR Common -----------------
    SectionTitle("FSR Common Settings");
    ShowTooltip("Affects both FSR-FG & Upscalers");

    bool useFsrVales = config->FsrUseFsrInputValues.value_or_default();
    if (ImGui::Checkbox("Use FSR Input Values", &useFsrVales))
        config->FsrUseFsrInputValues = useFsrVales;

    ImGui::Spacing();
    if (auto ch = ScopedCollapsingHeader("FoV & Camera Values"); ch.IsHeaderOpen())
    {
        ScopedIndent indent {};
        ImGui::Spacing();

        bool useVFov = config->FsrVerticalFov.has_value() || !config->FsrHorizontalFov.has_value();

        float vfov = config->FsrVerticalFov.value_or_default();
        float hfov = config->FsrHorizontalFov.has_value() ? config->FsrHorizontalFov.value() : 90.0f;

        if (useVFov && !config->FsrVerticalFov.has_value())
            config->FsrVerticalFov = vfov;
        else if (!useVFov && !config->FsrHorizontalFov.has_value())
            config->FsrHorizontalFov = hfov;

        if (ImGui::RadioButton("Use Vert. Fov", useVFov))
        {
            config->FsrHorizontalFov.reset();
            config->FsrVerticalFov = vfov;
            useVFov = true;
        }

        ImGui::SameLine(0.0f, 6.0f);

        if (ImGui::RadioButton("Use Horz. Fov", !useVFov))
        {
            config->FsrVerticalFov.reset();
            config->FsrHorizontalFov = hfov;
            useVFov = false;
        }

        if (useVFov)
        {
            if (ImGui::SliderFloat("Vert. FOV", &vfov, 0.0f, 180.0f, "%.1f"))
                config->FsrVerticalFov = vfov;

            ShowTooltip("Might help achieve better image quality");
        }
        else
        {
            if (ImGui::SliderFloat("Horz. FOV", &hfov, 0.0f, 180.0f, "%.1f"))
                config->FsrHorizontalFov = hfov;

            ShowTooltip("Might help achieve better image quality");
        }

        float cameraNear = config->FsrCameraNear.value_or_default();
        float cameraFar = config->FsrCameraFar.value_or_default();

        if (ImGui::SliderFloat("Camera Near", &cameraNear, 0.1f, 500000.0f, "%.1f"))
            config->FsrCameraNear = cameraNear;
        ShowTooltip("Might help achieve better image quality\n"
                    "And potentially less ghosting");

        if (ImGui::SliderFloat("Camera Far", &cameraFar, 0.1f, 500000.0f, "%.1f"))
            config->FsrCameraFar = cameraFar;
        ShowTooltip("Might help achieve better image quality\n"
                    "And potentially less ghosting");

        if (ImGui::Button("Reset Camera Values"))
        {
            config->FsrVerticalFov.reset();
            config->FsrHorizontalFov.reset();
            config->FsrCameraNear.reset();
            config->FsrCameraFar.reset();
        }

        ImGui::SameLine(0.0f, 6.0f);
        ImGui::Text("Near: %.1f Far: %.1f", currentFeature.camera_near < 500000.0f ? currentFeature.camera_near : 500000.0f,
                    currentFeature.camera_far < 500000.0f ? currentFeature.camera_far : 500000.0f);

        ImGui::Spacing();
        ImGui::Spacing();
    }
}

void ShowResetButton(Option<bool>* initFlag, const char* buttonName)
{
    ImGui::SameLine();

    ImGui::BeginDisabled(!initFlag->has_value());

    if (ImGui::Button(buttonName))
        initFlag->reset();

    ImGui::EndDisabled();
}

void RenderInitFlagsSettings(const FrameInfo&)
{
    auto config = &ns::config();

    // INIT -----------------------------
    SectionTitle("Init Flags");

    if (ImGui::BeginTable("init", 2, ImGuiTableFlags_SizingStretchSame))
    {
        ImGui::TableNextColumn();
        if (bool autoExposure = currentFeature.auto_exposure; ImGui::Checkbox("Auto Exposure", &autoExposure))
            config->AutoExposure = autoExposure;
        ShowTooltip("Some Unreal Engine games need this\n\n"
                    "Try using if colours flickering or\n"
                    "objects have ghosting trails\n\n"
                    "Always on when the game sends no exposure texture");
        ShowResetButton(&config->AutoExposure, "R");

        ImGui::TableNextColumn();
        if (bool depth = currentFeature.depth_inverted; ImGui::Checkbox("Depth Inverted", &depth))
            config->DepthInverted = depth;
        ShowTooltip("You shouldn't need to change it");
        ShowResetButton(&config->DepthInverted, "R##2");

        ImGui::TableNextColumn();
        ImGui::BeginDisabled(currentFeature.version.major >= 4); // fsr4-vk doesn't use it
        if (bool hdr = currentFeature.hdr; ImGui::Checkbox("HDR", &hdr))
            config->HDR = hdr;
        ImGui::EndDisabled();
        ShowTooltip("Might help with purple hue in some games");
        ShowResetButton(&config->HDR, "R##1");

        ImGui::TableNextColumn();
        if (bool jitter = currentFeature.jittered_motion; ImGui::Checkbox("Jitter Cancellation", &jitter))
            config->JitterCancellation = jitter;
        ShowTooltip("Fix for games that send motion data with preapplied jitter");
        ShowResetButton(&config->JitterCancellation, "R##3");

        ImGui::TableNextColumn();
        if (bool mv = !currentFeature.low_res_motion; ImGui::Checkbox("Display Res. MV", &mv))
        {
            config->DisplayResolution = mv;

            // Disable output scaling when display res MV is active
            if (mv)
                DisableOutputScaling();
        }
        ShowTooltip("Mostly a fix for Unreal Engine games\n"
                    "Top left part of the screen will be blurry");
        ShowResetButton(&config->DisplayResolution, "R##4");

        ImGui::TableNextColumn();
        ImGui::BeginDisabled(!currentFeature.has_mask);
        if (bool disableReactiveMask = config->DisableReactiveMask.value_or_default() || !currentFeature.has_mask;
            ImGui::Checkbox("Disable Reactive Mask", &disableReactiveMask))
            config->DisableReactiveMask = disableReactiveMask;
        ImGui::EndDisabled();

        if (currentFeature.has_mask)
            ShowTooltip("Allows the use of a Reactive mask\n"
                        "Keep in mind that a Reactive mask sent to DLSS\n"
                        "will not produce a good image in combination with FSR/XeSS");
        else
            ShowTooltip("Option disabled because the game doesn't provide a Reactive mask");

        ImGui::EndTable();
    }

    if (currentFeature.has_mask)
    {
        ImGui::BeginDisabled(config->DisableReactiveMask.value_or_default());

        auto useAsTransparency = config->FsrUseMaskForTransparency.value_or_default();
        if (ImGui::Checkbox("Use Reactive Mask as Transparency Mask", &useAsTransparency))
            config->FsrUseMaskForTransparency = useAsTransparency;

        bool useRM = config->DlssReactiveMaskBias.value_or_default() > 0.0f;
        if (ImGui::Checkbox("Use Binary Reactive Mask", &useRM))
        {
            if (useRM)
                config->DlssReactiveMaskBias = 0.45f;
            else
                config->DlssReactiveMaskBias.reset();
        }

        ImGui::EndDisabled();
    }
}

// Of OptiScaler's rows only FFX. "Use" is for its hot swapping between the game's upscaler and its own
void RenderUpscalerInputsSettings(const FrameInfo&)
{
    auto config = &ns::config();

    SectionTitle("Upscaler Inputs");

    static const bool startFfx = config->EnableFfxInputs.value_or_default();

    if (ImGui::BeginTable("upscalerInputs", 2, ImGuiTableFlags_SizingStretchSame))
    {
        ImGui::TableSetupColumn("Input", ImGuiTableColumnFlags_WidthStretch, 0.7f);
        ImGui::TableSetupColumn("Enable", ImGuiTableColumnFlags_WidthStretch, 3.0f);

        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextDisabled("Input");
        ImGui::TableNextColumn();
        ImGui::TextDisabled("Enable");
        ShowTooltip("Hook the inputs of this API, needed before they can be used");

        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("FFX");
        ImGui::TableNextColumn();
        if (bool enable = config->EnableFfxInputs.value_or_default(); ImGui::Checkbox("##enable", &enable))
            config->EnableFfxInputs = enable;
        ShowTooltip("Hook the inputs of this API\n\nAfter changing this option, please Save Settings.\n"
                    "It will be applied on next launch.");

        ImGui::EndTable();
    }

    if (startFfx != config->EnableFfxInputs.value_or_default())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, StatusWarn());
        ImGui::TextWrapped("Save Settings and restart the game for Enable and Pattern changes to apply");
        ImGui::PopStyleColor();
    }
}

// Of OptiScaler's box only the options for Vulkan
void RenderSpoofingSettings(const FrameInfo&)
{
    SectionTitle("Spoofing");

    auto config = &ns::config();
    const auto changedLater = [](const char* tooltip) {
        ShowTooltip(StrFmt("%s\n\nAfter changing this option, please Save Settings.\nIt will be applied on next launch.", tooltip).c_str());
    };

    if (ImGui::BeginTable("hooking", 2, ImGuiTableFlags_SizingStretchSame))
    {
        ImGui::TableNextColumn();
        if (bool spoof = config->VulkanSpoofing.value_or_default(); ImGui::Checkbox("VLK Spoofing", &spoof))
            config->VulkanSpoofing = spoof;
        changedLater("Enable Nvidia GPU spoofing for Vulkan\n"
                     "Detailed modifications available in the INI");

        ImGui::TableNextColumn();
        if (bool spoof = config->VulkanExtensionSpoofing.value_or_default(); ImGui::Checkbox("VLK Extension Spoofing", &spoof))
            config->VulkanExtensionSpoofing = spoof;
        changedLater("Enable Nvidia Extension spoofing for Vulkan\n"
                     "Detailed modifications available in the INI");

        ImGui::EndTable();
    }
}

void RenderStartupSettings(const FrameInfo&)
{
    SectionTitle("Startup");

    auto config = &ns::config();
    const auto changedLater = [](const char* tooltip) { ShowTooltip(StrFmt("%s\n\nSave Settings and restart the game to apply", tooltip).c_str()); };

    if (ImGui::BeginTable("plugins", 2, ImGuiTableFlags_SizingStretchSame))
    {
        ImGui::TableNextColumn();
        if (bool load = config->LoadAsiPlugins.value_or_default(); ImGui::Checkbox("Load ASI plugins", &load))
            config->LoadAsiPlugins = load;
        changedLater("Let NativeScaler load *.so files from plugins folder");

        ImGui::TableNextColumn();
        if (bool disable = config->DisableSplash.value_or_default(); ImGui::Checkbox("Disable Splash message", &disable))
            config->DisableSplash = disable;
        changedLater("Disables Startup Splash message (bottom left corner)");

        ImGui::EndTable();
    }
}

void RenderShaderSettings(const FrameInfo&)
{
    auto config = &ns::config();

    SectionTitle("Shaders");

    if (ImGui::BeginTable("limits", 2, ImGuiTableFlags_SizingStretchSame))
    {
        ImGui::TableNextColumn();
        if (bool extended = config->ExtendedLimits.value_or_default(); ImGui::Checkbox("Enable Extended Limits", &extended))
            config->ExtendedLimits = extended;
        ShowTooltip("Extended sliders limit for quality presets\n\n"
                    "Using this option changes resolution detection logic\n"
                    "and might cause issues and crashes!");

        ImGui::EndTable();
    }
}

void RenderAsiPlugins(const FrameInfo&)
{
    if (plugins::loaded().empty())
        return;

    ScopedCard card { "Loaded ASI Plugins" };
    for (const auto& name : plugins::loaded())
        ImGui::TextWrapped("%s", name.c_str());
}

void RenderSystemInfo(const FrameInfo& info)
{
    if (!ScopedCard::Shows("status_system"))
        return;

    ScopedCard card { "System" };

    // Long values get the whole row
    if (ImGui::BeginTable("statusSystem", 2, ImGuiTableFlags_SizingFixedFit))
    {
        ImGui::TableSetupColumn("##label");
        ImGui::TableSetupColumn("##value", ImGuiTableColumnFlags_WidthStretch);

        auto row = [&](const char* label, const std::string& value)
        {
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", label);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(value.c_str());
        };

        const auto api = info.gpu->apiVersion;
        row("GPU", info.gpu->deviceName);
        row("Vulkan", StrFmt("%u.%u.%u", VK_API_VERSION_MAJOR(api), VK_API_VERSION_MINOR(api), VK_API_VERSION_PATCH(api)));
        row("Game", executable_name());

        ImGui::TableNextColumn();
        ImGui::TextDisabled("Config");
        ImGui::TableNextColumn();
        ImGui::TextWrapped("%s", config_path().c_str());

        std::string asi;
        for (const auto& name : plugins::loaded())
            asi += asi.empty() ? name : ", " + name;
        if (!asi.empty())
            row("ASI", asi);

        ImGui::EndTable();
    }

    if (ImGui::BeginTable("statusRuntime", 4, ImGuiTableFlags_SizingStretchProp))
    {
        ImGui::TableSetupColumn("##l1", ImGuiTableColumnFlags_WidthStretch, 0.9f);
        ImGui::TableSetupColumn("##v1", ImGuiTableColumnFlags_WidthStretch, 1.1f);
        ImGui::TableSetupColumn("##l2", ImGuiTableColumnFlags_WidthStretch, 0.9f);
        ImGui::TableSetupColumn("##v2", ImGuiTableColumnFlags_WidthStretch, 1.1f);

        // Label and value, two pairs per row
        auto pair = [&](const char* label, const std::string& value, bool dim = false)
        {
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", label);

            ImGui::TableNextColumn();
            if (dim)
                ImGui::TextDisabled("%s", value.c_str());
            else
                ImGui::TextUnformatted(value.c_str());
        };

        const char* source = input::source;
        std::string ratioOverride = "Off";
        if (config().UpscaleRatioOverrideEnabled.value_or_default())
            ratioOverride = StrFmt("All %.2f", config().UpscaleRatioOverrideValue.value_or_default());
        else if (config().QualityRatioOverrideEnabled.value_or_default())
            ratioOverride = "Per preset";

        pair("API", "Vulkan");
        if (IsUpscalerActive())
        {
            pair("Input", currentFeature.input);
            pair("Render", StrFmt("%ux%u", currentFeature.render.width, currentFeature.render.height));
            pair("Output", StrFmt("%ux%u (%.2fx)", currentFeature.output.width, currentFeature.output.height, UpscaleRatio()));
            pair("Frames", std::to_string(currentFeature.frames));

            if (currentFeature.instances.size() > 1)
            {
                pair("Instances", std::to_string(currentFeature.instances.size()));
                ShowTooltip(UpscalerListTooltip().c_str());
            }
        }
        else
        {
            const char* idle = IdleInputs("FFX");
            pair("Input", idle ? std::string(idle) + " (idle)" : "None", true);
            pair("Render", "-", true);
            pair("Output", "-", true);
            pair("Frames", "-", true);
        }
        pair("Ratio override", ratioOverride, ratioOverride == "Off");
        const auto& mipBias = config().MipmapBiasOverride;
        pair("Mipmap bias", mipBias.has_value() ? StrFmt("%.3f", mipBias.value()) : "Off", !mipBias.has_value());
        const auto& anisotropy = config().AnisotropyOverride;
        pair("Anisotropy", anisotropy.has_value() ? std::to_string(anisotropy.value()) : "Auto", !anisotropy.has_value());
        pair("Display", StrFmt("%ux%u", info.extent.width, info.extent.height));
        pair("Format", FormatName(info.format));
        pair("Color", ColorSpaceName(info.color_space));
        pair("Present mode", PresentModeName(info.present_mode));
        pair("Images", std::to_string(info.image_count));
        pair("Menu input", source ? source : "None", !source);

        ImGui::EndTable();
    }

    // Too long for a pair
    ImGui::TextDisabled("Upscaler");
    ImGui::SameLine();
    if (IsUpscalerActive())
        ImGui::TextUnformatted(currentFeature.name.c_str());
    else
        ImGui::TextDisabled("None");
}

void RenderHooksAndFlags()
{
    if (ScopedCard::Shows("status_hooks"))
    {
        ScopedCard card { "Hooks" };

        if (ImGui::BeginTable("statusConfig", 3, ImGuiTableFlags_SizingStretchSame))
        {
            StatusFlag("NGX (DLSS)", ngx::seen());
            StatusFlag("FFX inputs", ffx_input::seen());
            const char* source = input::source;
            StatusFlag(source ? StrFmt("%s input", source).c_str() : "SDL input", source != nullptr);
            StatusFlag("FFX library", ffx::fsr4_provider() != nullptr);
            StatusFlag("VLK spoofing", config().VulkanSpoofing.value_or_default());
            StatusFlag("VLK ext. spoofing", config().VulkanExtensionSpoofing.value_or_default());
            StatusFlag("ASI plugins", config().LoadAsiPlugins.value_or_default());
            StatusFlag("Extended limits", config().ExtendedLimits.value_or_default(), true);

            ImGui::EndTable();
        }
    }

    if (!ScopedCard::Shows("status_init") || !IsUpscalerActive())
        return;

    ScopedCard card { "Init Flags" };

    if (ImGui::BeginTable("statusInit", 3, ImGuiTableFlags_SizingStretchSame))
    {
        StatusFlag("Auto exposure", currentFeature.auto_exposure);
        StatusFlag("Depth inverted", currentFeature.depth_inverted);
        StatusFlag("HDR", currentFeature.hdr);
        StatusFlag("Display res. MV", !currentFeature.low_res_motion);
        StatusFlag("Jitter cancel.", currentFeature.jittered_motion);
        StatusFlag("Output scaling", config().OutputScalingEnabled.value_or_default());
        StatusFlag("Sharp. override", config().OverrideSharpness.value_or_default());

        ImGui::EndTable();
    }
}

void RenderStatusInfo(const FrameInfo& info)
{
    // Dense on purpose, the whole page is meant to fit in a single screenshot
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                        ImVec2(ImGui::GetStyle().ItemSpacing.x, ImGui::GetStyle().ItemSpacing.y * 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(ImGui::GetStyle().CellPadding.x, 1.0f * theme::Scale()));

    RenderSystemInfo(info);
    RenderDetectedInfo();
    RenderHooksAndFlags();

    ImGui::PopStyleVar(2);
}

// SETTINGS -----------------------------
void RenderLoggingSettings(const FrameInfo&)
{
    auto config = &ns::config();

    SectionTitle("Logging");

    if (bool toFile = config->LogToFile.value_or_default(); ImGui::Checkbox("To File", &toFile))
    {
        config->LogToFile = toFile;
        log::prepare(*config);
    }

    ImGui::SameLine(0.0f, 6.0f);
    if (bool toConsole = config->LogToConsole.value_or_default(); ImGui::Checkbox("To Console", &toConsole))
    {
        config->LogToConsole = toConsole;
        log::prepare(*config);
    }

    ImGui::SameLine(0.0f, 6.0f);
    if (bool singleFile = config->LogSingleFile.value_or_default(); ImGui::Checkbox("Single File", &singleFile))
    {
        config->LogSingleFile = singleFile;
        log::prepare(*config);
    }

    const char* logLevels[] = { "Trace", "Debug", "Information", "Warning", "Error" };
    const char* selectedLevel = logLevels[std::clamp(config->LogLevel.value_or_default(), 0, 4)];

    if (ImGui::BeginCombo("Log Level", selectedLevel))
    {
        for (int n = 0; n < 5; n++)
        {
            if (ImGui::Selectable(logLevels[n], (config->LogLevel.value_or_default() == n)))
            {
                config->LogLevel = n;
                log::prepare(*config);
            }
        }

        ImGui::EndCombo();
    }
}

void RenderMenuScaleSettings(const FrameInfo&)
{
    auto config = &ns::config();

    SectionTitle("Menu");

    ImGui::PushItemWidth(100.0f * theme::Scale());

    if (theme::IsModern())
    {
        const auto autoScale = config->MenuScale.has_value() ? "Auto" : StrFmt("Auto (%dx)", (int) theme::Scale());
        const char* scales[] = { autoScale.c_str(), "1x", "2x" };
        int selected = config->MenuScale.has_value() ? (int) theme::Scale() : 0;

        if (ImGui::Combo("Menu Scale", &selected, scales, (int) std::size(scales)))
        {
            if (selected == 0)
                config->MenuScale.reset();
            else
                config->MenuScale = (float) selected;
        }

        ImGui::PopItemWidth();
        return;
    }

    auto autoText = config->MenuScale.has_value() ? "Auto" : StrFmt("Auto (%3.1f)", theme::Scale());
    // clang-format off
    const char* uiScales[] = { autoText.c_str(), "0.5", "0.6", "0.7", "0.8", "0.9", "1.0", "1.1",
                               "1.2", "1.3", "1.4", "1.5", "1.6", "1.7", "1.8", "1.9", "2.0" };
    // clang-format on

    const int _selectedScale =
        config->MenuScale.has_value() ? std::clamp((int) std::lround(config->MenuScale.value() * 10.0f) - 4, 1, 16) : 0;
    const char* selectedScaleName = uiScales[_selectedScale];

    if (ImGui::BeginCombo("Menu Scale", selectedScaleName))
    {
        for (int n = 0; n < (int) std::size(uiScales); n++)
        {
            if (ImGui::Selectable(uiScales[n], (_selectedScale == n)))
            {
                if (n == 0)
                    config->MenuScale.reset();
                else
                    config->MenuScale = 0.4f + (float) n / 10.0f;
            }
        }

        ImGui::EndCombo();
    }

    ImGui::PopItemWidth();
}

void RenderThemeSettings(const FrameInfo& info)
{
    auto config = &ns::config();

    // THEME -----------------------------
    ImGui::Spacing();
    if (auto ch = ScopedCollapsingHeader("Menu Theme and Color"); ch.IsHeaderOpen())
    {
        ScopedIndent indent {};
        ImGui::Spacing();

        static constexpr const char* themes[] = { "Dark", "Light", "Modern" }; // Same order as in MenuTheme
        int selected = (int) config->Theme.value_or_default();

        ImGui::SetNextItemWidth(150.0f * theme::Scale());
        if (ImGui::Combo("Theme", &selected, themes, (int) std::size(themes)))
        {
            config->Theme = (MenuTheme) selected;
        }

        // Comes with its own colors
        if (theme::IsModern())
        {
            ImGui::Spacing();
            return;
        }

        static constexpr std::pair<const char*, ImVec4> presets[] = {
            { "Blue", { 0.00f, 0.40f, 0.77f, 1.0f } },   { "Teal", { 0.00f, 1.00f, 0.91f, 1.0f } },
            { "Gray", { 0.54f, 0.54f, 0.54f, 1.0f } },   { "Yellow", { 1.00f, 0.89f, 0.00f, 1.0f } },
            { "Green", { 0.25f, 1.00f, 0.00f, 1.0f } },  { "Red", { 1.00f, 0.00f, 0.00f, 1.0f } },
            { "Orange", { 1.00f, 0.52f, 0.00f, 1.0f } }, { "Purple", { 0.576f, 0.00f, 1.00f, 1.0f } },
        };

        // Row of clickable swatches, same presets for the accent and the background
        auto presetSwatches = [&](const char* id, auto& r, auto& g, auto& b)
        {
            const float size = ImGui::GetFrameHeight();

            ImGui::PushID(id);
            for (const auto& [name, color] : presets)
            {
                if (name != presets[0].first)
                    ImGui::SameLine(0.0f, 4.0f);

                if (ImGui::ColorButton(name, color, ImGuiColorEditFlags_NoTooltip, ImVec2(size, size)))
                {
                    r = color.x;
                    g = color.y;
                    b = color.z;
                    theme::Changed();
                }

                ShowTooltip(name);
            }
            ImGui::PopID();
        };

        SectionTitle("Accent Colour");

        presetSwatches("accent", config->MenuAccentColorR, config->MenuAccentColorG, config->MenuAccentColorB);

        float accentColor[3] = { config->MenuAccentColorR.value_or_default(),
                                 config->MenuAccentColorG.value_or_default(),
                                 config->MenuAccentColorB.value_or_default() };

        if (ImGui::ColorEdit3("Custom Accent Color", accentColor, ImGuiColorEditFlags_NoColorMarkers))
        {
            config->MenuAccentColorR = accentColor[0];
            config->MenuAccentColorG = accentColor[1];
            config->MenuAccentColorB = accentColor[2];
            theme::Changed();
        }

        ImGui::Spacing();

        if (ImGui::Button("Reset Accent Color"))
        {
            config->MenuAccentColorR.reset();
            config->MenuAccentColorG.reset();
            config->MenuAccentColorB.reset();
            theme::Changed();
        }

        ImGui::Spacing();

        SectionTitle("Background Colour");

        presetSwatches("bg", config->MenuBGColorR, config->MenuBGColorG, config->MenuBGColorB);

        float bgColor[3] = { config->MenuBGColorR.value_or_default(), config->MenuBGColorG.value_or_default(),
                             config->MenuBGColorB.value_or_default() };

        if (ImGui::ColorEdit3("Custom BG Colour", bgColor, ImGuiColorEditFlags_NoColorMarkers))
        {
            config->MenuBGColorR = bgColor[0];
            config->MenuBGColorG = bgColor[1];
            config->MenuBGColorB = bgColor[2];
            theme::Changed();
        }

        ImGui::Spacing();

        auto alpha = config->MenuBGColorA.value_or_default();
        if (ImGui::SliderFloat("Background Alpha", &alpha, 0.0f, 1.0f))
        {
            config->MenuBGColorA = alpha;
            theme::Changed();
        }

        auto rounding = config->MenuRounding.value_or_default();
        if (ImGui::SliderFloat("Corner Rounding", &rounding, 0.0f, 16.0f, rounding < 0.5f ? "Square" : "%.0f px"))
        {
            config->MenuRounding = rounding;
            theme::Changed();
        }

        if (info.can_blur)
        {
            bool blur = config->MenuBlur.value_or_default();
            if (ImGui::Checkbox("Background Blur", &blur))
                config->MenuBlur = blur;
            ShowTooltip("Blur the game behind the menu\nOnly visible when Background Alpha is below 1");

            ImGui::BeginDisabled(!config->MenuBlur.value_or_default());

            auto blurStrength = config->MenuBlurStrength.value_or_default();
            if (ImGui::SliderFloat("Blur Strength", &blurStrength, 0.0f, 4.0f, "%.2f"))
                config->MenuBlurStrength = blurStrength;

            ImGui::EndDisabled();
        }

        ImGui::Spacing();

        if (ImGui::Button("Reset BG Colour"))
        {
            config->MenuBGColorR.reset();
            config->MenuBGColorG.reset();
            config->MenuBGColorB.reset();
            config->MenuBGColorA.reset();
            theme::Changed();
        }

        ImGui::Spacing();
    }
}

void RenderKeybindSettings(const FrameInfo&)
{
    auto config = &ns::config();

    SectionTitle("Keybinds");
    ScopedID sectionId { "Keybinds" };

    ImGui::TextUnformatted("Key combinations are currently NOT supported!");
    ImGui::TextUnformatted("Escape to cancel, Backspace to unbind");
    ImGui::Spacing();

    static KeyOption* waitingForKey = nullptr;

    const bool capturing = input::capturing_key; // read first, it is cleared last
    if (const int key = input::captured_key.exchange(0); key != 0 && waitingForKey != nullptr)
        *waitingForKey = key;
    if (!capturing)
        waitingForKey = nullptr;

    auto keybind = [&](const char* name, KeyOption& configKey)
    {
        ScopedID keyId { name };

        if (ImGui::Button(name))
        {
            waitingForKey = &configKey;
            input::captured_key = 0;
            input::capturing_key = true;
        }

        ImGui::SameLine();
        if (waitingForKey == &configKey)
        {
            ImGui::TextUnformatted("Press any key...");
            return;
        }

        ImGui::TextUnformatted(keys::name(configKey.value_or_default()).c_str());

        ImGui::SameLine();
        if (ImGui::Button("R"))
            configKey.reset();
    };

    keybind("Menu", config->ShortcutKey);
    keybind("FPS Overlay", config->FpsShortcutKey);
    keybind("FPS Overlay Cycle", config->FpsCycleShortcutKey);
    keybind("Frame Generation", config->FGShortcutKey);

    input::set_shortcuts(config->ShortcutKey.value_or_default(), config->FGShortcutKey.value_or_default(), config->FpsShortcutKey.value_or_default(),
                         config->FpsCycleShortcutKey.value_or_default());
}

// CUSTOM TAB -----------------------------
struct MenuBox
{
    const char* id;   // Saved to the config, the same as in OptiScaler
    const char* tab;  // Label of the tab it belongs to
    const char* name; // Shown in the Custom tab picker
    void (*draw)(const FrameInfo&);
    // Function that draws several boxes, ScopedCard::Shows(id) selects the one to draw
    void (*source)(const FrameInfo&) = nullptr;
    bool pinnable = true;
};

template <void (*render)(const FrameInfo&)> void Card(const FrameInfo& info)
{
    ScopedCard card;
    render(info);
}

// For the boxes in menu_post.cpp
template <void (*render)(const upscaler::Status&)> void FromStatus(const FrameInfo&) { render(currentFeature); }

void RenderTextureSettings(const FrameInfo&) { RenderApiAndTextureSettings(IsUpscalerActive()); }

void RenderCustomTabSettings(const FrameInfo&);

// Every box of every tab in the order they are drawn
// clang-format off
constexpr MenuBox boxes[] = {
    { "upscaler", "Upscaling", "Upscalers", [](const FrameInfo& info) { if (IsUpscalerActive()) Card<RenderActiveUpscalerSettings>(info); } },
    { "sharpness", "Upscaling", "Sharpness", [](const FrameInfo& info) { if (IsUpscalerActive()) Card<FromStatus<RenderActiveImageSettings>>(info); } },
    { "upscale_ratio", "Upscaling", "Upscale Ratio Override", [](const FrameInfo& info) { if (IsUpscalerActive()) Card<RenderUpscaleRatioSettings>(info); } },
    { "output_scaling", "Upscaling", "Output Scaling", [](const FrameInfo& info) { if (IsUpscalerActive()) Card<FromStatus<RenderOutputScalingSettings>>(info); } },
    { "shader_times", "Upscaling", "Per shader GPU times", [](const FrameInfo& info) { if (IsUpscalerActive()) Card<FromStatus<RenderShaderTimes>>(info); } },
    { "magnifier", "Upscaling", "Magnifier", [](const FrameInfo& info) { if (IsUpscalerActive()) Card<FromStatus<RenderMagnifierSettings>>(info); } },

    { "fg_selection", "Frame Gen", "Frame Generation", Card<RenderFrameGenerationSelection> },
    { "fg_flipmeter", "Frame Gen", "Frame Gen Settings", nullptr, RenderFrameGenerationRuntimeSettings },
    { "fg_nvngx", "Frame Gen", "Nvngx FG replacement", nullptr, RenderFrameGenerationRuntimeSettings },

    { "framerate", "Latency", "Framerate", Card<RenderFramerateSettings> },
    { "vsync", "Latency", "V-Sync", Card<RenderVsyncSettings> },

    { "mipmap", "Textures", "Mipmap Bias", nullptr, RenderTextureSettings },
    { "anisotropy", "Textures", "Anisotropic Filtering", nullptr, RenderTextureSettings },

    { "init_flags", "Compatibility", "Init Flags", [](const FrameInfo& info) { if (IsUpscalerActive()) Card<RenderInitFlagsSettings>(info); } },
    { "fsr_common", "Compatibility", "FSR Common Settings", [](const FrameInfo& info) { if (IsUpscalerActive()) Card<RenderFsrCommonSettings>(info); } },
    { "upscaler_inputs", "Compatibility", "Upscaler Inputs", Card<RenderUpscalerInputsSettings> },
    { "spoofing", "Compatibility", "Spoofing", [](const FrameInfo& info) { if (IsUpscalerActive()) Card<RenderSpoofingSettings>(info); } },
    { "plugins", "Compatibility", "Startup", Card<RenderStartupSettings> },
    { "shaders_limits", "Compatibility", "Shaders", [](const FrameInfo& info) { if (IsUpscalerActive()) Card<RenderShaderSettings>(info); } },

    { "menu_scale", "Menu", "Menu Scale", Card<RenderMenuScaleSettings> },
    { "theme", "Menu", "Theme and Color", Card<RenderThemeSettings> },
    { "fps_overlay", "Menu", "FPS Overlay", [](const FrameInfo&) { ScopedCard card; fps_overlay::RenderFpsOverlaySettings(); } },
    { "keybinds", "Menu", "Keybinds", Card<RenderKeybindSettings> },
    { "custom_tab", "Menu", "Custom Tab", Card<RenderCustomTabSettings>, nullptr, false },

    // Its tab draws it, that has another name
    { "loaded_asi_plugins", "Quirks / ASI", "Loaded ASI Plugins", RenderAsiPlugins },

    { "status_system", "Status", "System", nullptr, RenderStatusInfo },
    { "status_detected", "Status", "Detected", nullptr, RenderStatusInfo },
    { "status_hooks", "Status", "Hooks", nullptr, RenderStatusInfo },
    { "status_init", "Status", "Init Flags (active)", nullptr, RenderStatusInfo },
    { "logging", "Status", "Logging", Card<RenderLoggingSettings> },
};
// clang-format on

// Draws a single box, even when it's one of many drawn by the same function
void RenderMenuBox(const FrameInfo& info, const MenuBox& box)
{
    if (box.draw != nullptr)
    {
        box.draw(info);
        return;
    }

    ScopedCard::SetFilter(box.id);
    box.source(info);
    ScopedCard::SetFilter(nullptr);
}

// Ids are kept in a comma separated list
bool IsBoxPinned(std::string_view pinned, std::string_view id)
{
    for (size_t pos = pinned.find(id); pos != std::string_view::npos; pos = pinned.find(id, pos + 1))
    {
        const bool startOk = pos == 0 || pinned[pos - 1] == ',';
        const bool endOk = pos + id.size() == pinned.size() || pinned[pos + id.size()] == ',';

        if (startOk && endOk)
            return true;
    }

    return false;
}

// OptiScaler has more boxes, and the ini may be one of a Windows installation. It drops ids it doesn't know
std::string UnknownBoxes(std::string_view pinned)
{
    std::string unknown;

    while (!pinned.empty())
    {
        const std::string_view id = pinned.substr(0, pinned.find(','));
        pinned.remove_prefix(std::min(id.size() + 1, pinned.size()));

        if (!id.empty() && std::none_of(std::begin(boxes), std::end(boxes), [&](const MenuBox& box) { return id == box.id; }))
            unknown.append(",").append(id);
    }

    return unknown;
}

void RenderUpscalingState(const FrameInfo& info)
{
    if (IsUpscalerActive())
        return;

    Card<RenderUpscalerStateMessage>(info);
    RenderDetectedInfo();
}

void RenderCustomTab(const FrameInfo& info)
{
    const std::string pinned = config().CustomTabCards.value_or_default();

    bool anyPinned = false;
    const float startY = ImGui::GetCursorPosY();

    for (const auto& box : boxes)
    {
        if (!box.pinnable || !IsBoxPinned(pinned, box.id))
            continue;

        anyPinned = true;

        ImGui::PushID(box.id);

        // Explains why the upscaler settings are missing, the Upscaling tab draws it above its boxes
        if (std::strcmp(box.id, "upscaler") == 0 && !IsUpscalerActive())
            Card<RenderUpscalerStateMessage>(info);

        RenderMenuBox(info, box);
        ImGui::PopID();
    }

    // Boxes only show up when their feature is in use
    if (!anyPinned)
        ImGui::TextDisabled("Nothing picked yet, choose the boxes in Menu > Custom Tab");
    else if (ImGui::GetCursorPosY() == startY)
        ImGui::TextDisabled("None of the picked boxes are available right now");

    // Hint pinned to the bottom of the tab
    const float hintHeight = ImGui::GetFrameHeight();
    const float gap = ImGui::GetContentRegionAvail().y - hintHeight - ImGui::GetStyle().ItemSpacing.y;
    if (gap > 0.0f)
        ImGui::Dummy(ImVec2(0.0f, gap));
    else
        ImGui::Spacing();

    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    if (ImGui::SmallButton("Customise this tab"))
        requestedMenuTab = "Menu";
    ImGui::PopStyleColor(2);
}

void RenderCustomTabSettings(const FrameInfo&)
{
    auto config = &ns::config();

    SectionTitle("Custom Tab");

    if (bool enabled = config->CustomTabEnabled.value_or_default(); ImGui::Checkbox("Show Custom tab", &enabled))
        config->CustomTabEnabled = enabled;
    ShowTooltip("Adds a tab on top of the list that shows only the picked boxes");

    if (!config->CustomTabEnabled.value_or_default())
        return;

    ImGui::Spacing();

    if (auto ch = ScopedCollapsingHeader("Boxes to show"); ch.IsHeaderOpen())
    {
        const std::string pinned = config->CustomTabCards.value_or_default();
        std::string newPinned;
        bool changed = false;

        const char* lastTab = nullptr;
        bool tableOpen = false;

        for (const auto& box : boxes)
        {
            if (!box.pinnable)
                continue;

            if (lastTab == nullptr || std::strcmp(lastTab, box.tab) != 0)
            {
                if (tableOpen)
                    ImGui::EndTable();

                ImGui::TextDisabled("%s", box.tab);
                tableOpen = ImGui::BeginTable(box.tab, 2, ImGuiTableFlags_SizingStretchSame);
                lastTab = box.tab;
            }

            bool on = IsBoxPinned(pinned, box.id);

            if (tableOpen)
            {
                ImGui::TableNextColumn();

                ImGui::PushID(box.id);
                changed |= ImGui::Checkbox(box.name, &on);
                ImGui::PopID();
            }

            if (on)
                newPinned.append(",").append(box.id);
        }

        if (tableOpen)
            ImGui::EndTable();

        if (changed)
        {
            newPinned += UnknownBoxes(pinned);
            config->CustomTabCards = newPinned.empty() ? newPinned : newPinned.substr(1);
        }

        ImGui::Spacing();

        if (ImGui::Button("Reset Custom Tab"))
            config->CustomTabCards.reset();
    }
}

// WINDOW -----------------------------
float FooterPlotHeight()
{
    return ModernTheme::IsActive() ? ModernTheme::Units(28.0f) : ImGui::GetFrameHeight();
}

// Everything RenderMainMenuFooter draws, every item is followed by the item spacing
float FooterHeight()
{
    const auto& style = ImGui::GetStyle();

    // Graphs, buttons and the status bar
    if (ModernTheme::IsActive())
        return style.ItemSpacing.y * 4.0f + ImGui::GetTextLineHeight() + FooterPlotHeight() +
               ModernTheme::Units(ModernTheme::DialogButtonHeight) + ModernTheme::StatusPaneHeight();

    return 1.0f + style.ItemSpacing.y * 5.0f + ImGui::GetTextLineHeight() + FooterPlotHeight() +
           ImGui::GetFrameHeight();
}

void RenderMainMenuTabs(const FrameInfo& info)
{
    struct Tab
    {
        const char* group; // Groups are split by a line in the sidebar
        const char* label;
        void (*draw)(const FrameInfo&) = nullptr; // Drawn above the boxes of the tab
        bool (*visible)() = nullptr;              // Tab hidden when returned false
    };

    static constexpr Tab tabs[] = {
        { "main", "Custom", RenderCustomTab, [] { return config().CustomTabEnabled.value_or_default(); } },
        { "main", "Upscaling", RenderUpscalingState },
        { "main", "Frame Gen" },
        { "main", "Latency" },
        { "system", "Textures" },
        { "system", "Compatibility", [](const FrameInfo&) { if (!IsUpscalerActive()) ImGui::TextDisabled("No upscaler is active"); } },
        { "advanced", "Menu" },
        { "advanced", "ASI", RenderAsiPlugins, [] { return !plugins::loaded().empty(); } },
        { "advanced", "Status" },
    };

    // Tabs registered by plugins come after the built-in ones
    constexpr int builtinTabCount = (int) std::size(tabs);
    const auto pluginTabs = plugins::tabs();
    const int tabCount = builtinTabCount + (int) pluginTabs.size();

    auto isTabVisible = [&](int i) { return i >= builtinTabCount || tabs[i].visible == nullptr || tabs[i].visible(); };

    if (requestedMenuTab != nullptr)
    {
        for (int i = 0; i < builtinTabCount; i++)
        {
            if (std::strcmp(tabs[i].label, requestedMenuTab) == 0)
                selectedMenuTab = i;
        }

        requestedMenuTab = nullptr;
    }

    selectedMenuTab = std::clamp(selectedMenuTab, 0, tabCount - 1);

    // Selected tab can disappear, pick the first one that's visible
    for (int i = 0; i < builtinTabCount && !isTabVisible(selectedMenuTab); i++)
    {
        if (isTabVisible(i))
            selectedMenuTab = i;
    }

    auto drawTabContent = [&]()
    {
        if (selectedMenuTab >= builtinTabCount)
        {
            plugins::draw_tab(size_t(selectedMenuTab - builtinTabCount), theme::Scale());
            return;
        }

        const Tab& tab = tabs[selectedMenuTab];

        if (tab.draw != nullptr)
            tab.draw(info);

        void (*lastSource)(const FrameInfo&) = nullptr;

        for (const auto& box : boxes)
        {
            if (std::strcmp(box.tab, tab.label) != 0)
                continue;

            // A function with several boxes is drawn once for all of them
            if (box.draw != nullptr)
                box.draw(info);
            else if (box.source != lastSource)
                box.source(info);

            lastSource = box.source;
        }
    };

    // Tabs on top of the content instead of a sidebar
    if (ModernTheme::IsActive())
    {
        ImVector<ModernTheme::TabItem> items;
        std::vector<int> itemTabs;
        int selectedItem = 0;
        for (int i = 0; i < tabCount; i++)
        {
            if (!isTabVisible(i))
                continue;
            if (i == selectedMenuTab)
                selectedItem = items.Size;
            itemTabs.push_back(i);
            items.push_back({ i < builtinTabCount ? tabs[i].label : pluginTabs[size_t(i - builtinTabCount)].name.c_str() });
        }

        const float pageHeight = ImGui::GetContentRegionAvail().y - FooterHeight();

        const int clicked = ModernTheme::TabStrip(items, selectedItem, pageHeight);

        ImGui::PushID(selectedMenuTab);
        ModernTheme::BeginPage("##MenuTabBody", true);

        drawTabContent();

        ModernTheme::EndPage();
        ImGui::PopID();

        // On the next frame, so the tab and its page change together
        if (clicked >= 0)
            selectedMenuTab = itemTabs[size_t(clicked)];

        return;
    }

    const auto& style = ImGui::GetStyle();

    // Space kept free below for the frametime graph and the buttons
    const float footerHeight = FooterHeight();
    const float sidebarWidth = 130.0f * theme::Scale();
    const float tabHeight = ImGui::GetFrameHeight() * 1.35f;

    // Sidebar -----------------------------
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::BeginChild("##MenuSidebar", ImVec2(sidebarWidth, -footerHeight),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened);
    {
        const char* lastGroup = nullptr;

        for (int i = 0; i < tabCount; i++)
        {
            if (!isTabVisible(i))
                continue;

            const bool pluginTab = i >= builtinTabCount;
            const char* group = pluginTab ? "PLUGINS" : tabs[i].group;

            if (lastGroup != nullptr && strcmp(lastGroup, group) != 0)
                ImGui::Separator();

            lastGroup = group;

            const bool selected = selectedMenuTab == i;

            ImGui::PushID(i);
            if (ImGui::Selectable("##Tab", selected, 0, ImVec2(0.0f, tabHeight)))
                selectedMenuTab = i;
            ImGui::PopID();

            // Description comes from the plugin, so it isn't used as a format string
            const auto* plugin = pluginTab ? &pluginTabs[size_t(i - builtinTabCount)] : nullptr;
            if (plugin && !plugin->description.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            {
                ImGui::BeginTooltip();
                ImGui::TextUnformatted(plugin->description.c_str());
                ImGui::EndTooltip();
            }

            // Label is drawn manually to center it vertically
            const ImVec2 rectMin = ImGui::GetItemRectMin();
            auto drawList = ImGui::GetWindowDrawList();

            drawList->AddText(
                ImVec2(rectMin.x + 6.0f * theme::Scale(), rectMin.y + (tabHeight - ImGui::GetTextLineHeight()) * 0.5f),
                ImGui::GetColorU32(ImGuiCol_Text), plugin ? plugin->name.c_str() : tabs[i].label);
        }

        // Compact state of the upscaler and FG pinned to the bottom of the sidebar
        const auto statusItems = GetCompactStatus();
        const float statusHeight =
            1.0f + ImGui::GetTextLineHeightWithSpacing() * (float) statusItems.size() + style.ItemSpacing.y;
        const float gap = ImGui::GetContentRegionAvail().y - statusHeight - style.ItemSpacing.y;
        if (gap > 0.0f)
            ImGui::Dummy(ImVec2(0.0f, gap));

        ImGui::Separator();
        ImGui::Spacing();

        for (const auto& item : statusItems)
        {
            ImGui::TextDisabled("%s", item.label);
            ImGui::SameLine(0.0f, 8.0f * theme::Scale());
            ImGui::TextColored(item.color, "%s", item.text.c_str());
        }
    }

    ImGui::EndChild();

    ImGui::SameLine();

    // Scrollable content of the tab -----------------------------
    ImGui::BeginChild("##MenuContent", ImVec2(0.0f, -footerHeight), ImGuiChildFlags_NavFlattened,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    // Own ID per tab, so every tab remembers its scroll position
    ImGui::PushID(selectedMenuTab);
    ImGui::BeginChild("##MenuTabBody", ImVec2(0.0f, 0.0f));

    drawTabContent();

    ImGui::EndChild();
    ImGui::PopID();

    ImGui::EndChild();
    ImGui::PopStyleColor();
}

void RenderFrameTimeGraph()
{
    // With frame generation what is shown, averaged as in the FPS overlay
    const auto fg = framegen::status();
    const float frameTime = fg.generated > 0 && fg.output_fps > 0.0f ? 1000.0f / fg.output_fps : gFrameTimes.At(plotWidth - 1);

    // The history starts out empty
    float sum = 0.0f;
    int frames = 0;
    for (float time : gFrameTimes.data)
    {
        sum += time;
        frames += time > 0.0f;
    }
    const float averageFrameTime = frames > 0 ? sum / (float) frames : 0.0f;

    ImGui::Text("Frametime: %.2fms / %.1ffps (avg: %.1ffps)", frameTime, frameTime > 0.0f ? 1000.0f / frameTime : 0.0f,
                averageFrameTime > 0.0f ? 1000.0f / averageFrameTime : 0.0f);

    PlotLinesWithRange(
        "##FrameTime",
        [](void* rb, int idx) -> float { return static_cast<RingBuffer<float, plotWidth>*>(rb)->At(idx); },
        &gFrameTimes, plotWidth, ImVec2(0.0f, FooterPlotHeight()));
}

void RenderUpscalerTimeGraph()
{
    if (!IsUpscalerActive())
        return;

    // The history starts out empty
    float sum = 0.0f;
    int frames = 0;
    for (float time : gUpscalerTimes.data)
    {
        sum += time;
        frames += time > 0.0f;
    }

    const float last = gUpscalerTimes.At(plotWidth - 1);
    const float average = frames > 0 ? sum / (float) frames : 0.0f;

    // Combined time of all the active upscalers
    if (currentFeature.instances.size() > 1)
    {
        ImGui::Text("Upscalers (%zu): %.2fms (avg: %.2fms)", currentFeature.instances.size(), last, average);
        ShowTooltip(UpscalerListTooltip().c_str());
    }
    else
    {
        ImGui::Text("Upscaler GPU time: %.2fms (avg: %.2fms)", last, average);
    }

    PlotLinesWithRange(
        "##UpscalerTime",
        [](void* rb, int idx) -> float { return static_cast<RingBuffer<float, plotWidth>*>(rb)->At(idx); },
        &gUpscalerTimes, plotWidth, ImVec2(0.0f, FooterPlotHeight()));
}

void RenderMainMenuBottomBar()
{
    const auto saveLabel = "Save Settings";
    const auto closeLabel = "Close";

    if (ModernTheme::IsActive())
    {
        const float spacing = ModernTheme::Units(6.0f);
        const float buttonsWidth =
            ModernTheme::DialogButtonWidth(saveLabel) + spacing + ModernTheme::DialogButtonWidth(closeLabel);

        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - buttonsWidth);

        if (ModernTheme::DialogButton(saveLabel, true))
            SaveSettings();

        ImGui::SameLine(0.0f, spacing);

        if (ModernTheme::DialogButton(closeLabel))
            CloseMenu();

        // Status bar, panes of the same width
        const auto items = GetCompactStatus();
        const float gap = ModernTheme::Units(2.0f);
        const float count = (float) items.size();
        const float width = std::floor((ImGui::GetContentRegionAvail().x - gap * (count - 1.0f)) / count);

        for (size_t i = 0; i < items.size(); i++)
        {
            if (i > 0)
                ImGui::SameLine(0.0f, gap);

            // The last one also takes what's left from the rounding
            ModernTheme::StatusPane(items[i].label, items[i].text.c_str(), items[i].color,
                                    i + 1 < items.size() ? width : 0.0f);
        }

        return;
    }

    // BOTTOM LINE ---------------
    auto& style = ImGui::GetStyle();
    float rightButtonsWidth = ImGui::CalcTextSize(saveLabel, nullptr, true).x +
                              ImGui::CalcTextSize(closeLabel, nullptr, true).x + style.FramePadding.x * 4.0f + 6.0f;

    float avail = ImGui::GetContentRegionAvail().x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - rightButtonsWidth);

    if (ImGui::Button(saveLabel))
        SaveSettings();

    ImGui::SameLine(0.0f, 6.0f);

    if (ImGui::Button(closeLabel))
        CloseMenu();
}

void RenderMainMenuFooter()
{
    if (!ModernTheme::IsActive())
    {
        ImGui::Separator();
        ImGui::Spacing();
    }

    // Placed by hand instead of using a table or SameLine. Both of them carry the text baseline of the
    // first graph over to the second one, which made it sit a few pixels lower
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float graphWidth = (ImGui::GetContentRegionAvail().x - spacing) * 0.5f;
    const ImVec2 startPos = ImGui::GetCursorPos();

    ImGui::PushItemWidth(graphWidth);

    RenderFrameTimeGraph();
    const float endY = ImGui::GetCursorPosY();

    // The indent is needed because the cursor goes back to the left edge after every item
    ImGui::SetCursorPosY(startPos.y);
    ImGui::Indent(graphWidth + spacing);
    RenderUpscalerTimeGraph();
    ImGui::Unindent(graphWidth + spacing);

    ImGui::PopItemWidth();

    ImGui::SetCursorPosY(endY);

    RenderMainMenuBottomBar();
}

// API | GPU | Input, above the tabs
void RenderGameInfoRow(const FrameInfo& info)
{
    // Game name is in the window title
    ScopedCard card;
    const std::string line = StrFmt("Vulkan | %s | Input: %s", info.gpu->deviceName,
                                    currentFeature.active ? currentFeature.input.c_str() : "None");

    const float avail = ImGui::GetContentRegionAvail().x;
    const float textWidth = ImGui::CalcTextSize(line.c_str()).x;
    if (textWidth < avail)
    {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - textWidth) * 0.5f);
        ImGui::TextUnformatted(line.c_str());
    }
    else
    {
        ImGui::TextWrapped("%s", line.c_str());
    }
}

bool RenderMainMenuWindow(const FrameInfo& info)
{
    bool blurUsed = false;
    const auto& io = ImGui::GetIO();
    const bool modernTheme = theme::IsModern();

    // Overlays keep the regular look
    ModernTheme::Scope modernScope(modernTheme);

    ImGui::PushFont(nullptr, theme::MenuFontSize(theme::Scale()));

    // Fixed width, only the tab content scrolls. Keeps the menu from growing or shrinking when tabs change
    // Height can be changed by the user with the resize grip and is stored unscaled in the config
    const ImGuiWindowFlags mainFlags = ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse |
                                       ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

    const float wantedHeight = config().MenuHeight.has_value() ? config().MenuHeight.value()
                               : modernTheme                   ? 680.0f
                                                               : config().MenuHeight.value_or_default();
    const float menuWidth = std::min((modernTheme ? 560.0f : 680.0f) * theme::Scale(), io.DisplaySize.x - 20.0f);
    const float maxMenuHeight = io.DisplaySize.y - 20.0f;
    const float minMenuHeight = std::min(300.0f * theme::Scale(), maxMenuHeight);
    const float menuHeight = std::clamp(wantedHeight * theme::Scale(), minMenuHeight, maxMenuHeight);

    ImGui::SetNextWindowSize(ImVec2(menuWidth, menuHeight), ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints(ImVec2(menuWidth, minMenuHeight), ImVec2(menuWidth, maxMenuHeight));

    const std::string windowTitle =
        StrFmt("NativeScaler " NATIVESCALER_VERSION " - %s###NativeScalerMenu", executable_name().c_str());

    bool menuOpen = true;

    if (ImGui::Begin(windowTitle.c_str(), modernTheme ? &menuOpen : nullptr, mainFlags))
    {
        // API, GPU and input, above the tabs.
        RenderGameInfoRow(info);

        // Tabs on the left, tab content on the right.
        RenderMainMenuTabs(info);

        // Graph and buttons, always visible regardless of the selected tab.
        RenderMainMenuFooter();

        auto winSize = ImGui::GetWindowSize();
        auto winPos = ImGui::GetWindowPos();

        // Menu was resized by the user
        if (std::abs(winSize.y - menuHeight) > 0.5f)
            config().MenuHeight = std::round(winSize.y / theme::Scale());

        if (lastPosition.x < -900.0f || (lastPosition.x >= winPos.x - 1.0f && lastPosition.y >= winPos.y - 1.0f &&
                                         lastPosition.x <= winPos.x + 1.0f && lastPosition.y <= winPos.y + 1.0f))
        {
            float posX;
            float posY;

            posX = ((float) io.DisplaySize.x - winSize.x) / 2.0f;
            posY = ((float) io.DisplaySize.y - winSize.y) / 2.0f;

            // don't position menu outside of screen
            if (posX < 0.0 || posY < 0.0)
            {
                posX = 50;
                posY = 50;
            }

            ImGui::SetWindowPos(ImVec2 { posX, posY });
            lastPosition.x = posX;
            lastPosition.y = posY;
        }

        // Blurred game image behind the window, the semi transparent window background tints it
        if (info.blur_texture != VK_NULL_HANDLE && blurs_background())
        {
            const ImVec2 blurMin = ImGui::GetWindowPos();
            const ImVec2 blurMax = ImVec2(blurMin.x + ImGui::GetWindowWidth(), blurMin.y + ImGui::GetWindowHeight());
            const ImVec2 uvMul =
                ImVec2(info.blur_uv_scale[0] / io.DisplaySize.x, info.blur_uv_scale[1] / io.DisplaySize.y);
            const float offset = info.blur_uv_offset;

            ImGui::GetBackgroundDrawList()->AddImageRounded(
                (ImTextureID) info.blur_texture, blurMin, blurMax,
                ImVec2(blurMin.x * uvMul.x + offset, blurMin.y * uvMul.y + offset),
                ImVec2(blurMax.x * uvMul.x + offset, blurMax.y * uvMul.y + offset), IM_COL32_WHITE,
                ImGui::GetStyle().WindowRounding);

            blurUsed = true;
        }
    }
    ImGui::End();

    RenderMipmapBiasWindow(currentFeature, IsUpscalerActive(), mainFlags);

    if (!menuOpen)
        CloseMenu();

    ImGui::PopFont();
    return blurUsed;
}

void RenderSplashWindow()
{
    constexpr double fadeTime = 1000.0;

    const auto& io = ImGui::GetIO();
    const double now = MillisecondsNow();

    splashHeight = 0.0f;
    if (now <= splashStart || now >= splashLimit)
        return;

    const bool useTheme = config().OverlaysUseTheme.value_or_default();

    float windowAlpha = 1.0f;
    if (const double diff = now - splashStart; diff < fadeTime)
        windowAlpha = (float) (diff / fadeTime);
    else if (const double diff = splashLimit - now; diff < fadeTime)
        windowAlpha = (float) (diff / fadeTime);

    ImGui::SetNextWindowSize({ 0.0f, 0.0f });
    ImGui::SetNextWindowBgAlpha(config().FpsOverlayAlpha.value_or_default());
    ImGui::SetNextWindowPos(splashPosition, ImGuiCond_Always);

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, windowAlpha);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12, 8));
    ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(0, 0, 0, 0));
    if (!useTheme)
    {
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }

    if (ImGui::Begin("Splash", nullptr,
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDecoration |
                         ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing |
                         ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs))
    {
        ImGui::PushFont(nullptr, theme::MenuFontSize(std::max(1.0f, io.DisplaySize.y / 720.0f)));

        ImGui::Text("NativeScaler - %s for menu", keys::name(config().ShortcutKey.value_or_default()).c_str());
        ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, 0.7f), "%s", splashMessage);

        ImGui::PopFont();

        splashHeight = ImGui::GetWindowSize().y;
        splashPosition = ImVec2(0.0f, io.DisplaySize.y - splashHeight);
    }
    ImGui::End();

    ImGui::PopStyleColor(useTheme ? 1 : 3);
    ImGui::PopStyleVar(2);
}
} // namespace

bool init()
{
    if (inited)
        return false;

    inited = true;
    lastPosition = ImVec2(-1000.0f, -1000.0f);
    theme::Init();

    // ImGui's own clipboard doesn't leave the process
    if (input::source != nullptr)
    {
        auto& platform = ImGui::GetPlatformIO();
        platform.Platform_GetClipboardTextFn = [](ImGuiContext*) -> const char*
        {
            static std::string text;
            text = input::clipboard_text();
            return text.c_str();
        };
        platform.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) { input::set_clipboard_text(text); };
    }
    return true;
}

void shutdown()
{
    fps_overlay::Shutdown();
    theme::Shutdown();
    inited = false;
}

bool present(VkExtent2D screen)
{
    const double now = MillisecondsNow();

    if (lastTime > 0.0)
    {
        const float gameTime = (float) (now - lastTime);
        gGameFrameTimes.Push(gameTime);

        // As in OptiScaler the output's own intervals while frames are generated
        const auto intervals = framegen::take_intervals();
        for (const float interval : intervals)
            gFrameTimes.Push(interval);
        if (intervals.empty() && framegen::status().generated == 0)
            gFrameTimes.Push(gameTime);
    }
    lastTime = now;

    if (reload_changed_config())
    {
        upscaler::apply_config();
        frame_limit::apply_config();
        present_mode::apply_config();
        sampler_overrides::apply_config();
        framegen::apply_config();
    }
    HandleFrameGenerationShortcut();
    if (!input::menu_visible)
        CloseMipmapBiasWindow();

    currentFeature = upscaler::status(screen);
    // As in OptiScaler the last one stays while there is none, after the game made a new feature for example
    gUpscalerTimes.Push(currentFeature.gpu_time > 0.0f ? currentFeature.gpu_time : gUpscalerTimes.At(plotWidth - 1));

    if (splashLimit == 0.0)
    {
        splashStart = now + 100.0;
        splashLimit = config().DisableSplash.value_or_default() ? now : splashStart + splashTime;
        splashMessage = splashText[std::random_device {}() % std::size(splashText)];
    }

    const bool showFps = fps_overlay::HandleShortcuts();
    return showFps || input::menu_visible || notifications::any() || (now > splashStart && now < splashLimit);
}

void before_frame(const ImGuiIO& io)
{
    theme::Update(io);
    fps_overlay::UpdateOverlayFont();

    // Without the menu nothing reacts to the mouse, which stays where it was last seen in the menu
    ImGui::GetIO().ConfigFlags = input::menu_visible ? ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad
                                                     : ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoKeyboard;
    auto& backendFlags = ImGui::GetIO().BackendFlags;
    backendFlags = input::has_gamepad ? backendFlags | ImGuiBackendFlags_HasGamepad : backendFlags & ~ImGuiBackendFlags_HasGamepad;
}

bool blurs_background()
{
    return input::menu_visible && config().MenuBlur.value_or_default() &&
           ImGui::GetStyleColorVec4(ImGuiCol_WindowBg).w < 1.0f;
}

float blur_strength() { return std::clamp(config().MenuBlurStrength.value_or_default(), 0.0f, 4.0f); }

bool draw(const FrameInfo& info)
{
    bool blurUsed = false;
    RenderSplashWindow();
    notifications::render(ImGui::GetIO().DisplaySize.y);
    fps_overlay::RenderPerformanceOverlay({ lastTime, &gFrameTimes, &gGameFrameTimes, &gUpscalerTimes,
                                            IsUpscalerActive() ? &currentFeature : nullptr, splashHeight });

    const bool visible = input::menu_visible;
    if (visible)
    {
        blurUsed = RenderMainMenuWindow(info);
        upscaler::apply_config(); // whatever was changed
        frame_limit::apply_config();
        present_mode::apply_config();
        sampler_overrides::apply_config();
        framegen::apply_config();
    }

    input::want_text = visible && ImGui::GetIO().WantTextInput;
    input::cursor = visible ? ImGui::GetMouseCursor() : ImGuiMouseCursor_Arrow;
    return blurUsed;
}
} // namespace ns::menu
