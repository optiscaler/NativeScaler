#pragma once

// Custom providers, as OptiScaler's CustomProviders.h: libraries in custom/<name>/<kind> of one of the opti_folders(), or functions a
// plugin registered.
//   custom/<name>/ffx_vk  an upscaler with the FidelityFX API, see ffx_provider.cpp
//   custom/<name>/dlssg   generates frames, with the API of libnvidia-ngx-dlssg.so, see framegen/dlssg_generator.cpp
// Names ignore the case, and a plugin's goes before a folder's. The folders are only read once.

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <strings.h>
#include <vector>

namespace ns
{
struct FeatureUser;
}

namespace ns::custom_providers
{
enum class Kind { FfxVk, Dlssg };

struct NoCase
{
    bool operator()(const std::string& a, const std::string& b) const { return strcasecmp(a.c_str(), b.c_str()) < 0; }
};

struct Exports
{
    std::string name;                             // as the folder or plugin has it
    std::filesystem::path path;                   // empty for a plugin
    std::function<void*(const char*)> function;   // null for what isn't exported
    std::string error;                            // why the library can't be loaded, there are no functions then
};

std::vector<std::string> names(Kind kind); // sorted
bool has(Kind kind, const std::string& name);
// Loads the library and gives it the plugin API. It is never unloaded. Nothing when there is none with that name
std::optional<Exports> load(Kind kind, const std::string& name);
bool register_plugin(Kind kind, const std::string& name, void* (*get_proc)(void* user_data, const char* export_name), void* user_data);

// What the ones with a vulkan_requirements.ini next to the library need from the device, under requirements_user(). Never loads them: some
// hook system functions, and don't clean up when they are unloaded
std::vector<FeatureUser> requirements(Kind kind);
std::string requirements_user(Kind kind, const std::string& name); // a name can have both kinds

bool is_library(const char* path); // one of them, or another library in such a folder
} // namespace ns::custom_providers
