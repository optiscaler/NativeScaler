#include "core/config.hpp"
#include "core/log.hpp"
#include "menu/input/keys.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <dlfcn.h>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <string_view>
#include <type_traits>
#include <unistd.h>
#include <utility>
#include <vector>

namespace ns
{
namespace
{
std::string trim(const std::string& s)
{
    const auto first = s.find_first_not_of(" \t\r");
    if (first == std::string::npos)
        return {};
    return s.substr(first, s.find_last_not_of(" \t\r") - first + 1);
}

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

// Numbers go through <charconv>: games set the user's locale, where the decimal separator may be a comma.
void parse(Option<std::string>& option, const std::string& value) { option = value; }
// As OptiScaler's read functions, a value with anything else in it is the same as auto
void parse(Option<bool>& option, const std::string& value)
{
    if (const auto text = lower(value); text == "true" || text == "false")
        option = text == "true";
}
template <typename T> std::optional<T> parse_number(std::string_view text)
{
    if (text.starts_with('+'))
        text.remove_prefix(1);
    T number {};
    const auto* const end = text.data() + text.size();
    std::from_chars_result result;
    if constexpr (std::is_integral_v<T>)
    {
        const bool hex = text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X') && text[2] != '-';
        result = std::from_chars(text.data() + (hex ? 2 : 0), end, number, hex ? 16 : 10);
    }
    else
    {
        result = std::from_chars(text.data(), end, number);
        if (!std::isfinite(number))
            return std::nullopt;
    }
    return result.ec == std::errc() && result.ptr == end ? std::optional(number) : std::nullopt;
}
template <typename T>
    requires std::is_arithmetic_v<T>
void parse(Option<T>& option, const std::string& value)
{
    // Unsigned ones are read as int as well: too large above 0x7fffffff, and -1 is the largest
    using Number = std::conditional_t<std::is_integral_v<T>, int, T>;
    if (const auto number = parse_number<Number>(value))
        option = T(*number);
}

// The enums saved as a number, out of range ones are limited by LimitOverlaySettings
template <typename T>
    requires std::is_same_v<std::underlying_type_t<T>, uint32_t>
void parse(Option<T>& option, const std::string& value)
{
    if (const auto number = parse_number<int>(value))
        option = T(*number);
}

constexpr const char* kThemes[] = { "dark", "light", "modern" }; // Same order as in MenuTheme
void parse(Option<MenuTheme>& option, const std::string& value)
{
    option = MenuTheme::Dark; // for unknown ones
    for (int i = 0; i < int(std::size(kThemes)); i++)
        if (lower(value) == kThemes[i])
            option = MenuTheme(i);
}

// Also as in OptiScaler's OptiTypes.h, where lcda is only read
constexpr std::pair<SharpenShader, const char*> kSharpenShaders[] = {
    { SharpenShader::RCAS, "rcas" },          { SharpenShader::DepthAware, "da" },   { SharpenShader::DepthAwareDAS, "das" },
    { SharpenShader::DepthAwareDAS, "lcda" }, { SharpenShader::BabaNeural, "baba" }, { SharpenShader::OptiSharpen, "opti" },
};
void parse(Option<SharpenShader>& option, const std::string& value)
{
    option = SharpenShader::RCAS;
    for (const auto& [shader, name] : kSharpenShaders)
        if (lower(value) == name)
            option = shader;
}
void parse(Option<Scaler>& option, const std::string& value)
{
    switch (parse_number<int>(value).value_or(-1))
    {
    case 0: option = Scaler::FSR1; break;
    // Values from older ini files, these scalers no longer exist. As in OptiScaler, the remaining one closest in look
    case 2: // Catmull-Rom
    case 3: // Lanczos2
    case 5: // Kaiser2
    case 1: option = Scaler::Bicubic; break;
    case 6: // Kaiser3
    case 4: option = Scaler::Lanczos3; break;
    case 7: option = Scaler::Magic; break;
    default: break;
    }
}

std::string print(const std::string& value) { return value; }
std::string print(bool value) { return value ? "true" : "false"; }
std::string print(MenuTheme value) { return kThemes[int(value)]; }
std::string print(SharpenShader value)
{
    for (const auto& [shader, name] : kSharpenShaders)
        if (shader == value)
            return name;
    return "auto";
}
std::string print(Scaler value) { return std::to_string(int(value)); }
template <typename T> std::string print(T value)
{
    char buffer[64];
    if constexpr (std::is_enum_v<T>)
        return print(std::underlying_type_t<T>(value));
    else if constexpr (std::is_floating_point_v<T>) // six decimals, as OptiScaler has them from std::to_string
        return { buffer, std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::fixed, 6).ptr };
    else
        return { buffer, std::to_chars(buffer, buffer + sizeof(buffer), value).ptr };
}
std::string print_hex(uint32_t value)
{
    char buffer[16] = "0x";
    return { buffer, std::to_chars(buffer + 2, buffer + sizeof(buffer), value, 16).ptr };
}
std::string saved_value(const auto& option)
{
    const auto value = option.value_for_config();
    return value ? print(*value) : "auto";
}
std::string saved_value(const KeyOption& option) // unbound is -1
{
    const auto value = option.value_for_config();
    return !value ? "auto" : *value > 0 ? print_hex(uint32_t(*value)) : print(*value);
}
std::string saved_value(const Option<uint32_t>& option) // colors
{
    const auto value = option.value_for_config();
    return value ? print_hex(*value) : "auto";
}

// Everything in the file as text, for plugins. Changed ones are written with the next save
struct RawValue
{
    std::string section, key; // as written
    std::optional<std::string> value;
    bool changed = false;
};
std::mutex g_raw_mutex; // and the file
std::map<std::pair<std::string, std::string>, RawValue> g_raw;

// Every setting in the order it is saved in, visit(section, key, comment, option)
template <typename ConfigType, typename Visitor> void visit_options(ConfigType& c, Visitor&& visit)
{
    visit("Upscalers", "VulkanUpscaler",
          "What runs in place of the game's DLSS: ffx (amd_fidelityfx_upscaler_vk.so, FSR 4.x), fsr31, fsr22 (FSR 2.3),\n"
          "; the name of a custom upscaler, or dlss (leaves it alone, read when the game starts)\n"
          "; Default (auto) is ffx, or fsr31 when that can't run, and dlss with an NVIDIA GPU", c.VulkanUpscaler);
    visit("FrameGen", "Enabled", "Enables Frame Generation\n; true or false - Default (auto) is false", c.FGEnabled);
    visit("FrameGen", "FGInput",
          "Selected FG Input/Source, read when the game starts\n"
          "; upscaler - Upscaler must be enabled\n"
          "; nofg, upscaler - Default (auto) is nofg", c.FGInput);
    visit("FrameGen", "FGOutput",
          "Selected FG Output, read when the game starts\n"
          "; flipmeter - frames of the FGNvngxReplacement, shown in time by the compositor or NativeScaler\n"
          "; nofg, flipmeter - Default (auto) is nofg", c.FGOutput);
    visit("FrameGen", "FGNvngxReplacement",
          "What generates the frames: FSR FG (FSR 3.1, 2X only)\n"
          "; Or the name of a custom FG with 'dlssg', a library with the API of libnvidia-ngx-dlssg.so\n"
          "; Default (auto) is FSR FG", c.FGNvngxReplacement);
    visit("FrameGen", "SkipReset",
          "Ignores Reset signals coming from FG inputs\n; true or false - Default (auto) is false", c.FGSkipReset);
    visit("FlipMeter", "InterpolationCount",
          "Sets interpolated frame count (MFG) of the Flip Meter output\n"
          "; 1 = 2X | 2 = 3X | 3 = 4X | 4 = 5X | 5 = 6X\n"
          "; Default (auto) is 1", c.FGFlipMeterInterpolationCount);
    visit("Inputs", "EnableDlssInputs",
          "Hook NVIDIA's NGX (libnvidia-ngx.so.1) and use Dlss Inputs, read when the game starts\n"
          "; true or false - Default (auto) is true", c.EnableDlssInputs);
    visit("Inputs", "EnableFfxInputs",
          "Hook the FidelityFX API (amd_fidelityfx_upscaler_vk.so), read when the game starts\n"
          "; true or false - Default (auto) is true", c.EnableFfxInputs);
    visit("Framerate", "FramerateLimit",
          "Frame rate limit that uses Reflex whenever possible\n"
          "; This includes any tech that replaces Reflex like XeLL or AntiLag 2\n"
          "; Generated frames count too, 120 with 2X is 60 from the game\n"
          "; float - Default (auto) is 0.0 (disabled)", c.FramerateLimit);
    visit("FSR", "VerticalFov", "Camera vertical FOV for FSR 3.1, 0.0 to 180.0 - Default (auto) is 60.0", c.FsrVerticalFov);
    visit("FSR", "HorizontalFov", "Used when the vertical one isn't set, 0.0 to 180.0 - Default (auto) is off",
          c.FsrHorizontalFov);
    visit("FSR", "CameraNear", "Default (auto) is 0.1", c.FsrCameraNear);
    visit("FSR", "CameraFar", "Default (auto) is 100000.0", c.FsrCameraFar);
    visit("FSR", "UseFsrInputValues",
          "Camera values of FSR inputs go before the ones above - true or false - Default (auto) is true",
          c.FsrUseFsrInputValues);
    visit("FSR", "UpscalerIndex", "Upscaler of amd_fidelityfx_upscaler_vk.so, in the order it reports them - Default (auto) is 0",
          c.FfxUpscalerIndex);
    visit("FSR", "DebugView", "true or false - Default (auto) is false", c.FsrDebugView);
    visit("FSR", "VelocityFactor",
          "FSR 3.1, 0.0 to 1.0, lower is more stable, higher has less ghosting - Default (auto) is 0.5", c.FsrVelocity);
    visit("FSR", "ReactiveScale", "FSR 3.1, 0.0 or more - Default (auto) is 0.333", c.FsrReactiveScale);
    visit("FSR", "ShadingScale", "FSR 3.1, 0.0 or more - Default (auto) is 0.5", c.FsrShadingScale);
    visit("FSR", "AccAddPerFrame", "FSR 3.1, 0.0 to 1.0 - Default (auto) is 0.333", c.FsrAccAddPerFrame);
    visit("FSR", "MinDisOccAcc", "FSR 3.1, -1.0 to 1.0 - Default (auto) is 0.0", c.FsrMinDisOccAcc);
    visit("FSR", "UseReactiveMaskForTransparency", "Use DLSS's mask as transparency mask - Default (auto) is true",
          c.FsrUseMaskForTransparency);
    visit("FSR", "DlssReactiveMaskBias", "Above 0.0 DLSS's mask is also the reactive mask - Default (auto) is 0.0",
          c.DlssReactiveMaskBias);
    visit("FSR", "Fsr4EnableWatermark", "true or false - Default (auto) is false", c.Fsr4EnableWatermark);
    visit("FSR", "FsrNonLinearColorSpace",
          "The game's color is non-linear, sRGB or PQ - true or false - Default (auto) is false", c.FsrNonLinearColorSpace);
    visit("FSR", "FsrNonLinearSRGB", nullptr, c.FsrNonLinearSRGB);
    visit("FSR", "FsrNonLinearPQ", nullptr, c.FsrNonLinearPQ);
    visit("Sharpness", "Shader",
          "Used when [CAS] Enabled is true: rcas, da, das, baba or opti - Default (auto) is rcas\n"
          "; rcas: AMD's Robust Contrast-Adaptive Sharpening\n"
          "; da: RCAS with depth-based edge detection, das: smarter and heavier\n"
          "; baba: small neural network from the BaBa ReShade shaders\n"
          "; opti: OptiSharpen, small neural network trained for OptiScaler", c.SharpnessShader);
    visit("Sharpness", "OverrideSharpness",
          "Use the value below instead of the game's - true or false - Default (auto) is false", c.OverrideSharpness);
    visit("Sharpness", "Sharpness", "0.0 to 1.0 - Default (auto) is 0.4", c.Sharpness);
    visit("OutputScaling", "Enabled", "Enable Output Scaling - true or false - Default (auto) is false", c.OutputScalingEnabled);
    visit("OutputScaling", "Multiplier", "Output Scaling ratio, 0.5 - 3.0 - Default (auto) is 1.5", c.OutputScalingMultiplier);
    visit("OutputScaling", "Downscaler",
          "Downscaler to use for Output Scaling\n"
          "; 0 = FSR1 (Bicubic above a ratio of 2.0) | 1 = Bicubic | 4 = Lanczos3 | 7 = MAGIC\n"
          "; Default (auto) is 0 (FSR1)", c.OutputScalingDownscaler);
    visit("CAS", "Enabled", "Enables the sharpening shader - true or false - Default (auto) is false", c.RcasEnabled);
    visit("CAS", "MotionSharpnessEnabled", "Enable Motion Sharpness - true or false - Default (auto) is false",
          c.MotionSharpnessEnabled);
    visit("CAS", "MotionSharpness",
          "Sharpening will be added or removed according to motion length, -1.3 to 1.3 - Default (auto) is 0.2",
          c.MotionSharpness);
    visit("CAS", "MotionThreshold",
          "How much a pixel should move before Motion Sharpness is applied, 0.0 - 100.0 - Default (auto) is 0.0",
          c.MotionThreshold);
    visit("CAS", "MotionScaleLimit",
          "How much a pixel should move to reach maximum MotionSharpness value, 0.0 - 100.0 - Default (auto) is 10.0",
          c.MotionScaleLimit);
    visit("CAS", "ContrastEnabled", "Enable Contrast based sharpening - true or false - Default (auto) is false",
          c.ContrastEnabled);
    visit("CAS", "Contrast", "Lowers sharpness at high contrast areas, 0.0 - 2.0  - Default (auto) is 0.0", c.Contrast);
    visit("CAS", "SharpenerDebug",
          "Reddish hue for added, greenish for reduced sharpness, blue tint for detected edges in Depth Aware sharpening\n"
          "; true or false - Default (auto) is false", c.MotionSharpnessDebug);
    visit("CAS", "DADepthScale", "How strongly sharpening is reduced across depth edges - Default (auto) is 35.0",
          c.DADepthScale);
    visit("CAS", "DADepthBias", "Ignores small depth differences before edge detection - Default (auto) is 0.001",
          c.DADepthBias);
    visit("CAS", "DAClampOutput", "Clamps the final image to the [0, 1] range - true or false - Default (auto) is false",
          c.DAClampOutput);
    visit("CAS", "BabaModel", "0 = Model A, standard | 1 = Model B, edge-enhanced - Default (auto) is 0", c.BabaNeuralModel);
    visit("CAS", "BabaEdgeResponse",
          "Negative values smooth edges, positive values enhance them, -1.0 - 1.0 - Default (auto) is 0.0",
          c.BabaNeuralEdgeResponse);
    visit("CAS", "BabaDebugView", "0 = Normal | 1 = Sharpening map | 2 = Residual map - Default (auto) is 0",
          c.BabaNeuralDebugView);
    visit("CAS", "OptiSharpenModel",
          "0 = Natural D10 | 1 = B50-E1 | 2 = Crisp D10 p50 - Default (auto) is 1",
          c.OptiSharpenModel);
    visit("CAS", "OptiSharpenDebugView", "0 = Normal | 1 = Sharpening map | 2 = Change magnitude - Default (auto) is 0",
          c.OptiSharpenDebugView);
    visit("CAS", "OptiSharpenTexture",
          "Texture boost of the OPTI sharpener, brings out fine texture on top of the sharpening\n"
          "; Doesn't depend on Sharpness, it also works when that's 0\n"
          "; 0 - Off, 1.5 - Light, 2.9 - Strong\n"
          "; 0.0 - 3.0 - Default (auto) is 1.5", c.OptiSharpenTexture);
    visit("InitFlags", "AutoExposure", "true or false - Default (auto) is what the game asks for", c.AutoExposure);
    visit("InitFlags", "DepthInverted", nullptr, c.DepthInverted);
    visit("InitFlags", "HDR", nullptr, c.HDR);
    visit("InitFlags", "JitterCancellation", nullptr, c.JitterCancellation);
    visit("InitFlags", "DisplayResolution", nullptr, c.DisplayResolution);
    visit("InitFlags", "DisableReactiveMask", "true or false - Default (auto) is false", c.DisableReactiveMask);
    visit("UpscaleRatio", "UpscaleRatioOverrideEnabled",
          "One ratio for all of the game's upscaler presets - true or false - Default (auto) is false",
          c.UpscaleRatioOverrideEnabled);
    visit("UpscaleRatio", "UpscaleRatioOverrideValue", "Default (auto) is 1.3", c.UpscaleRatioOverrideValue);
    visit("QualityOverrides", "QualityRatioOverrideEnabled",
          "A ratio for each preset - true or false - Default (auto) is false", c.QualityRatioOverrideEnabled);
    visit("QualityOverrides", "QualityRatioDLAA", "Default (auto) is 1.0, 1.3, 1.5, 1.7, 2.0 and 3.0", c.QualityRatio_DLAA);
    visit("QualityOverrides", "QualityRatioUltraQuality", nullptr, c.QualityRatio_UltraQuality);
    visit("QualityOverrides", "QualityRatioQuality", nullptr, c.QualityRatio_Quality);
    visit("QualityOverrides", "QualityRatioBalanced", nullptr, c.QualityRatio_Balanced);
    visit("QualityOverrides", "QualityRatioPerformance", nullptr, c.QualityRatio_Performance);
    visit("QualityOverrides", "QualityRatioUltraPerformance", nullptr, c.QualityRatio_UltraPerformance);
    visit("V-Sync", "VulkanPresentMode",
          "Vulkan present mode override, VkPresentModeKHR value. Can be changed live from the menu.\n"
          "; 0 = Immediate (V-Sync Off), 1 = Mailbox, 2 = FIFO (V-Sync On), 3 = FIFO Relaxed,\n"
          "; 1000361000 = FIFO Latest Ready - Default (auto) is the game's", c.VulkanPresentMode);
    visit("Anisotropy", "AnisotropyOverride",
          "Override max Anisotropy/Anisotropic Filtering for textures\n"
          "; 2, 4, 8, 16 - Default (auto) is disabled", c.AnisotropyOverride);
    visit("Anisotropy", "ModifyComparison",
          "Change comparison filters to Anisotropic ones\n; true or false - Default (auto) is true", c.AnisotropyModifyComp);
    visit("Anisotropy", "ModifyMinMax",
          "Change min/max filters to Anisotropic ones\n; true or false - Default (auto) is true", c.AnisotropyModifyMinMax);
    visit("Anisotropy", "SkipPointFilter",
          "Skip overriding on point filters\n; true or false - Default (auto) is true", c.AnisotropySkipPointFilter);
    visit("Mipmap", "MipmapBiasOverride",
          "Override value for Mipmap LOD bias\n; -15.0 - 15.0 - Default (auto) is disabled", c.MipmapBiasOverride);
    visit("Mipmap", "MipmapBiasFixedOverride",
          "Use a fixed value for LOD bias\n; true or false - Default (auto) is false", c.MipmapBiasFixedOverride);
    visit("Mipmap", "MipmapBiasScaleOverride",
          "Use override value as scale multiplier\n; true or false - Default (auto) is false", c.MipmapBiasScaleOverride);
    visit("Mipmap", "MipmapBiasOverrideAll",
          "Override all textures LOD bias (normally only overriding < 0 values)\n"
          "; true or false - Default (auto) is false", c.MipmapBiasOverrideAll);
    visit("Libraries", "OptiDllPath",
          "Main folder of OptiScaler, with the folders plugins and custom\n"
          "; Default is OptiScaler next to the executable, and the folder of libnativescaler.so for all games", c.OptiDllPath);
    visit("Libraries", "FfxVkSRPath",
          "amd_fidelityfx_upscaler_vk.so or its folder, read when the game starts\n"
          "; Default (auto) is the folder of libnativescaler.so", c.FfxVkSRPath);
    visit("Spoofing", "SpoofedVendorId",
          "VendorID to spoof\n"
          "; 0x10de = Nvidia | 0x8086 = Intel | 0x1002 = AMD\n"
          "; Integer value - Default (auto) is 0x10de", c.SpoofedVendorId);
    visit("Spoofing", "SpoofedDeviceId",
          "DeviceID to spoof\n"
          "; 0x2684 = 4090 | 0xE20B = B580 | 0x7550 9070 XT\n"
          "; Integer value - Default (auto) is 0x2684 (4090)", c.SpoofedDeviceId);
    visit("Spoofing", "TargetVendorId",
          "Target VendorID to be spoofed\n; Integer value - Default (auto) is all", c.TargetVendorId);
    visit("Spoofing", "TargetDeviceId", "Target DeviceID to be spoofed\n; Default (auto) is all", c.TargetDeviceId);
    visit("Spoofing", "SpoofedGPUName",
          "Spoofed GPU name\n"
          "; NVIDIA GeForce RTX 4090 | Intel(R) Arc(TM) B580 Graphics | AMD Radeon RX 9070 XT\n"
          "; Default (auto) is NVIDIA GeForce RTX 4090", c.SpoofedGPUName);
    visit("Spoofing", "Vulkan",
          "Enables Nvidia GPU spoofing for Vulkan (can be changed above to spoof other vendors)\n"
          "; true or false - Default (auto) is false", c.VulkanSpoofing);
    visit("Spoofing", "VulkanExtensionSpoofing",
          "Enables Nvidia extension spoofing for Vulkan\n; true or false - Default (auto) is false", c.VulkanExtensionSpoofing);
    visit("Spoofing", "VulkanVRAM",
          "Spoof amount of VRAM for Vulkan\n; Spoofed amount in GBs - Default (auto) is disabled", c.VulkanVRAM);
    visit("Plugins", "Path", "Default is plugins under OptiDllPath", c.PluginPath);
    visit("Plugins", "LoadAsiPlugins",
          "Lets OptiScaler load *.asi files in plugins folder, here *.so files\n"
          "; true or false - Default (auto) is true", c.LoadAsiPlugins);
    visit("Plugins", "LateAsiPluginsDelay",
          "Delay before injecting late-loaded files in plugins folder\n"
          "; To load a plugin late, add -loadlate to its filename before the extension, e.g. \"myplugin-loadlate.so\"\n"
          "; Integer value in seconds - Default (auto) is 30", c.LateAsiPluginsDelay);
    visit("Menu", "ShortcutKey",
          "Shortcut key for opening menu\n"
          "; https://learn.microsoft.com/en-us/windows/win32/inputdev/virtual-key-codes\n"
          "; Integer value - Default (auto) is 0x2D which equals VK_INSERT/Insert key\n"
          "; -1 -> No shortcut key", c.ShortcutKey);
    visit("Menu", "ExtendedLimits",
          "Extends Scaling Ratio limits to 0.1 - 6.0\n; true or false - Default (auto) is false", c.ExtendedLimits);
    visit("Menu", "UseHQFont",
          "Use High Quality Font for Menu\n; true or false - Default (auto) is true", c.UseHQFont);
    visit("Menu", "FontSize",
          "Controls the size of just the font without touching other style elements\n"
          "; Mostly useful when using custom fonts via TTFFontPath\n"
          "; float - Default (auto) is 14.0", c.FontSize);
    visit("Menu", "TTFFontPath",
          "Path to a font to be used as HQ Font, requires UseHQFont=true\n"
          "; Best to use monospace fonts\n"
          "; A file name is enough for a font of the system, a path of Windows is looked up by it too\n"
          "; Default (auto) is Hack-Regular bundled with NativeScaler", c.TTFFontPath);
    visit("Menu", "Theme", "dark, light or modern - Default (auto) is dark", c.Theme);
    visit("Menu", "Scale", "0.5 to 2.0 - Default (auto) depends on the output height", c.MenuScale);
    visit("Menu", "Height", "Height of the menu before scaling, 300.0 or more", c.MenuHeight);
    visit("Menu", "Rounding", "Corner rounding of the menu - Default (auto) is 2.0", c.MenuRounding);
    visit("Menu", "AccentColorR", "Colors of the dark and light themes, 0.0 to 1.0", c.MenuAccentColorR);
    visit("Menu", "AccentColorG", nullptr, c.MenuAccentColorG);
    visit("Menu", "AccentColorB", nullptr, c.MenuAccentColorB);
    visit("Menu", "BGColorR", nullptr, c.MenuBGColorR);
    visit("Menu", "BGColorG", nullptr, c.MenuBGColorG);
    visit("Menu", "BGColorB", nullptr, c.MenuBGColorB);
    visit("Menu", "BGColorA", nullptr, c.MenuBGColorA);
    visit("Menu", "Blur",
          "Blur the game image behind the menu, visible when background alpha is below 1\n"
          "; true or false - Default (auto) true", c.MenuBlur);
    visit("Menu", "BlurStrength",
          "Strength of the blur behind the menu\n; 0.0 to 4.0 - Default (auto) 1.0", c.MenuBlurStrength);
    visit("Menu", "CustomTabEnabled",
          "Shows the Custom tab with the boxes picked in Menu > Custom Tab - true or false - Default (auto) is true",
          c.CustomTabEnabled);
    visit("Menu", "CustomTabCards", nullptr, c.CustomTabCards);
    visit("Menu", "DisableSplash", "true or false - Default (auto) is false", c.DisableSplash);
    visit("Menu", "ShowFps", "Enables FPS overlay\n; true or false - Default (auto) is false", c.ShowFps);
    visit("Menu", "FpsScale",
          "In-game FPS Overlay scale, independent from the menu scale when set\n"
          "; 0.5 to 3.0 - Default (auto) is using the same scale as menu", c.FpsScale);
    visit("Menu", "FpsOverlayPos",
          "FPS overlay position\n"
          "; 0 = Top Left | 1 = Top Right | 2 = Bottom Left | 3 Bottom Right\n"
          "; 4 = Top Center | 5 = Bottom Center | 6 = Custom (FpsOverlayPosX/Y)\n"
          "; 0 to 6 - Default (auto) is 0", c.FpsOverlayPosition);
    visit("Menu", "FpsOverlayPosX",
          "FPS overlay position when FpsOverlayPos is 6, 0.0 is left/top and 1.0 right/bottom of the screen\n"
          "; 0.0 to 1.0 - Default (auto) is 0.0", c.FpsOverlayPosX);
    visit("Menu", "FpsOverlayPosY", nullptr, c.FpsOverlayPosY);
    visit("Menu", "FpsOverlayType",
          "FPS overlay type\n"
          "; Each type before Custom is a preset of the rows, Custom shows FpsOverlayRows\n"
          "; 0 = Just FPS | 1 = Simple | 2 = Detailed | 3 = Detailed + Graph | 4 Full | 5 Full + Graph | "
          "6 Low latency timings\n"
          "; 7 = Custom\n"
          "; 0 to 7 - Default (auto) is 5", c.FpsOverlayType);
    visit("Menu", "FGShortcutKey",
          "Shortcut key for FG enabled/disabled\n"
          "; https://learn.microsoft.com/en-us/windows/win32/inputdev/virtual-key-codes\n"
          "; Integer value - Default (auto) is 0x23 -> VK_END/End key\n"
          "; -1 -> No shortcut key", c.FGShortcutKey);
    visit("Menu", "FpsShortcutKey",
          "Shortcut key for FPS overlay\n"
          "; https://learn.microsoft.com/en-us/windows/win32/inputdev/virtual-key-codes\n"
          "; Integer value - Default (auto) is 0x21 -> VK_PRIOR/Page up key\n"
          "; -1 -> No shortcut key", c.FpsShortcutKey);
    visit("Menu", "FpsCycleShortcutKey",
          "Shortcut key for FPS overlay type cycle\n"
          "; https://learn.microsoft.com/en-us/windows/win32/inputdev/virtual-key-codes\n"
          "; Integer value - Default (auto) is 0x22 -> VK_NEXT/Page down key\n"
          "; -1 -> No shortcut key", c.FpsCycleShortcutKey);
    visit("Menu", "FpsOverlayHorizontal",
          "Enables Horizontal FPS overlay layout\n; true or false - Default (auto) is false", c.FpsOverlayHorizontal);
    visit("Menu", "FpsOverlayShowRatio",
          "Shows the current upscale ratio (and render -> output resolution) in the FPS overlay types from Simple to\n"
          "; Low latency timings, Custom has the upscale row for it\n"
          "; true or false - Default (auto) is false", c.FpsOverlayShowRatio);
    visit("Menu", "FpsOverlayCompactLabels",
          "Shorter labels in the FPS overlay (UPS, FT, UT...), for a narrower overlay\n"
          "; true or false - Default (auto) is false", c.FpsOverlayCompactLabels);
    visit("Menu", "FpsOverlayHideAverages",
          "Only the current values in the FPS overlay, without the averages next to FPS, frame time and upscaler time\n"
          "; true or false - Default (auto) is false", c.FpsOverlayHideAverages);
    visit("Menu", "FpsOverlayHideApi",
          "Hides the API (VLK) from the FPS row in the FPS overlay\n"
          "; true or false - Default (auto) is false", c.FpsOverlayHideApi);
    visit("Menu", "FpsOverlayHideUpscaler",
          "Hides the upscaler info (e.g. DLSS -> FSR 4.1.1) at the end of the FPS row in the FPS overlay\n"
          "; true or false - Default (auto) is false", c.FpsOverlayHideUpscaler);
    visit("Menu", "FpsOverlayRows",
          "Rows of the Custom FPS overlay type in their order, comma separated, a row starting with - is hidden:\n"
          "; fps, upscale, frametime, frametimegraph, upscaler, upscalergraph, lowlatency\n"
          "; Rows left out are hidden. Default (auto) is the rows of Full + Graph", c.FpsOverlayRows);
    visit("Menu", "FpsOverlayFpsRow",
          "What the FPS row of the Custom FPS overlay type shows with the FPS\n"
          "; 0 = Just FPS | 1 = Frame time | 2 = Average FPS - Default (auto) is 2\n"
          "; The API and upscaler are shown with 1 and 2", c.FpsOverlayFpsRowType);
    visit("Menu", "FpsOverlayRowSpacing",
          "Space between the FPS overlay rows in pixels, before FpsScale\n"
          "; 0.0 to 32.0 - Default (auto) is twice the item spacing", c.FpsOverlayRowSpacing);
    visit("Menu", "FpsOverlayUpdateInterval",
          "How often the FPS overlay's FPS, frame time and upscaler time change in milliseconds, averaged in between so they\n"
          "; can be read. 0 updates them every frame\n"
          "; 0.0 to 1000.0 - Default (auto) is 0.0", c.FpsOverlayUpdateInterval);
    visit("Menu", "FpsOverlayAlpha",
          "FPS Overlay background alpha\n; 0.0 to 1.0 - Default (auto) is 0.45", c.FpsOverlayAlpha);
    visit("Menu", "FpsOverlayGraphHeight",
          "FPS Overlay graph height multiplier\n; 0.5 to 3.0 - Default (auto) is 1.0", c.FpsOverlayGraphHeight);
    visit("Menu", "FpsOverlayFont",
          "FPS Overlay font, a file name in the system's font folders (e.g. segoeui.ttf) or a full path\n"
          "; Default (auto) is the menu font", c.FpsOverlayFont);
    visit("Menu", "FpsOverlayFontSize",
          "FPS Overlay font size in pixels, before FpsScale\n"
          "; 8.0 to 48.0 - Default (auto) is the menu font size", c.FpsOverlayFontSize);
    visit("Menu", "FpsOverlayLetterSpacing",
          "FPS Overlay extra horizontal spacing between characters in pixels\n"
          "; -2.0 to 8.0 - Default (auto) is 0.0", c.FpsOverlayLetterSpacing);
    visit("Menu", "FpsOverlayLabelScale",
          "FPS Overlay size of the labels (names like FPS:) and values (numbers), multiplies the font size\n"
          "; 0.5 to 2.0 - Default (auto) is 1.0", c.FpsOverlayLabelScale);
    visit("Menu", "FpsOverlayValueScale", nullptr, c.FpsOverlayValueScale);
    visit("Menu", "FpsOverlayLabelColor",
          "FPS Overlay colors as 0xRRGGBB, used when OverlaysUseTheme is false\n"
          "; Default (auto) is 0xeaeaea for labels, 0xffffff for values, 0x00ff00 for graph and 0x000000 for background",
          c.FpsOverlayLabelColor);
    visit("Menu", "FpsOverlayValueColor", nullptr, c.FpsOverlayValueColor);
    visit("Menu", "FpsOverlayGraphColor", nullptr, c.FpsOverlayGraphColor);
    visit("Menu", "FpsOverlayBGColor", nullptr, c.FpsOverlayBGColor);
    visit("Menu", "FpsOverlayShadow",
          "FPS Overlay text shadow\n; 0 = Off | 1 = Shadow | 2 = Outline - Default (auto) is 1", c.FpsOverlayShadowType);
    visit("Menu", "FpsOverlayShadowStrength",
          "FPS Overlay text shadow thickness and darkness, outline thickness\n"
          "; 0.0 to 1.0 - Default (auto) is 0.4", c.FpsOverlayShadowStrength);
    visit("Menu", "FpsOverlayShadowColor",
          "FPS Overlay text shadow or outline color as 0xRRGGBB\n; Default (auto) is 0x000000", c.FpsOverlayShadowColor);
    visit("Menu", "FpsOverlayRounding",
          "FPS Overlay corner radius in pixels, 0 is square\n; 0.0 to 16.0 - Default (auto) is 2.0", c.FpsOverlayRounding);
    visit("Menu", "OverlaysUseTheme",
          "Overlays uses the theme colors\n; true or false - Default (auto) is false", c.OverlaysUseTheme);
    visit("Magnifier", "Enabled",
          "Enables magnifier\n"
          "; By default, only visible when menu is visible and follows the cursor\n"
          "; true or false - Default (auto) is false", c.MagnifierEnabled);
    visit("Magnifier", "Size",
          "Radius of the magnifier at % of screen height\n; float - Default (auto) is 15.0", c.MagnifierSize);
    visit("Magnifier", "ZoomFactor", "The zoom factor of the magnifier\n; 2 - 20 - Default (auto) is 4", c.MagnifierZoomFactor);
    visit("Magnifier", "BorderSize",
          "Black border width of the magnifier, as % of screen height\n; 0.0 - 2.0 - Default (auto) is 0.3",
          c.MagnifierBorderSize);
    visit("Magnifier", "CursorOffsetX",
          "Position offset of the magnifier in relation to the mouse position, in pixels\n"
          "; -1000 - 1000 - Default (auto) is 0", c.MagnifierCursorOffsetX);
    visit("Magnifier", "CursorOffsetY", nullptr, c.MagnifierCursorOffsetY);
    visit("Magnifier", "StaticPosX",
          "Static position of the magnifier, as % of screen\n"
          "; Having both values set will switch the magnifier to a static mode\n"
          "; In static mode, the magnifier is always visible, even when the menu is not\n"
          "; 0 - 100 - Default (auto) is none", c.MagnifierStaticPosX);
    visit("Magnifier", "StaticPosY", nullptr, c.MagnifierStaticPosY);
    visit("Log", "LogToFile", "Should a log file be created\n; true or false - Default (auto) is false", c.LogToFile);
    visit("Log", "LogLevel",
          "Verbosity level of file logs\n"
          "; 0 = Trace / 1 = Debug / 2 = Info / 3 = Warning / 4 = Error\n"
          "; Default (auto) is 0 = Trace", c.LogLevel);
    visit("Log", "LogToConsole",
          "Log to console (Log level is always 2 (Info) for performance reasons)\n"
          "; true or false - Default (auto) is false", c.LogToConsole);
    visit("Log", "SingleFile",
          "When set to false creates a new log file for every OptiScaler session\n"
          "; true or false - Default (auto) is true", c.LogSingleFile);
    visit("Log", "LogFileName",
          "Custom log filename\n"
          "; You can also specify a custom *path* for the log\n"
          "; Default (auto) is the executable's name with .log in ~/.local/state/nativescaler", c.LogFileName);
    visit("Log", "LogAsync", "Enables Async logging\n; true or false - Default (auto) is false", c.LogAsync);
}

// Read, then replaced by the ones they became and deleted when saving
template <typename ConfigType, typename Visitor> void visit_old_options(ConfigType& c, Visitor&& visit)
{
    visit("Menu", "ToggleKey", nullptr, c.ToggleKey);
    visit("Menu", "LightTheme", nullptr, c.LightTheme);
}

// The ranges of OptiScaler's Config::Reload, the FPS overlay's are in LimitOverlaySettings
void limit_settings(Config& c)
{
    const auto limit = [](auto& option, auto low, auto high) {
        if (option.has_value())
            option = std::clamp(option.value(), low, high);
    };
    limit(c.Sharpness, 0.0f, 1.3f);
    limit(c.MenuScale, 0.5f, 2.0f);
    limit(c.MenuHeight, 300.0f, std::numeric_limits<float>::max());
    limit(c.MenuRounding, 0.0f, 16.0f);
    limit(c.MenuBlurStrength, 0.0f, 4.0f);
    limit(c.MotionSharpness, -1.3f, 1.3f);
    limit(c.MotionThreshold, 0.0f, 100.0f);
    limit(c.MotionScaleLimit, 0.01f, 100.0f);
    limit(c.Contrast, 0.0f, 2.0f);
    limit(c.BabaNeuralModel, 0, 1);
    limit(c.BabaNeuralEdgeResponse, -1.0f, 1.0f);
    limit(c.BabaNeuralDebugView, 0, 2);
    limit(c.OptiSharpenModel, 0, 2);
    limit(c.OptiSharpenDebugView, 0, 2);
    limit(c.OptiSharpenTexture, 0.0f, 3.0f);
    limit(c.MagnifierSize, 0.0f, 100.0f);
    limit(c.MagnifierZoomFactor, 2, 20);
    limit(c.MagnifierBorderSize, 0.0f, 2.0f);
    limit(c.MagnifierCursorOffsetX, -1000.0f, 1000.0f);
    limit(c.MagnifierCursorOffsetY, -1000.0f, 1000.0f);
    limit(c.MagnifierStaticPosX, 0.0f, 100.0f);
    limit(c.MagnifierStaticPosY, 0.0f, 100.0f);
    limit(c.OutputScalingMultiplier, 0.5f, 3.0f);

    // These aren't limited but ignored
    if (const int count = c.FGFlipMeterInterpolationCount.value_or_default(); count < 1 || count > 5)
        c.FGFlipMeterInterpolationCount.reset();
    if (c.AnisotropyOverride.has_value() && (c.AnisotropyOverride.value() > 16 || c.AnisotropyOverride.value() < 1))
        c.AnisotropyOverride.reset();
    if (c.MipmapBiasOverride.has_value() && (c.MipmapBiasOverride.value() > 15.0f || c.MipmapBiasOverride.value() < -15.0f))
        c.MipmapBiasOverride.reset();

    // Only sRGB or PQ should be enabled
    if (c.FsrNonLinearPQ.value_or_default())
        c.FsrNonLinearSRGB.reset();
    else if (c.FsrNonLinearSRGB.value_or_default())
        c.FsrNonLinearPQ.reset();
    if (c.FsrNonLinearPQ.value_or_default() || c.FsrNonLinearSRGB.value_or_default())
        c.FsrNonLinearColorSpace.set_volatile_value(true);
}

// Lines of an ini as OptiScaler's parser reads them, which doesn't care what follows a section's name
std::optional<std::string> section_name(const std::string& line) // trimmed
{
    const auto end = line.find(']');
    if (line.empty() || line[0] != '[' || end == std::string::npos)
        return std::nullopt;
    return trim(line.substr(1, end - 1));
}
constexpr std::string_view kUtf8Mark = "\xEF\xBB\xBF"; // Notepad puts it in front of the first line

Config load()
{
    Config cfg;
    std::lock_guard raw_lock(g_raw_mutex);
    g_raw.clear();
    std::ifstream in(config_path());
    std::string section, written_section;
    bool first = true;
    for (std::string line; std::getline(in, line);)
    {
        if (std::exchange(first, false) && line.starts_with(kUtf8Mark))
            line.erase(0, kUtf8Mark.size());
        line = trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#')
            continue;
        if (const auto name = section_name(line))
        {
            written_section = *name;
            section = lower(written_section);
            continue;
        }
        const auto eq = line.find('=');
        if (eq == std::string::npos || eq == 0 || line[0] == '[')
            continue;

        const auto name = lower(trim(line.substr(0, eq)));
        const auto value = trim(line.substr(eq + 1));
        g_raw[{ section, name }] = { written_section, trim(line.substr(0, eq)), value };
        bool known = false;
        const auto read = [&](const char* s, const char* key, const char*, auto& option) {
            if (lower(s) != section || lower(key) != name)
                return;
            known = true;
            if (lower(value) != "auto")
                parse(option, value);
        };
        visit_options(cfg, read);
        visit_old_options(cfg, read);
        // Most of OptiScaler's options, when the game also has a Windows version with it
        if (!known)
            LOG_DEBUG("config: unused option %s in [%s]", name.c_str(), section.c_str());
    }
    log::prepare(cfg);
    if (cfg.ToggleKey.has_value() && !cfg.ShortcutKey.has_value())
    {
        if (const int key = keys::from_sdl_name(cfg.ToggleKey.value()); key != 0)
            cfg.ShortcutKey = key;
        else
            LOG_WARN("config: unknown key '%s'", cfg.ToggleKey.value().c_str());
    }
    cfg.ToggleKey.reset();
    if (cfg.LightTheme.value_or_default() && !cfg.Theme.has_value())
        cfg.Theme = MenuTheme::Light;
    cfg.LightTheme.reset();
    limit_settings(cfg);
    cfg.LimitOverlaySettings();
    return cfg;
}
} // namespace

