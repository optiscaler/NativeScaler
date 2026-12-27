// Taken from OptiScaler (menu/menu_common), names kept so code can move between the projects.

#include "menu/menu_theme.hpp"
#include "core/config.hpp"
#include "core/log.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <imgui.h>
#include <imgui_modern_theme.h>
#include <unordered_map>
#include <vector>

#include <hack/Hack_Compressed.h>

namespace ns::theme
{
float fontSize = 14.0f;

namespace
{
bool hqFont = true; // UseHQFont
bool modernTheme = false;
bool styleChanged = true;
float menuResScale = 0.0f;
ImFont* classicFont = nullptr;

std::string Lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return text;
}

// Every font of the system by its file name in lower case: configs and presets have the names Windows uses, where the case
// doesn't matter. Read once, on the first look at a font
const std::unordered_map<std::string, std::filesystem::path>& SystemFonts()
{
    static const auto fonts = []
    {
        namespace fs = std::filesystem;
        std::vector<fs::path> folders { xdg_dir("XDG_DATA_HOME", ".local/share") / "fonts" };
        if (const char* home = std::getenv("HOME"))
            folders.push_back(fs::path(home) / ".fonts");
        folders.insert(folders.end(), { "/usr/local/share/fonts", "/usr/share/fonts" });
        // The host's, inside of a Steam runtime
        folders.insert(folders.end(), { "/run/host/user-fonts", "/run/host/local-fonts", "/run/host/fonts" });

        std::unordered_map<std::string, fs::path> found;
        for (const auto& folder : folders)
        {
            std::error_code ec;
            fs::recursive_directory_iterator file(
                folder, fs::directory_options::follow_directory_symlink | fs::directory_options::skip_permission_denied, ec);
            for (; !ec && file != fs::recursive_directory_iterator(); file.increment(ec))
            {
                if (file.depth() > 8) // links may go in circles
                    file.disable_recursion_pending();
                const auto extension = Lower(file->path().extension().string());
                if (extension == ".ttf" || extension == ".otf" || extension == ".ttc")
                    found.emplace(Lower(file->path().filename().string()), file->path());
            }
        }
        LOG_DEBUG("menu: %zu fonts in the system", found.size());
        return found;
    }();
    return fonts;
}

// The modern theme only looks right at whole numbers, so the menu is 1x or 2x with it
int ModernMenuScale(float scale) { return scale >= 1.5f ? 2 : 1; }

float MenuResolutionScale(const ImGuiIO& io)
{
    float result = config().MenuScale.has_value() ? config().MenuScale.value()
                                                  : std::floor(io.DisplaySize.y / 108.0f) / 10.0f;
    result = std::clamp(result, 0.5f, 2.0f);
    return modernTheme ? (float) ModernMenuScale(result) : result;
}

// OptiScaler draws this menu with ImGui 1.92.0. Newer ImGui defaults that would change how it looks are set back.
void KeepOptiScalerLook(ImGuiStyle& style)
{
    // Filled triangles, not stroked chevrons. The values for 1.92's shape are swapped in ImGui's own comment: x is the
    // size across the arrow, y the one along it
    style.SymbolArrowSizeFactor = ImVec2(0.693f, 0.60f);
    style.SymbolArrowThicknessFactor = 0.0f;
}

void ApplyThemeStyle(ImGuiStyle& style)
{
    KeepOptiScalerLook(style);

    if (modernTheme)
    {
        ModernTheme::ApplyStyle(style, (int) menuResScale); // Already scaled
        return;
    }

    auto conf = &config();
    bool lightTheme = conf->Theme.value_or_default() == MenuTheme::Light;

    if (lightTheme)
        ImGui::StyleColorsLight(&style); // for the colors not set below

    style.WindowRounding = conf->MenuRounding.value_or_default();
    style.ChildRounding = 2.0f;
    style.FrameRounding = 2.0f;
    style.PopupRounding = 2.0f;
    style.ScrollbarRounding = 2.0f;
    style.GrabRounding = 2.0f;
    style.TabRounding = 2.0f;

    style.WindowBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;

    style.FrameBorderSize = lightTheme ? 1.0f : 0.0f;
    style.TabBorderSize = lightTheme ? 1.0f : 0.0f;

    style.ScrollbarSize = 10.0f;
    style.GrabMinSize = 10.0f;

    auto Clamp01 = [](float v) { return std::max(0.0f, std::min(v, 1.0f)); };

    auto Mix = [](const ImVec4& a, const ImVec4& b, float t, float alpha = 1.0f)
    { return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, alpha); };

