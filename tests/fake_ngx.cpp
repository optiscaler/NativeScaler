// Stand-in for the libnvsdk_ngx.so a native game ships. Its Vulkan functions fail as on a GPU without DLSS, so a test
// that upscales got there through the layer. The parameter functions call through the vtable, as NVIDIA's do.

#include "../src/inputs/ngx_types.hpp"

using namespace ns::ngx;

#define API extern "C" __attribute__((visibility("default")))

API Result NVSDK_NGX_VULKAN_Init(unsigned long long, const wchar_t*, VkInstance, VkPhysicalDevice, VkDevice,
                                 PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr, const void*, int)
{
    return FailFeatureNotSupported;
}
API int ns_probe() { return 2; } // for testapp's --dl-check
API Result NVSDK_NGX_VULKAN_Shutdown1(VkDevice) { return FailNotInitialized; }
API Result NVSDK_NGX_VULKAN_GetParameters(Parameter**) { return FailNotInitialized; }
API Result NVSDK_NGX_VULKAN_CreateFeature(VkCommandBuffer, int, const Parameter*, Handle**) { return FailNotInitialized; }
API Result NVSDK_NGX_VULKAN_ReleaseFeature(Handle*) { return FailNotInitialized; }
API Result NVSDK_NGX_VULKAN_EvaluateFeature_C(VkCommandBuffer, const Handle*, const Parameter*, void*)
{
    return FailNotInitialized;
}
API Result NVSDK_NGX_VULKAN_RequiredExtensions(uint32_t*, const char***, uint32_t*, const char***) { return Fail; }

API void NVSDK_NGX_Parameter_SetF(Parameter* p, const char* name, float value) { p->Set(name, value); }
API void NVSDK_NGX_Parameter_SetI(Parameter* p, const char* name, int value) { p->Set(name, value); }
API void NVSDK_NGX_Parameter_SetUI(Parameter* p, const char* name, unsigned value) { p->Set(name, value); }
API void NVSDK_NGX_Parameter_SetVoidPointer(Parameter* p, const char* name, void* value) { p->Set(name, value); }
API Result NVSDK_NGX_Parameter_GetUI(Parameter* p, const char* name, unsigned* value) { return p->Get(name, value); }
API Result NVSDK_NGX_Parameter_GetVoidPointer(Parameter* p, const char* name, void** value) { return p->Get(name, value); }
