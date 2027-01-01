#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>
#include <string_view>

namespace ns
{
// What of a setting is saved, everything else is "auto"
enum HasDefaultValue
{
    WithDefault, // what differs from the default
    NoDefault,   // whatever is set. "auto" means something else than a value, the one it is given here is a stand-in
    SoftDefault, // whatever is set, the default may not be the same everywhere
};

// A setting that stays on "auto" until something sets it. Same interface as OptiScaler's CustomOptional.
template <typename T> class Option
{
  public:
    Option(T default_value, HasDefaultValue state = WithDefault) : m_default(std::move(default_value)), m_state(state) {}
    Option& operator=(T value)
    {
        m_value = std::move(value);
        m_volatile = false;
        return *this;
    }
    // Isn't saved, the ini keeps what was set before
    void set_volatile_value(T value)
    {
        if (!m_volatile)
            m_config_ini = m_value;
        m_volatile = true;
        m_value = std::move(value);
    }

    bool has_value() const { return m_value.has_value(); }
    const T& value() const { return *m_value; }
    const T& value_or_default() const { return m_value ? *m_value : m_default; }
    T value_or(T other) const { return m_value ? *m_value : other; } // for the ones without a default
    std::optional<T> value_for_config() const // none is saved as "auto"
    {
        const auto& value = m_volatile ? m_config_ini : m_value;
        return m_state == WithDefault && value == m_default ? std::nullopt : value;
    }
    void reset()
    {
        m_value.reset();
        m_volatile = false;
    }

  private:
    T m_default;
    HasDefaultValue m_state;
    std::optional<T> m_value, m_config_ini;
    bool m_volatile = false;
};

enum class MenuTheme { Dark, Light, Modern };
enum class SharpenShader { RCAS, DepthAware, DepthAwareDAS, BabaNeural, OptiSharpen };
enum class Scaler
{
    FSR1 = 0,
    Bicubic = 1,
    // Don't reuse 2, 3, 5 and 6. Older ini files have them for scalers that no longer exist, parse() maps them
    Lanczos3 = 4,
    Magic = 7,
};

// A Windows virtual key code, -1 for none. Saved in hex, as they are listed
struct KeyOption : Option<int>
{
    using Option::Option;
    using Option::operator=;
};

enum FpsOverlayPos : uint32_t
{
    FpsOverlayPos_TopLeft,
    FpsOverlayPos_TopRight,
    FpsOverlayPos_BottomLeft,
    FpsOverlayPos_BottomRight,
    FpsOverlayPos_TopCenter,
    FpsOverlayPos_BottomCenter,
    FpsOverlayPos_Custom, // FpsOverlayPosX/Y
    FpsOverlayPos_COUNT,
};

enum FpsOverlayShadow : uint32_t
{
    FpsOverlayShadow_Off,
    FpsOverlayShadow_Shadow,
    FpsOverlayShadow_Outline,
    FpsOverlayShadow_COUNT,
};

enum FpsOverlay : uint32_t
{
    FpsOverlay_JustFPS,
    FpsOverlay_Simple,
    FpsOverlay_Detailed,
    FpsOverlay_DetailedGraph,
    FpsOverlay_Full,
    FpsOverlay_FullGraph,
    FpsOverlay_LowLatencyTimings,
    FpsOverlay_Custom, // FpsOverlayRows and FpsOverlayFpsRow
    FpsOverlay_COUNT,
};

// What the FPS row shows with the FPS
enum FpsOverlayFpsRow : uint32_t
{
    FpsOverlayFpsRow_JustFps,   // Only the number
    FpsOverlayFpsRow_FrameTime, // The API, frame time, frame generation and upscaler
    FpsOverlayFpsRow_Average,   // The API, average FPS, frame generation and upscaler
    FpsOverlayFpsRow_COUNT,
};

// Names and ini keys follow OptiScaler where it has the same setting.
struct Config
{
    // [Upscalers]
    Option<std::string> VulkanUpscaler { "ffx", SoftDefault }; // auto: leaves DLSS alone when there is an NVIDIA GPU