    auto Luminance = [](const ImVec4& c) { return c.x * 0.2126f + c.y * 0.7152f + c.z * 0.0722f; };

    auto Saturate = [&](const ImVec4& color, float amount)
    {
        float lum = Luminance(color);

        return ImVec4(Clamp01(lum + (color.x - lum) * amount), Clamp01(lum + (color.y - lum) * amount),
                      Clamp01(lum + (color.z - lum) * amount), color.w);
    };

    ImVec4 accent = ImVec4(conf->MenuAccentColorR.value_or_default(), conf->MenuAccentColorG.value_or_default(),
                           conf->MenuAccentColorB.value_or_default(), 1.0f);

    ImVec4 bgAccent = ImVec4(conf->MenuBGColorR.value_or_default(), conf->MenuBGColorG.value_or_default(),
                             conf->MenuBGColorB.value_or_default(), 1.0f);

    const ImVec4 bgDark = lightTheme ? ImVec4(0.80f, 0.82f, 0.86f, 1.00f) : ImVec4(0.09f, 0.09f, 0.10f, 1.00f);
    const ImVec4 bgMid = lightTheme ? ImVec4(0.89f, 0.91f, 0.95f, 1.00f) : ImVec4(0.11f, 0.11f, 0.12f, 1.00f);
    const ImVec4 bgLight = lightTheme ? ImVec4(0.96f, 0.97f, 0.99f, 1.00f) : ImVec4(0.14f, 0.14f, 0.15f, 1.00f);

    const ImVec4 textPrimary = lightTheme ? ImVec4(0.05f, 0.06f, 0.08f, 1.00f) : ImVec4(0.90f, 0.93f, 0.95f, 1.00f);
    const ImVec4 textDim = lightTheme ? ImVec4(0.22f, 0.25f, 0.31f, 1.00f) : ImVec4(0.54f, 0.58f, 0.62f, 1.00f);

    const ImVec4 borderCol = lightTheme ? ImVec4(0.35f, 0.40f, 0.50f, 1.00f) : ImVec4(0.24f, 0.24f, 0.26f, 1.00f);
    const ImVec4 dimBg = lightTheme ? ImVec4(0.30f, 0.33f, 0.38f, 0.20f) : ImVec4(0.09f, 0.10f, 0.13f, 0.20f);
    const ImVec4 modalDimBg = lightTheme ? ImVec4(0.22f, 0.24f, 0.28f, 0.55f) : ImVec4(0.04f, 0.04f, 0.07f, 0.55f);

    // MenuBGColor: only background/surface tint.
    auto BgTint = [&](const ImVec4& base, float strength = 1.0f, float alpha = 1.0f)
    {
        float t = lightTheme ? (0.180f * strength) : (0.120f * strength);
        return Mix(base, bgAccent, t, alpha);
    };

    // MenuAccentColor: all visible interactive accent colors.
    auto AccentSoft = [&](float alpha = 1.0f)
    { return lightTheme ? Mix(bgLight, accent, 0.14f, alpha) : Mix(bgDark, accent, 0.32f, alpha); };

    auto AccentMed = [&](float alpha = 1.0f)
    { return lightTheme ? Mix(bgLight, accent, 0.42f, alpha) : Mix(bgDark, accent, 0.55f, alpha); };

    auto AccentStrong = [&](float alpha = 1.0f) { return ImVec4(accent.x, accent.y, accent.z, alpha); };

    const ImVec4 bgTitle = AccentSoft();

    auto SurfaceHover = [&](float alpha = 1.0f)
    { return lightTheme ? Mix(bgLight, accent, 0.12f, alpha) : Mix(bgLight, accent, 0.18f, alpha); };

    auto SurfaceActive = [&](float alpha = 1.0f)
    { return lightTheme ? Mix(bgLight, accent, 0.20f, alpha) : Mix(bgLight, accent, 0.28f, alpha); };

