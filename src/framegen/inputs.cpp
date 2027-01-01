#include "framegen/inputs.hpp"
#include "core/log.hpp"

#include <algorithm>
#include <utility>

namespace ns::framegen
{
namespace
{
constexpr uint32_t kCapture[] = {
#include "fg_capture.inc"
};
constexpr VkFormat kDepthFormat = VK_FORMAT_R32_SFLOAT, kMotionFormat = VK_FORMAT_R16G16_SFLOAT;
constexpr uint32_t kUnseen = 8;
} // namespace

Inputs::Inputs(DeviceData& device, std::span<const uint32_t> families) : m_device(device), m_families(families.begin(), families.end()) {}

Inputs::~Inputs()
{
    const auto& d = m_device;
    for (auto& slot : m_slots)
    {
        destroy_image(d, slot.depth);
        destroy_image(d, slot.motion);
    }
    for (auto& old : m_old)
        destroy_image(d, old.image);
    for (const auto& pass : m_passes)
        for (const auto view : pass.views)
            d.DestroyImageView(d.handle, view, nullptr);
    d.DestroyDescriptorPool(d.handle, m_pool, nullptr);
    d.DestroyPipeline(d.handle, m_pipeline, nullptr);
    d.DestroyPipelineLayout(d.handle, m_layout, nullptr);
    d.DestroyDescriptorSetLayout(d.handle, m_set_layout, nullptr);
}

bool Inputs::ensure_pipeline()
{
    if (m_pipeline)
        return true;
    if (m_failed)
        return false;
    const auto& d = m_device;
    const VkDescriptorSetLayoutBinding bindings[] = {
        { 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
    };
    VkDescriptorSetLayoutCreateInfo set_info { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    set_info.bindingCount = 2;
    set_info.pBindings = bindings;
    const VkPushConstantRange constants { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(VkExtent2D) };
    VkPipelineLayoutCreateInfo layout_info { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &m_set_layout;
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges = &constants;
    VkShaderModuleCreateInfo shader_info { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    shader_info.codeSize = sizeof(kCapture);
    shader_info.pCode = kCapture;
    const uint32_t count = uint32_t(m_passes.size() * 2);
    const VkDescriptorPoolSize sizes[] = { { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, count }, { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, count } };
    VkDescriptorPoolCreateInfo pool_info { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    pool_info.maxSets = count;
    pool_info.poolSizeCount = 2;
    pool_info.pPoolSizes = sizes;

    VkShaderModule shader = VK_NULL_HANDLE;
    bool ok = d.CreateDescriptorSetLayout(d.handle, &set_info, nullptr, &m_set_layout) == VK_SUCCESS &&
              d.CreatePipelineLayout(d.handle, &layout_info, nullptr, &m_layout) == VK_SUCCESS &&
              d.CreateShaderModule(d.handle, &shader_info, nullptr, &shader) == VK_SUCCESS &&
              d.CreateDescriptorPool(d.handle, &pool_info, nullptr, &m_pool) == VK_SUCCESS;
    if (ok)
    {
        VkComputePipelineCreateInfo info { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        info.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
        info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        info.stage.module = shader;
        info.stage.pName = "main";
        info.layout = m_layout;
        ok = d.CreateComputePipelines(d.handle, VK_NULL_HANDLE, 1, &info, nullptr, &m_pipeline) == VK_SUCCESS;
    }
    d.DestroyShaderModule(d.handle, shader, nullptr);
    for (auto& pass : m_passes)
    {
        const VkDescriptorSetLayout layouts[] = { m_set_layout, m_set_layout };
        VkDescriptorSetAllocateInfo info { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        info.descriptorPool = m_pool;
        info.descriptorSetCount = 2;
        info.pSetLayouts = layouts;
        ok = ok && d.AllocateDescriptorSets(d.handle, &info, pass.sets.data()) == VK_SUCCESS;
    }
    if (!ok)
    {
        LOG_ERROR("framegen: can't create the pipeline that copies depth and motion vectors");
        m_failed = true;
    }
    return ok;
}

bool Inputs::ensure_image(OwnedImage& image, VkFormat format, VkExtent2D size)
{
    if (image && image.size.width >= size.width && image.size.height >= size.height)
        return true;
    size = { std::max(size.width, image.size.width), std::max(size.height, image.size.height) };
    if (image)
        m_old.push_back({ std::exchange(image, {}), m_captures });
    return create_image(m_device, image, format, size, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                        m_families);
}

void Inputs::forget_images()
{
    std::erase_if(m_old, [&](Old& old) {
        if (old.number >= m_forget_until || m_captures - old.number < m_passes.size())
            return false;
        destroy_image(m_device, old.image);
        return true;
    });
}

void Inputs::capture(const CaptureInfo& info)
{
    std::lock_guard lock(m_mutex);
    if (!info.depth || !info.motion || !ensure_pipeline())
        return;
    forget_images();
    // One that was never presented goes when nothing else is left, the oldest first
    Slot* slot = nullptr;
    for (auto& s : m_slots)
        if (s.state == Slot::State::Free && (!slot || s.number < slot->number))
            slot = &s;
    if (!slot)
        for (auto& s : m_slots)
            if (s.state != Slot::State::Taken && (!slot || s.number < slot->number))
                slot = &s;
    if (!slot)
        return;
    const auto& data = info.data;
    slot->state = Slot::State::Free;
    if (!ensure_image(slot->depth, kDepthFormat, data.depth_size) || !ensure_image(slot->motion, kMotionFormat, data.motion_size))
        return;

    const auto& d = m_device;
    auto& pass = m_passes[m_captures % m_passes.size()];
    const Image* const from[] = { &info.depth, &info.motion };
    const OwnedImage* const to[] = { &slot->depth, &slot->motion };
    const VkExtent2D sizes[] = { data.depth_size, data.motion_size };
    for (size_t i = 0; i < 2; i++)
    {
        // New ones every time: the game may destroy an image, and another one can get its handle
        d.DestroyImageView(d.handle, pass.views[i], nullptr);
        pass.views[i] = VK_NULL_HANDLE;
        VkImageViewCreateInfo view { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        view.image = from[i]->image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = from[i]->format;
        view.subresourceRange = { i == 0 ? info.depth_aspect : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT), 0, 1, 0, 1 };
        if (d.CreateImageView(d.handle, &view, nullptr, &pass.views[i]) != VK_SUCCESS)
            return;
        const VkDescriptorImageInfo images[] = { { VK_NULL_HANDLE, pass.views[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                                                 { VK_NULL_HANDLE, to[i]->view, VK_IMAGE_LAYOUT_GENERAL } };
        VkWriteDescriptorSet writes[2] {};
        for (uint32_t binding = 0; binding < 2; binding++)
        {
            writes[binding] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            writes[binding].dstSet = pass.sets[i];
            writes[binding].dstBinding = binding;
            writes[binding].descriptorCount = 1;
            writes[binding].descriptorType = binding ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            writes[binding].pImageInfo = &images[binding];
        }
        d.UpdateDescriptorSets(d.handle, 2, writes, 0, nullptr);
    }

    const Transition before[] = { { slot->depth.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL },
                                  { slot->motion.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL } };
    const Transition after[] = { { slot->depth.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
                                 { slot->motion.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL } };
    transition(d, info.cmd, before);
    d.CmdBindPipeline(info.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
    for (size_t i = 0; i < 2; i++)
    {
        d.CmdBindDescriptorSets(info.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_layout, 0, 1, &pass.sets[i], 0, nullptr);
        d.CmdPushConstants(info.cmd, m_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(sizes[i]), &sizes[i]);
        d.CmdDispatch(info.cmd, (sizes[i].width + 7) / 8, (sizes[i].height + 7) / 8, 1);
    }
    transition(d, info.cmd, after);

    slot->state = Slot::State::Recorded;
    slot->cmd = info.cmd;
    slot->number = ++m_captures;
    slot->data = data;
    slot->data.depth = slot->depth;
    slot->data.motion = slot->motion;
    m_used = true;
    m_unseen = std::min(m_unseen + 1, kUnseen * 2);
}

void Inputs::submitted(std::span<const VkCommandBuffer> buffers, std::span<const VkSemaphore> signals)
{
    if (!m_used)
        return;
    std::lock_guard lock(m_mutex);
    m_batches++;
    for (const auto semaphore : signals)
        m_signals[semaphore] = m_batches;
    if (m_signals.size() > 1024) // of swapchains and frames that are long gone
        std::erase_if(m_signals, [&](const auto& signal) { return signal.second + 512 < m_batches; });
    for (auto& slot : m_slots)
        if (slot.state == Slot::State::Recorded && std::ranges::find(buffers, slot.cmd) != buffers.end())
        {
            slot.state = Slot::State::Submitted;
            slot.batch = m_batches;
            m_unseen = 0;
        }
}

int Inputs::take(std::span<const VkSemaphore> waits)
{
    std::lock_guard lock(m_mutex);
    uint64_t last = 0;
    for (const auto semaphore : waits)
        if (const auto it = m_signals.find(semaphore); it != m_signals.end())
            last = std::max(last, it->second);
    if (!last) // without semaphores, or with some that we don't know
        last = m_batches;
    Slot* found = nullptr;
    for (auto& slot : m_slots)
        if (slot.state == Slot::State::Submitted && slot.batch <= last && (!found || slot.number > found->number))
            found = &slot;
    // Never seen: the oldest one then, the game may be recording the frame after this one already. Not more than that one
    if (!found && m_unseen >= kUnseen)
        for (auto& slot : m_slots)
            if (slot.state == Slot::State::Recorded && slot.number + 1 >= m_captures && (!found || slot.number < found->number))
                found = &slot;
    if (!found)
        return -1;
    for (auto& slot : m_slots) // those before it missed their present
        if ((slot.state == Slot::State::Submitted || slot.state == Slot::State::Recorded) && slot.number < found->number)
            slot.state = Slot::State::Free;
    found->state = Slot::State::Taken;
    return int(found - m_slots.data());
}

void Inputs::generator_gone()
{
    std::lock_guard lock(m_mutex);
    m_forget_until = m_captures + 1;
}

void Inputs::release(int slot)
{
    std::lock_guard lock(m_mutex);
    if (slot >= 0)
        m_slots[size_t(slot)].state = Slot::State::Free;
}
} // namespace ns::framegen
