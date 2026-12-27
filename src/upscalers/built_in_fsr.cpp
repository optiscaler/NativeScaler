#include "upscalers/built_in_fsr.hpp"
#include "layer/vk_dispatch.hpp"
#include "upscalers/ffx_provider_api.hpp"

#include <string_view>

// The FidelityFX API of third_party/fidelityfx-fsr3, see built_in_fsr_names.hpp
extern "C"
{
ffxReturnCode_t nsFsrCreateContext(ffxContext*, ffxCreateContextDescHeader*, const ffxAllocationCallbacks*);
ffxReturnCode_t nsFsrDestroyContext(ffxContext*, const ffxAllocationCallbacks*);
ffxReturnCode_t nsFsrConfigure(ffxContext*, const ffxConfigureDescHeader*);
ffxReturnCode_t nsFsrQuery(ffxContext*, ffxQueryDescHeader*);
ffxReturnCode_t nsFsrDispatch(ffxContext*, const ffxDispatchDescHeader*);
}

// VULKAN -----------------------------
// What its backend calls directly. Everything else it gets with vkGetDeviceProcAddr. The device is one that went through the layer
// and the GPU its DeviceData::physical_device, so these are the next layer's functions and give the real values, also with spoofing
using ns::find_device;
using ns::find_instance;

extern "C"
{
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL nsFsrVkGetDeviceProcAddr(VkDevice device, const char* name)
{
    return find_device(device)->GetDeviceProcAddr(device, name);
}
VKAPI_ATTR VkResult VKAPI_CALL nsFsrVkAllocateMemory(VkDevice device, const VkMemoryAllocateInfo* info,
                                                     const VkAllocationCallbacks* allocator, VkDeviceMemory* memory)
{
    return find_device(device)->AllocateMemory(device, info, allocator, memory);
}
VKAPI_ATTR VkResult VKAPI_CALL nsFsrVkCreateBuffer(VkDevice device, const VkBufferCreateInfo* info,
                                                   const VkAllocationCallbacks* allocator, VkBuffer* buffer)
{
    return find_device(device)->CreateBuffer(device, info, allocator, buffer);
}
VKAPI_ATTR VkResult VKAPI_CALL nsFsrVkCreateImage(VkDevice device, const VkImageCreateInfo* info,
                                                  const VkAllocationCallbacks* allocator, VkImage* image)
{
    return find_device(device)->CreateImage(device, info, allocator, image);
}
VKAPI_ATTR void VKAPI_CALL nsFsrVkDestroyBuffer(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks* allocator)
{
    find_device(device)->DestroyBuffer(device, buffer, allocator);
}
VKAPI_ATTR void VKAPI_CALL nsFsrVkDestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks* allocator)
{
    find_device(device)->DestroyImage(device, image, allocator);
}
VKAPI_ATTR void VKAPI_CALL nsFsrVkGetBufferMemoryRequirements(VkDevice device, VkBuffer buffer, VkMemoryRequirements* requirements)
{
    find_device(device)->GetBufferMemoryRequirements(device, buffer, requirements);
}
VKAPI_ATTR void VKAPI_CALL nsFsrVkGetImageMemoryRequirements(VkDevice device, VkImage image, VkMemoryRequirements* requirements)
{
    find_device(device)->GetImageMemoryRequirements(device, image, requirements);
}
VKAPI_ATTR VkResult VKAPI_CALL nsFsrVkEnumerateDeviceExtensionProperties(VkPhysicalDevice gpu, const char* layer, uint32_t* count,
                                                                         VkExtensionProperties* extensions)
{
    return find_instance(gpu)->EnumerateDeviceExtensionProperties(gpu, layer, count, extensions);
}
VKAPI_ATTR void VKAPI_CALL nsFsrVkGetPhysicalDeviceFeatures2(VkPhysicalDevice gpu, VkPhysicalDeviceFeatures2* features)
{
    // Null below Vulkan 1.1 without the extension, which the layer raises for the upscalers
    if (const auto instance = find_instance(gpu); instance->GetPhysicalDeviceFeatures2)
        instance->GetPhysicalDeviceFeatures2(gpu, features);
}
VKAPI_ATTR void VKAPI_CALL nsFsrVkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice gpu, VkPhysicalDeviceMemoryProperties* memory)
{
    find_instance(gpu)->GetPhysicalDeviceMemoryProperties(gpu, memory);
}
VKAPI_ATTR void VKAPI_CALL nsFsrVkGetPhysicalDeviceProperties(VkPhysicalDevice gpu, VkPhysicalDeviceProperties* properties)
{
    find_instance(gpu)->GetPhysicalDeviceProperties(gpu, properties);
}
VKAPI_ATTR void VKAPI_CALL nsFsrVkGetPhysicalDeviceProperties2(VkPhysicalDevice gpu, VkPhysicalDeviceProperties2* properties)
{
    if (const auto instance = find_instance(gpu); instance->GetPhysicalDeviceProperties2)
        instance->GetPhysicalDeviceProperties2(gpu, properties);
}
}

namespace ns::ffx
{
void* built_in_function(const char* name)
{
    const std::string_view wanted(name);
    if (wanted == "ffxCreateContext")
        return reinterpret_cast<void*>(&nsFsrCreateContext);
    if (wanted == "ffxDestroyContext")
        return reinterpret_cast<void*>(&nsFsrDestroyContext);
    if (wanted == "ffxConfigure")
        return reinterpret_cast<void*>(&nsFsrConfigure);
    if (wanted == "ffxQuery")
        return reinterpret_cast<void*>(&nsFsrQuery);
    if (wanted == "ffxDispatch")
        return reinterpret_cast<void*>(&nsFsrDispatch);
    return nullptr;
}
} // namespace ns::ffx