    auto TitleActive = [&](float alpha = 1.0f)
    { return lightTheme ? Mix(bgTitle, accent, 0.18f, alpha) : Mix(bgTitle, accent, 0.16f, alpha); };

    auto PlotAccent = [&](float alpha = 1.0f)
    {
        if (lightTheme)
        {
            // Darken slightly for contrast on light bg — no channel floors
            return Mix(accent, ImVec4(0.00f, 0.00f, 0.00f, 1.00f), 0.20f, alpha);
        }

        // Brighten slightly for visibility on dark bg — no channel floors
        return Mix(accent, ImVec4(1.00f, 1.00f, 1.00f, 1.00f), 0.35f, alpha);
    };

    auto PlotAccentHovered = [&](float alpha = 1.0f)
    {
        if (lightTheme)
        {
            return Mix(PlotAccent(alpha), ImVec4(0.00f, 0.00f, 0.00f, 1.00f), 0.15f, alpha);
        }

        return Mix(PlotAccent(alpha), ImVec4(1.00f, 1.00f, 1.00f, 1.00f), 0.25f, alpha);
    };

    auto AccentReadable = [&](float alpha = 1.0f)
    {
        // Apply saturation boost and luminance correction only here,
        // so AccentStrong / AccentMed / AccentSoft stay true to the user's pick.
        ImVec4 a = Saturate(accent, lightTheme ? 1.35f : 1.25f);
        float lum = Luminance(a);

        if (lightTheme && lum > 0.72f)
            a = Mix(a, ImVec4(0.0f, 0.0f, 0.0f, 1.0f), 0.35f, 1.0f);

        if (!lightTheme && lum < 0.25f)
            a = Mix(a, ImVec4(1.0f, 1.0f, 1.0f, 1.0f), 0.30f, 1.0f);

        return ImVec4(a.x, a.y, a.z, alpha);
    };

    ImVec4* c = style.Colors;

    float minAlpha = conf->MenuBGColorA.value_or_default() >= 0.5f
                         ? conf->MenuBGColorA.value_or_default()
                         : 0.5f;

    c[ImGuiCol_Text] = textPrimary;
    c[ImGuiCol_TextDisabled] = textDim;
    c[ImGuiCol_TextLink] = AccentReadable();

    // MenuBGColor only.
    c[ImGuiCol_WindowBg] = BgTint(bgDark, 1.00f, conf->MenuBGColorA.value_or_default());
    c[ImGuiCol_ChildBg] = BgTint(bgMid, 1.10f, minAlpha + 0.1f);
    c[ImGuiCol_PopupBg] =
        lightTheme ? BgTint(bgLight, 0.90f) : BgTint(ImVec4(0.09f, 0.10f, 0.13f, 0.97f), 0.90f, 0.97f);
    c[ImGuiCol_MenuBarBg] = BgTint(bgDark, 0.85f);

