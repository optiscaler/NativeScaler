#include "menu/overlay.hpp"
#include "core/log.hpp"
#include "framegen/framegen.hpp"
#include "menu/input/input.hpp"
#include "menu/menu.hpp"

#include <algorithm>
#include <backends/imgui_impl_vulkan.h>
#include <cstring>
#include <imgui.h>
#include <string_view>

namespace ns
{
void imgui_assert_failed(const char* expression, const char* file, int line)
{
    LOG_ERROR("imgui: assertion failed: %s (%s:%d)", expression, file, line);
}

namespace
{
constexpr uint32_t kUiSrgbFormat[] = {
#include "ui_srgb_format.inc"
};
constexpr uint32_t kUiHdr10[] = {
#include "ui_hdr10.inc"
};
constexpr uint32_t kUiScrgb[] = {
#include "ui_scrgb.inc"
};

bool check(VkResult result, const char* what)
{
    if (result != VK_SUCCESS)
        LOG_ERROR("overlay: %s failed: %d", what, int(result));
    return result == VK_SUCCESS;
}

bool is_srgb_format(VkFormat format)
{
    return format == VK_FORMAT_B8G8R8A8_SRGB || format == VK_FORMAT_R8G8B8A8_SRGB ||
           format == VK_FORMAT_A8B8G8R8_SRGB_PACK32;
}

VkShaderModuleCreateInfo fragment_shader(VkFormat format, VkColorSpaceKHR color_space)
{
    VkShaderModuleCreateInfo info {};
    const auto use = [&](const auto& code) {
        info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        info.codeSize = sizeof(code);
        info.pCode = code;
    };
    if (color_space == VK_COLOR_SPACE_HDR10_ST2084_EXT)
        use(kUiHdr10);
    else if (color_space == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT)
        use(kUiScrgb);
    else if (is_srgb_format(format))
        use(kUiSrgbFormat);
    return info; // otherwise empty: ImGui's own shader
}

// ImGui's backend has global entry points without a user pointer; set around every use of the backend, under the
// overlay's lock.
thread_local Overlay* t_overlay = nullptr;

// Command buffers created below the loader's trampoline miss its dispatch pointer.
VKAPI_ATTR VkResult VKAPI_CALL allocate_command_buffers(VkDevice device, const VkCommandBufferAllocateInfo* info,
                                                        VkCommandBuffer* buffers)
{
    auto& data = t_overlay->device();
    const VkResult result = data.AllocateCommandBuffers(device, info, buffers);
    for (uint32_t i = 0; result == VK_SUCCESS && i < info->commandBufferCount; i++)
        data.SetDeviceLoaderData(device, buffers[i]);
    return result;
}

// The real one needs every queue of the device to be externally synchronized, which only the game can guarantee.
// All of the backend's work is on the presenting queue.
VKAPI_ATTR VkResult VKAPI_CALL device_wait_idle(VkDevice)
{
    return t_overlay->device().QueueWaitIdle(t_overlay->queue());
}

PFN_vkVoidFunction load_function(const char* name, void* user)
{
    auto& data = *static_cast<DeviceData*>(user);
    if (std::strcmp(name, "vkAllocateCommandBuffers") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(allocate_command_buffers);
    if (std::strcmp(name, "vkDeviceWaitIdle") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(device_wait_idle);
    const std::string_view view(name);
    if (view.starts_with("vkGetPhysicalDevice") || view == "vkEnumeratePhysicalDevices" || view == "vkDestroySurfaceKHR")
        return data.instance->GetInstanceProcAddr(data.instance->handle, name);
    return data.GetDeviceProcAddr(data.handle, name);
}

struct ScopedContext
{
    ScopedContext(Overlay* overlay, ImGuiContext* context) : previous(ImGui::GetCurrentContext())
    {
        t_overlay = overlay;
        ImGui::SetCurrentContext(context);
    }
    ~ScopedContext()
    {
        ImGui::SetCurrentContext(previous);
        t_overlay = nullptr;
    }
    ImGuiContext* previous;
};
} // namespace

Overlay::Overlay(DeviceData& device) : m_device(device)
{
    device.instance->GetPhysicalDeviceProperties(device.physical_device, &m_gpu);
}

Overlay::~Overlay()
{
    std::lock_guard lock(m_mutex);
    ScopedContext scope(this, m_imgui);
    for (auto& [handle, swapchain] : m_swapchains)
        destroy_images(swapchain);
    destroy_renderer();
    m_blur.reset();
    for (auto semaphore : m_retired_semaphores)
        m_device.DestroySemaphore(m_device.handle, semaphore, nullptr);
    for (auto& frame : m_frames)
    {
        m_device.DestroyFence(m_device.handle, frame.fence, nullptr);
        m_device.DestroySemaphore(m_device.handle, frame.given, nullptr);
        m_device.DestroySemaphore(m_device.handle, frame.drawn, nullptr);
    }
    m_device.DestroyCommandPool(m_device.handle, m_pool, nullptr);
    m_device.DestroyCommandPool(m_device.handle, m_transfer_pool, nullptr);
    if (m_imgui)
    {
        menu::shutdown();
        ImGui::DestroyContext(m_imgui);
    }
}

void Overlay::on_create_swapchain(VkSwapchainKHR handle, const VkSwapchainCreateInfoKHR& info)
{
    std::lock_guard lock(m_mutex);
    auto& swapchain = m_swapchains[handle] = { info.imageFormat, info.imageColorSpace, info.imageExtent, info.presentMode, {} };
    swapchain.can_blur = info.imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    swapchain.shared = info.imageSharingMode == VK_SHARING_MODE_CONCURRENT;
    LOG_INFO("swapchain created: %ux%u, format %d, colour space %d, present mode %d", info.imageExtent.width,
             info.imageExtent.height, int(info.imageFormat), int(info.imageColorSpace), int(info.presentMode));
    if (!swapchain.can_blur)
        LOG_INFO("overlay: no background blur, the surface's images can't be copied");
}

void Overlay::on_destroy_swapchain(VkSwapchainKHR handle)
{
    std::lock_guard lock(m_mutex);
    const auto it = m_swapchains.find(handle);
    if (it == m_swapchains.end())
        return;
    wait_frames();
    ScopedContext scope(this, m_imgui);
    destroy_images(it->second);
    m_swapchains.erase(it);
}

// Only one swapchain: more than one per present is practically unheard of in games.
VkSemaphore Overlay::draw_locked(VkQueue queue, VkSwapchainKHR handle, const std::function<bool(Swapchain&, std::vector<uint32_t>&)>& find,
                                 uint32_t wait_count, const VkSemaphore* waits)
{
    std::lock_guard lock(m_mutex);
    const auto it = m_swapchains.find(handle);
    // When the game presents from a queue without graphics, its other threads may be using the one that draws. Waiting for the
    // last frame comes before the lock. The game may hold it for long, for one that waits for this very thread it would be forever
    std::unique_lock<std::timed_mutex> game_queue;
    bool ready = it != m_swapchains.end();
    if (const VkQueue graphics = m_device.graphics_queue; ready && graphics && graphics != queue)
    {
        if (const auto fence = m_frames[m_frame].fence)
            m_device.WaitForFences(m_device.handle, 1, &fence, VK_TRUE, UINT64_MAX);
        game_queue = std::unique_lock(m_device.graphics_queue_mutex, std::chrono::milliseconds(50));
        ready = game_queue.owns_lock();
    }
    if (!ready || !ensure_queue(queue))
        return VK_NULL_HANDLE;
    ScopedContext scope(this, m_imgui);
    auto& swapchain = it->second;
    std::vector<uint32_t> indices;
    if (!ensure_renderer(swapchain) || !find(swapchain, indices) || !draw(queue, swapchain, indices, wait_count, waits))
        return VK_NULL_HANDLE;
    return swapchain.images[indices.back()].rendered;
}

VkResult Overlay::present(VkQueue queue, const VkPresentInfoKHR& info)
{
    VkExtent2D screen {};
    if (info.swapchainCount > 0)
    {
        std::lock_guard lock(m_mutex);
        if (const auto it = m_swapchains.find(info.pSwapchains[0]); it != m_swapchains.end())
            screen = it->second.extent;
    }
    if (!menu::present(screen) || info.swapchainCount == 0)
        return m_device.QueuePresentKHR(queue, &info);

    const auto rendered = draw_locked(
        queue, info.pSwapchains[0],
        [&](Swapchain& swapchain, std::vector<uint32_t>& indices) {
            indices.push_back(info.pImageIndices[0]);
            return ensure_images(info.pSwapchains[0], swapchain) && indices[0] < swapchain.images.size();
        },
        info.waitSemaphoreCount, info.pWaitSemaphores);
    if (!rendered)
        return m_device.QueuePresentKHR(queue, &info);

    VkPresentInfoKHR modified = info;
    modified.waitSemaphoreCount = 1;
    modified.pWaitSemaphores = &rendered;
    return m_device.QueuePresentKHR(queue, &modified);
}

bool Overlay::begin_frame(VkExtent2D screen) { return menu::present(screen); }

VkSemaphore Overlay::draw_frame(VkQueue queue, VkSwapchainKHR handle, const std::vector<VkImage>& images, VkSemaphore wait)
{
    return draw_locked(
        queue, handle,
        [&](Swapchain& swapchain, std::vector<uint32_t>& indices) {
            for (const auto image : images)
            {
                auto it = std::ranges::find_if(swapchain.images, [&](const Image& known) { return known.image == image; });
                if (it == swapchain.images.end())
                {
                    if (!add_image(swapchain, image))
                        return false;
                    it = swapchain.images.end() - 1;
                }
                indices.push_back(uint32_t(it - swapchain.images.begin()));
            }
            return !indices.empty();
        },
        1, &wait);
}

// The queue to draw on: the presenting one, or one of the game's with graphics when that can't
bool Overlay::ensure_queue(VkQueue queue)
{
    if (queue == m_present_queue)
        return true;
    if (queue == m_rejected_queue)
        return false;

    uint32_t family = 0;
    {
        std::lock_guard lock(m_device.queue_mutex);
        const auto it = m_device.queue_families.find(queue);
        if (it == m_device.queue_families.end())
            return false;
        family = it->second;
    }
    if (m_families.empty())
    {
        uint32_t count = 0;
        m_device.instance->GetPhysicalDeviceQueueFamilyProperties(m_device.physical_device, &count, nullptr);
        m_families.resize(count);
        m_device.instance->GetPhysicalDeviceQueueFamilyProperties(m_device.physical_device, &count, m_families.data());
    }

    VkQueue draws = queue;
    uint32_t draws_family = family;
    if (!(m_families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
    {
        draws = m_device.graphics_queue;
        std::lock_guard lock(m_device.queue_mutex);
        if (draws)
            draws_family = m_device.queue_families.at(draws);
    }
    const bool other = m_queue && draws_family != m_queue_family;
    if (!draws || other)
    {
        LOG_WARN("overlay: cannot draw on presents from queue family %u, %s", family,
                 other ? "another family is in use" : "the game has no queue with graphics");
        m_rejected_queue = queue;
        return false;
    }

    if (!m_queue && !start(draws, draws_family))
    {
        m_rejected_queue = queue;
        return false;
    }
    if (draws != m_queue)
    {
        // Same family: everything but ImGui's upload queue carries over.
        wait_frames();
        ScopedContext scope(this, m_imgui);
        destroy_renderer();
        m_queue = draws;
    }
    if (family != m_queue_family && !ensure_transfer(family))
    {
        m_rejected_queue = queue;
        return false;
    }
    m_present_queue = queue;
    m_present_family = family;
    LOG_INFO("overlay: drawing on queue family %u%s", m_queue_family, foreign() ? ", the game presents from another one" : "");
    return true;
}

bool Overlay::start(VkQueue queue, uint32_t family)
{
    VkCommandPoolCreateInfo pool_info { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = family;
    VkFenceCreateInfo fence_info { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;

    bool ok = check(m_device.CreateCommandPool(m_device.handle, &pool_info, nullptr, &m_pool), "vkCreateCommandPool");
    for (auto& frame : m_frames)
    {
        VkCommandBufferAllocateInfo cmd_info { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        cmd_info.commandPool = m_pool;
        cmd_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cmd_info.commandBufferCount = 1;
        ok = ok && check(m_device.AllocateCommandBuffers(m_device.handle, &cmd_info, &frame.cmd), "vkAllocateCommandBuffers") &&
             check(m_device.CreateFence(m_device.handle, &fence_info, nullptr, &frame.fence), "vkCreateFence");
        if (ok)
            m_device.SetDeviceLoaderData(m_device.handle, frame.cmd);
    }
    if (!ok)
        return false;

    m_queue = queue;
    m_queue_family = family;
    m_compute = m_families[family].queueFlags & VK_QUEUE_COMPUTE_BIT;

    IMGUI_CHECKVERSION();
    auto* previous = ImGui::GetCurrentContext();
    m_imgui = ImGui::CreateContext();
    ImGui::SetCurrentContext(m_imgui);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr; // would land in the game's working directory
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    if (!menu::init())
    {
        LOG_WARN("overlay: another device already shows the menu");
        ImGui::DestroyContext(m_imgui);
        ImGui::SetCurrentContext(previous);
        m_imgui = nullptr;
        m_queue = VK_NULL_HANDLE;
        return false;
    }
    ImGui::SetCurrentContext(previous);
    return true;
}

// What the presenting queue needs when it isn't the one that draws
bool Overlay::ensure_transfer(uint32_t family)
{
    if (m_transfer_pool && family == m_transfer_family)
        return true;
    wait_frames();
    m_device.DestroyCommandPool(m_device.handle, m_transfer_pool, nullptr);
    m_transfer_pool = VK_NULL_HANDLE;
    m_transfer_family = family;

    VkCommandPoolCreateInfo pool_info { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = family;
    if (!check(m_device.CreateCommandPool(m_device.handle, &pool_info, nullptr, &m_transfer_pool), "vkCreateCommandPool"))
        return false;
    const VkSemaphoreCreateInfo semaphore_info { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    for (auto& frame : m_frames)
    {
        VkCommandBuffer buffers[2];
        VkCommandBufferAllocateInfo cmd_info { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        cmd_info.commandPool = m_transfer_pool;
        cmd_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cmd_info.commandBufferCount = 2;
        if (!check(m_device.AllocateCommandBuffers(m_device.handle, &cmd_info, buffers), "vkAllocateCommandBuffers"))
            return false;
        for (const auto buffer : buffers)
            m_device.SetDeviceLoaderData(m_device.handle, buffer);
        frame.give = buffers[0];
        frame.take = buffers[1];
        for (auto* semaphore : { &frame.given, &frame.drawn })
            if (!*semaphore && !check(m_device.CreateSemaphore(m_device.handle, &semaphore_info, nullptr, semaphore), "vkCreateSemaphore"))
                return false;
    }
    return true;
}

// One half of handing an image to another queue family, the other half is recorded for that one
void Overlay::change_owner(VkCommandBuffer cmd, VkImage image, uint32_t from, uint32_t to, VkPipelineStageFlags before,
                           VkPipelineStageFlags after, VkAccessFlags written, VkAccessFlags used)
{
    VkImageMemoryBarrier b { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.srcAccessMask = written;
    b.dstAccessMask = used;
    b.oldLayout = b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    b.srcQueueFamilyIndex = from;
    b.dstQueueFamilyIndex = to;
    b.image = image;
    b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    m_device.CmdPipelineBarrier(cmd, before, after, 0, 0, nullptr, 0, nullptr, 1, &b);
}

bool Overlay::record_transfer(VkCommandBuffer cmd, VkImage image, uint32_t from, uint32_t to)
{
    VkCommandBufferBeginInfo begin { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (!check(m_device.BeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return false;
    constexpr VkPipelineStageFlags all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    change_owner(cmd, image, from, to, all, all, from == m_present_family ? VK_ACCESS_MEMORY_WRITE_BIT : 0, 0);
    return check(m_device.EndCommandBuffer(cmd), "vkEndCommandBuffer");
}

bool Overlay::ensure_renderer(const Swapchain& swapchain)
{
    if (m_render_pass && m_format == swapchain.format && m_color_space == swapchain.color_space)
        return true;

    wait_frames();
    destroy_renderer();

    VkAttachmentDescription attachment {};
    attachment.format = swapchain.format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    attachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    const VkAttachmentReference reference { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription subpass {};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    // Chains the layout transition to the semaphore wait, which is at the same stage.
    VkSubpassDependency dependency {};
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0;
    dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    // And from the one after it to a change of the image's owner
    VkSubpassDependency after {};
    after.srcSubpass = 0;
    after.dstSubpass = VK_SUBPASS_EXTERNAL;
    after.srcStageMask = after.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    after.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    const VkSubpassDependency dependencies[] = { dependency, after };
    VkRenderPassCreateInfo pass_info { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
    pass_info.attachmentCount = 1;
    pass_info.pAttachments = &attachment;
    pass_info.subpassCount = 1;
    pass_info.pSubpasses = &subpass;
    pass_info.dependencyCount = 2;
    pass_info.pDependencies = dependencies;
    if (!check(m_device.CreateRenderPass(m_device.handle, &pass_info, nullptr, &m_render_pass), "vkCreateRenderPass"))
        return false;

    ImGui_ImplVulkan_InitInfo init {};
    init.ApiVersion = VK_API_VERSION_1_0;
    init.Instance = m_device.instance->handle;
    init.PhysicalDevice = m_device.physical_device;
    init.Device = m_device.handle;
    init.QueueFamily = m_queue_family;
    init.Queue = m_queue;
    init.DescriptorPoolSize = 16;
    init.MinImageCount = 2;
    // Each drawing takes the next of its vertex buffers, and there is one for every generated frame
    init.ImageCount = uint32_t(m_frames.size() * (framegen::active() ? framegen::kMaxGenerated + 1 : 1));
    init.PipelineInfoMain.RenderPass = m_render_pass;
    init.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    init.CheckVkResultFn = [](VkResult result) { check(result, "a call of the ImGui backend"); };
    init.CustomShaderFragCreateInfo = fragment_shader(swapchain.format, swapchain.color_space);
    if (!ImGui_ImplVulkan_LoadFunctions(init.ApiVersion, load_function, &m_device) || !ImGui_ImplVulkan_Init(&init))
    {
        LOG_ERROR("overlay: the ImGui backend failed to start");
        m_device.DestroyRenderPass(m_device.handle, m_render_pass, nullptr);
        m_render_pass = VK_NULL_HANDLE;
        m_rejected_queue = m_present_queue;
        m_present_queue = m_queue = VK_NULL_HANDLE;
        return false;
    }
    m_format = swapchain.format;
    m_color_space = swapchain.color_space;
    return true;
}

bool Overlay::ensure_images(VkSwapchainKHR handle, Swapchain& swapchain)
{
    if (!swapchain.images.empty())
        return true;

    uint32_t count = 0;
    m_device.GetSwapchainImagesKHR(m_device.handle, handle, &count, nullptr);
    std::vector<VkImage> images(count);
    if (!check(m_device.GetSwapchainImagesKHR(m_device.handle, handle, &count, images.data()), "vkGetSwapchainImagesKHR"))
        return false;

    for (const auto image : images)
        if (!add_image(swapchain, image))
        {
            destroy_images(swapchain);
            return false;
        }
    return true;
}

bool Overlay::add_image(Swapchain& swapchain, VkImage handle)
{
    Image image;
    image.image = handle;
    VkImageViewCreateInfo view_info { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    view_info.image = image.image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = swapchain.format;
    view_info.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkFramebufferCreateInfo framebuffer_info { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
    framebuffer_info.renderPass = m_render_pass;
    framebuffer_info.attachmentCount = 1;
    framebuffer_info.pAttachments = &image.view;
    framebuffer_info.width = swapchain.extent.width;
    framebuffer_info.height = swapchain.extent.height;
    framebuffer_info.layers = 1;
    const VkSemaphoreCreateInfo semaphore_info { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };

    const bool ok = check(m_device.CreateImageView(m_device.handle, &view_info, nullptr, &image.view), "vkCreateImageView") &&
                    check(m_device.CreateFramebuffer(m_device.handle, &framebuffer_info, nullptr, &image.framebuffer), "vkCreateFramebuffer") &&
                    check(m_device.CreateSemaphore(m_device.handle, &semaphore_info, nullptr, &image.rendered), "vkCreateSemaphore");
    swapchain.images.push_back(image);
    return ok;
}

void Overlay::ensure_blur(Swapchain& swapchain)
{
    if (!menu::blurs_background())
    {
        // Kept for when the menu opens again, but not when the blur was turned off
        if (swapchain.blur && input::menu_visible)
        {
            wait_frames();
            destroy_blur(swapchain);
        }
        return;
    }
    if (swapchain.blur || !swapchain.can_blur || !m_compute)
        return;
    if (!m_blur)
        m_blur = std::make_unique<MenuBlur>(m_device);
    swapchain.can_blur = m_blur->create(swapchain.blur, swapchain.format, swapchain.extent); // no new attempt every frame
}

bool Overlay::draw(VkQueue queue, Swapchain& swapchain, const std::vector<uint32_t>& indices, uint32_t wait_count,
                   const VkSemaphore* waits)
{
    auto& frame = m_frames[m_frame];
    auto& image = swapchain.images[indices.back()]; // the only one without frame generation
    if (!check(m_device.WaitForFences(m_device.handle, 1, &frame.fence, VK_TRUE, UINT64_MAX), "vkWaitForFences"))
        return false;

    const auto now = std::chrono::steady_clock::now();
    auto& io = ImGui::GetIO();
    io.DisplaySize = { float(swapchain.extent.width), float(swapchain.extent.height) };
    io.DeltaTime = std::clamp(std::chrono::duration<float>(now - m_last_frame).count(), 0.0001f, 0.1f);
    m_last_frame = now;

    input::drain(io);
    ImGui_ImplVulkan_NewFrame();
    menu::before_frame(io);
    ensure_blur(swapchain);
    ImGui::NewFrame();
    menu::FrameInfo frame_info { &m_gpu, swapchain.extent, swapchain.format, swapchain.color_space, swapchain.present_mode,
                                 uint32_t(swapchain.images.size()) };
    frame_info.can_blur = swapchain.can_blur && m_compute;
    if (swapchain.blur)
    {
        frame_info.blur_texture = swapchain.blur.texture;
        std::copy_n(swapchain.blur.uv_scale, 2, frame_info.blur_uv_scale);
        // Everything else is converted to HDR in ui.frag, the blurred image is already
        if (swapchain.color_space == VK_COLOR_SPACE_HDR10_ST2084_EXT || swapchain.color_space == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT)
            frame_info.blur_uv_offset = 4.0f;
    }
    const bool blurred = menu::draw(frame_info);
    ImGui::Render();

    VkCommandBufferBeginInfo begin { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (!check(m_device.BeginCommandBuffer(frame.cmd, &begin), "vkBeginCommandBuffer"))
        return false;
    const VkPipelineStageFlags first_use = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | (blurred ? VK_PIPELINE_STAGE_TRANSFER_BIT : 0);
    const bool transfer = foreign() && !swapchain.shared;
    if (transfer)
        change_owner(frame.cmd, image.image, m_present_family, m_queue_family, first_use, first_use, 0,
                     VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | (blurred ? VK_ACCESS_TRANSFER_READ_BIT : 0));
    if (blurred)
        m_blur->record(frame.cmd, swapchain.blur, image.image, menu::blur_strength());
    VkRenderPassBeginInfo pass { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    pass.renderPass = m_render_pass;
    pass.renderArea.extent = swapchain.extent;
    for (const auto index : indices)
    {
        pass.framebuffer = swapchain.images[index].framebuffer;
        m_device.CmdBeginRenderPass(frame.cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), frame.cmd);
        m_device.CmdEndRenderPass(frame.cmd);
    }
    if (transfer)
        change_owner(frame.cmd, image.image, m_queue_family, m_present_family, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0);
    if (!check(m_device.EndCommandBuffer(frame.cmd), "vkEndCommandBuffer"))
        return false;
    if (transfer && (!record_transfer(frame.give, image.image, m_present_family, m_queue_family) ||
                     !record_transfer(frame.take, image.image, m_queue_family, m_present_family)))
        return false;

    const auto submit = [&](VkQueue to, uint32_t count, const VkSemaphore* semaphores, VkPipelineStageFlags stage, VkCommandBuffer cmd,
                            VkSemaphore signal, VkFence fence) {
        const std::vector<VkPipelineStageFlags> stages(count, stage);
        VkSubmitInfo info { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
        info.waitSemaphoreCount = count;
        info.pWaitSemaphores = semaphores;
        info.pWaitDstStageMask = stages.data();
        info.commandBufferCount = cmd ? 1 : 0;
        info.pCommandBuffers = &cmd;
        info.signalSemaphoreCount = 1;
        info.pSignalSemaphores = &signal;
        return check(m_device.QueueSubmit(to, 1, &info, fence), "vkQueueSubmit");
    };
    m_device.ResetFences(m_device.handle, 1, &frame.fence);
    bool ok;
    if (!foreign())
        ok = submit(queue, wait_count, waits, first_use, frame.cmd, image.rendered, frame.fence);
    else // the presenting queue gives the image to the one that draws and gets it back
        ok = submit(queue, wait_count, waits, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, transfer ? frame.give : VK_NULL_HANDLE, frame.given, VK_NULL_HANDLE) &&
             submit(m_queue, 1, &frame.given, first_use, frame.cmd, frame.drawn, VK_NULL_HANDLE) &&
             submit(queue, 1, &frame.drawn, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, transfer ? frame.take : VK_NULL_HANDLE, image.rendered, frame.fence);
    if (!ok)
    {
        // The fence would never signal again.
        m_device.DestroyFence(m_device.handle, frame.fence, nullptr);
        VkFenceCreateInfo fence_info { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        m_device.CreateFence(m_device.handle, &fence_info, nullptr, &frame.fence);
        return false;
    }
    m_frame = (m_frame + 1) % uint32_t(m_frames.size());
    return true;
}

void Overlay::wait_frames()
{
    for (auto& frame : m_frames)
        if (frame.fence)
            m_device.WaitForFences(m_device.handle, 1, &frame.fence, VK_TRUE, UINT64_MAX);
}

void Overlay::destroy_blur(Swapchain& swapchain)
{
    if (swapchain.blur)
        m_blur->destroy(swapchain.blur);
}

void Overlay::destroy_images(Swapchain& swapchain)
{
    destroy_blur(swapchain);
    for (auto& image : swapchain.images)
    {
        m_device.DestroyFramebuffer(m_device.handle, image.framebuffer, nullptr);
        m_device.DestroyImageView(m_device.handle, image.view, nullptr);
        if (image.rendered)
            m_retired_semaphores.push_back(image.rendered);
    }
    swapchain.images.clear();
}

void Overlay::destroy_renderer()
{
    if (!m_render_pass)
        return;
    for (auto& [handle, swapchain] : m_swapchains)
        destroy_blur(swapchain); // has a texture of ImGui's backend
    ImGui_ImplVulkan_Shutdown();
    m_device.DestroyRenderPass(m_device.handle, m_render_pass, nullptr);
    m_render_pass = VK_NULL_HANDLE;
}
} // namespace ns
