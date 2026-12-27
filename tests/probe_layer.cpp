// A Vulkan layer between NativeScaler and the driver, which remembers how swapchains are really created and presented.
// What a device is created with is printed with one of these:
//   NS_PROBE_HIDE=EXTENSION  a driver without that device extension
//   NS_PROBE_FAIL=N          the first N attempts to create a device fail, 0 for none

#include "latency_checks.hpp"
#include "layer/vulkan_requirements.hpp"

#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace
{
const char* const g_hidden = std::getenv("NS_PROBE_HIDE");
const char* const g_fail = std::getenv("NS_PROBE_FAIL");
PFN_vkEnumerateDeviceExtensionProperties g_extensions;

checks::Probe g_state;
PFN_vkGetInstanceProcAddr g_gipa;
PFN_vkGetDeviceProcAddr g_gdpa;
PFN_vkCreateSwapchainKHR g_create;
PFN_vkQueuePresentKHR g_present;
PFN_vkCreateSampler g_sampler;

template <typename T> const T* find(const void* next, VkStructureType type)
{
    auto* s = static_cast<const VkBaseInStructure*>(next);
    while (s && s->sType != type)
        s = s->pNext;
    return reinterpret_cast<const T*>(s);
}

template <typename T> T* link(const void* next, VkStructureType type)
{
    for (auto* s = static_cast<const VkBaseInStructure*>(next); s; s = s->pNext)
        if (auto* info = reinterpret_cast<const T*>(s); s->sType == type && info->function == VK_LAYER_LINK_INFO)
            return const_cast<T*>(info);
    return nullptr;
}

VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo* info, const VkAllocationCallbacks* allocator, VkInstance* instance)
{
    auto* chain = link<VkLayerInstanceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO);
    g_gipa = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;
    g_state.instance.assign(info->ppEnabledExtensionNames, info->ppEnabledExtensionNames + info->enabledExtensionCount);
    return reinterpret_cast<PFN_vkCreateInstance>(g_gipa(nullptr, "vkCreateInstance"))(info, allocator, instance);
}

VkResult VKAPI_CALL CreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR* info, const VkAllocationCallbacks* allocator,
                                       VkSwapchainKHR* swapchain)
{
    const auto* list =
        find<VkSwapchainPresentModesCreateInfoKHR>(info->pNext, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODES_CREATE_INFO_KHR);
    g_state.mode = int(info->presentMode);
    g_state.min_images = info->minImageCount;
    g_state.listed = list ? list->presentModeCount : 0;
    g_state.picked = -1;
    g_state.created++;
    return g_create(device, info, allocator, swapchain);
}

VkResult VKAPI_CALL QueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* info)
{
    if (const auto* picked = find<VkSwapchainPresentModeInfoKHR>(info->pNext, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_KHR))
        g_state.picked = int(picked->pPresentModes[0]);
    return g_present(queue, info);
}

VkResult VKAPI_CALL CreateSampler(VkDevice device, const VkSamplerCreateInfo* info, const VkAllocationCallbacks* allocator, VkSampler* sampler)
{
    g_state.sampler = *info;
    g_state.sampler.pNext = nullptr;
    return g_sampler(device, info, allocator, sampler);
}

