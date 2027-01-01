#include "upscalers/ffx_provider.hpp"
#include "core/config.hpp"
#include "core/custom_providers.hpp"
#include "core/log.hpp"
#include "layer/device_features.hpp"
#include "layer/vk_dispatch.hpp"
#include "menu/notifications.hpp"
#include "upscalers/built_in_fsr.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>

namespace ns::ffx
{
namespace
{
constexpr const char* kFsr4Library = "amd_fidelityfx_upscaler_vk.so";

// A path from the config may be the library or its folder. The default is the user's folder, then next to this library.
std::filesystem::path fsr4_path()
{
    namespace fs = std::filesystem;
    std::error_code ec;
    if (const auto& option = config().FfxVkSRPath; option.has_value() && !option.value().empty() && !option.value().ends_with(".dll")) // one of a Windows OptiScaler
    {
        fs::path path = option.value();
        if (option.value().starts_with("~/"))
            if (const char* home = std::getenv("HOME"))
                path = fs::path(home) / option.value().substr(2);
        return fs::is_directory(path, ec) ? path / kFsr4Library : path;
    }
    const auto user = user_folder();
    return (!user.empty() && fs::exists(user / kFsr4Library, ec) ? user : library_folder()) / kFsr4Library;
}

struct Loaded
{
    std::optional<Provider> provider;
    std::string error;
};

Loaded fail(std::string error)
{
    LOG_WARN("ffx: %s", error.c_str());
    return { {}, std::move(error) };
}

// From the functions a library exports, or the ones of a plugin
Loaded resolve(const std::string& path, const std::function<void*(const char*)>& find)
{
    Provider p;
    p.path = path;
    p.CreateContext = reinterpret_cast<PfnFfxCreateContext>(find("ffxCreateContext"));
    p.DestroyContext = reinterpret_cast<PfnFfxDestroyContext>(find("ffxDestroyContext"));
    p.Configure = reinterpret_cast<PfnFfxConfigure>(find("ffxConfigure"));
    p.Query = reinterpret_cast<PfnFfxQuery>(find("ffxQuery"));
    p.Dispatch = reinterpret_cast<PfnFfxDispatch>(find("ffxDispatch"));
    if (!p.CreateContext || !p.DestroyContext || !p.Query || !p.Dispatch)
        return fail(p.path + " is not a FidelityFX API provider");

    uint64_t count = 0;
    ffxQueryDescGetVersions query {};
    query.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    query.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    query.outputCount = &count;
    if (p.Query(nullptr, &query.header) == FFX_API_RETURN_OK && count > 0)
    {
        std::vector<uint64_t> ids(count);
        std::vector<const char*> names(count);
        query.versionIds = ids.data();
        query.versionNames = names.data();
        if (p.Query(nullptr, &query.header) == FFX_API_RETURN_OK)
            for (uint64_t i = 0; i < count && i < ids.size(); i++)
            {
                Version version { ids[i], names[i] ? names[i] : "" };
                std::sscanf(version.name.c_str(), "%d.%d.%d", &version.major, &version.minor, &version.patch);
                p.versions.push_back(std::move(version));
            }
    }
    if (p.versions.empty())
        return fail(p.path + " reports no upscalers");

    LOG_INFO("ffx: loaded %s", p.path.c_str());
    for (const auto& version : p.versions)
        LOG_INFO("ffx: upscaler %s (%016llx)", version.name.c_str(), static_cast<unsigned long long>(version.id));
    return { std::move(p), {} };
}

// Where fsr4-vk logs, also a custom one. By itself that would be next to the library
void set_fsr4_log()
{
    static const bool set = [] {
        const auto log_path = xdg_dir("XDG_STATE_HOME", ".local/state") / "nativescaler" / "fsr4-vk.log";
        std::error_code ec;
        std::filesystem::create_directories(log_path.parent_path(), ec); // our own log may be off
        return setenv("FSR4_VK_LOG_PATH", log_path.c_str(), 0) == 0;
    }();
    (void) set;
}

Loaded load(const std::filesystem::path& path)
{
    set_fsr4_log();
    std::error_code ec;
    if (!std::filesystem::exists(path, ec))
        return fail(path.string() + " not found");
    // Local, and only looked up through the handle: the names are the same in every provider
    void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle)
        return fail(dlerror());
    return resolve(path.string(), [handle](const char* name) { return dlsym(handle, name); });
}

const Loaded& fsr4()
{
    static const Loaded loaded = [] {
        std::error_code ec;
        const auto path = fsr4_path();
        auto result = load(path);
        // Without the library that's fine, there are ours. But not when one was put there
        if (!result.provider && (path != library_folder() / kFsr4Library || std::filesystem::exists(path, ec)))
            notifications::insert(notifications::Type::Error, 10000, "Can't load amd_fidelityfx_upscaler_vk\n" + result.error);
        return result;
    }();
    return loaded;
}

const Loaded& built_in()
{
    static const Loaded loaded = resolve("built in", built_in_function);
    return loaded;
}

std::vector<Upscaler> list(const Provider* provider)
{
    std::vector<Upscaler> upscalers;
    if (provider)
        for (const auto& version : provider->versions)
            upscalers.push_back({ provider, &version });
    return upscalers;
}

// CUSTOM -----------------------------
constexpr const char* kLegacyLibrary = "amd_fidelityfx_vk.so"; // FFX SDK 1.x

std::recursive_mutex g_custom_mutex; // a custom library may register another one when it is loaded
std::map<std::string, std::unique_ptr<Custom>, custom_providers::NoCase> g_customs; // that were asked for, never removed
} // namespace

