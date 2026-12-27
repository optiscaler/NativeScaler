// Stand-in for the static libnvsdk_ngx.a most games link: opens the driver's libnvidia-ngx.so.1, looks up the same functions
// in the same order, keeps them in static storage and passes the calls on, in the order of parameters the driver's
// functions have. Written from what the SDK 310.9.16 does, nothing of it is in here.

#include "../src/inputs/ngx_types.hpp"

#include <cstring>
#include <dlfcn.h>

using namespace ns::ngx;

namespace
{
constexpr Result FailPlatformError = Fail | 2, FailOutOfDate = Fail | 12, FailNotImplemented = Fail | 18;

struct PathList
{
    const wchar_t* const* paths;
    unsigned count;
};

struct Core
{
    Result (*Init)(unsigned long long, const wchar_t*, VkInstance, VkPhysicalDevice, VkDevice, int);
    Result (*Init_Ext)(unsigned long long, const wchar_t*, VkInstance, VkPhysicalDevice, VkDevice, int, const void*);
    Result (*Init_Ext2)(unsigned long long, const wchar_t*, VkInstance, VkPhysicalDevice, VkDevice, PFN_vkGetInstanceProcAddr,
                        PFN_vkGetDeviceProcAddr, int, const void*);
    Result (*Init_ProjectID)(const char*, int, const char*, const wchar_t*, VkInstance, VkPhysicalDevice, VkDevice, int, const void*);
    Result (*Init_ProjectID_Ext)(const char*, int, const char*, const wchar_t*, VkInstance, VkPhysicalDevice, VkDevice,
                                 PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr, int, const void*);
    Result (*Shutdown)();
    Result (*Shutdown1)(VkDevice, int*);
    Result (*GetParameters)(Parameter**);
    Result (*GetScratchBufferSize)(int, const Parameter*, size_t*);
    Result (*CreateFeature)(VkCommandBuffer, int, const Parameter*, Handle**);
    Result (*CreateFeature1)(VkDevice, VkCommandBuffer, int, const Parameter*, Handle**);
    Result (*EvaluateFeature)(VkCommandBuffer, const Handle*, const Parameter*, void*);
    Result (*ReleaseFeature)(Handle*);
    Result (*GetFeatureRequirements)(VkInstance, VkPhysicalDevice, const FeatureDiscoveryInfo*, FeatureRequirement*);
    Result (*GetFeatureInstanceExtensionRequirements)(const FeatureDiscoveryInfo*, uint32_t*, VkExtensionProperties**);
    Result (*GetFeatureDeviceExtensionRequirements)(VkInstance, VkPhysicalDevice, const FeatureDiscoveryInfo*, uint32_t*,
                                                    VkExtensionProperties**);
    Result (*AllocateParameters)(Parameter**);
    Result (*GetCapabilityParameters)(Parameter**);
    Result (*DestroyParameters)(Parameter*);
} core;
void* library = nullptr; // never closed

bool open()
{
    if (!library)
        library = dlopen("libnvidia-ngx.so.1", RTLD_NOW);
    return library;
}

template <typename T> void find(T& function, const char* name) { function = reinterpret_cast<T>(dlsym(library, name)); }

Result load()
{
    if (core.Init && core.Shutdown && core.GetParameters && core.GetScratchBufferSize && core.CreateFeature &&
        core.EvaluateFeature && core.ReleaseFeature)
        return Success;
    core = {};
    if (open())
    {
#define FIND(name) find(core.name, "NVSDK_NGX_VULKAN_" #name)
        FIND(Init);
        FIND(Init_Ext);
        FIND(Init_Ext2);
        FIND(Init_ProjectID);
        FIND(Init_ProjectID_Ext);
        FIND(Shutdown);
        FIND(Shutdown1);
        FIND(GetParameters);
        FIND(GetScratchBufferSize);
        FIND(CreateFeature);
        FIND(CreateFeature1);
        FIND(EvaluateFeature);
        FIND(ReleaseFeature);
        FIND(GetFeatureRequirements);
        FIND(GetFeatureInstanceExtensionRequirements);
        FIND(GetFeatureDeviceExtensionRequirements);
        FIND(AllocateParameters);
        FIND(GetCapabilityParameters);
        FIND(DestroyParameters);
    }
    if (core.Init && core.Shutdown && core.GetParameters && core.GetScratchBufferSize && core.CreateFeature &&
        core.EvaluateFeature && core.ReleaseFeature)
        return Success;
    core = {};
    return FailFeatureNotSupported;
}

// For the questions that may come before Init
void load_requirements()
{
    if (library || !open())
        return;
    FIND(GetFeatureRequirements);
    FIND(GetFeatureInstanceExtensionRequirements);
    FIND(GetFeatureDeviceExtensionRequirements);
#undef FIND
}

bool has_paths(const void* info)
{
    const auto* list = static_cast<const PathList*>(info);
    return list && list->paths && list->count;
}

Result shutdown(VkDevice device)
{
    int left = 0;
    Result result = FailNotInitialized;
    if (!device && core.Shutdown)
        result = core.Shutdown();
    else if (core.Shutdown1)
        result = core.Shutdown1(device, &left);
    if (result == Success && left == 0)
        core = {};
    return result;
}
} // namespace