std::filesystem::path xdg_dir(const char* variable, const char* home_fallback)
{
    if (const char* dir = std::getenv(variable); dir && dir[0] == '/')
        return dir;
    const char* home = std::getenv("HOME");
    return std::filesystem::path(home ? home : "/tmp") / home_fallback;
}

const std::filesystem::path& config_path()
{
    static const std::filesystem::path path = []() -> std::filesystem::path {
        if (const char* file = std::getenv("NATIVESCALER_CONFIG"); file && *file)
            return file;
        // Where OptiScaler has its own. Some games have the Windows version in the same folder, so they can't share one file
        std::error_code ec;
        const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
        const auto file = exe.parent_path() / "NativeScaler.ini";
        if (!ec && (std::filesystem::exists(file, ec) || access(exe.parent_path().c_str(), W_OK) == 0))
            return file;
        return xdg_dir("XDG_CONFIG_HOME", ".config") / "nativescaler" / (executable_name() + ".ini");
    }();
    return path;
}

namespace
{
// Changes only the values that differ. The file may be a copy of a Windows OptiScaler's, with settings, comments and line
// endings of its own.
// Without a config only the raw values.
std::string update_ini(std::string text, const Config* config)
{
    const bool marked = text.starts_with(kUtf8Mark);
    if (marked)
        text.erase(0, kUtf8Mark.size());
    const std::string eol = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    std::vector<std::string> lines;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);)
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        lines.push_back(std::move(line));
    }

    const auto is_blank = [&](size_t i) { return i >= lines.size() || trim(lines[i]).empty(); };
    const auto is_comment = [&](size_t i) {
        const auto line = trim(lines[i]);
        return !line.empty() && (line[0] == ';' || line[0] == '#');
    };
    const auto key_name = [&](size_t i) { // in lower case, empty when the line has none
        const auto eq = lines[i].find('=');
        const auto line = trim(lines[i]);
        return eq == std::string::npos || line[0] == '[' || is_comment(i) ? std::string() : lower(trim(lines[i].substr(0, eq)));
    };
    const auto update_value = [&](const char* section, const char* key, const char* comment, const std::string& value, bool add) {
        bool inside = false, found = false;
        size_t last = 0; // line of the section after which a new option goes, 0 when there is no such section
        for (size_t i = 0; i < lines.size(); i++)
        {
            if (const auto name = section_name(trim(lines[i])))
            {
                inside = lower(*name) == lower(section);
                if (inside)
                    last = i + 1;
                continue;
            }
            // Comments at the end of a section usually belong to the header of the next one
            if (!inside || is_blank(i) || is_comment(i))
                continue;
            last = i + 1;
            if (key_name(i) != lower(key))
                continue;
            found = true; // goes on: when it is there twice the last one counts
            const auto eq = lines[i].find('=');
            if (trim(lines[i].substr(eq + 1)) != value)
            {
                const auto start = lines[i].find_first_not_of(" \t", eq + 1);
                lines[i] = lines[i].substr(0, start == std::string::npos ? eq + 1 : start) + value;
            }
        }

        if (found || !add)
            return;
        std::vector<std::string> added;
        if (last == 0 || comment)
            added.push_back("");
        if (last == 0)
        {
            added.push_back(std::string("[") + section + "]");
            last = lines.size();
        }
        if (comment)
        {
            std::istringstream parts(std::string("; ") + comment);
            for (std::string line; std::getline(parts, line);)
                added.push_back(line);
        }
        added.push_back(std::string(key) + " = " + value);
        lines.insert(lines.begin() + std::ptrdiff_t(last), added.begin(), added.end());
    };
    // With its comment, as OptiScaler's parser does it, unless another option follows that may share it
    const auto remove_key = [&](const std::string& section, const std::string& key, bool remove_empty) {
        const auto erase = [&](size_t from, size_t to) {
            lines.erase(lines.begin() + std::ptrdiff_t(from), lines.begin() + std::ptrdiff_t(to));
        };
        bool inside = false;
        for (size_t i = 0; i < lines.size();)
        {
            if (const auto name = section_name(trim(lines[i])))
                inside = lower(*name) == lower(section);
            if (!inside || key_name(i) != lower(key))
            {
                i++;
                continue;
            }
            size_t first = i;
            while (first > 0 && is_comment(first - 1) && (is_blank(i + 1) || key_name(i + 1).empty()))
                first--;
            if (first > 0 && is_blank(first - 1) && is_blank(i + 1))
                first--;
            erase(first, i + 1);
            i = first;
        }
        for (size_t i = 0; remove_empty && i < lines.size(); i++)
        {
            const auto name = section_name(trim(lines[i]));
            size_t end = i + 1;
            while (end < lines.size() && is_blank(end))
                end++;
            if (name && lower(*name) == lower(section) && (end == lines.size() || section_name(trim(lines[end]))))
                erase(i--, end);
        }
    };
    if (config)
    {
        visit_options(*config, [&](const char* section, const char* key, const char* comment, const auto& option) {
            const auto value = saved_value(option);
            update_value(section, key, comment, value, value != "auto"); // none is the same as auto
        });
        visit_old_options(*config, [&](const char* section, const char* key, const char*, const auto&) {
            remove_key(section, key, false);
        });
    }
    for (const auto& [id, raw] : g_raw)
    {
        if (!raw.changed)
            continue;
        if (raw.value)
            update_value(raw.section.c_str(), raw.key.c_str(), nullptr, *raw.value, true);
        else
            remove_key(raw.section, raw.key, true);
    }

    std::string out(marked ? kUtf8Mark : "");
    for (const auto& line : lines)
        out += line + eol;
    return out;
}