    c[ImGuiCol_Border] = borderCol;
    c[ImGuiCol_BorderShadow] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);

    // Neutral background, not MenuBGColor.
    c[ImGuiCol_FrameBg] = BgTint(bgLight, 0.50f, minAlpha + 0.15f);
    c[ImGuiCol_FrameBgHovered] = SurfaceHover();
    c[ImGuiCol_FrameBgActive] = SurfaceActive();

    c[ImGuiCol_TitleBg] = BgTint(bgTitle, 0.40f);
    c[ImGuiCol_TitleBgActive] = TitleActive();
    c[ImGuiCol_TitleBgCollapsed] = ImVec4(bgTitle.x, bgTitle.y, bgTitle.z, 0.75f);

    c[ImGuiCol_ScrollbarBg] = BgTint(bgDark, 0.60f, minAlpha + 0.2f);
    c[ImGuiCol_ScrollbarGrab] = AccentSoft();
    c[ImGuiCol_ScrollbarGrabHovered] = AccentMed();
    c[ImGuiCol_ScrollbarGrabActive] = AccentStrong();

    c[ImGuiCol_CheckMark] = AccentReadable();
    c[ImGuiCol_SliderGrab] = AccentMed();
    c[ImGuiCol_SliderGrabActive] = AccentReadable();
    c[ImGuiCol_InputTextCursor] = AccentReadable();

    c[ImGuiCol_Button] = AccentSoft();
    c[ImGuiCol_ButtonHovered] = AccentMed();
    c[ImGuiCol_ButtonActive] = AccentStrong();

    c[ImGuiCol_Header] = AccentSoft(0.90f);
    c[ImGuiCol_HeaderHovered] = AccentMed(0.95f);
    c[ImGuiCol_HeaderActive] = AccentStrong();

    c[ImGuiCol_Separator] = borderCol;
    c[ImGuiCol_SeparatorHovered] = AccentMed(0.85f);
    c[ImGuiCol_SeparatorActive] = AccentStrong();

    c[ImGuiCol_ResizeGrip] = AccentSoft(0.30f);
    c[ImGuiCol_ResizeGripHovered] = AccentStrong(0.70f);
    c[ImGuiCol_ResizeGripActive] = AccentStrong(0.95f);

    c[ImGuiCol_Tab] = BgTint(bgDark, 0.60f);
    c[ImGuiCol_TabHovered] = AccentMed(0.85f);
    c[ImGuiCol_TabSelected] = AccentMed();
    c[ImGuiCol_TabSelectedOverline] = AccentStrong();
    c[ImGuiCol_TabDimmed] = BgTint(bgDark, 0.60f);
    c[ImGuiCol_TabDimmedSelected] = AccentSoft(0.75f);
    c[ImGuiCol_TabDimmedSelectedOverline] = borderCol;


    c[ImGuiCol_PlotLines] = PlotAccent();
    c[ImGuiCol_PlotLinesHovered] = PlotAccentHovered();
    c[ImGuiCol_PlotHistogram] = PlotAccent(0.85f);
    c[ImGuiCol_PlotHistogramHovered] = PlotAccentHovered();

    c[ImGuiCol_TableHeaderBg] = BgTint(bgMid, 0.80f, minAlpha + 0.25f);
    c[ImGuiCol_TableBorderStrong] = borderCol;
    c[ImGuiCol_TableBorderLight] = lightTheme ? ImVec4(0.68f, 0.72f, 0.80f, 1.00f) : AccentSoft();
    c[ImGuiCol_TableRowBg] = ImVec4(0.00f, 0.00f, 0.00f, 0.0f);
    c[ImGuiCol_TableRowBgAlt] = lightTheme ? ImVec4(0.00f, 0.00f, 0.00f, 0.045f) : ImVec4(1.00f, 1.00f, 1.00f, 0.03f);

    c[ImGuiCol_TreeLines] = borderCol;
    c[ImGuiCol_TextSelectedBg] = AccentMed(0.38f);
    c[ImGuiCol_DragDropTarget] = AccentStrong(0.90f);
    c[ImGuiCol_NavCursor] = AccentReadable();
    c[ImGuiCol_NavWindowingHighlight] = AccentStrong(0.70f);
    c[ImGuiCol_NavWindowingDimBg] = dimBg;
    c[ImGuiCol_ModalWindowDimBg] = modalDimBg;

    // A ticked checkbox keeps the frame color
    c[ImGuiCol_CheckboxSelectedBg] = c[ImGuiCol_FrameBg];

    // Since 1.93 ScaleAllSizes also scales the borders, which removes them below 1x and doubles them at 2x
    const ImGuiStyle unscaled = style;
    style.ScaleAllSizes(menuResScale);
    style.WindowBorderSize = unscaled.WindowBorderSize;
    style.ChildBorderSize = unscaled.ChildBorderSize;
    style.PopupBorderSize = unscaled.PopupBorderSize;
    style.FrameBorderSize = unscaled.FrameBorderSize;
    style.TabBorderSize = unscaled.TabBorderSize;
    style.TabBarBorderSize = unscaled.TabBarBorderSize;
    style.TreeLinesSize = unscaled.TreeLinesSize;
    style.SeparatorSize = unscaled.SeparatorSize;
    style.SeparatorTextBorderSize = unscaled.SeparatorTextBorderSize;
    style.ScrollbarPadding = std::clamp(std::floor((style.ScrollbarSize - 2.0f) * 0.5f), 0.0f, 3.0f);
    style.MouseCursorScale = 1.0f;
}
} // namespace