#define API extern "C" Result

API NVSDK_NGX_VULKAN_RequiredExtensions(uint32_t* instance_count, const char*** instance, uint32_t* device_count, const char*** device)
{
    static const char* for_instance[] = { VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME };
    static const char* for_device[] = { VK_NVX_BINARY_IMPORT_EXTENSION_NAME, VK_NVX_IMAGE_VIEW_HANDLE_EXTENSION_NAME,
                                        VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME };
    *instance_count = 1;
    *instance = for_instance;
    *device_count = 4;
    *device = for_device;
    return Success;
}
API NVSDK_NGX_VULKAN_Init(unsigned long long app, const wchar_t* path, VkInstance instance, VkPhysicalDevice gpu, VkDevice device,
                          PFN_vkGetInstanceProcAddr gipa, PFN_vkGetDeviceProcAddr gdpa, const void* info, int version)
{
    if (const Result result = load(); result != Success)
        return result;
    if (core.Init_Ext2)
        return core.Init_Ext2(app, path, instance, gpu, device, gipa, gdpa, version, info);
    if (gipa && gdpa)
        return FailOutOfDate;
    if (core.Init_Ext)
        return core.Init_Ext(app, path, instance, gpu, device, version, info);
    return has_paths(info) ? FailOutOfDate : core.Init(app, path, instance, gpu, device, version);
}
API NVSDK_NGX_VULKAN_Init_with_ProjectID(const char* project, int engine, const char* engine_version, const wchar_t* path,
                                         VkInstance instance, VkPhysicalDevice gpu, VkDevice device, PFN_vkGetInstanceProcAddr gipa,
                                         PFN_vkGetDeviceProcAddr gdpa, const void* info, int version)
{
    if (const Result result = load(); result != Success)
        return result;
    if (core.Init_ProjectID_Ext)
        return core.Init_ProjectID_Ext(project, engine, engine_version, path, instance, gpu, device, gipa, gdpa, version, info);
    if ((gipa && gdpa) || !core.Init_ProjectID)
        return FailOutOfDate;
    return core.Init_ProjectID(project, engine, engine_version, path, instance, gpu, device, version, info);
}
API NVSDK_NGX_VULKAN_Shutdown() { return shutdown(VK_NULL_HANDLE); }
API NVSDK_NGX_VULKAN_Shutdown1(VkDevice device) { return shutdown(device); }

API NVSDK_NGX_VULKAN_GetParameters(Parameter** out) { return core.GetParameters ? core.GetParameters(out) : FailNotInitialized; }
#define AFTER_INIT(name, parameters, arguments)                                                                      \
    API NVSDK_NGX_VULKAN_##name parameters                                                                           \
    {                                                                                                                \
        return !core.Init ? FailNotInitialized : core.name ? core.name arguments : FailOutOfDate;                    \
    }
AFTER_INIT(AllocateParameters, (Parameter** out), (out))
AFTER_INIT(GetCapabilityParameters, (Parameter** out), (out))
AFTER_INIT(DestroyParameters, (Parameter* params), (params))
AFTER_INIT(GetScratchBufferSize, (int feature, const Parameter* params, size_t* size), (feature, params, size))
API NVSDK_NGX_VULKAN_CreateFeature(VkCommandBuffer cmd, int feature, Parameter* params, Handle** handle)
{
    if (!core.CreateFeature)
        return FailNotInitialized;
    // The SDK gives every preset without a hint the one it was made with
    unsigned preset = 0;
    if (params->Get("DLSS.Hint.Render.Preset.Quality", &preset) != Success || !preset)
        params->Set("DLSS.Hint.Render.Preset.Quality", 0x8000000bu);
    return core.CreateFeature(cmd, feature, params, handle);
}
AFTER_INIT(CreateFeature1, (VkDevice device, VkCommandBuffer cmd, int feature, Parameter* params, Handle** handle),
           (device, cmd, feature, params, handle))