std::string new_ini(const Config& config)
{
    std::ostringstream out;
    std::string section;
    visit_options(config, [&](const char* s, const char* key, const char* comment, const auto& option) {
        if (section != s)
        {
            out << (section.empty() ? "[" : "\n[") << s << "]\n";
            section = s;
        }
        if (comment)
            out << "; " << comment << '\n';
        out << key << '=' << saved_value(option) << '\n';
    });
    return out.str();
}

bool save_file(const Config* config)
{
    std::lock_guard lock(g_raw_mutex);
    std::error_code ec;
    auto path = config_path();
    if (const auto target = std::filesystem::canonical(path, ec); !ec)
        path = target; // a link stays one
    std::string text;
    if (std::filesystem::exists(path, ec))
    {
        std::ifstream in(path, std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(in), {});
        if (!in)
        {
            LOG_ERROR("config: cannot read %s, not saving over it", path.c_str());
            return false;
        }
    }
    if (text.empty() && config)
        text = new_ini(*config);
    text = update_ini(text, config);

    // Through a second file, so a crash of the game can't leave half of one
    auto temporary = path;
    temporary += ".tmp";
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream file(temporary, std::ios::trunc | std::ios::binary);
    file << text;
    file.close();
    if (file)
        std::filesystem::rename(temporary, path, ec);
    const bool saved = file && !ec;
    if (saved)
        LOG_INFO("config: saved to %s", path.c_str());
    else
        LOG_ERROR("config: cannot write %s", path.c_str());
    if (saved)
        for (auto& [id, raw] : g_raw)
            raw.changed = false;
    return saved;
}
} // namespace