    // [FrameGen], the input and output are read when the game starts
    Option<bool> FGEnabled { false, SoftDefault };
    Option<std::string> FGInput { "nofg" };   // nofg or upscaler. OptiScaler's others are kept, but do nothing
    Option<std::string> FGOutput { "nofg" };  // nofg or flipmeter
    Option<std::string> FGNvngxReplacement { "Nukems" }; // the name of a generator, for others the first one is used
    Option<bool> FGSkipReset { false };

    // [FlipMeter]
    Option<int> FGFlipMeterInterpolationCount { 1 }; // generated frames for each of the game's

    // [Inputs]
    Option<bool> EnableDlssInputs { true };
    Option<bool> EnableFfxInputs { true, SoftDefault };

    // [Framerate]
    Option<float> FramerateLimit { 0.0f }; // 0 is off

    // [FSR]
    Option<int> FfxUpscalerIndex { 0 };
    Option<bool> FsrDebugView { false };
    Option<bool> Fsr4EnableWatermark { false };
    Option<bool> FsrNonLinearColorSpace { false };
    Option<bool> FsrNonLinearSRGB { false };
    Option<bool> FsrNonLinearPQ { false };
    Option<bool> FsrUseMaskForTransparency { true };
    // Only on or off here, as in OptiScaler with Vulkan. Its default is 0.45, so a 0 has to be saved
    Option<float> DlssReactiveMaskBias { 0.0f, SoftDefault };

    // [FSR], only FSR 3.1
    Option<float> FsrVelocity { 0.5f };
    Option<float> FsrReactiveScale { 0.333f };
    Option<float> FsrShadingScale { 0.5f };
    Option<float> FsrAccAddPerFrame { 0.333f };
    Option<float> FsrMinDisOccAcc { 0.0f };
    Option<float> FsrVerticalFov { 60.0f };
    Option<float> FsrHorizontalFov { 0.0f }; // off by default
    Option<float> FsrCameraNear { 0.1f };
    Option<float> FsrCameraFar { 100000.0f };
    Option<bool> FsrUseFsrInputValues { true, SoftDefault };

    // [Sharpness]
    Option<SharpenShader> SharpnessShader { SharpenShader::RCAS };
    Option<bool> OverrideSharpness { false };
    Option<float> Sharpness { 0.4f };

    // [OutputScaling]
    Option<bool> OutputScalingEnabled { false };
    Option<float> OutputScalingMultiplier { 1.5f };
    Option<Scaler> OutputScalingDownscaler { Scaler::FSR1, SoftDefault };

    // [CAS]
    Option<bool> RcasEnabled { false };
    Option<bool> MotionSharpnessEnabled { false };
    Option<float> MotionSharpness { 0.2f };
    Option<float> MotionThreshold { 0.0f };
    Option<float> MotionScaleLimit { 10.0f };
    Option<bool> ContrastEnabled { false };
    Option<float> Contrast { 0.0f };
    Option<bool> MotionSharpnessDebug { false };
    Option<float> DADepthScale { 35.0f, NoDefault }; // for depth that isn't linear
    Option<float> DADepthBias { 0.001f, NoDefault };
    Option<bool> DAClampOutput { false, NoDefault };
    Option<int> BabaNeuralModel { 0 };             // 0 = Model A (standard), 1 = Model B (edge-enhanced)
    Option<float> BabaNeuralEdgeResponse { 0.0f }; // -1 smooth edges, +1 enhance edges
    Option<int> BabaNeuralDebugView { 0 };         // 0 = normal, 1 = sharpening map, 2 = residual map
    Option<int> OptiSharpenModel { 1 };            // 0 = Natural D10, 1 = B50-E1, 2 = Crisp D10 p50
    Option<int> OptiSharpenDebugView { 0 };        // 0 = normal, 1 = sharpening map, 2 = change magnitude
    Option<float> OptiSharpenTexture { 1.5f };     // 0 = off, 1.5 = light, 2.9 = strong