std::vector<std::string> custom_names() { return custom_providers::names(custom_providers::Kind::FfxVk); }

const Custom* custom(const std::string& name)
{
    std::lock_guard lock(g_custom_mutex);
    if (const auto it = g_customs.find(name); it != g_customs.end())
        return it->second.get();

    Loaded loaded;
    std::string written = name;
    set_fsr4_log();
    if (const auto exports = custom_providers::load(custom_providers::Kind::FfxVk, name))
    {
        written = exports->name;
        loaded = exports->function ? resolve(exports->path.empty() ? written + " (plugin)" : exports->path.string(), exports->function) : fail(exports->error);
    }
    else
    {
        return nullptr; // not remembered, a plugin may still register it
    }

    auto entry = std::make_unique<Custom>();
    if (loaded.provider)
    {
        entry->provider = std::move(*loaded.provider);
        entry->provider.custom = written;
        entry->provider.backend_v2 = !entry->provider.path.ends_with(std::string("/") + kLegacyLibrary);
        for (const auto& version : entry->provider.versions)
            entry->upscalers.push_back({ &entry->provider, &version });
    }
    else
    {
        entry->error = "Can't load " + written + ": " + loaded.error;
    }
    return (g_customs[written] = std::move(entry)).get();
}

bool custom_without_requirements()
{
    return custom_providers::requirements(custom_providers::Kind::FfxVk).size() < custom_names().size();
}

bool available(const DeviceData& device)
{
    return !library_upscalers(device).empty() || !built_in_upscalers(device).empty() || !custom_names().empty();
}

const Provider* fsr4_provider() { return fsr4().provider ? &*fsr4().provider : nullptr; }
std::string fsr4_problem(const DeviceData& device)
{
    std::error_code ec;
    if (!fsr4_provider())
    {
        const auto path = fsr4_path();
        if (std::filesystem::exists(path, ec))
            return "It can't be loaded: " + fsr4().error;
        const auto parent = path.parent_path(); // from the config, unless it is the default
        return std::string(kFsr4Library) + " is missing. Build it from github.com/Astyyyyy/fsr4-vk\nand put it into " +
               shown_path(parent == library_folder() ? user_folder() : parent) + "\nThen restart the game.";
    }
    const auto* base = device.find_set(feature_users::fsr4.name, kBaseSet);
    return device.fsr4_ready ? "" : "This GPU or driver can't run it" + (base ? ", missing: " + base->missing : std::string());
}
const Provider* built_in_provider() { return &*built_in().provider; }
const Provider* provider() { return fsr4_provider() ? fsr4_provider() : built_in_provider(); }

// The lists are handed out by reference, so they are made once
const std::vector<Upscaler>& library_upscalers(const DeviceData& device)
{
    static const std::vector<Upscaler> none, all = list(fsr4_provider());
    return device.fsr4_ready ? all : none;
}

