#pragma once

#include "layer/vk_dispatch.hpp"
#include "layer/vulkan_requirements.hpp"

#include <memory>
#include <string>
#include <vector>

namespace ns
{
// Who needs something from the device: an upscaler, or a part of the layer
struct FeatureUser
{
    std::string name;
    std::vector<VulkanRequirements> sets;
};
// The set an upscaler can't run without. When it can't be enabled, none of the others are
inline constexpr const char* kBaseSet = "Base";
// Of feature_users::framegen
inline constexpr const char* kPresentTimingSet = "Present timing";
inline constexpr const char* kFsrFramegenSet = "FSR FG";

namespace feature_users // what we have ourselves, in the format of custom upscalers
{
extern const FeatureUser fsr4;     // fsr4-vk, and custom upscalers that don't say what they need
extern const FeatureUser fsr31;    // FSR 3.1 and 2, and post_process.cpp
extern const FeatureUser framegen; // framegen/present_timing.cpp and fsr_generator.cpp
extern const FeatureUser textures; // sampler_overrides.cpp
} // namespace feature_users

// A vkCreateDevice call with the extensions and features of the sets added to what the game asks for. Each set is enabled as a
// whole or not at all, the first ones go before others they exclude. Feature structs the game passes are edited in place, they may
// be nested in others we can't copy, and put back by the destructor.
class DeviceFeatures
{
  public:
    DeviceFeatures(const InstanceData& instance, VkPhysicalDevice gpu, const VkDeviceCreateInfo& game, const std::vector<FeatureUser>& users);
    ~DeviceFeatures();
    DeviceFeatures(const DeviceFeatures&) = delete;
    DeviceFeatures& operator=(const DeviceFeatures&) = delete;

    const VkDeviceCreateInfo& info() const;
    const std::vector<FeatureSet>& sets() const;
    bool fsr31() const { return m_fsr31; } // whether FSR 3.1 can run on a device created with info(), also with the game's features
    bool fsr31_fp16() const { return m_fsr31_fp16; }
    // The same, and whether that is the feature of Vulkan 1.2. The one of VK_EXT_buffer_device_address needs no flag for the memory
    bool buffer_device_address() const { return m_buffer_device_address; }
    bool memory_device_address() const { return m_memory_device_address; }

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    bool m_fsr31 = false, m_fsr31_fp16 = false, m_buffer_device_address = false, m_memory_device_address = false;
};

// INSTANCE -----------------------------
// The version and the extensions the sets need. Only extensions that exist
uint32_t needed_api_version(const std::vector<FeatureUser>& users);
std::vector<std::string> needed_instance_extensions(const std::vector<FeatureUser>& users, const VkInstanceCreateInfo& game);
} // namespace ns