AFTER_INIT(ReleaseFeature, (Handle* handle), (handle))
AFTER_INIT(EvaluateFeature, (VkCommandBuffer cmd, const Handle* handle, const Parameter* params, void* callback),
           (cmd, handle, params, callback))
API NVSDK_NGX_VULKAN_EvaluateFeature_C(VkCommandBuffer cmd, const Handle* handle, const Parameter* params, void* callback)
{
    return NVSDK_NGX_VULKAN_EvaluateFeature(cmd, handle, params, callback);
}

API NVSDK_NGX_VULKAN_GetFeatureRequirements(VkInstance instance, VkPhysicalDevice gpu, const FeatureDiscoveryInfo* info, FeatureRequirement* out)
{
    load_requirements();
    return core.GetFeatureRequirements ? core.GetFeatureRequirements(instance, gpu, info, out) : FailNotImplemented;
}
API NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements(const FeatureDiscoveryInfo* info, uint32_t* count, VkExtensionProperties** out)
{
    // The only one that doesn't open the library, it may be called before there is an instance
    const Result result = core.GetFeatureInstanceExtensionRequirements ? core.GetFeatureInstanceExtensionRequirements(info, count, out)
                                                                       : FailNotImplemented;
    if (result != FailNotImplemented)
        return result;
    static VkExtensionProperties fallback { VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME, 1 };
    *count = 1;
    *out = &fallback;
    return Success;
}
API NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements(VkInstance instance, VkPhysicalDevice gpu, const FeatureDiscoveryInfo* info,
                                                           uint32_t* count, VkExtensionProperties** out)
{
    load_requirements();
    const Result result = core.GetFeatureDeviceExtensionRequirements
                              ? core.GetFeatureDeviceExtensionRequirements(instance, gpu, info, count, out)
                              : FailNotImplemented;
    if (result != FailNotImplemented)
        return result;
    static VkExtensionProperties fallback[] = { { VK_NVX_BINARY_IMPORT_EXTENSION_NAME, 1 }, { VK_NVX_IMAGE_VIEW_HANDLE_EXTENSION_NAME, 1 },
                                                { VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME, 1 }, { VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, 1 } };
    *count = 4;
    *out = fallback;
    return Success;
}
API NVSDK_NGX_UpdateFeature(const void* application, int feature)
{
    static void* own = dlopen("libnvidia-ngx.so.1", RTLD_NOW); // the SDK has another handle for this
    static const auto update = own ? reinterpret_cast<Result (*)(const void*, int)>(dlsym(own, "NVSDK_NGX_UpdateFeature")) : nullptr;
    return !own ? FailPlatformError : update ? update(application, feature) : FailNotImplemented;
}

#define PARAMETER extern "C"
PARAMETER void NVSDK_NGX_Parameter_SetULL(Parameter* p, const char* name, unsigned long long value) { p->Set(name, value); }
PARAMETER void NVSDK_NGX_Parameter_SetF(Parameter* p, const char* name, float value) { p->Set(name, value); }
PARAMETER void NVSDK_NGX_Parameter_SetD(Parameter* p, const char* name, double value) { p->Set(name, value); }
PARAMETER void NVSDK_NGX_Parameter_SetUI(Parameter* p, const char* name, unsigned value) { p->Set(name, value); }
PARAMETER void NVSDK_NGX_Parameter_SetI(Parameter* p, const char* name, int value) { p->Set(name, value); }
PARAMETER void NVSDK_NGX_Parameter_SetVoidPointer(Parameter* p, const char* name, void* value) { p->Set(name, value); }
PARAMETER Result NVSDK_NGX_Parameter_GetULL(Parameter* p, const char* name, unsigned long long* value) { return p->Get(name, value); }
PARAMETER Result NVSDK_NGX_Parameter_GetF(Parameter* p, const char* name, float* value) { return p->Get(name, value); }
PARAMETER Result NVSDK_NGX_Parameter_GetD(Parameter* p, const char* name, double* value) { return p->Get(name, value); }
PARAMETER Result NVSDK_NGX_Parameter_GetUI(Parameter* p, const char* name, unsigned* value) { return p->Get(name, value); }
PARAMETER Result NVSDK_NGX_Parameter_GetI(Parameter* p, const char* name, int* value) { return p->Get(name, value); }
PARAMETER Result NVSDK_NGX_Parameter_GetVoidPointer(Parameter* p, const char* name, void** value) { return p->Get(name, value); }
