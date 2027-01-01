#include "core/plugins.hpp"
#include "core/config.hpp"
#include "core/custom_providers.hpp"
#include "core/log.hpp"
#include "framegen/framegen.hpp"
#include "menu/input/input.hpp"
#include "menu/menu_widgets.hpp"
#include "upscalers/upscaler.hpp"

#include <nativescaler_plugin.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <exception>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <strings.h>
#include <thread>
#include <utility>

// From OptiScaler (plugins/PluginApi.cpp), names kept so code can move between the projects.

struct OptiPlugin
{
    enum class InitState
    {
        Running,
        Accepted,
        Declined,
    };

    std::string name;
    std::string section; // Plugin.<name> in the ini
    InitState initState = InitState::Running;
};

namespace ns::plugins
{
namespace
{
struct PluginTab
{
    OptiPlugin* plugin;
    std::string name;
    std::string description;
    OptiDrawTabFn draw;
    void* userData;
    bool faulted = false;
};

// Plugins live as long as the process, the API keeps pointers to them
std::vector<std::unique_ptr<OptiPlugin>> _plugins;
std::vector<PFN_OptiPluginInit> _inited;
std::vector<std::shared_ptr<PluginTab>> _tabs;
std::vector<std::shared_ptr<PluginTab>> _pendingTabs;
std::vector<std::string> _loaded;
std::mutex _mutex;

// State of the draw callback that is running, widgets do nothing without it
struct TabDrawState
{
    std::optional<ScopedCard> card;
    bool disabled = false;
};

thread_local TabDrawState* _draw = nullptr;

// Plugin code is called through this, an exception in it disables the plugin instead of the game. A crash doesn't: OptiScaler
// catches those too, but a signal handler can't continue safely
template <typename F> bool Call(const OptiPlugin& plugin, const char* what, F&& function)
{
    // libgcc is linked statically, and its unwinder only knows the size of the registers after an exception of our own. The
    // plugin throws with another one, and ours would abort in _Unwind_SetGR when it is asked to catch that
    static const bool initialized = [] {
        try
        {
            throw 0;
        }
        catch (int)
        {
            return true;
        }
    }();
    (void) initialized;

    try
    {
        function();
        return true;
    }
    catch (const std::exception& e)
    {
        LOG_ERROR("[%s] Exception while %s: %s", plugin.name.c_str(), what, e.what());
    }
    catch (...)
    {
        LOG_ERROR("[%s] Exception while %s", plugin.name.c_str(), what);
    }
    return false;
}

// Plugins pick their text colors without knowing the theme, a light green made for the dark one is unreadable on the
// gray of the modern one or the light one. Colors too close to the background are darkened or lightened until they are
// readable, the others are kept as they are. The overlay's shader converts everything for HDR
ImVec4 ReadableTextColor(const ImVec4& color)
{
    auto srgbToLinear = [](float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); };

    // WCAG relative luminance and contrast ratio
    auto luminance = [&](const ImVec4& c)
    { return 0.2126f * srgbToLinear(c.x) + 0.7152f * srgbToLinear(c.y) + 0.0722f * srgbToLinear(c.z); };
    auto contrast = [](float a, float b) { return (std::max(a, b) + 0.05f) / (std::min(a, b) + 0.05f); };

    // Child windows of the menu are transparent, plugin tabs are drawn right on the window
    const ImVec4& window = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);

    // Towards black on light backgrounds, which keeps the hue and saturation, towards white on dark ones
    const float windowLum = luminance(window);
    const float target = contrast(0.0f, windowLum) >= contrast(1.0f, windowLum) ? 0.0f : 1.0f;

    // The game shows through a see-through window (MenuBGColorA), counted as the worst case of it,
    // black behind a light window and white behind a dark one
    const float alpha = std::clamp(window.w, 0.0f, 1.0f);
    const ImVec4 background(window.x * alpha + target * (1.0f - alpha), window.y * alpha + target * (1.0f - alpha),
                            window.z * alpha + target * (1.0f - alpha), 1.0f);

    // Same as normal text in WCAG AA
    constexpr float minContrast = 4.5f;

