#pragma once

// OptiScaler's plugin API (plugin_sdk/optiscaler_plugin.h) for native libraries. They come from the plugins folder, from
// custom/<name>/<kind>, or are in the process already and call OptiRegisterPlugin (plugin_sdk/nativescaler_plugin.h).

#include <string>
#include <vector>

struct ImGuiContext;

namespace ns::plugins
{
// The plugins folder, once. Before anything asks for an upscaler, a plugin may register one
void load();
// Calls OptiPluginInit when the library has it, name is its [Plugin.<name>] section
void init_library(void* handle, const std::string& name);

std::vector<std::string> loaded(); // for the menu: file names, and the names of those that registered themselves

// The rest is for the presenting thread
struct TabInfo
{
    std::string name, description;
};
std::vector<TabInfo> tabs();
void draw_tab(size_t index, float menu_scale);
} // namespace ns::plugins
