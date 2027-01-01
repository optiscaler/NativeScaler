// Gets the program's FidelityFX API calls to ffx_input.cpp, through dl_hooks.cpp.

#include "core/config.hpp"
#include "core/custom_providers.hpp"
#include "core/log.hpp"
#include "hooks/dl_hooks.hpp"
#include "inputs/ffx_input.hpp"

#include <atomic>
#include <dlfcn.h>
#include <link.h>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace ns::ffx_input
{
namespace
{
// The upscaler alone, the loader of FFX SDK 2.x, and the library of SDK 1.x that has everything
constexpr const char* kLibraries[] = { "amd_fidelityfx_upscaler_vk.so", "amd_fidelityfx_loader_vk.so",
                                       "amd_fidelityfx_vk.so" };

const dl::Function kFunctions[] = {
    { "ffxCreateContext", reinterpret_cast<void*>(&ffxCreateContext) },
    { "ffxDestroyContext", reinterpret_cast<void*>(&ffxDestroyContext) },
    { "ffxConfigure", reinterpret_cast<void*>(&ffxConfigure) },
    { "ffxQuery", reinterpret_cast<void*>(&ffxQuery) },
    { "ffxDispatch", reinterpret_cast<void*>(&ffxDispatch) },
};

std::atomic<bool> g_enabled { false }, g_seen { false };

std::mutex g_library_mutex; // what follows
std::vector<std::string> g_preloaded; // loaded by the program before we were there
std::string g_requested;              // what it passed to dlopen
ffx::Provider g_program_library;
bool g_program_library_loaded = false;

bool is_ffx_library(const char* path)
{
    const auto name = dl::file_name(path);
    for (const char* library : kLibraries)
        if (name == library)
            return !custom_providers::is_library(path);
    return false;
}

const void* module_base(const void* address)
{
    Dl_info info {};
    return address && dladdr(address, &info) ? info.dli_fbase : nullptr;
}

// Those that aren't redirected themselves: with a loader among them it would get us in place of its upscaler
std::vector<uintptr_t> excluded_modules()
{
    std::vector<uintptr_t> excluded;
    if (const auto* provider = ffx::fsr4_provider())
        excluded.push_back(reinterpret_cast<uintptr_t>(provider->CreateContext));
    dl_iterate_phdr([](dl_phdr_info* info, size_t, void* user) {
        if (dl::file_name(info->dlpi_name).starts_with("amd_fidelityfx_") || custom_providers::is_library(info->dlpi_name))
            for (int i = 0; i < info->dlpi_phnum; i++)
                if (info->dlpi_phdr[i].p_type == PT_LOAD)
                    static_cast<std::vector<uintptr_t>*>(user)->push_back(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
        return 0;
    }, &excluded);
    return excluded;
}

const dl::Library kLibrary {
    .log = "ffx input",
    .functions = kFunctions,
    .imports = kFunctions, // forwarding goes through program_library()
    .matches = is_ffx_library,
    // Without us there would be one only if the library is linked or was opened with RTLD_GLOBAL
    .in_global_scope = [] { return g_seen || !g_preloaded.empty(); },
    .excluded = excluded_modules,
    .seen = [](const char* how, const char* path) {
        if (path)
        {
            std::lock_guard lock(g_library_mutex);
            g_requested = path;
        }
        set_seen(how);
    },
};

bool resolve(void* handle, const std::string& path, ffx::Provider& out)
{
    out = {};
    out.path = path;
    out.CreateContext = reinterpret_cast<PfnFfxCreateContext>(dlsym(handle, "ffxCreateContext"));
    out.DestroyContext = reinterpret_cast<PfnFfxDestroyContext>(dlsym(handle, "ffxDestroyContext"));
    out.Configure = reinterpret_cast<PfnFfxConfigure>(dlsym(handle, "ffxConfigure"));
    out.Query = reinterpret_cast<PfnFfxQuery>(dlsym(handle, "ffxQuery"));
    out.Dispatch = reinterpret_cast<PfnFfxDispatch>(dlsym(handle, "ffxDispatch"));
    return out.CreateContext && out.DestroyContext && out.Configure && out.Query && out.Dispatch &&
           out.CreateContext != &ffxCreateContext; // someone's link with that name to us
}
} // namespace

void decide()
{
    static std::once_flag once;
    std::call_once(once, [] {
        // Before our own provider is loaded, it has the same name
        g_preloaded = dl::loaded(is_ffx_library);
        if (!config().EnableFfxInputs.value_or_default() || config().VulkanUpscaler.value_or_default() == "dlss")
            LOG_INFO("ffx input: off in the config, a program that uses the FidelityFX API is left alone");
        else
            g_enabled = true;
    });
}

bool enabled() { return g_enabled; }
bool seen() { return g_seen; }

void set_seen(const char* how)
{
    if (g_enabled && !g_seen.exchange(true))
        LOG_INFO("ffx input: the program uses the FidelityFX API (%s)", how);
}

void install_hooks()
{
    if (!g_enabled)
        return;
    static std::once_flag once;
    std::call_once(once, [] {
        dl::add(kLibrary);
        dl::install();
        const int slots = dl::import_slots(kLibrary);
        LOG_INFO("ffx input: hooked, %d dlopen and dlsym slots, %d ffx slots", dl::slots(), slots);
        for (const auto& path : g_preloaded)
        {
            ffx::Provider library;
            void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_NOLOAD);
            if (!handle || !resolve(handle, path, library))
                continue;
            const int found = dl::replace_saved(kLibrary, handle);
            LOG_INFO("ffx input: %s was loaded before us, %d saved function pointers replaced%s", path.c_str(), found,
                     found || slots ? "" : ". If it keeps some on the heap, it goes on without NativeScaler");
            if (found > 0)
                set_seen("had looked the functions up before");
        }
    });
}

const ffx::Provider* program_library()
{
    std::lock_guard lock(g_library_mutex);
    if (g_program_library_loaded)
        return &g_program_library;

    const auto use = [](void* handle, const std::string& path) {
        ffx::Provider library;
        if (!handle || !resolve(handle, path, library))
            return false;
        const auto* own = ffx::fsr4_provider();
        if (own && module_base(reinterpret_cast<void*>(library.CreateContext)) == module_base(reinterpret_cast<void*>(own->CreateContext)))
            return false; // the same file as our provider: no other library
        g_program_library = library;
        g_program_library_loaded = true;
        LOG_INFO("ffx input: forwarding to the program's %s", path.c_str());
        return true;
    };
    for (const auto& path : dl::loaded(is_ffx_library))
        if (use(dlopen(path.c_str(), RTLD_NOW | RTLD_NOLOAD), path))
            return &g_program_library;
    if (!g_requested.empty() && use(dlopen(g_requested.c_str(), RTLD_NOW | RTLD_LOCAL), g_requested))
        return &g_program_library;
    return nullptr;
}
} // namespace ns::ffx_input