    const float backgroundLum = luminance(background);
    if (contrast(luminance(color), backgroundLum) >= minContrast)
        return color;

    auto mixed = [&](float t)
    {
        return ImVec4(color.x + (target - color.x) * t, color.y + (target - color.y) * t,
                      color.z + (target - color.z) * t, color.w);
    };

    // Smallest change that reaches the contrast, all the way to black or white when nothing else does
    float low = 0.0f;
    float high = 1.0f;

    for (int i = 0; i < 16; i++)
    {
        const float mid = (low + high) * 0.5f;

        if (contrast(luminance(mixed(mid)), backgroundLum) >= minContrast)
            high = mid;
        else
            low = mid;
    }

    return mixed(high);
}

void ShowItemTooltip(const char* text)
{
    if (text == nullptr || !ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        return;

    ImGui::BeginTooltip();
    ImGui::TextUnformatted(text);
    ImGui::EndTooltip();
}

void WrappedText(const char* text, const ImVec4* color)
{
    if (color != nullptr)
        ImGui::PushStyleColor(ImGuiCol_Text, ReadableTextColor(*color));

    ImGui::TextWrapped("%s", text);

    if (color != nullptr)
        ImGui::PopStyleColor();
}

// Copies at most bufferSize - 1 bytes without cutting a UTF-8 character in half
void CopyUtf8(const std::string& value, char* buffer, size_t bufferSize)
{
    if (buffer == nullptr || bufferSize == 0)
        return;

    size_t length = std::min(value.size(), bufferSize - 1);

    // Continuation bytes are 10xxxxxx
    if (length < value.size())
    {
        while (length > 0 && (static_cast<unsigned char>(value[length]) & 0xC0) == 0x80)
            length--;
    }

    memcpy(buffer, value.data(), length);
    buffer[length] = '\0';
}

// "auto" is treated as a missing value, like for OptiScaler options
std::optional<std::string> ReadValue(OptiPlugin* plugin, const char* key)
{
    if (plugin == nullptr || key == nullptr)
        return std::nullopt;

    auto value = ini::get(plugin->section, key);
    if (value.has_value() && strcasecmp(value->c_str(), "auto") == 0)
        return std::nullopt;

    return value;
}

template <typename T> std::optional<T> ParseNumber(const std::string& text)
{
    T value {};
    const char* end = text.data() + text.size();
    auto [ptr, ec] = std::from_chars(text.data(), end, value);

    if (ec != std::errc() || ptr != end)
        return std::nullopt;

    return value;
}

void WriteValue(OptiPlugin* plugin, const char* key, const std::string& value)
{
    if (plugin != nullptr && key != nullptr)
        ini::set(plugin->section, key, value);
}

// API functions -----------------------------

bool Api_RegisterTab(OptiPlugin* plugin, const char* name, const char* description, OptiDrawTabFn draw, void* userData)
{
    if (plugin == nullptr || name == nullptr || name[0] == '\0' || draw == nullptr)
        return false;

    auto tab = std::make_shared<PluginTab>();
    tab->plugin = plugin;
    tab->name = name;
    tab->description = description != nullptr ? description : "";
    tab->draw = draw;
    tab->userData = userData;

    std::lock_guard<std::mutex> lock(_mutex);

    switch (plugin->initState)
    {
    case OptiPlugin::InitState::Running:
        _pendingTabs.push_back(std::move(tab));
        break;
    case OptiPlugin::InitState::Accepted:
        _tabs.push_back(std::move(tab));
        break;
    default:
        return false;
    }

    LOG_INFO("[%s] Registered tab: %s", plugin->name.c_str(), name);

    return true;
}

void Api_Section(const char* title)
{
    if (_draw == nullptr)
        return;

    // Card border is drawn when the card closes, it shouldn't take the alpha of disabled widgets
    if (_draw->disabled)
        ImGui::EndDisabled();

    _draw->card.reset();

    if (_draw->disabled)
        ImGui::BeginDisabled();

    _draw->card.emplace(title);
}

void Api_Separator()
{
    if (_draw != nullptr)
        ImGui::Separator();
}

void Api_SameLine()
{
    if (_draw != nullptr)
        ImGui::SameLine();
}

void Api_Spacing()
{
    if (_draw != nullptr)
        ImGui::Spacing();
}

void Api_Disabled(bool disabled)
{
    if (_draw == nullptr || _draw->disabled == disabled)
        return;

    if (disabled)
        ImGui::BeginDisabled();
    else
        ImGui::EndDisabled();

    _draw->disabled = disabled;
}

void Api_ItemTooltip(const char* text)
{
    if (_draw != nullptr)
        ShowItemTooltip(text);
}

void Api_Text(const char* text)
{
    if (_draw != nullptr && text != nullptr)
        WrappedText(text, nullptr);
}

void Api_TextDisabled(const char* text)
{
    if (_draw == nullptr || text == nullptr)
        return;

    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

void Api_TextColored(float r, float g, float b, float a, const char* text)
{
    if (_draw == nullptr || text == nullptr)
        return;

    const ImVec4 color(r, g, b, a);
    WrappedText(text, &color);
}

bool Api_Button(const char* label) { return _draw != nullptr && label != nullptr && ImGui::Button(label); }

bool Api_Checkbox(const char* label, bool* value)
{
    return _draw != nullptr && label != nullptr && value != nullptr && ImGui::Checkbox(label, value);
}

bool Api_SliderFloat(const char* label, float* value, float min, float max, const char* format)
{
    if (_draw == nullptr || label == nullptr || value == nullptr)
        return false;

    return ImGui::SliderFloat(label, value, min, max, format != nullptr ? format : "%.3f",
                              ImGuiSliderFlags_AlwaysClamp);
}

bool Api_SliderInt(const char* label, int32_t* value, int32_t min, int32_t max, const char* format)
{
    if (_draw == nullptr || label == nullptr || value == nullptr)
        return false;

    return ImGui::SliderInt(label, value, min, max, format != nullptr ? format : "%d", ImGuiSliderFlags_AlwaysClamp);
}

bool Api_ItemDeactivatedAfterEdit() { return _draw != nullptr && ImGui::IsItemDeactivatedAfterEdit(); }

bool Api_Combo(const char* label, int32_t* current, const char* const* items, int32_t itemCount,
               const bool* itemDisabled)
{
    if (_draw == nullptr || label == nullptr || current == nullptr || (items == nullptr && itemCount > 0))
        return false;

    const bool validIndex = *current >= 0 && *current < itemCount && items[*current] != nullptr;
    const char* preview = validIndex ? items[*current] : "";
    bool changed = false;

    if (ImGui::BeginCombo(label, preview))
    {
        for (int32_t i = 0; i < itemCount; i++)
        {
            ImGui::PushID(i);

            ImGui::BeginDisabled(itemDisabled != nullptr && itemDisabled[i]);

            const bool selected = *current == i;
            if (ImGui::Selectable(items[i] != nullptr ? items[i] : "", selected) && !selected)
            {
                *current = i;
                changed = true;
            }

            if (selected)
                ImGui::SetItemDefaultFocus();

            ImGui::EndDisabled();
            ImGui::PopID();
        }

        ImGui::EndCombo();
    }

    return changed;
}

bool Api_InputText(const char* label, char* buffer, size_t bufferSize)
{
    if (_draw == nullptr || label == nullptr || buffer == nullptr || bufferSize == 0)
        return false;

    return ImGui::InputText(label, buffer, bufferSize);
}

bool Api_ColorEdit(const char* label, float* rgba, bool withAlpha)
{
    if (_draw == nullptr || label == nullptr || rgba == nullptr)
        return false;

    return withAlpha ? ImGui::ColorEdit4(label, rgba) : ImGui::ColorEdit3(label, rgba);
}

bool Api_IsMenuOpen() { return input::menu_visible; }

bool Api_GetBool(OptiPlugin* plugin, const char* key, bool defaultValue)
{
    auto value = ReadValue(plugin, key);
    if (!value.has_value())
        return defaultValue;

    std::string lower = *value;
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return (char) std::tolower(c); });

    if (lower == "true" || lower == "1")
        return true;

    if (lower == "false" || lower == "0")
        return false;

    return defaultValue;
}

