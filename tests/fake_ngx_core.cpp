// Stand-in for the driver's libnvidia-ngx.so.1 on a system with NVIDIA's driver: Init answers with a result nobody else
// gives, so a test sees that the call got here, with its parameters where they belong.

#include "../src/inputs/ngx_types.hpp"

using namespace ns::ngx;

#define API extern "C" __attribute__((visibility("default"))) Result

static Result check(VkDevice device, int version) { return device && version == 0x15 ? Fail | 17 : FailInvalidParameter; }

API NVSDK_NGX_VULKAN_Init(unsigned long long, const wchar_t*, VkInstance, VkPhysicalDevice, VkDevice device, int version)
{
    return check(device, version);
}
API NVSDK_NGX_VULKAN_Init_Ext2(unsigned long long, const wchar_t*, VkInstance, VkPhysicalDevice, VkDevice device,
                               PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr, int version, const void*)
{
    return check(device, version);
}
API NVSDK_NGX_VULKAN_Init_ProjectID_Ext(const char*, int, const char*, const wchar_t*, VkInstance, VkPhysicalDevice, VkDevice device,
                                        PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr, int version, const void*)
{
    return check(device, version);
}
API NVSDK_NGX_VULKAN_Shutdown() { return FailNotInitialized; }
API NVSDK_NGX_VULKAN_Shutdown1(VkDevice, int*) { return FailNotInitialized; }
API NVSDK_NGX_VULKAN_GetParameters(Parameter**) { return FailNotInitialized; }
API NVSDK_NGX_VULKAN_GetScratchBufferSize(int, const Parameter*, size_t*) { return FailNotInitialized; }
API NVSDK_NGX_VULKAN_CreateFeature(VkCommandBuffer, int, const Parameter*, Handle**) { return FailNotInitialized; }
API NVSDK_NGX_VULKAN_EvaluateFeature(VkCommandBuffer, const Handle*, const Parameter*, void*) { return FailNotInitialized; }
API NVSDK_NGX_VULKAN_ReleaseFeature(Handle*) { return FailNotInitialized; }
API NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements(const FeatureDiscoveryInfo*, uint32_t* count, VkExtensionProperties**)
{
    *count = 7;
    return Success;
}
API NVSDK_NGX_UpdateFeature(const void*, int) { return Success; }
API NVSDK_NGX_CUDA_Init(unsigned long long) { return Fail | 17; }