    // [InitFlags], auto: what the game asks for
    Option<bool> AutoExposure { false, NoDefault };
    Option<bool> DepthInverted { false, NoDefault };
    Option<bool> HDR { false, NoDefault };
    Option<bool> JitterCancellation { false, NoDefault };
    Option<bool> DisplayResolution { false, NoDefault };
    Option<bool> DisableReactiveMask { false, NoDefault };

    // [UpscaleRatio]
    Option<bool> UpscaleRatioOverrideEnabled { false };
    Option<float> UpscaleRatioOverrideValue { 1.3f };

    // [QualityOverrides]
    Option<bool> QualityRatioOverrideEnabled { false };
    Option<float> QualityRatio_DLAA { 1.0f };
    Option<float> QualityRatio_UltraQuality { 1.3f };
    Option<float> QualityRatio_Quality { 1.5f };
    Option<float> QualityRatio_Balanced { 1.7f };
    Option<float> QualityRatio_Performance { 2.0f };
    Option<float> QualityRatio_UltraPerformance { 3.0f };

    // [V-Sync]
    Option<int> VulkanPresentMode { -1, NoDefault }; // VkPresentModeKHR, no value means the game's

    // [Anisotropy], for the samplers the game creates from then on
    Option<int> AnisotropyOverride { 0, NoDefault }; // disabled by default
    Option<bool> AnisotropyModifyComp { true };
    Option<bool> AnisotropyModifyMinMax { true };
    Option<bool> AnisotropySkipPointFilter { true };

    // [Mipmap], for the same
    Option<float> MipmapBiasOverride { 0.0f, NoDefault }; // disabled by default
    Option<bool> MipmapBiasFixedOverride { false };
    Option<bool> MipmapBiasScaleOverride { false };
    Option<bool> MipmapBiasOverrideAll { false };

    // [Libraries]
    Option<std::string> OptiDllPath { "", NoDefault }; // the folder with "plugins" and "custom", see opti_folders()
    Option<std::string> FfxVkSRPath { "", NoDefault };

    // [Spoofing], read when the game starts
    Option<uint32_t> SpoofedVendorId { 0x10de };
    Option<uint32_t> SpoofedDeviceId { 0x2684 };
    Option<uint32_t> TargetVendorId { 0, NoDefault }; // No value means all
    Option<uint32_t> TargetDeviceId { 0, NoDefault };
    Option<std::string> SpoofedGPUName { "NVIDIA GeForce RTX 4090" };
    Option<bool> VulkanSpoofing { false, SoftDefault };
    Option<bool> VulkanExtensionSpoofing { false, SoftDefault };
    Option<int> VulkanVRAM { 0, NoDefault }; // GB, disabled by default

    // [Plugins], read when the game starts
    Option<std::string> PluginPath { "", NoDefault };
    Option<bool> LoadAsiPlugins { true };
    Option<int> LateAsiPluginsDelay { 30 }; // seconds

