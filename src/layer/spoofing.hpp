#pragma once

#include "layer/vk_dispatch.hpp"

#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

// Vulkan_Spoofing.cpp of OptiScaler: the program sees its GPU as an NVIDIA one, for games that only offer DLSS there.
// Only what the program asks the loader for is changed. The layer's own calls go to the next layer and get the real values.
namespace ns::spoofing
{
void apply_config(); // before the first instance is created, later changes need a restart

// The function to give out in place of the next layer's, null when nothing about it is spoofed
PFN_vkVoidFunction find_hook(const char* name);

// For the calling thread, around calls into libraries that link libvulkan themselves: their calls come through the layer like
// the game's, and have to get the real values. ScopedSkipSpoofingThread in OptiScaler
void begin_skip();
void end_skip();
bool skipping(); // the call comes from such a library, not from the game

// While a library starts or makes something, on a GPU that isn't NVIDIA's: when it creates an instance of its own, the loader opens every driver
// there is. NVIDIA's runs a program then, and the kernel holds that back until the GPU has nothing to do, which in a game is never
class WithoutNvidiaDriver
{
  public:
    explicit WithoutNvidiaDriver(const DeviceData& device);
    ~WithoutNvidiaDriver();
    WithoutNvidiaDriver(const WithoutNvidiaDriver&) = delete;
    WithoutNvidiaDriver& operator=(const WithoutNvidiaDriver&) = delete;

  private:
    bool m_counted = false;
};

// The game's device creation without the extensions that only exist in our list, and without their feature structs. The game's
// pNext chain may be in read-only memory, so it is always copied: device_features.cpp enables features in its structs
class DeviceInfo
{
  public:
    DeviceInfo(const InstanceData& instance, VkPhysicalDevice gpu, const VkDeviceCreateInfo& game);
    ~DeviceInfo();
    DeviceInfo(const DeviceInfo&) = delete;
    DeviceInfo& operator=(const DeviceInfo&) = delete;

    const VkDeviceCreateInfo* get() const { return &m_info; }

  private:
    void copy_chain(const std::vector<VkStructureType>& removed);

    VkDeviceCreateInfo m_info;
    std::vector<const char*> m_extensions;
    std::vector<std::unique_ptr<std::max_align_t[]>> m_copies;
    std::vector<std::pair<const void**, const void*>> m_undo; // in the game's chain
};
} // namespace ns::spoofing
