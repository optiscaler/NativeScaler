#pragma once

// AMD's headers mark the entry points with __declspec, which only declares them here: they are always looked up in the
// provider's handle.

#ifndef _WIN32
#define __declspec(x)
#endif
#include <upscalers/include/ffx_upscale.h>
#ifndef _WIN32
#undef __declspec
#endif

#include <vulkan/vulkan.h>

// From ffx_api_vk.h, which the SDK doesn't ship for Linux
constexpr ffxStructType_t kFfxCreateBackendVk = 3;
constexpr ffxStructType_t kFfxCreateBackendVk2 = 0x01000003; // of FFX SDK 2.x, the same struct
struct FfxCreateBackendVkDesc
{
    ffxCreateContextDescHeader header;
    VkDevice device;
    VkPhysicalDevice physicalDevice;
    PFN_vkGetDeviceProcAddr getDeviceProcAddr;
};

// Ours, for our FSR 3.1 and 2: ffx_api_vk.h of third_party/fidelityfx-fsr3
constexpr ffxStructType_t kFfxEnabledFeaturesVk = 0x010000F0;
struct FfxEnabledFeaturesVkDesc
{
    ffxCreateContextDescHeader header;
    bool shaderFloat16;
};