bool Config::SaveIni() const { return save_file(this); }

namespace ini
{
namespace
{
// A line break would become another setting
std::string one_line(std::string text)
{
    std::replace_if(text.begin(), text.end(), [](char c) { return c == '\n' || c == '\r'; }, ' ');
    return trim(text);
}
void change(const std::string& section, const std::string& key, std::optional<std::string> value)
{
    config(); // loads the file first
    std::lock_guard lock(g_raw_mutex);
    auto& raw = g_raw[{ lower(section), lower(key) }];
    if (raw.key.empty())
        raw = { one_line(section), one_line(key), {} };
    else if (raw.value == value)
        return;
    raw.value = std::move(value);
    raw.changed = true;
}
} // namespace

std::optional<std::string> get(const std::string& section, const std::string& key)
{
    config();
    std::lock_guard lock(g_raw_mutex);
    const auto it = g_raw.find({ lower(section), lower(key) });
    return it != g_raw.end() ? it->second.value : std::nullopt;
}
void set(const std::string& section, const std::string& key, const std::string& value) { change(section, key, one_line(value)); }
void remove(const std::string& section, const std::string& key) { change(section, key, {}); }
bool save() { return save_file(nullptr); }
} // namespace ini

std::filesystem::path library_folder()
{
    Dl_info self {};
    dladdr(reinterpret_cast<const void*>(&library_folder), &self);
    return std::filesystem::path(self.dli_fname ? self.dli_fname : "").parent_path();
}

