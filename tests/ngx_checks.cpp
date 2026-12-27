#include "ngx_checks.hpp"
#include "../src/inputs/ngx_types.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <link.h>
#include <string>
#include <unistd.h>

using namespace ns::ngx;

// Old SDKs and tests/fake_ngx.cpp don't have all of them
#define SDK extern "C" __attribute__((weak)) Result
SDK NVSDK_NGX_VULKAN_Init(unsigned long long, const wchar_t*, VkInstance, VkPhysicalDevice, VkDevice, PFN_vkGetInstanceProcAddr,
                          PFN_vkGetDeviceProcAddr, const void*, int);
SDK NVSDK_NGX_VULKAN_Init_with_ProjectID(const char*, int, const char*, const wchar_t*, VkInstance, VkPhysicalDevice, VkDevice,
                                         PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr, const void*, int);
SDK NVSDK_NGX_VULKAN_Shutdown();
SDK NVSDK_NGX_VULKAN_Shutdown1(VkDevice);
SDK NVSDK_NGX_VULKAN_GetParameters(Parameter**);
SDK NVSDK_NGX_VULKAN_AllocateParameters(Parameter**);
SDK NVSDK_NGX_VULKAN_GetCapabilityParameters(Parameter**);
SDK NVSDK_NGX_VULKAN_DestroyParameters(Parameter*);
SDK NVSDK_NGX_VULKAN_GetScratchBufferSize(int, const Parameter*, size_t*);
SDK NVSDK_NGX_VULKAN_CreateFeature(VkCommandBuffer, int, Parameter*, Handle**);
SDK NVSDK_NGX_VULKAN_CreateFeature1(VkDevice, VkCommandBuffer, int, Parameter*, Handle**);
SDK NVSDK_NGX_VULKAN_ReleaseFeature(Handle*);
SDK NVSDK_NGX_VULKAN_RequiredExtensions(uint32_t*, const char***, uint32_t*, const char***);
SDK NVSDK_NGX_VULKAN_GetFeatureRequirements(VkInstance, VkPhysicalDevice, const FeatureDiscoveryInfo*, FeatureRequirement*);
SDK NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements(const FeatureDiscoveryInfo*, uint32_t*, VkExtensionProperties**);
SDK NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements(VkInstance, VkPhysicalDevice, const FeatureDiscoveryInfo*, uint32_t*,
                                                           VkExtensionProperties**);
SDK NVSDK_NGX_UpdateFeature(const void*, int);
#undef SDK
extern "C"
{
__attribute__((weak)) void NVSDK_NGX_Parameter_SetULL(Parameter*, const char*, unsigned long long);
__attribute__((weak)) void NVSDK_NGX_Parameter_SetD(Parameter*, const char*, double);
void NVSDK_NGX_Parameter_SetF(Parameter*, const char*, float);
void NVSDK_NGX_Parameter_SetI(Parameter*, const char*, int);
void NVSDK_NGX_Parameter_SetUI(Parameter*, const char*, unsigned);
void NVSDK_NGX_Parameter_SetVoidPointer(Parameter*, const char*, void*);
__attribute__((weak)) Result NVSDK_NGX_Parameter_GetULL(Parameter*, const char*, unsigned long long*);
__attribute__((weak)) Result NVSDK_NGX_Parameter_GetD(Parameter*, const char*, double*);
__attribute__((weak)) Result NVSDK_NGX_Parameter_GetF(Parameter*, const char*, float*);
__attribute__((weak)) Result NVSDK_NGX_Parameter_GetI(Parameter*, const char*, int*);
Result NVSDK_NGX_Parameter_GetUI(Parameter*, const char*, unsigned*);
Result NVSDK_NGX_Parameter_GetVoidPointer(Parameter*, const char*, void**);
}