void Init()
{
    hqFont = config().UseHQFont.value_or_default();
    fontSize = config().FontSize.value_or_default();
    // OptiScaler takes any size, but there has to be something to read and the glyphs have to fit into memory
    if (!hqFont || !(fontSize > 0.0f))
        fontSize = 14.0f;
    fontSize = std::clamp(fontSize, 4.0f, 100.0f);

    classicFont = hqFont ? AddMenuFont(nullptr) : ImGui::GetIO().Fonts->AddFontDefaultBitmap(); // the default one of ImGui 1.92.0
    ImGui::GetIO().FontDefault = classicFont;
    modernTheme = false;
    styleChanged = true;
}

void Shutdown()
{
    ModernTheme::ForgetFonts();
    classicFont = nullptr;
}

void Update(const ImGuiIO& io)
{
    const bool wantModern = config().Theme.value_or_default() == MenuTheme::Modern;
    if (wantModern != modernTheme)
    {
        modernTheme = wantModern;
        styleChanged = true;
        ImGui::GetIO().FontDefault =
            modernTheme ? ModernTheme::EnsureFonts(hack_compressed_compressed_data_base85) : classicFont;
    }

    const float scale = MenuResolutionScale(io);
    if (scale == menuResScale && !styleChanged)
        return;

    menuResScale = scale;
    styleChanged = false;

    ImGuiStyle style; // Sizes are scaled in place, so always start from the defaults
    ApplyThemeStyle(style);
    ImGui::GetStyle() = style;
}

void Changed() { styleChanged = true; }

std::filesystem::path FontPath(const std::string& name)
{
    std::error_code ec;
    const auto usable = [&ec](const std::filesystem::path& path)
    { return std::filesystem::is_regular_file(path, ec) ? path : std::filesystem::path(); };

    // There are no Windows drives, but the file may be here
    const bool windows = name.size() > 1 && name[1] == ':';
    if (!windows && name.find_first_of("/\\") != std::string::npos)
        return usable(option_path(name));

    const auto file = name.substr(name.find_last_of("/\\:") + 1);
    const auto font = SystemFonts().find(Lower(file));
    return font != SystemFonts().end() ? font->second : file.empty() ? std::filesystem::path() : usable(option_path(file));
}

ImFont* AddMenuFont(const ImFontConfig* fontConfig)
{
    if (!hqFont)
        return nullptr;

    auto atlas = ImGui::GetIO().Fonts;
    ImFontConfig bundled = fontConfig != nullptr ? *fontConfig : ImFontConfig();

    if (const auto wanted = config().TTFFontPath.value_or(""); !wanted.empty())
    {
        std::error_code ec;
        const auto path = FontPath(wanted);
        const auto size = path.empty() ? 0 : std::filesystem::file_size(path, ec);
        ImFontConfig custom = bundled;
        custom.Flags |= ImFontFlags_NoLoadError;

        // ImGui reads the whole file, and complains about one with less than 100 bytes
        const bool readable = !ec && size > 100 && size < 256 * 1024 * 1024;
        if (auto font = readable ? atlas->AddFontFromFileTTF(path.c_str(), fontSize, &custom) : nullptr; font != nullptr)
        {
            // For what it doesn't have, the menu needs all of ASCII
            bundled.MergeMode = true;
            bundled.DstFont = font;
            atlas->AddFontFromMemoryCompressedBase85TTF(hack_compressed_compressed_data_base85, fontSize, &bundled);
            return font;
        }
        LOG_WARN("menu: cannot use the font %s, %s", wanted.c_str(), path.empty() ? "there is no such file" : path.c_str());
    }

    return atlas->AddFontFromMemoryCompressedBase85TTF(hack_compressed_compressed_data_base85, fontSize, &bundled);
}

bool IsModern() { return modernTheme; }
bool UsesHQFont() { return modernTheme || hqFont; }
float Scale() { return menuResScale; }

float MenuFontSize(float scale)
{
    if (modernTheme)
        return ModernTheme::FontSize() * (float) ModernMenuScale(scale);

    return std::round(scale * (hqFont ? fontSize : 13.0f)); // the bitmap font's own size
}
} // namespace ns::theme