int32_t Api_GetInt(OptiPlugin* plugin, const char* key, int32_t defaultValue)
{
    auto value = ReadValue(plugin, key);
    if (!value.has_value())
        return defaultValue;

    return ParseNumber<int32_t>(*value).value_or(defaultValue);
}

float Api_GetFloat(OptiPlugin* plugin, const char* key, float defaultValue)
{
    auto value = ReadValue(plugin, key);
    if (!value.has_value())
        return defaultValue;

    return ParseNumber<float>(*value).value_or(defaultValue);
}

bool Api_GetString(OptiPlugin* plugin, const char* key, char* buffer, size_t bufferSize, const char* defaultValue)
{
    auto value = ReadValue(plugin, key);

    if (!value.has_value())
    {
        CopyUtf8(defaultValue != nullptr ? defaultValue : "", buffer, bufferSize);
        return false;
    }

    CopyUtf8(*value, buffer, bufferSize);
    return true;
}

void Api_SetBool(OptiPlugin* plugin, const char* key, bool value) { WriteValue(plugin, key, value ? "true" : "false"); }

void Api_SetInt(OptiPlugin* plugin, const char* key, int32_t value) { WriteValue(plugin, key, std::to_string(value)); }

// Shortest text that reads back as the same float
void Api_SetFloat(OptiPlugin* plugin, const char* key, float value)
{
    char text[32];
    WriteValue(plugin, key, { text, std::to_chars(text, text + sizeof(text), value).ptr });
}

