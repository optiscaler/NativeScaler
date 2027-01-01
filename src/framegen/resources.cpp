#include "framegen/resources.hpp"
#include "core/log.hpp"

namespace ns::framegen
{
namespace
{
bool allocate(const DeviceData& device, const VkMemoryRequirements& needs, VkMemoryPropertyFlags wanted, VkDeviceMemory& memory, bool address = false)
{
    VkPhysicalDeviceMemoryProperties props;
    device.instance->GetPhysicalDeviceMemoryProperties(device.physical_device, &props);
    for (uint32_t i = 0; i < props.memoryTypeCount; i++)
    {
        if (!(needs.memoryTypeBits >> i & 1) || (props.memoryTypes[i].propertyFlags & wanted) != wanted)
            continue;
        VkMemoryAllocateInfo info { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        VkMemoryAllocateFlagsInfo flags { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO };
        flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
        info.pNext = address ? &flags : nullptr;
        info.allocationSize = needs.size;
        info.memoryTypeIndex = i;
        return device.AllocateMemory(device.handle, &info, nullptr, &memory) == VK_SUCCESS;
    }
    return false;
}

template <typename Info> void share(Info& info, std::span<const uint32_t> families)
{
    info.sharingMode = families.size() > 1 ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE;
    if (families.size() > 1)
    {
        info.queueFamilyIndexCount = uint32_t(families.size());
        info.pQueueFamilyIndices = families.data();
    }
}
} // namespace

bool create_image(const DeviceData& device, OwnedImage& image, VkFormat format, VkExtent2D size, VkImageUsageFlags usage,
                  std::span<const uint32_t> families)
{
    VkImageCreateInfo info { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = { size.width, size.height, 1 };
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.usage = usage;
    share(info, families);
    return create_image(device, image, info, true);
}

bool create_image(const DeviceData& device, OwnedImage& image, const VkImageCreateInfo& info, bool view)
{
    destroy_image(device, image);
    VkMemoryRequirements needs {};
    bool ok = device.CreateImage(device.handle, &info, nullptr, &image.image) == VK_SUCCESS;
    if (ok)
    {
        device.GetImageMemoryRequirements(device.handle, image.image, &needs);
        ok = allocate(device, needs, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, image.memory) &&
             device.BindImageMemory(device.handle, image.image, image.memory, 0) == VK_SUCCESS;
    }
    if (ok && view)
    {
        VkImageViewCreateInfo view_info { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        view_info.image = image.image;
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = info.format;
        view_info.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        ok = device.CreateImageView(device.handle, &view_info, nullptr, &image.view) == VK_SUCCESS;
    }
    if (!ok)
    {
        LOG_ERROR("framegen: can't create an image of %ux%u, format %d", info.extent.width, info.extent.height, int(info.format));
        destroy_image(device, image);
        return false;
    }
    image.format = info.format;
    image.usage = info.usage;
    image.size = { info.extent.width, info.extent.height };
    return true;
}

void destroy_image(const DeviceData& device, OwnedImage& image)
{
    device.DestroyImageView(device.handle, image.view, nullptr);
    device.DestroyImage(device.handle, image.image, nullptr);
    device.FreeMemory(device.handle, image.memory, nullptr);
    image = {};
}

bool create_flag(const DeviceData& device, OwnedFlag& flag, std::span<const uint32_t> families)
{
    VkBufferCreateInfo info { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    info.size = sizeof(uint32_t);
    info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (device.buffer_device_address) // what NVIDIA's DLSSG writes through
        info.usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    share(info, families);
    VkMemoryRequirements needs {};
    void* data = nullptr;
    bool ok = device.CreateBuffer(device.handle, &info, nullptr, &flag.buffer) == VK_SUCCESS;
    if (ok)
    {
        device.GetBufferMemoryRequirements(device.handle, flag.buffer, &needs);
        ok = allocate(device, needs, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, flag.memory,
                      device.memory_device_address) &&
             device.BindBufferMemory(device.handle, flag.buffer, flag.memory, 0) == VK_SUCCESS &&
             device.MapMemory(device.handle, flag.memory, 0, VK_WHOLE_SIZE, 0, &data) == VK_SUCCESS;
    }
    if (!ok)
    {
        destroy_flag(device, flag);
        return false;
    }
    flag.value = static_cast<uint32_t*>(data);
    *flag.value = 0;
    return true;
}

void destroy_flag(const DeviceData& device, OwnedFlag& flag)
{
    device.DestroyBuffer(device.handle, flag.buffer, nullptr);
    device.FreeMemory(device.handle, flag.memory, nullptr);
    flag = {};
}

void transition(const DeviceData& device, VkCommandBuffer cmd, std::span<const Transition> transitions)
{
    std::vector<VkImageMemoryBarrier> barriers;
    for (const auto& t : transitions)
    {
        VkImageMemoryBarrier b { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        b.oldLayout = t.from;
        b.newLayout = t.to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = t.image;
        b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        barriers.push_back(b);
    }
    device.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr,
                              uint32_t(barriers.size()), barriers.data());
}

VkFormat without_srgb(VkFormat format)
{
    switch (format)
    {
    case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return VK_FORMAT_A8B8G8R8_UNORM_PACK32;
    default: return format;
    }
}

bool has_format_feature(const DeviceData& device, VkFormat format, VkFormatFeatureFlags feature)
{
    VkFormatProperties props {};
    device.instance->GetPhysicalDeviceFormatProperties(device.physical_device, format, &props);
    return (props.optimalTilingFeatures & feature) == feature;
}
} // namespace ns::framegen