std::filesystem::path user_folder()
{
    const char* home = std::getenv("HOME");
    return home && *home ? std::filesystem::path(home) / ".local/lib/nativescaler" : std::filesystem::path();
}

std::string shown_path(const std::filesystem::path& path)
{
    const char* home = std::getenv("HOME");
    const std::string text = path.string(), start = home ? home + std::string("/") : std::string();
    return start.size() > 1 && text.starts_with(start) ? "~/" + text.substr(start.size()) : text;
}

std::filesystem::path option_path(const std::string& value)
{
    if (value.size() > 1 && value[1] == ':')
        return {};
    std::string text = value;
    std::replace(text.begin(), text.end(), '\\', '/');
    if (text.starts_with("~/"))
        if (const char* home = std::getenv("HOME"))
            return std::filesystem::path(home) / text.substr(2);
    std::error_code ec;
    return (std::filesystem::read_symlink("/proc/self/exe", ec).parent_path() / text).lexically_normal();
}

const std::vector<std::filesystem::path>& opti_folders()
{
    static const auto folders = [] {
        std::vector<std::filesystem::path> found;
        std::error_code ec;
        const auto& option = config().OptiDllPath;
        // Not the executable's folder itself, which OptiScaler falls back to: games have libraries in a plugins folder there
        for (const auto& folder : { option_path(option.has_value() && !option.value().empty() ? option.value() : "OptiScaler"),
                                    user_folder(), library_folder() })
            if (!folder.empty() && std::filesystem::is_directory(folder, ec) && std::ranges::find(found, folder) == found.end())
                found.push_back(folder);
        return found;
    }();
    return folders;
}