void Api_SetString(OptiPlugin* plugin, const char* key, const char* value)
{
    WriteValue(plugin, key, value != nullptr ? value : "");
}

void Api_ResetValue(OptiPlugin* plugin, const char* key)
{
    if (plugin != nullptr && key != nullptr)
        ini::remove(plugin->section, key);
}

bool Api_SaveSettings(OptiPlugin* plugin)
{
    if (plugin == nullptr)
        return false;

    return ini::save();
}

void Api_Log(OptiPlugin* plugin, OptiLogLevel level, const char* message)
{
    if (plugin == nullptr || message == nullptr)
        return;

    const auto to = level == OptiLog_Debug   ? log::Level::Debug
                    : level == OptiLog_Warn  ? log::Level::Warn
                    : level == OptiLog_Error ? log::Level::Error
                                             : log::Level::Info;
    log::write(to, "[%s] %s", plugin->name.c_str(), message);
}

bool Api_ReInitUpscalers(OptiPlugin* plugin)
{
    if (plugin == nullptr)
        return false;

    LOG_INFO("[%s] Requested upscaler re-init", plugin->name.c_str());
    upscaler::reinit();
    return true;
}

bool Api_RegisterProvider(OptiPlugin* plugin, const char* name, OptiProviderKind kind, OptiGetProcFn getProc,
                          void* userData)
{
    if (plugin == nullptr || name == nullptr)
        return false;

    if (kind != OptiProvider_FfxVk && kind != OptiProvider_Dlssg)
    {
        LOG_INFO("[%s] Provider %s is of kind %d, only FfxVk and Dlssg are supported", plugin->name.c_str(), name, int(kind));
        return false;
    }

    LOG_INFO("[%s] Registering provider %s", plugin->name.c_str(), name);
    const auto ours = kind == OptiProvider_Dlssg ? custom_providers::Kind::Dlssg : custom_providers::Kind::FfxVk;

    if (!custom_providers::register_plugin(ours, name, getProc, userData))
        return false;

    if (kind == OptiProvider_Dlssg)
        framegen::generators_changed();

    return true;
}

