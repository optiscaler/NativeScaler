#include "menu/menu_blur.hpp"
#include "core/log.hpp"

#include <backends/imgui_impl_vulkan.h>

#include <iterator>

namespace ns
{
namespace
{
constexpr uint32_t kMenuBlur[] = {
#include "menublur.inc"
};

constexpr VkFormat kBlurFormat = VK_FORMAT_R16G16B16A16_SFLOAT; // as the shader declares it
constexpr uint32_t DownsampleFactor = 4;                        // matches the shader
constexpr uint32_t BlurIterations = 2;                          // horizontal and vertical pass pairs
constexpr VkImageSubresourceRange kRange { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

enum class BlurMode : uint32_t { Downsample, Horizontal, Vertical }; // also the index of the pass's descriptor set

struct InternalMenuBlurParams
{
    BlurMode Mode;
    float Spacing;
    float Padding[2];
};

VkExtent2D downsampled(VkExtent2D extent)
{
    return { (extent.width + DownsampleFactor - 1) / DownsampleFactor, (extent.height + DownsampleFactor - 1) / DownsampleFactor };
}

// The copy has the same bits with another name: the blur then works on encoded values, as on a UNORM swapchain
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
} // namespace

MenuBlur::MenuBlur(DeviceData& device) : m_device(device)
{
    m_ready = init();
    if (!m_ready)
        LOG_ERROR("blur: the shader's pipeline can't be created, no background blur");
}

bool MenuBlur::init()
{
    const auto& d = m_device;
    VkSamplerCreateInfo sampler_info { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sampler_info.magFilter = sampler_info.minFilter = VK_FILTER_LINEAR;
    sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (d.CreateSampler(d.handle, &sampler_info, nullptr, &m_sampler) != VK_SUCCESS)
        return false;

    const VkDescriptorSetLayoutBinding bindings[] = {
        { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
    };
    VkDescriptorSetLayoutCreateInfo set_info { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    set_info.bindingCount = uint32_t(std::size(bindings));
    set_info.pBindings = bindings;
    if (d.CreateDescriptorSetLayout(d.handle, &set_info, nullptr, &m_set_layout) != VK_SUCCESS)
        return false;
    const VkPushConstantRange constants { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(InternalMenuBlurParams) };
    VkPipelineLayoutCreateInfo layout_info { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &m_set_layout;
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges = &constants;
    if (d.CreatePipelineLayout(d.handle, &layout_info, nullptr, &m_layout) != VK_SUCCESS)
        return false;

    VkShaderModuleCreateInfo module_info { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    module_info.codeSize = sizeof(kMenuBlur);
    module_info.pCode = kMenuBlur;
    VkShaderModule module = VK_NULL_HANDLE;
    if (d.CreateShaderModule(d.handle, &module_info, nullptr, &module) != VK_SUCCESS)
        return false;
    VkComputePipelineCreateInfo pipeline_info { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    pipeline_info.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
    pipeline_info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline_info.stage.module = module;
    pipeline_info.stage.pName = "CSMain";
    pipeline_info.layout = m_layout;
    const VkResult result = d.CreateComputePipelines(d.handle, VK_NULL_HANDLE, 1, &pipeline_info, nullptr, &m_pipeline);
    d.DestroyShaderModule(d.handle, module, nullptr);
    return result == VK_SUCCESS;
}

MenuBlur::~MenuBlur()
{
    const auto& d = m_device;
    d.DestroyPipeline(d.handle, m_pipeline, nullptr);
    d.DestroyPipelineLayout(d.handle, m_layout, nullptr);
    d.DestroyDescriptorSetLayout(d.handle, m_set_layout, nullptr);
    d.DestroySampler(d.handle, m_sampler, nullptr);
}

bool MenuBlur::create_image(Image& image, VkFormat format, VkExtent2D extent, VkImageUsageFlags usage)
{
    const auto& d = m_device;
    VkImageCreateInfo info { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = { extent.width, extent.height, 1 };
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.usage = usage;
    if (d.CreateImage(d.handle, &info, nullptr, &image.image) != VK_SUCCESS)
        return false;

    VkMemoryRequirements requirements;
    d.GetImageMemoryRequirements(d.handle, image.image, &requirements);
    VkPhysicalDeviceMemoryProperties memory;
    d.instance->GetPhysicalDeviceMemoryProperties(d.physical_device, &memory);
    VkMemoryAllocateInfo alloc { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    alloc.allocationSize = requirements.size;
    while (alloc.memoryTypeIndex < memory.memoryTypeCount &&
           (!(requirements.memoryTypeBits >> alloc.memoryTypeIndex & 1) ||
            !(memory.memoryTypes[alloc.memoryTypeIndex].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)))
        alloc.memoryTypeIndex++;
    if (alloc.memoryTypeIndex == memory.memoryTypeCount ||
        d.AllocateMemory(d.handle, &alloc, nullptr, &image.memory) != VK_SUCCESS ||
        d.BindImageMemory(d.handle, image.image, image.memory, 0) != VK_SUCCESS)
        return false;

    VkImageViewCreateInfo view_info { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    view_info.image = image.image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = format;
    view_info.subresourceRange = kRange;
    return d.CreateImageView(d.handle, &view_info, nullptr, &image.view) == VK_SUCCESS;
}

void MenuBlur::destroy_image(Image& image)
{
    const auto& d = m_device;
    d.DestroyImageView(d.handle, image.view, nullptr);
    d.DestroyImage(d.handle, image.image, nullptr);
    d.FreeMemory(d.handle, image.memory, nullptr);
    image = {};
}

bool MenuBlur::create(Target& target, VkFormat format, VkExtent2D extent)
{
    if (!m_ready)
        return false;
    const auto& d = m_device;

    const VkFormat copy_format = without_srgb(format);
    VkFormatProperties props {};
    d.instance->GetPhysicalDeviceFormatProperties(d.physical_device, copy_format, &props);
    constexpr VkFormatFeatureFlags wanted = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if ((props.optimalTilingFeatures & wanted) != wanted)
    {
        LOG_WARN("blur: no background blur, format %d can't be sampled", int(format));
        return false;
    }

    constexpr auto sets = uint32_t(std::tuple_size_v<decltype(Target::sets)>);
    const VkDescriptorPoolSize sizes[] = { { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, sets },
                                           { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, sets } };
    VkDescriptorPoolCreateInfo pool_info { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    pool_info.maxSets = sets;
    pool_info.poolSizeCount = uint32_t(std::size(sizes));
    pool_info.pPoolSizes = sizes;
    VkDescriptorSetAllocateInfo set_info { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    const VkDescriptorSetLayout layouts[sets] = { m_set_layout, m_set_layout, m_set_layout };
    set_info.descriptorSetCount = sets;
    set_info.pSetLayouts = layouts;

    const auto size = downsampled(extent);
    constexpr VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    bool ok = create_image(target.copy, copy_format, extent, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT) &&
              create_image(target.blur_a, kBlurFormat, size, usage) && create_image(target.blur_b, kBlurFormat, size, usage) &&
              d.CreateDescriptorPool(d.handle, &pool_info, nullptr, &target.pool) == VK_SUCCESS;
    set_info.descriptorPool = target.pool;
    ok = ok && d.AllocateDescriptorSets(d.handle, &set_info, target.sets.data()) == VK_SUCCESS;
    if (ok)
    {
        // In the order of BlurMode. The images stay in GENERAL
        const VkImageView inputs[sets] = { target.copy.view, target.blur_a.view, target.blur_b.view };
        const VkImageView outputs[sets] = { target.blur_a.view, target.blur_b.view, target.blur_a.view };
        for (uint32_t i = 0; i < sets; i++)
        {
            const VkDescriptorImageInfo input { m_sampler, inputs[i], VK_IMAGE_LAYOUT_GENERAL };
            const VkDescriptorImageInfo output { VK_NULL_HANDLE, outputs[i], VK_IMAGE_LAYOUT_GENERAL };
            VkWriteDescriptorSet writes[2] {};
            for (uint32_t binding = 0; binding < 2; binding++)
            {
                writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                writes[binding].dstSet = target.sets[i];
                writes[binding].dstBinding = binding;
                writes[binding].descriptorCount = 1;
                writes[binding].descriptorType = sizes[binding].type;
                writes[binding].pImageInfo = binding ? &output : &input;
            }
            d.UpdateDescriptorSets(d.handle, 2, writes, 0, nullptr);
        }
        target.texture = ImGui_ImplVulkan_AddTexture(target.blur_a.view, VK_IMAGE_LAYOUT_GENERAL);
    }
    if (!target.texture)
    {
        LOG_ERROR("blur: no images of %ux%u, format %d, for the background blur", extent.width, extent.height, int(format));
        destroy(target);
        return false;
    }
    target.extent = extent;
    target.uv_scale[0] = float(extent.width) / float(size.width * DownsampleFactor);
    target.uv_scale[1] = float(extent.height) / float(size.height * DownsampleFactor);
    LOG_INFO("blur: background blur at %ux%u, format %d", extent.width, extent.height, int(format));
    return true;
}

void MenuBlur::destroy(Target& target)
{
    const auto& d = m_device;
    if (target.texture)
        ImGui_ImplVulkan_RemoveTexture(target.texture);
    d.DestroyDescriptorPool(d.handle, target.pool, nullptr);
    for (auto* image : { &target.copy, &target.blur_a, &target.blur_b })
        destroy_image(*image);
    target = {};
}

void MenuBlur::record(VkCommandBuffer cmd, const Target& target, VkImage image, float strength)
{
    const auto& d = m_device;
    constexpr VkPipelineStageFlags transfer = VK_PIPELINE_STAGE_TRANSFER_BIT, compute = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;

    // Our images are overwritten, so their content can go. The first stages also cover the reads of the previous frame:
    // compute for the copy, fragment for the menu
    VkImageMemoryBarrier barriers[4];
    for (auto& b : barriers)
    {
        b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.subresourceRange = kRange;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    }
    barriers[0].image = image;
    barriers[0].oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barriers[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barriers[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barriers[1].image = target.copy.image;
    barriers[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barriers[2].image = target.blur_a.image;
    barriers[3].image = target.blur_b.image;
    d.CmdPipelineBarrier(cmd, transfer | compute | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, transfer | compute, 0, 0, nullptr, 0,
                         nullptr, 4, barriers);

    VkImageCopy region {};
    region.srcSubresource = region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    region.extent = { target.extent.width, target.extent.height, 1 };
    d.CmdCopyImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target.copy.image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);

    VkMemoryBarrier copied { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    copied.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    copied.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barriers[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barriers[0].newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barriers[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    d.CmdPipelineBarrier(cmd, transfer, compute | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 1, &copied, 0, nullptr, 1,
                         barriers);

    const auto size = downsampled(target.extent);
    const auto pass = [&](BlurMode mode) {
        // Strength scales the distance between the samples, 1.0 is a regular 9 tap gaussian
        const InternalMenuBlurParams params { mode, strength, {} };
        d.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_layout, 0, 1, &target.sets[size_t(mode)], 0, nullptr);
        d.CmdPushConstants(cmd, m_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(params), &params);
        d.CmdDispatch(cmd, (size.width + 7) / 8, (size.height + 7) / 8, 1);
    };
    const auto written = [&](VkPipelineStageFlags stage, VkAccessFlags access) {
        VkMemoryBarrier b { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
        b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        b.dstAccessMask = access;
        d.CmdPipelineBarrier(cmd, compute, stage, 0, 1, &b, 0, nullptr, 0, nullptr);
    };
    d.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
    pass(BlurMode::Downsample);
    for (uint32_t i = 0; strength > 0.0f && i < BlurIterations; i++)
        for (const auto mode : { BlurMode::Horizontal, BlurMode::Vertical })
        {
            written(compute, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
            pass(mode);
        }
    written(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
}
} // namespace ns