namespace ngx_checks
{
namespace
{
constexpr int kVersion = 0x15;
constexpr int kFrameGeneration = 11, kRayReconstruction = 13;
constexpr const char* kLibrary = "libnvidia-ngx.so.1";

bool calls = false, dl = false, early = false, module = false, extensions_wanted = false;
const char* owner = "libnativescaler.so"; // of what --ngx-dl finds
long init_result = 0;
int failed = 0;

// SDK 2.x, whose Init doesn't take Vulkan's functions. Asked before the layer is there, it fills in what is missing here
const bool old_sdk = NVSDK_NGX_VULKAN_AllocateParameters && !NVSDK_NGX_VULKAN_GetFeatureRequirements;

// As a program without the SDK may keep them
void* early_handle = nullptr;
void* early_function = nullptr;

struct Discovery : FeatureDiscoveryInfo // with room for the rest of the SDK's
{
    unsigned long long more[8] {};
};

void check(bool ok, const char* what)
{
    std::printf("%s ngx: %s\n", ok ? "ok  " : "FAIL", what);
    failed += !ok;
}
void check(const char* what, Result result, Result expected)
{
    std::printf("%s ngx: %s", result == expected ? "ok  " : "FAIL", what);
    std::printf(result == expected ? "\n" : ", %x instead of %x\n", result, expected);
    failed += result != expected;
}

std::string module_of(const void* address)
{
    Dl_info info {};
    if (!address || !dladdr(address, &info) || !info.dli_fname)
        return "nothing";
    const std::string path = info.dli_fname;
    return path.substr(path.rfind('/') + 1);
}
bool is_owner(const void* function) { return module_of(function).starts_with(owner); }

void check_dl()
{
    for (const char* name : { kLibrary, "libnvidia-ngx.so", "/usr/lib/libnvidia-ngx.so.1", "/does/not/exist/libnvidia-ngx.so.620.85.02" })
        for (const int flags : { RTLD_NOW, RTLD_LAZY | RTLD_GLOBAL, RTLD_NOW | RTLD_NOLOAD })
        {
            void* handle = dlopen(name, flags);
            if (!std::strcmp(owner, "libnvidia-ngx") && !handle)
                continue; // not everyone has all of them
            void* init = handle ? dlsym(handle, "NVSDK_NGX_VULKAN_Init") : nullptr;
            void* versioned = handle ? dlvsym(handle, "NVSDK_NGX_VULKAN_Init", "Base") : nullptr;
            link_map* map = nullptr;
            const bool info = handle && dlinfo(handle, RTLD_DI_LINKMAP, &map) == 0 && map && module_of(init) == module_of(map->l_ld);
            const std::string what = std::string(name) + ", flags " + std::to_string(flags) + ", from " + module_of(init);
            check(is_owner(init) && (!versioned || versioned == init) && info, what.c_str());
            const bool ours = !std::strcmp(owner, "libnativescaler.so"); // stays, the library may be gone
            check(handle && dlclose(handle) == 0 && (!ours || is_owner(init)), "closed again");
        }
    void* handle = dlopen(kLibrary, RTLD_NOW);
    dlerror();
    const bool unknown = !handle || dlsym(handle, "NVSDK_NGX_NoSuchFunction");
    check(!unknown && dlerror(), "an unknown function");
    if (!std::strcmp(owner, "libnativescaler.so"))
        check(!dlsym(handle, "NVSDK_NGX_CUDA_Init"), "no CUDA");
    void* feature = dlopen("libnvidia-ngx-dlss.so.0.0.0", RTLD_NOW);
    check(!feature, "a feature's library isn't the driver's");
    // Not the driver's function, whether the SDK is linked or not
    check(!is_owner(dlsym(RTLD_DEFAULT, "NVSDK_NGX_VULKAN_Init")) || !std::strcmp(owner, "libnvidia-ngx"), "RTLD_DEFAULT");
    if (early_handle)
    {
        check(is_owner(dlsym(early_handle, "NVSDK_NGX_VULKAN_Init")), "a handle from before the instance");
        dlerror();
        const void* newer = dlsym(early_handle, "NVSDK_NGX_VULKAN_AllocateParameters"); // tests/fake_ngx_core.cpp lacks it
        check(std::strcmp(owner, "libnativescaler.so") || (is_owner(newer) && !dlerror()), "what an older library lacks");
        check(is_owner(early_function), "a function from before the instance");
    }
}

void check_parameters(Parameter* p)
{
    unsigned long long ull = 0;
    double d = 0;
    float f = 0;
    unsigned ui = 0;
    int i = 0;
    void* pointer = nullptr;
    NVSDK_NGX_Parameter_SetF(p, "F", 1.5f);
    NVSDK_NGX_Parameter_SetI(p, "I", -7);
    NVSDK_NGX_Parameter_SetUI(p, "UI", 4000000000u);
    NVSDK_NGX_Parameter_SetVoidPointer(p, "P", &pointer);
    check(NVSDK_NGX_Parameter_GetUI(p, "UI", &ui) == Success && ui == 4000000000u, "unsigned");
    check(NVSDK_NGX_Parameter_GetVoidPointer(p, "P", &pointer) == Success && pointer == &pointer, "pointer");
    if (NVSDK_NGX_Parameter_GetF && NVSDK_NGX_Parameter_GetI)
        check(NVSDK_NGX_Parameter_GetF(p, "F", &f) == Success && f == 1.5f && NVSDK_NGX_Parameter_GetI(p, "I", &i) == Success && i == -7 &&
                  NVSDK_NGX_Parameter_GetI(p, "F", &i) == Success && i == 1, "float and int");
    if (NVSDK_NGX_Parameter_SetD && NVSDK_NGX_Parameter_SetULL && NVSDK_NGX_Parameter_GetD && NVSDK_NGX_Parameter_GetULL)
    {
        NVSDK_NGX_Parameter_SetD(p, "D", 0.1);
        NVSDK_NGX_Parameter_SetULL(p, "ULL", 1ull << 40);
        check(NVSDK_NGX_Parameter_GetD(p, "D", &d) == Success && d == 0.1 && NVSDK_NGX_Parameter_GetULL(p, "ULL", &ull) == Success &&
                  ull == 1ull << 40, "double and 64 bit");
    }
    check(NVSDK_NGX_Parameter_GetUI(p, "Nothing", &ui) != Success, "a parameter that isn't there");
}

void check_features(const scene::Context& ctx, Parameter* p)
{
    for (const int feature : { kRayReconstruction, kFrameGeneration })
    {
        Handle* handle = nullptr;
        check(feature == kRayReconstruction ? "no ray reconstruction" : "no frame generation",
              NVSDK_NGX_VULKAN_CreateFeature(ctx.cmd, feature, p, &handle), FailFeatureNotSupported);
        check(!handle, "and no handle");
        Discovery info {};
        info.sdk_version = kVersion;
        info.feature = feature;
        FeatureRequirement requirement {};
        if (NVSDK_NGX_VULKAN_GetFeatureRequirements)
        {
            check("its requirements", NVSDK_NGX_VULKAN_GetFeatureRequirements(ctx.instance, ctx.gpu, &info, &requirement), FailFeatureNotSupported);
            check(requirement.unsupported != 0, "aren't met");
        }
    }
    Discovery info {};
    info.sdk_version = kVersion;
    info.feature = FeatureSuperSampling;
    FeatureRequirement requirement { 1, 0, {} };
    uint32_t count = 99;
    VkExtensionProperties* list = nullptr;
    if (NVSDK_NGX_VULKAN_GetFeatureRequirements)
        check(NVSDK_NGX_VULKAN_GetFeatureRequirements(ctx.instance, ctx.gpu, &info, &requirement) == Success && !requirement.unsupported,
              "requirements of DLSS");
    if (NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements)
        check(NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements(&info, &count, &list) == Success && count == 0, "instance extensions");
    count = 99;
    if (NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements)
        check(NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements(ctx.instance, ctx.gpu, &info, &count, &list) == Success && count == 0,
              "device extensions");
    if (NVSDK_NGX_UpdateFeature)
        check("update", NVSDK_NGX_UpdateFeature(&info.more, FeatureSuperSampling), Success);
}

Result init(const scene::Context& ctx, bool with_functions)
{
    static const wchar_t* const paths[] = { L"/tmp" };
    struct // NVSDK_NGX_FeatureCommonInfo
    {
        const wchar_t* const* paths = nullptr;
        unsigned count = 0;
        void* internal = nullptr;
        void* log = nullptr;
        int level = 0;
        bool only = false;
    } info;
    info.paths = paths;
    info.count = 1;
    using OldInit = Result (*)(unsigned long long, const wchar_t*, VkInstance, VkPhysicalDevice, VkDevice, const void*, int);
    if (old_sdk)
        return reinterpret_cast<OldInit>(reinterpret_cast<void*>(&NVSDK_NGX_VULKAN_Init))(1234, L"/tmp", ctx.instance, ctx.gpu,
                                                                                          ctx.device, &info, 0x14);
    return NVSDK_NGX_VULKAN_Init(1234, L"/tmp", ctx.instance, ctx.gpu, ctx.device, with_functions ? &vkGetInstanceProcAddr : nullptr,
                                 with_functions ? &vkGetDeviceProcAddr : nullptr, &info, kVersion);
}

void check_calls(const scene::Context& ctx)
{
    Parameter* shared = nullptr;
    check(init(ctx, false) == Success && NVSDK_NGX_VULKAN_GetParameters(&shared) == Success && shared, "Init with a list of paths");
    if (!shared)
        return;
    if (NVSDK_NGX_VULKAN_AllocateParameters && NVSDK_NGX_VULKAN_GetCapabilityParameters && NVSDK_NGX_VULKAN_DestroyParameters)
    {
        Parameter* p = nullptr;
        check("AllocateParameters", NVSDK_NGX_VULKAN_AllocateParameters(&p), Success);
        if (!p)
            return;
        check_parameters(p);
        check("DestroyParameters", NVSDK_NGX_VULKAN_DestroyParameters(p), Success);
        p = nullptr;
        check("GetCapabilityParameters", NVSDK_NGX_VULKAN_GetCapabilityParameters(&p), Success);
        if (!p)
            return;
        unsigned dlss = 0, rr = 1, fg = 1;
        check(NVSDK_NGX_Parameter_GetUI(p, "SuperSampling.Available", &dlss) == Success && dlss == 1 &&
                  NVSDK_NGX_Parameter_GetUI(p, "SuperSamplingDenoising.Available", &rr) == Success && rr == 0 &&
                  NVSDK_NGX_Parameter_GetUI(p, "FrameGeneration.Available", &fg) == Success && fg == 0, "only DLSS is available");
        check_features(ctx, p);
        size_t size = 99;
        check(NVSDK_NGX_VULKAN_GetScratchBufferSize(FeatureSuperSampling, p, &size) == Success && size == 0, "scratch buffer");

        for (const auto& [name, value] : { std::pair("Width", 640u), std::pair("Height", 360u), std::pair("OutWidth", 1280u),
                                           std::pair("OutHeight", 720u) })
            NVSDK_NGX_Parameter_SetUI(p, name, value);
        NVSDK_NGX_Parameter_SetI(p, "DLSS.Feature.Create.Flags", 0x43);
        Handle* handle = nullptr;
        check("CreateFeature1", NVSDK_NGX_VULKAN_CreateFeature1(ctx.device, ctx.cmd, FeatureSuperSampling, p, &handle), Success);
        if (handle)
        {
            Handle copy = *handle; // the first call frees it
            check("ReleaseFeature", NVSDK_NGX_VULKAN_ReleaseFeature(handle), Success);
            check("a second time", NVSDK_NGX_VULKAN_ReleaseFeature(&copy), FailFeatureNotFound);
        }
        check("DestroyParameters", NVSDK_NGX_VULKAN_DestroyParameters(p), Success);
    }
    else
    {
        check_parameters(shared);
        check_features(ctx, shared);
    }

    check("Shutdown1", NVSDK_NGX_VULKAN_Shutdown1(ctx.device), Success);
    if (NVSDK_NGX_VULKAN_Init_with_ProjectID)
    {
        check("Init_with_ProjectID", NVSDK_NGX_VULKAN_Init_with_ProjectID("a0f57b54-1daf-4934-90ae-c4035c19df04", 0, "1.0", L"/tmp",
              ctx.instance, ctx.gpu, ctx.device, nullptr, nullptr, nullptr, kVersion), Success);
        check("GetParameters", NVSDK_NGX_VULKAN_GetParameters(&shared), Success);
        check("Shutdown", NVSDK_NGX_VULKAN_Shutdown ? NVSDK_NGX_VULKAN_Shutdown() : Success, Success);
    }
    check("Init with Vulkan's functions", init(ctx, true), Success);
    check("Shutdown1", NVSDK_NGX_VULKAN_Shutdown1(ctx.device), Success);
}
void check_module(const scene::Context& ctx)
{
    char path[4096] {};
    if (readlink("/proc/self/exe", path, sizeof(path) - 1) < 0)
        return;
    *std::strrchr(path, '/') = 0;
    void* handle = dlopen((std::string(path) + "/libngx_module.so").c_str(), RTLD_NOW | RTLD_LOCAL);
    const auto start = handle ? reinterpret_cast<decltype(&NVSDK_NGX_VULKAN_Init)>(dlsym(handle, "NVSDK_NGX_VULKAN_Init")) : nullptr;
    const auto stop = handle ? reinterpret_cast<decltype(&NVSDK_NGX_VULKAN_Shutdown1)>(dlsym(handle, "NVSDK_NGX_VULKAN_Shutdown1")) : nullptr;
    check(start && stop && !is_owner(reinterpret_cast<void*>(start)), "the module has the SDK's functions");
    if (!start || !stop)
        return;
    check("Init in a module", start(1, L"/tmp", ctx.instance, ctx.gpu, ctx.device, nullptr, nullptr, nullptr, kVersion), Success);
    check("Shutdown1 in a module", stop(ctx.device), Success);
}
} // namespace

bool parse(const char* argument)
{
    if (!std::strcmp(argument, "--ngx-check"))
        calls = true;
    else if (!std::strcmp(argument, "--ngx-dl"))
        dl = true;
    else if (!std::strcmp(argument, "--ngx-dl=real"))
        dl = true, owner = "libnvidia-ngx";
    else if (!std::strcmp(argument, "--ngx-early"))
        early = true;
    else if (!std::strcmp(argument, "--ngx-module"))
        module = true;
    else if (!std::strcmp(argument, "--ngx-extensions"))
        extensions_wanted = true;
    else if (!std::strncmp(argument, "--ngx-init=", 11))
        init_result = std::strtol(argument + 11, nullptr, 16);
    else
        return false;
    return true;
}

void before_instance()
{
    if (!early)
        return;
    if (NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements)
    {
        Discovery info {};
        info.sdk_version = kVersion;
        info.feature = FeatureSuperSampling;
        uint32_t count = 0;
        VkExtensionProperties* list = nullptr;
        const Result result = NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements(&info, &count, &list);
        std::printf("ngx: before the instance %x, %u extensions\n", result, count);
        if (NVSDK_NGX_UpdateFeature)
            std::printf("ngx: update before the instance %x\n", NVSDK_NGX_UpdateFeature(&info.more, FeatureSuperSampling));
    }
    early_handle = dlopen(kLibrary, RTLD_NOW);
    early_function = early_handle ? dlsym(early_handle, "NVSDK_NGX_VULKAN_GetParameters") : nullptr;
    std::printf("ngx: %s before the instance\n", early_handle ? "the library is open" : "no library");
}

void add_device_extensions(VkPhysicalDevice gpu, std::vector<const char*>& extensions)
{
    if (!extensions_wanted)
        return;
    uint32_t instance_count = 0, device_count = 0, count = 0;
    const char **for_instance = nullptr, **for_device = nullptr;
    NVSDK_NGX_VULKAN_RequiredExtensions(&instance_count, &for_instance, &device_count, &for_device);
    vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> available(count);
    vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, available.data());
    for (uint32_t i = 0; i < device_count; i++)
    {
        bool found = false;
        for (const auto& extension : available)
            found = found || !std::strcmp(extension.extensionName, for_device[i]);
        std::printf("ngx: wants %s%s\n", for_device[i], found ? "" : ", which the GPU doesn't have");
        if (found)
            extensions.push_back(for_device[i]);
    }
}

bool run(const scene::Context& ctx)
{
    if (dl)
        check_dl();
    if (calls)
        check_calls(ctx);
    if (module)
        check_module(ctx);
    if (init_result)
        check("Init", init(ctx, false), Result(init_result));
    return !init_result;
}

int failures() { return failed; }
} // namespace ngx_checks