VkResult VKAPI_CALL EnumerateDeviceExtensionProperties(VkPhysicalDevice gpu, const char* layer, uint32_t* count, VkExtensionProperties* out)
{
    if (layer)
        return g_extensions(gpu, layer, count, out);
    uint32_t all = 0;
    g_extensions(gpu, nullptr, &all, nullptr);
    std::vector<VkExtensionProperties> list(all);
    g_extensions(gpu, nullptr, &all, list.data());
    std::erase_if(list, [](const auto& e) { return !std::strcmp(e.extensionName, g_hidden); });
    const auto room = out ? *count : uint32_t(list.size());
    *count = std::min(room, uint32_t(list.size()));
    if (out)
        std::copy_n(list.begin(), *count, out);
    return *count < list.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

void remember_device(const VkDeviceCreateInfo& info)
{
    g_state.devices++;
    auto& names = g_state.device;
    names.assign(info.ppEnabledExtensionNames, info.ppEnabledExtensionNames + info.enabledExtensionCount);
    // Which of the structs has a feature doesn't matter here
    ns::for_each_vulkan_feature([&](const ns::VulkanFeature& feature) {
        const auto read = [](const void* s, uint32_t index) {
            VkBool32 value = VK_FALSE;
            if (s)
                std::memcpy(&value, static_cast<const char*>(s) + ns::VulkanFeatureStruct::offset(index), sizeof(value));
            return value;
        };
        const bool core = feature.structure->type == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        VkPhysicalDeviceFeatures2 features { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
        if (info.pEnabledFeatures)
            features.features = *info.pEnabledFeatures;
        if (read(find<void>(info.pNext, VkStructureType(feature.structure->type)), feature.index) || (core && read(&features, feature.index)) ||
            (feature.combined && read(find<void>(info.pNext, VkStructureType(feature.combined->type)), feature.combined_index)))
            names.push_back(feature.name());
    });
}

void print_device(const VkDeviceCreateInfo& info)
{
    std::printf("driver gets:");
    for (auto* s = static_cast<const VkBaseInStructure*>(info.pNext); s; s = s->pNext)
        if (s->sType != VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO)
            std::printf(" %d", int(s->sType));
    std::printf("\ndriver enables:");
    for (const auto& name : g_state.device)
        std::printf(" %s", name.c_str());
    std::printf("\n");
}

VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice gpu, const VkDeviceCreateInfo* info, const VkAllocationCallbacks* allocator,
                                 VkDevice* device)
{
    remember_device(*info);
    if (g_hidden || g_fail)
        print_device(*info);
    if (static int attempts = 0; g_fail && attempts++ < std::atoi(g_fail))
        return VK_ERROR_INITIALIZATION_FAILED;
    if (g_hidden)
    {
        for (uint32_t i = 0; i < info->enabledExtensionCount; i++)
            if (!std::strcmp(info->ppEnabledExtensionNames[i], g_hidden))
                return VK_ERROR_EXTENSION_NOT_PRESENT;
        if (!std::strcmp(g_hidden, VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME) &&
            find<VkBaseInStructure>(info->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_EXT))
            return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    auto* chain = link<VkLayerDeviceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
    const auto gipa = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    g_gdpa = chain->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;
    const VkResult result = reinterpret_cast<PFN_vkCreateDevice>(gipa(nullptr, "vkCreateDevice"))(gpu, info, allocator, device);
    if (result == VK_SUCCESS)
    {
        g_create = reinterpret_cast<PFN_vkCreateSwapchainKHR>(g_gdpa(*device, "vkCreateSwapchainKHR"));
        g_present = reinterpret_cast<PFN_vkQueuePresentKHR>(g_gdpa(*device, "vkQueuePresentKHR"));
        g_sampler = reinterpret_cast<PFN_vkCreateSampler>(g_gdpa(*device, "vkCreateSampler"));
    }
    return result;
}

PFN_vkVoidFunction VKAPI_CALL GetDeviceProcAddr(VkDevice device, const char* name)
{
    if (!std::strcmp(name, "vkGetDeviceProcAddr"))
        return reinterpret_cast<PFN_vkVoidFunction>(GetDeviceProcAddr);
    if (!std::strcmp(name, "vkCreateSwapchainKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(CreateSwapchainKHR);
    if (!std::strcmp(name, "vkQueuePresentKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(QueuePresentKHR);
    if (!std::strcmp(name, "vkCreateSampler"))
        return reinterpret_cast<PFN_vkVoidFunction>(CreateSampler);
    return g_gdpa(device, name);
}

PFN_vkVoidFunction VKAPI_CALL GetInstanceProcAddr(VkInstance instance, const char* name)
{
    if (!std::strcmp(name, "vkGetInstanceProcAddr"))
        return reinterpret_cast<PFN_vkVoidFunction>(GetInstanceProcAddr);
    if (!std::strcmp(name, "vkCreateInstance"))
        return reinterpret_cast<PFN_vkVoidFunction>(CreateInstance);
    if (!std::strcmp(name, "vkCreateDevice"))
        return reinterpret_cast<PFN_vkVoidFunction>(CreateDevice);
    if (!std::strcmp(name, "vkGetDeviceProcAddr"))
        return reinterpret_cast<PFN_vkVoidFunction>(GetDeviceProcAddr);
    if (g_hidden && instance && !std::strcmp(name, "vkEnumerateDeviceExtensionProperties"))
    {
        g_extensions = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(g_gipa(instance, name));
        return reinterpret_cast<PFN_vkVoidFunction>(EnumerateDeviceExtensionProperties);
    }
    return g_gipa ? g_gipa(instance, name) : nullptr;
}
} // namespace

extern "C" __attribute__((visibility("default"))) const checks::Probe* ns_probe_state() { return &g_state; }

extern "C" __attribute__((visibility("default"))) VkResult VKAPI_CALL
vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* negotiate)
{
    negotiate->loaderLayerInterfaceVersion = 2;
    negotiate->pfnGetInstanceProcAddr = GetInstanceProcAddr;
    negotiate->pfnGetDeviceProcAddr = GetDeviceProcAddr;
    negotiate->pfnGetPhysicalDeviceProcAddr = nullptr;
    return VK_SUCCESS;
}