std::string Config::GetValue(std::string_view section, std::string_view key) const
{
    std::string value = "auto";
    visit_options(*this, [&](const char* s, const char* k, const char*, const auto& option) {
        if (section == s && key == k)
            value = saved_value(option);
    });
    return value;
}

void Config::SetValue(std::string_view section, std::string_view key, const std::string& value)
{
    visit_options(*this, [&](const char* s, const char* k, const char*, auto& option) {
        if (section != s || key != k)
            return;
        option.reset();
        if (lower(value) != "auto")
            parse(option, value);
    });
}

const std::string& executable_name()
{
    static const std::string name = [] {
        std::error_code ec;
        const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
        return ec ? std::string("unknown") : exe.filename().string();
    }();
    return name;
}

Config& config()
{
    static Config cfg = load();
    return cfg;
}

bool reload_changed_config()
{
    static const char* enabled = std::getenv("NATIVESCALER_RELOAD");
    if (!enabled || std::string_view(enabled) != "1")
        return false;
    std::error_code ec;
    static uintmax_t last_size = std::filesystem::file_size(config_path(), ec);
    const auto size = std::filesystem::file_size(config_path(), ec);
    if (ec || size == last_size) // the test application only appends
        return false;
    last_size = size;
    config() = load();
    return true;
}
} // namespace ns