const std::vector<Upscaler>& built_in_upscalers(const DeviceData& device)
{
    static const std::vector<Upscaler> none, all = list(built_in_provider());
    return device.fsr31_ready ? all : none;
}

const Upscaler* find(const std::vector<Upscaler>& upscalers, int major)
{
    for (const auto& upscaler : upscalers)
        if (upscaler.version->major == major)
            return &upscaler;
    return nullptr;
}

const char* result_name(ffxReturnCode_t result)
{
    switch (result)
    {
    case FFX_API_RETURN_OK: return "OK";
    case FFX_API_RETURN_ERROR: return "ERROR";
    case FFX_API_RETURN_ERROR_UNKNOWN_DESCTYPE: return "ERROR_UNKNOWN_DESCTYPE";
    case FFX_API_RETURN_ERROR_RUNTIME_ERROR: return "ERROR_RUNTIME_ERROR";
    case FFX_API_RETURN_NO_PROVIDER: return "NO_PROVIDER";
    case FFX_API_RETURN_ERROR_MEMORY: return "ERROR_MEMORY";
    case FFX_API_RETURN_ERROR_PARAMETER: return "ERROR_PARAMETER";
    default: return "unknown";
    }
}

uint32_t surface_format(VkFormat format)
{
    switch (format)
    {
    case VK_FORMAT_R32G32B32A32_SFLOAT: return FFX_API_SURFACE_FORMAT_R32G32B32A32_FLOAT;
    case VK_FORMAT_R16G16B16A16_SFLOAT: return FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT;
    case VK_FORMAT_R32G32B32_SFLOAT: return FFX_API_SURFACE_FORMAT_R32G32B32_FLOAT;
    case VK_FORMAT_R32G32_SFLOAT: return FFX_API_SURFACE_FORMAT_R32G32_FLOAT;
    case VK_FORMAT_R8G8B8A8_UNORM: return FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_R8G8B8A8_SNORM: return FFX_API_SURFACE_FORMAT_R8G8B8A8_SNORM;
    case VK_FORMAT_R8G8B8A8_SRGB: return FFX_API_SURFACE_FORMAT_R8G8B8A8_SRGB;
    case VK_FORMAT_B8G8R8A8_UNORM: return FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_SRGB: return FFX_API_SURFACE_FORMAT_B8G8R8A8_SRGB;
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return FFX_API_SURFACE_FORMAT_R11G11B10_FLOAT;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return FFX_API_SURFACE_FORMAT_R10G10B10A2_UNORM;
    case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32: return FFX_API_SURFACE_FORMAT_R9G9B9E5_SHAREDEXP;
    // FFX has no 16 bit normalized formats with two channels, AMD's backends and fsr4-vk use these in their place
    case VK_FORMAT_R16G16_UNORM: return FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_R16G16_SNORM: return FFX_API_SURFACE_FORMAT_R8G8B8A8_SNORM;
    case VK_FORMAT_R16G16_SFLOAT: return FFX_API_SURFACE_FORMAT_R16G16_FLOAT;
    case VK_FORMAT_R16_SFLOAT: return FFX_API_SURFACE_FORMAT_R16_FLOAT;
    case VK_FORMAT_R16_UNORM:
    case VK_FORMAT_D16_UNORM:
    case VK_FORMAT_D16_UNORM_S8_UINT: return FFX_API_SURFACE_FORMAT_R16_UNORM;
    case VK_FORMAT_R8_UNORM: return FFX_API_SURFACE_FORMAT_R8_UNORM;
    case VK_FORMAT_R8_UINT: return FFX_API_SURFACE_FORMAT_R8_UINT;
    case VK_FORMAT_R8G8_UNORM: return FFX_API_SURFACE_FORMAT_R8G8_UNORM;
    case VK_FORMAT_R32_SFLOAT:
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT: return FFX_API_SURFACE_FORMAT_R32_FLOAT;
    case VK_FORMAT_R32_UINT:
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_X8_D24_UNORM_PACK32: return FFX_API_SURFACE_FORMAT_R32_UINT;
    default: return FFX_API_SURFACE_FORMAT_UNKNOWN;
    }
}
} // namespace ns::ffx
