#pragma once

#include "framegen/generator.hpp"

#include <span>
#include <vector>

namespace ns::framegen
{
struct OwnedImage : Image
{
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageUsageFlags usage = 0;
    uint64_t seen_by = 0; // the number of the last generator that got it, 0 for none
};
// Used by every queue family in the list, without handing it over between them. The view has the image's format
bool create_image(const DeviceData& device, OwnedImage& image, VkFormat format, VkExtent2D size, VkImageUsageFlags usage,
                  std::span<const uint32_t> families);
bool create_image(const DeviceData& device, OwnedImage& image, const VkImageCreateInfo& info, bool view);
void destroy_image(const DeviceData& device, OwnedImage& image); // the GPU has to be through with it

struct OwnedFlag // 4 bytes that the GPU writes and the CPU reads
{
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    volatile uint32_t* value = nullptr;
};
bool create_flag(const DeviceData& device, OwnedFlag& flag, std::span<const uint32_t> families);
void destroy_flag(const DeviceData& device, OwnedFlag& flag);

struct Transition
{
    VkImage image;
    VkImageLayout from, to;
};
// Everything before is finished and visible to everything after
void transition(const DeviceData& device, VkCommandBuffer cmd, std::span<const Transition> transitions);

VkFormat without_srgb(VkFormat format);
bool has_format_feature(const DeviceData& device, VkFormat format, VkFormatFeatureFlags feature);
} // namespace ns::framegen