const OptiPluginApi _api = {
    .size = sizeof(OptiPluginApi),
    .version = OPTI_PLUGIN_API_VERSION,

    .RegisterTab = Api_RegisterTab,

    .Section = Api_Section,
    .Separator = Api_Separator,
    .SameLine = Api_SameLine,
    .Spacing = Api_Spacing,
    .Disabled = Api_Disabled,
    .ItemTooltip = Api_ItemTooltip,
    .ItemDeactivatedAfterEdit = Api_ItemDeactivatedAfterEdit,

    .Text = Api_Text,
    .TextDisabled = Api_TextDisabled,
    .TextColored = Api_TextColored,

    .Button = Api_Button,
    .Checkbox = Api_Checkbox,
    .SliderFloat = Api_SliderFloat,
    .SliderInt = Api_SliderInt,
    .Combo = Api_Combo,
    .InputText = Api_InputText,
    .ColorEdit = Api_ColorEdit,

    .IsMenuOpen = Api_IsMenuOpen,

    .GetBool = Api_GetBool,
    .GetInt = Api_GetInt,
    .GetFloat = Api_GetFloat,
    .GetString = Api_GetString,
    .SetBool = Api_SetBool,
    .SetInt = Api_SetInt,
    .SetFloat = Api_SetFloat,
    .SetString = Api_SetString,
    .ResetValue = Api_ResetValue,
    .SaveSettings = Api_SaveSettings,

    .Log = Api_Log,

    .ReInitUpscalers = Api_ReInitUpscalers,

    .RegisterProvider = Api_RegisterProvider,
};

bool InitPlugin(PFN_OptiPluginInit init, const std::string& name)
{
    OptiPlugin* plugin = nullptr;

    {
        std::lock_guard<std::mutex> lock(_mutex);

        // A plugin may register itself and also be in the plugins folder
        if (std::ranges::find(_inited, init) != _inited.end())
            return false;

        _inited.push_back(init);

        auto& created = _plugins.emplace_back(std::make_unique<OptiPlugin>());
        created->name = name;
        created->section = "Plugin." + name;
        plugin = created.get();
    }

    LOG_INFO("plugins: initializing the API for %s", name.c_str());

    bool accepted = false;
    const bool finished = Call(*plugin, "running OptiPluginInit", [&] { accepted = init(&_api, plugin); });

    if (finished && !accepted)
        LOG_INFO("[%s] Declined the plugin API", name.c_str());

    std::lock_guard<std::mutex> lock(_mutex);

    // Declined plugins can't register tabs later either
    plugin->initState = finished && accepted ? OptiPlugin::InitState::Accepted : OptiPlugin::InitState::Declined;

    if (plugin->initState == OptiPlugin::InitState::Accepted)
    {
        for (const auto& tab : _pendingTabs)
        {
            if (tab->plugin == plugin)
                _tabs.push_back(tab);
        }
    }

    std::erase_if(_pendingTabs, [plugin](const auto& tab) { return tab->plugin == plugin; });
    return plugin->initState == OptiPlugin::InitState::Accepted;
}

// FOLDER -----------------------------
constexpr std::string_view kLateSuffix = "-loadlate";

bool is_late(const std::filesystem::path& path)
{
    const auto name = path.stem().string();
    return name.size() > kLateSuffix.size() && strcasecmp(name.c_str() + name.size() - kLateSuffix.size(), kLateSuffix.data()) == 0;
}

void load_file(const std::filesystem::path& path)
{
    void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle)
    {
        LOG_ERROR("plugins: %s", dlerror());
        return;
    }
    LOG_INFO("plugins: loaded %s", path.c_str());
    {
        std::lock_guard lock(_mutex);
        _loaded.push_back(path.filename().string());
    }
    if (const auto init = reinterpret_cast<void (*)()>(dlsym(handle, "InitializeASI")))
        init();

    // The name shouldn't change when the plugin is switched to late loading
    auto name = path.stem().string();
    if (is_late(path))
        name.resize(name.size() - kLateSuffix.size());
    init_library(handle, name);
}

std::vector<std::filesystem::path> folder_files()
{
    std::vector<std::filesystem::path> folders, files;
    std::error_code ec;
    if (const auto& option = config().PluginPath; option.has_value() && !option.value().empty())
        if (const auto path = option_path(option.value()); std::filesystem::is_directory(path, ec))
            folders.push_back(path);
    if (folders.empty())
        for (const auto& folder : opti_folders())
            folders.push_back(folder / "plugins");
    for (const auto& folder : folders)
        for (const auto& entry : std::filesystem::directory_iterator(folder, ec))
        {
            // The game's own folder goes before the one for all games
            const auto same = [&](const auto& other) { return other.filename() == entry.path().filename(); };
            if (entry.path().extension() == ".so" && entry.is_regular_file(ec) && std::ranges::none_of(files, same))
                files.push_back(entry.path());
        }
    std::ranges::sort(files, {}, [](const auto& path) { return path.filename(); });
    return files;
}
} // namespace

