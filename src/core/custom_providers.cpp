#include "core/custom_providers.hpp"
#include "core/config.hpp"
#include "core/log.hpp"
#include "core/plugins.hpp"
#include "layer/device_features.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <string_view>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace ns::custom_providers
{
namespace
{
namespace fs = std::filesystem;

struct KindInfo
{
    const char* folder;
    const char* log;
    std::vector<std::string_view> standard_names; // the first ones first
    bool versions;                                // they can have a version behind them, as NVIDIA's
    std::string_view entry_point; // the library without a standard name has it. The ones it brings along can sort before it
};
const KindInfo& info(Kind kind)
{
    static const KindInfo infos[] = {
        { "ffx_vk", "custom upscaler", { "amd_fidelityfx_upscaler_vk.so", "amd_fidelityfx_vk.so" }, false, {} },
        { "dlssg", "custom frame generation", { "libnvidia-ngx-dlssg.so" }, true, "NVSDK_NGX_VULKAN_CreateFeature" },
    };
    return infos[size_t(kind)];
}

struct Registered
{
    void* (*get_proc)(void*, const char*);
    void* user_data;
};
std::mutex g_mutex;
std::array<std::map<std::string, Registered, NoCase>, 2> g_registered;

// Whether the name is anywhere in the file, without running its code. A library that only imports the function has it as well
bool mentions(const fs::path& path, std::string_view name)
{
    const int file = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    struct stat status {};
    bool found = false;
    if (file >= 0 && fstat(file, &status) == 0 && status.st_size > 0)
        if (void* data = mmap(nullptr, size_t(status.st_size), PROT_READ, MAP_PRIVATE, file, 0); data != MAP_FAILED)
        {
            found = memmem(data, size_t(status.st_size), name.data(), name.size()) != nullptr;
            munmap(data, size_t(status.st_size));
        }
    if (file >= 0)
        close(file);
    return found;
}

// 310.9.16 behind the name and a dot, empty for anything else, such as a backup
std::vector<int> version_behind(const std::string& file, std::string_view name)
{
    std::vector<int> version;
    if (!file.starts_with(std::string(name) + "."))
        return version;
    for (const char* at = file.c_str() + name.size(); *at;)
    {
        const char* const start = ++at; // behind the dot
        int number = 0;
        const auto [end, error] = std::from_chars(start, file.c_str() + file.size(), number);
        if (error != std::errc() || number < 0 || (*end && *end != '.'))
            return {};
        version.push_back(number);
        at = end;
    }
    return version;
}

fs::path library_in(const fs::path& folder, const KindInfo& kind)
{
    std::error_code ec;
    std::vector<fs::path> found;
    for (const auto& entry : fs::directory_iterator(folder, ec))
        if (entry.is_regular_file(ec))
            found.push_back(entry.path());
    std::ranges::sort(found);
    for (const auto standard : kind.standard_names)
    {
        if (const auto it = std::ranges::find(found, folder / standard); it != found.end())
            return *it;
        const auto version = [&](const fs::path& path) { return version_behind(path.filename().string(), standard); };
        if (const auto it = std::ranges::max_element(found, {}, version); kind.versions && it != found.end() && !version(*it).empty())
            return *it;
    }
    std::erase_if(found, [](const auto& path) { return path.extension() != ".so"; });
    if (found.size() > 1 && !kind.entry_point.empty())
        if (const auto it = std::ranges::find_if(found, [&](const auto& path) { return mentions(path, kind.entry_point); }); it != found.end())
            return *it;
    return found.empty() ? fs::path() : found.front();
}

// By name. The game's own folder goes before the one for all games
const std::map<std::string, fs::path, NoCase>& folders(Kind kind)
{
    static const auto all = [] {
        std::array<std::map<std::string, fs::path, NoCase>, 2> found;
        std::error_code ec;
        for (const auto& root : opti_folders())
            for (const auto& entry : fs::directory_iterator(root / "custom", ec))
                for (const auto k : { Kind::FfxVk, Kind::Dlssg })
                    if (auto library = library_in(entry.path() / info(k).folder, info(k)); !library.empty())
                        if (found[size_t(k)].try_emplace(entry.path().filename().string(), library).second)
                            LOG_INFO("custom: %s %s in %s", info(k).log, entry.path().filename().c_str(), library.c_str());
        return found;
    }();
    return all[size_t(kind)];
}

// By name, read once
const std::map<std::string, FeatureUser, NoCase>& requirement_files(Kind kind)
{
    static const auto read = [](Kind k) {
        constexpr std::uintmax_t kMaxSize = 65536;
        std::map<std::string, FeatureUser, NoCase> found;
        for (const auto& [name, library] : folders(k))
        {
            const auto path = library.parent_path() / "vulkan_requirements.ini";
            std::error_code ec;
            if (!fs::exists(path, ec))
                continue;
            FeatureUser user { requirements_user(k, name), {} };
            std::ifstream in(path, std::ios::binary);
            if (const auto size = fs::file_size(path, ec); ec || size > kMaxSize || !in)
                user.sets.push_back({ .name = kBaseSet, .error = "can't read " + path.string() });
            else
                user.sets = parse_vulkan_requirements(std::string { std::istreambuf_iterator<char>(in), {} });
            LOG_INFO("custom: %s has %zu sets of Vulkan requirements in %s", name.c_str(), user.sets.size(), path.c_str());
            for (const auto& set : user.sets)
                if (!set.error.empty())
                    LOG_WARN("custom: %s [%s] can't be used: %s", name.c_str(), set.name.c_str(), set.error.c_str());
            found.emplace(name, std::move(user));
        }
        return found;
    };
    static const std::array files { read(Kind::FfxVk), read(Kind::Dlssg) };
    return files[size_t(kind)];
}
} // namespace

std::vector<std::string> names(Kind kind)
{
    std::lock_guard lock(g_mutex);
    std::map<std::string, bool, NoCase> found;
    for (const auto& [name, registered] : g_registered[size_t(kind)])
        found[name] = true;
    for (const auto& [name, path] : folders(kind))
        found.try_emplace(name, false);
    std::vector<std::string> list;
    for (const auto& [name, plugin] : found)
        list.push_back(name);
    return list;
}

bool has(Kind kind, const std::string& name)
{
    std::lock_guard lock(g_mutex);
    return g_registered[size_t(kind)].contains(name) || folders(kind).contains(name);
}

std::optional<Exports> load(Kind kind, const std::string& name)
{
    Exports exports;
    {
        std::lock_guard lock(g_mutex);
        const auto& registered = g_registered[size_t(kind)];
        if (const auto plugin = registered.find(name); plugin != registered.end())
        {
            exports.name = plugin->first;
            exports.function = [from = plugin->second](const char* function) { return from.get_proc(from.user_data, function); };
            return exports;
        }
        const auto folder = folders(kind).find(name);
        if (folder == folders(kind).end())
            return std::nullopt;
        exports.name = folder->first;
        exports.path = folder->second;
    }
    // Without the lock, the library may register something itself. Local, and only looked up through the handle: the names are the same in
    // every provider
    void* handle = dlopen(exports.path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle)
    {
        exports.error = dlerror();
        LOG_WARN("custom: %s", exports.error.c_str());
        return exports;
    }
    exports.function = [handle](const char* function) { return dlsym(handle, function); };
    // The folder's name is the plugin's name, the libraries mostly have the standard ones
    plugins::init_library(handle, exports.name);
    return exports;
}

bool register_plugin(Kind kind, const std::string& name, void* (*get_proc)(void*, const char*), void* user_data)
{
    if (name.empty() || !get_proc)
        return false;
    std::lock_guard lock(g_mutex);
    if (!g_registered[size_t(kind)].try_emplace(name, Registered { get_proc, user_data }).second)
    {
        LOG_WARN("custom: %s %s is already registered", info(kind).log, name.c_str());
        return false;
    }
    LOG_INFO("custom: registered %s %s", info(kind).log, name.c_str());
    return true;
}

std::vector<FeatureUser> requirements(Kind kind)
{
    std::lock_guard lock(g_mutex);
    std::vector<FeatureUser> users;
    for (const auto& [name, user] : requirement_files(kind))
        if (!g_registered[size_t(kind)].contains(name)) // a plugin's goes before the folder's
            users.push_back(user);
    return users;
}

std::string requirements_user(Kind kind, const std::string& name) { return kind == Kind::Dlssg ? name + " (frame generation)" : name; }

bool is_library(const char* path)
{
    const auto parent = fs::path(path ? path : "").parent_path();
    return (parent.filename() == info(Kind::FfxVk).folder || parent.filename() == info(Kind::Dlssg).folder) &&
           parent.parent_path().parent_path().filename() == "custom";
}
} // namespace ns::custom_providers