    // [Menu]
    KeyOption ShortcutKey { 0x2D };              // VK_INSERT
    Option<std::string> ToggleKey { "" };        // of older configs, an SDL key name. Becomes ShortcutKey when loading
    Option<bool> LightTheme { false };           // also of older configs, from before there were more themes
    Option<bool> ExtendedLimits { false };
    // These three are read when the menu is created
    Option<bool> UseHQFont { true };
    Option<float> FontSize { 14.0f };
    Option<std::string> TTFFontPath { "", NoDefault };
    Option<MenuTheme> Theme { MenuTheme::Dark };
    Option<float> MenuScale { 1.0f, NoDefault };    // auto: from the output height
    Option<float> MenuHeight { 815.0f, NoDefault }; // before scaling, auto: depends on the theme
    Option<float> MenuRounding { 2.0f };
    Option<float> MenuAccentColorR { 0.00f };
    Option<float> MenuAccentColorG { 0.40f };
    Option<float> MenuAccentColorB { 0.77f };
    Option<float> MenuBGColorR { 0.0f };
    Option<float> MenuBGColorG { 0.0f };
    Option<float> MenuBGColorB { 0.0f };
    Option<float> MenuBGColorA { 0.93f };
    Option<bool> MenuBlur { true };
    Option<float> MenuBlurStrength { 1.0f };
    Option<bool> CustomTabEnabled { true };
    Option<std::string> CustomTabCards {
        "upscaler,sharpness,fg_selection,fg_fsrfg,fg_xefg,fg_dlssg,fg_flipmeter,"
        "fg_reprojection,fg_optifg,fg_nvngx,fg_fsrfg_inputs,fg_sl_inputs,framerate"
    }; // Comma separated ids of the boxes, OptiScaler's default. Those that aren't in the menu are kept
    Option<bool> DisableSplash { false };
    Option<bool> ShowFps { false };
    Option<float> FpsScale { 0.0f, NoDefault }; // No value means same as MenuScale
    Option<FpsOverlayPos> FpsOverlayPosition { FpsOverlayPos_TopLeft };
    // Position for FpsOverlayPos_Custom, 0.0 left/top to 1.0 right/bottom
    Option<float> FpsOverlayPosX { 0.0f };
    Option<float> FpsOverlayPosY { 0.0f };
    Option<FpsOverlay> FpsOverlayType { FpsOverlay_FullGraph };
    KeyOption FGShortcutKey { 0x23 };       // VK_END
    KeyOption FpsShortcutKey { 0x21 };      // VK_PRIOR
    KeyOption FpsCycleShortcutKey { 0x22 }; // VK_NEXT
    Option<bool> FpsOverlayHorizontal { false };
    Option<bool> FpsOverlayShowRatio { false };
    Option<bool> FpsOverlayCompactLabels { false };
    Option<bool> FpsOverlayHideAverages { false };
    Option<bool> FpsOverlayHideApi { false };
    Option<bool> FpsOverlayHideUpscaler { false };
    // Rows of the Custom overlay type in their order, comma separated keys, hidden ones start with -.
    // No value means the default overlay type's rows
    Option<std::string> FpsOverlayRows { "", NoDefault };
    Option<FpsOverlayFpsRow> FpsOverlayFpsRowType { FpsOverlayFpsRow_Average }; // Of the Custom type
    Option<float> FpsOverlayRowSpacing { -1.0f, NoDefault };                    // No value means the default spacing
    // Milliseconds the values that change every frame are kept, 0 updates them every frame
    Option<float> FpsOverlayUpdateInterval { 0.0f };
    Option<float> FpsOverlayAlpha { 0.45f };
    Option<float> FpsOverlayGraphHeight { 1.0f };
    // A file in the system's font folders or a full path, no value means the menu font
    Option<std::string> FpsOverlayFont { "", NoDefault };
    Option<float> FpsOverlayFontSize { 0.0f, NoDefault }; // No value means the menu font size
    Option<float> FpsOverlayLetterSpacing { 0.0f };
    // Labels are the names like FPS:, values their numbers
    Option<float> FpsOverlayLabelScale { 1.0f };
    Option<float> FpsOverlayValueScale { 1.0f };
    // 0xRRGGBB, used when the overlays don't use the theme colors
    Option<uint32_t> FpsOverlayLabelColor { 0xEAEAEA };
    Option<uint32_t> FpsOverlayValueColor { 0xFFFFFF };
    Option<uint32_t> FpsOverlayGraphColor { 0x00FF00 };
    Option<uint32_t> FpsOverlayBGColor { 0x000000 };
    Option<FpsOverlayShadow> FpsOverlayShadowType { FpsOverlayShadow_Shadow };
    Option<float> FpsOverlayShadowStrength { 0.4f };
    Option<uint32_t> FpsOverlayShadowColor { 0x000000 };
    Option<float> FpsOverlayRounding { 2.0f };
    Option<bool> OverlaysUseTheme { false };