void init_library(void* handle, const std::string& name)
{
    if (const auto init = reinterpret_cast<PFN_OptiPluginInit>(dlsym(handle, OPTI_PLUGIN_INIT_NAME)))
        InitPlugin(init, name);
}

void load()
{
    // A plugin may create an instance of its own from here, which comes back to this function
    static std::recursive_mutex mutex;
    static bool done = false;
    std::lock_guard lock(mutex);
    if (std::exchange(done, true) || !config().LoadAsiPlugins.value_or_default())
        return;

    std::vector<std::filesystem::path> late;
    for (const auto& path : folder_files())
    {
        if (is_late(path))
            late.push_back(path);
        else
            load_file(path);
    }
    if (late.empty())
        return;
    const auto delay = std::chrono::seconds(std::max(config().LateAsiPluginsDelay.value_or_default(), 0));
    std::thread([late, delay] {
        std::this_thread::sleep_for(delay);
        for (const auto& path : late)
            load_file(path);
    }).detach();
}

std::vector<std::string> loaded()
{
    std::lock_guard lock(_mutex);
    return _loaded;
}

std::vector<TabInfo> tabs()
{
    std::lock_guard<std::mutex> lock(_mutex);

    std::vector<TabInfo> tabs;
    tabs.reserve(_tabs.size());

    for (const auto& tab : _tabs)
        tabs.push_back({ tab->name, tab->description });

    return tabs;
}

void draw_tab(size_t index, float menuScale)
{
    std::shared_ptr<PluginTab> tab;

    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (index >= _tabs.size())
            return;

        tab = _tabs[index];
    }

    if (tab->faulted)
    {
        ImGui::TextColored(ReadableTextColor(ImVec4(1.0f, 0.4f, 0.4f, 1.0f)), "%s",
                           "This plugin crashed while drawing its tab and was disabled.\nCheck the log for details.");
        return;
    }

    // Lock isn't held while the plugin runs, it can register more tabs from here
    TabDrawState state;

    ImGuiErrorRecoveryState recovery;
    ImGui::ErrorRecoveryStoreState(&recovery);

    ImGui::PushID(tab->plugin->name.c_str());
    ImGui::PushID(tab->name.c_str());
    ImGui::PushItemWidth(220.0f * menuScale);

    _draw = &state;
    const bool finished = Call(*tab->plugin, "drawing a tab, which is disabled now", [&] { tab->draw(tab->userData); });
    _draw = nullptr;

    if (!finished)
    {
        tab->faulted = true;

        // Closes whatever was left open when the plugin threw, popups of a combo for example.
        // Also pops the IDs and the disabled state from above, but not the item width.
        auto& io = ImGui::GetIO();
        const bool enableAssert = io.ConfigErrorRecoveryEnableAssert;
        const bool enableTooltip = io.ConfigErrorRecoveryEnableTooltip;
        io.ConfigErrorRecoveryEnableAssert = false;
        io.ConfigErrorRecoveryEnableTooltip = false;

        ImGui::ErrorRecoveryTryToRecoverState(&recovery);

        io.ConfigErrorRecoveryEnableAssert = enableAssert;
        io.ConfigErrorRecoveryEnableTooltip = enableTooltip;

        ImGui::PopItemWidth();
        state.card.reset();
        return;
    }

    if (state.disabled)
        ImGui::EndDisabled();

    state.card.reset();

    ImGui::PopItemWidth();
    ImGui::PopID();
    ImGui::PopID();
}
} // namespace ns::plugins

// For libraries that are in the process on their own, another Vulkan layer for example
extern "C" __attribute__((visibility("default"))) bool OptiRegisterPlugin(const char* name, PFN_OptiPluginInit init)
{
    if (!name || !*name || !init)
        return false;
    const bool accepted = ns::plugins::InitPlugin(init, name);
    if (accepted)
    {
        std::lock_guard lock(ns::plugins::_mutex);
        ns::plugins::_loaded.push_back(name);
    }
    return accepted;
}