    // [Magnifier]
    Option<bool> MagnifierEnabled { false };
    Option<float> MagnifierSize { 15.0f }; // % of screen height
    Option<int> MagnifierZoomFactor { 4 };
    Option<float> MagnifierBorderSize { 0.3f };    // % of screen height
    Option<float> MagnifierCursorOffsetX { 0.0f }; // pixels
    Option<float> MagnifierCursorOffsetY { 0.0f };
    // % of the screen. Only when both are set, else it follows the cursor
    Option<float> MagnifierStaticPosX { 50.0f, NoDefault };
    Option<float> MagnifierStaticPosY { 50.0f, NoDefault };

    // [Log], log::prepare applies them
    Option<bool> LogToFile { false };
    Option<int> LogLevel { 0 }; // 0 trace, 1 debug, 2 info, 3 warning, 4 error
    Option<bool> LogToConsole { false };
    Option<bool> LogSingleFile { true };
    Option<std::string> LogFileName { "" }; // empty: the executable's name in ~/.local/state/nativescaler
    Option<bool> LogAsync { false };

    bool SaveIni() const;

    // One setting as it is saved, "auto" when it has the default. For keys that don't exist: "auto", ignored
    std::string GetValue(std::string_view section, std::string_view key) const;
    void SetValue(std::string_view section, std::string_view key, const std::string& value);

    // The FPS overlay's settings that differ from the defaults as a code, to keep them outside the ini and share
    // them without a file (config_overlay.cpp)
    std::string ExportOverlaySettings() const;
    bool ImportOverlaySettings(std::string_view code);

    // A code's settings as text, also a preset: Key=Value separated by ';', keys without the FpsOverlay prefix.
    // What it doesn't list goes back to the default.
    bool ApplyOverlaySettings(std::string_view text);

    void LimitOverlaySettings(); // to their ranges, after loading them from somewhere
};

// Loaded on first use from config_path(). After that only the menu, on the presenting
// thread, reads and changes it.
Config& config();
// For tests, with NATIVESCALER_RELOAD=1: reads the file again when it was changed. Returns whether it did.
bool reload_changed_config();

// NativeScaler.ini next to the executable, where OptiScaler has its own. $NATIVESCALER_CONFIG is used instead when set, and
// $XDG_CONFIG_HOME/nativescaler/<executable>.ini when the game's folder can't be written to.
const std::filesystem::path& config_path();
std::filesystem::path xdg_dir(const char* variable, const char* home_fallback);

// Where OptiScaler's "plugins" and "custom" folders may be: OptiDllPath or OptiScaler next to the executable, then for all
// games user_folder() and the folder of this library. Only those that exist.
const std::vector<std::filesystem::path>& opti_folders();
std::filesystem::path library_folder(); // of this library
std::string shown_path(const std::filesystem::path& path); // for messages, with ~ for $HOME
std::filesystem::path user_folder();    // ~/.local/lib/nativescaler, the same unless a package installed it. Empty without $HOME
std::filesystem::path option_path(const std::string& value); // relative to the executable, empty for one of a Windows drive

// Values that aren't options of ours, for plugins and custom upscalers. From any thread. Names ignore the case.
namespace ini
{
std::optional<std::string> get(const std::string& section, const std::string& key);
void set(const std::string& section, const std::string& key, const std::string& value);
void remove(const std::string& section, const std::string& key);
bool save(); // only these, Config::SaveIni saves them as well
} // namespace ini
const std::string& executable_name();
} // namespace ns
