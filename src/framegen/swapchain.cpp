#include "framegen/swapchain.hpp"
#include "core/log.hpp"
#include "layer/device_features.hpp"
#include "layer/frame_limit.hpp"
#include "menu/notifications.hpp"
#include "menu/overlay.hpp"

#include <algorithm>
#include <chrono>
#include <pthread.h>
#include <utility>

namespace ns::framegen
{
namespace
{
constexpr VkImageLayout kPresent = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, kFrom = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        kTo = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kRead = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        kGeneral = VK_IMAGE_LAYOUT_GENERAL, kNew = VK_IMAGE_LAYOUT_UNDEFINED;
constexpr auto kLook = std::chrono::milliseconds(100); // how often a wait for the display looks whether it still makes sense
constexpr uint64_t kSettle = kSecond;                  // without generated frames until the game's present mode comes back

template <typename T> const T* find_struct(const void* chain, VkStructureType type)
{
    for (auto* s = static_cast<const VkBaseInStructure*>(chain); s; s = s->pNext)
        if (s->sType == type)
            return reinterpret_cast<const T*>(s);
    return nullptr;
}

void copy_image(const DeviceData& device, VkCommandBuffer cmd, VkImage from, VkImage to, VkExtent2D size)
{
    VkImageCopy region {};
    region.srcSubresource = region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    region.extent = { size.width, size.height, 1 };
    device.CmdCopyImage(cmd, from, kFrom, to, kTo, 1, &region);
}

VkCommandPool create_pool(const DeviceData& device, uint32_t family)
{
    VkCommandPoolCreateInfo info { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    info.queueFamilyIndex = family;
    VkCommandPool pool = VK_NULL_HANDLE;
    return device.CreateCommandPool(device.handle, &info, nullptr, &pool) == VK_SUCCESS ? pool : VK_NULL_HANDLE;
}

bool create_cmd(const DeviceData& device, VkCommandPool pool, VkCommandBuffer& cmd)
{
    VkCommandBufferAllocateInfo info { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    info.commandPool = pool;
    info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    info.commandBufferCount = 1;
    if (!pool || device.AllocateCommandBuffers(device.handle, &info, &cmd) != VK_SUCCESS)
        return false;
    device.SetDeviceLoaderData(device.handle, cmd);
    return true;
}

bool create_sync(const DeviceData& device, VkFence& fence, VkSemaphore& semaphore)
{
    const VkFenceCreateInfo fence_info { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, VK_FENCE_CREATE_SIGNALED_BIT };
    const VkSemaphoreCreateInfo semaphore_info { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    return device.CreateFence(device.handle, &fence_info, nullptr, &fence) == VK_SUCCESS &&
           device.CreateSemaphore(device.handle, &semaphore_info, nullptr, &semaphore) == VK_SUCCESS;
}

bool begin(const DeviceData& device, VkCommandBuffer cmd)
{
    VkCommandBufferBeginInfo info { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    return device.BeginCommandBuffer(cmd, &info) == VK_SUCCESS;
}

// Presents each second, from their times
float rate(const std::deque<uint64_t>& times)
{
    return times.size() > 1 && times.back() > times.front() ? float(double(times.size() - 1) * double(kSecond) / double(times.back() - times.front())) : 0.0f;
}

// How much the time between two frames differs from the average of those around it, in milliseconds
float unevenness(const std::deque<uint64_t>& times)
{
    if (times.size() < 16)
        return 0.0f;
    const double average = double(times.back() - times.front()) / double(times.size() - 1);
    double sum = 0.0;
    for (size_t i = 1; i < times.size(); i++)
        sum += std::abs(double(times[i] - times[i - 1]) - average);
    return float(sum / double(times.size() - 1) / double(kMillisecond));
}

void remember(std::deque<uint64_t>& times, uint64_t time)
{
    times.push_back(time);
    while (times.size() > 64)
        times.pop_front();
}
} // namespace

// THE GAME'S THREAD -----------------------------
std::string Swapchain::problem(Output& output, const VkSwapchainCreateInfoKHR& info)
{
    auto& device = output.device();
    if (info.imageArrayLayers != 1)
        return "it has layers, for stereo";
    if (info.flags & (VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR | VK_SWAPCHAIN_CREATE_SPLIT_INSTANCE_BIND_REGIONS_BIT_KHR))
        return "it is protected or for several GPUs";
    if (info.presentMode == VK_PRESENT_MODE_SHARED_DEMAND_REFRESH_KHR || info.presentMode == VK_PRESENT_MODE_SHARED_CONTINUOUS_REFRESH_KHR)
        return "the game draws into the image that is on the display";
    for (auto* s = static_cast<const VkBaseInStructure*>(info.pNext); s; s = s->pNext)
        if (s->sType != VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO && s->sType != VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_CONTROL_EXT &&
            s->sType != VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODES_CREATE_INFO_KHR)
            return "the game uses something unknown with it, struct " + std::to_string(int(s->sType));

    const auto& instance = *device.instance;
    VkSurfaceCapabilitiesKHR caps {};
    if (instance.GetPhysicalDeviceSurfaceCapabilitiesKHR(device.physical_device, info.surface, &caps) != VK_SUCCESS ||
        !(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
        return "nothing can be copied into its images";
    VkBool32 presents = VK_FALSE;
    instance.GetPhysicalDeviceSurfaceSupportKHR(device.physical_device, output.queue_family(), info.surface, &presents);
    return presents ? "" : "the only queue that is left can't present";
}

Swapchain::Swapchain(Output& output, const VkSwapchainCreateInfoKHR& info)
    : m_output(output), m_device(output.device()), m_info(info), m_format(without_srgb(info.imageFormat)), m_timing(output.device())
{
    m_info.pNext = nullptr;
    m_info.oldSwapchain = VK_NULL_HANDLE;
    if (info.imageSharingMode == VK_SHARING_MODE_CONCURRENT)
        m_game_families.assign(info.pQueueFamilyIndices, info.pQueueFamilyIndices + info.queueFamilyIndexCount);
    m_info.pQueueFamilyIndices = m_game_families.data();
    if (const auto* list = find_struct<VkImageFormatListCreateInfo>(info.pNext, VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO))
        m_view_formats.assign(list->pViewFormats, list->pViewFormats + list->viewFormatCount);
}

Swapchain::~Swapchain()
{
    stop();
    LOG_INFO("framegen: swapchain destroyed after %llu frames of the game and %llu generated ones, at the end %.1f FPS, uneven by %.2f ms, "
             "generating took the GPU %.2f ms",
             static_cast<unsigned long long>(m_frames), static_cast<unsigned long long>(m_generated), double(rate(m_presented)),
             double(unevenness(m_displayed)), double(m_last_gpu_time));
    const auto& d = m_device;
    for (auto& packet : m_packets)
    {
        if (packet.fence)
            d.WaitForFences(d.handle, 1, &packet.fence, VK_TRUE, UINT64_MAX);
        for (auto& image : packet.images)
            m_output.give_back(image);
        m_output.give_back(packet.skip);
        d.DestroyFence(d.handle, packet.fence, nullptr);
        d.DestroySemaphore(d.handle, packet.recorded, nullptr);
    }
    for (auto& proxy : m_proxies)
        destroy_image(d, proxy.image);
    destroy_driver(m_driver);
    for (auto& copy : m_copies)
    {
        d.DestroyFence(d.handle, copy.fence, nullptr);
        d.DestroySemaphore(d.handle, copy.acquired, nullptr);
    }
    for (const auto semaphore : m_old_semaphores)
        d.DestroySemaphore(d.handle, semaphore, nullptr);
    d.DestroyCommandPool(d.handle, m_pool, nullptr);
    d.DestroyCommandPool(d.handle, m_copy_pool, nullptr);
    set_presents_per_frame(1);
    Status s = status();
    s.swapchain = false;
    s.generated = 0;
    publish(s);
}

VkResult Swapchain::create(VkSwapchainKHR old_driver)
{
    const auto& d = m_device;
    m_timing_problem = PresentTiming::problem(d, m_info.surface);
    m_can_generate = has_format_feature(d, m_format, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);

    const bool timed = m_timing_problem.empty() && m_info.presentMode == VK_PRESENT_MODE_FIFO_KHR;
    if (const auto result = create_driver(m_info.presentMode, m_info.minImageCount, timed, old_driver); result != VK_SUCCESS)
        return result;

    // One more than the game asks for: one is always on its way to us
    m_proxies.resize(std::max(m_info.minImageCount, 2u) + 1);
    VkImageFormatListCreateInfo list { VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO };
    list.viewFormatCount = uint32_t(m_view_formats.size());
    list.pViewFormats = m_view_formats.data();
    VkImageCreateInfo image { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    if (m_info.flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR)
    {
        image.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
        image.pNext = m_view_formats.empty() ? nullptr : &list;
    }
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = m_info.imageFormat;
    image.extent = { m_info.imageExtent.width, m_info.imageExtent.height, 1 };
    image.mipLevels = image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.usage = m_info.imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    image.sharingMode = m_info.imageSharingMode;
    image.queueFamilyIndexCount = uint32_t(m_game_families.size());
    image.pQueueFamilyIndices = m_game_families.data();
    bool ok = true;
    for (auto& proxy : m_proxies)
        ok = ok && create_image(d, proxy.image, image, false);
    for (auto& packet : m_packets)
        ok = ok && create_sync(d, packet.fence, packet.recorded) && m_output.take_flag(packet.skip);
    m_copy_pool = create_pool(d, m_output.queue_family());
    for (auto& copy : m_copies)
        ok = ok && create_cmd(d, m_copy_pool, copy.cmd) && create_sync(d, copy.fence, copy.acquired);
    if (!ok)
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;

    LOG_INFO("framegen: swapchain %ux%u, format %d, colour space %d, the game draws into %zu images, %s", m_info.imageExtent.width,
             m_info.imageExtent.height, int(m_info.imageFormat), int(m_info.imageColorSpace), m_proxies.size(),
             m_timing_problem.empty() ? "the compositor can hold frames (VK_EXT_present_timing)"
                                      : ("frames are held by waiting, VK_EXT_present_timing: " + m_timing_problem).c_str());
    m_ready_thread = std::thread([this] { run_ready(); });
    m_thread = std::thread([this] { run(); });
    return VK_SUCCESS;
}

VkSwapchainKHR Swapchain::retire()
{
    stop();
    {
        std::lock_guard lock(m_mutex);
        m_result = VK_ERROR_OUT_OF_DATE_KHR;
    }
    m_changed.notify_all();
    return m_driver.handle;
}

VkResult Swapchain::images(uint32_t* count, VkImage* images) const
{
    if (!images)
    {
        *count = uint32_t(m_proxies.size());
        return VK_SUCCESS;
    }
    *count = std::min(*count, uint32_t(m_proxies.size()));
    for (uint32_t i = 0; i < *count; i++)
        images[i] = m_proxies[i].image.image;
    return *count < m_proxies.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

VkResult Swapchain::acquire(uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t* index)
{
    {
        std::unique_lock lock(m_mutex);
        Proxy* free = nullptr;
        const auto ready = [&] {
            free = nullptr;
            for (auto& proxy : m_proxies) // in the order they came back
                if (proxy.state == Proxy::State::Free && (!free || proxy.freed < free->freed))
                    free = &proxy;
            return free || m_result < 0;
        };
        if (timeout > 3600 * kSecond) // longer ones are too long for the clock
            m_changed.wait(lock, ready);
        else if (!m_changed.wait_for(lock, std::chrono::nanoseconds(timeout), ready))
            return timeout ? VK_TIMEOUT : VK_NOT_READY;
        if (m_result < 0)
            return m_result;
        free->state = Proxy::State::Acquired;
        *index = uint32_t(free - m_proxies.data());
    }
    if (!semaphore && !fence)
        return VK_SUCCESS;
    // The GPU is through with it already, so there is nothing to wait for
    auto& queue = m_output.signal_queue();
    std::lock_guard lock(queue.mutex);
    return submit(queue.handle, {}, VK_NULL_HANDLE, semaphore, fence);
}

void Swapchain::release(const uint32_t* indices, uint32_t count)
{
    {
        std::lock_guard lock(m_mutex);
        for (uint32_t i = 0; i < count; i++)
        {
            m_proxies[indices[i]].state = Proxy::State::Free;
            m_proxies[indices[i]].freed = ++m_freed;
        }
    }
    m_changed.notify_all();
}

VkResult Swapchain::state()
{
    std::lock_guard lock(m_mutex);
    return m_result;
}

void Swapchain::set_hdr_metadata(const VkHdrMetadataEXT& metadata)
{
    std::lock_guard lock(m_mutex);
    m_hdr = metadata;
    m_hdr->pNext = nullptr;
    m_hdr_changed = true;
}

VkResult Swapchain::wait_for_present(uint64_t id, uint64_t timeout)
{
    uint64_t due = 0;
    {
        std::unique_lock lock(m_mutex);
        const auto shown = [&] { return m_shown_id >= id || m_result < 0; };
        if (timeout > 3600 * kSecond)
            m_changed.wait(lock, shown);
        else if (!m_changed.wait_for(lock, std::chrono::nanoseconds(timeout), shown))
            return VK_TIMEOUT;
        if (m_shown_id < id)
            return m_result;
        due = m_shown_id == id ? m_shown_at : 0;
    }
    if (due > now_ns() + timeout)
        return VK_TIMEOUT;
    wait_until(due); // the compositor may still be holding it
    return VK_SUCCESS;
}

VkResult Swapchain::submit(VkQueue queue, std::span<const VkSemaphore> waits, VkCommandBuffer cmd, VkSemaphore signal, VkFence fence)
{
    const std::vector<VkPipelineStageFlags> stages(waits.size(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    VkSubmitInfo info { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    info.waitSemaphoreCount = uint32_t(waits.size());
    info.pWaitSemaphores = waits.data();
    info.pWaitDstStageMask = stages.data();
    info.commandBufferCount = cmd ? 1 : 0;
    info.pCommandBuffers = &cmd;
    info.signalSemaphoreCount = signal ? 1 : 0;
    info.pSignalSemaphores = &signal;
    const auto result = m_device.QueueSubmit(queue, 1, &info, fence);
    if (result != VK_SUCCESS)
        LOG_ERROR("framegen: vkQueueSubmit failed: %d", int(result));
    return result;
}

bool Swapchain::ensure_recording(uint32_t family)
{
    if (m_pool && m_pool_family == family)
        return true;
    for (const auto& packet : m_packets)
        m_device.WaitForFences(m_device.handle, 1, &packet.fence, VK_TRUE, UINT64_MAX);
    m_device.DestroyCommandPool(m_device.handle, m_pool, nullptr);
    m_pool = create_pool(m_device, family);
    m_pool_family = family;
    uint32_t count = 0;
    const auto& instance = *m_device.instance;
    instance.GetPhysicalDeviceQueueFamilyProperties(m_device.physical_device, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    instance.GetPhysicalDeviceQueueFamilyProperties(m_device.physical_device, &count, families.data());
    m_compute = family < count && families[family].queueFlags & VK_QUEUE_COMPUTE_BIT;
    if (!m_compute)
        LOG_WARN("framegen: the game presents from a queue that can't compute, nothing is generated");
    bool ok = m_pool != VK_NULL_HANDLE;
    for (auto& packet : m_packets)
        ok = ok && create_cmd(m_device, m_pool, packet.cmd);
    return ok;
}

Swapchain::Packet* Swapchain::free_packet()
{
    std::unique_lock lock(m_mutex);
    Packet* packet = nullptr;
    m_changed.wait(lock, [&] {
        for (size_t i = 0; i < kPackets; i++)
            if (!m_busy[i])
                packet = &m_packets[i];
        return packet || m_result < 0;
    });
    return m_result < 0 ? nullptr : packet;
}

// What was recorded stays valid whatever this returns
uint32_t Swapchain::generate(Packet& packet, std::span<const VkSemaphore> waits)
{
    const auto s = settings();
    m_why_none = "it is off";
    if (!s.enabled)
        return 0;
    m_why_none = "the upscaler didn't run for it";
    packet.input = m_output.inputs().take(waits);
    if (packet.input < 0) // a menu or a loading screen, or the upscaler is off
        return 0;
    auto data = m_output.inputs().data(packet.input);
    Target target { m_info.imageExtent, m_format, m_info.imageColorSpace, data.gpu, s.options, {} };
    if (s.fixed_inputs)
    {
        // When it grows the preset was changed or the resolution is dynamic. Once is enough for the largest there can be
        const auto& size = data.depth_size;
        if (size.width > m_max_render.width || size.height > m_max_render.height)
            m_max_render = m_max_render.width ? VkExtent2D { std::max(size.width, m_info.imageExtent.width), std::max(size.height, m_info.imageExtent.height) }
                                              : size;
        target.inputs = { m_max_render, data.depth_inverted, data.jittered_motion, !(data.motion_size == data.depth_size) };
    }
    packet.generator = m_output.generator(target);
    m_why_none = "the generator isn't ready";
    if (!packet.generator)
        return 0;
    m_why_none = "there is no memory";

    const uint32_t count = std::min({ s.count, packet.generator->max_generated(), kMaxGenerated });
    for (uint32_t i = 0; i < count; i++)
        if (!packet.images[i] && !m_output.take_image(packet.images[i], m_format, m_info.imageExtent,
                                                      VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                                          VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
            return 0;
    for (uint32_t i = 0; i < count; i++)
        m_output.mark_seen(packet.images[i]);
    m_output.mark_seen(packet.images[kMaxGenerated]);

    // What is before this frame has to be the last one it knows
    data.reset = (data.reset && !s.skip_reset) || m_last_generated + 1 != packet.frame.id || m_last_generator != m_output.generator_number();
    m_last_generated = packet.frame.id;
    m_last_generator = m_output.generator_number();

    std::vector<Transition> before, after;
    std::vector<Image> outputs;
    for (uint32_t i = 0; i < count; i++)
    {
        before.push_back({ packet.images[i].image, kNew, kGeneral });
        after.push_back({ packet.images[i].image, kGeneral, kPresent });
        outputs.push_back(packet.images[i]);
    }
    transition(m_device, packet.cmd, before);
    *packet.skip.value = 0;
    GenerateInfo info;
    info.cmd = packet.cmd;
    info.frame = packet.frame.id;
    info.data = &data;
    info.backbuffer = packet.images[kMaxGenerated];
    info.outputs = outputs;
    info.skip_flag = packet.skip.buffer;
    if (!m_gpu_time)
        m_gpu_time = std::make_unique<GpuTime>(m_output.shared_device());
    m_gpu_time->start(packet.cmd);
    const auto result = packet.generator->generate(info);
    m_gpu_time->end(packet.cmd);
    m_last_gpu_time = m_gpu_time->read().milliseconds;
    VkBufferMemoryBarrier flag { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
    flag.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    flag.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    flag.srcQueueFamilyIndex = flag.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    flag.buffer = packet.skip.buffer;
    flag.size = VK_WHOLE_SIZE;
    m_device.CmdPipelineBarrier(packet.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &flag, 0, nullptr);
    transition(m_device, packet.cmd, after);

    const auto error = result == Generator::Result::Failed ? packet.generator->error() : std::string();
    const bool went_back = result != Generator::Result::Skipped && m_output.generator_ran(result == Generator::Result::Generated);
    if (error != m_generate_error)
    {
        m_generate_error = error;
        m_generate_error_of = s.generator;
        if (!error.empty())
        {
            LOG_ERROR("framegen: %s", error.c_str());
            if (!went_back)
                notifications::insert(notifications::Type::Error, 10000, "Frame generation failed to run!");
        }
    }
    m_why_none = result == Generator::Result::Skipped ? "it is the first one or comes after a cut" : "the generator failed";
    return result == Generator::Result::Generated ? count : 0;
}

bool Swapchain::record(Packet& packet, std::span<const VkSemaphore> waits)
{
    auto& own = packet.images[kMaxGenerated];
    if (!own && !m_output.take_image(own, m_format, m_info.imageExtent,
                                     VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
        return false;
    if (!begin(m_device, packet.cmd))
        return false;
    const auto proxy = m_proxies[packet.proxy].image.image;
    const Transition before[] = { { proxy, kPresent, kFrom }, { own.image, kNew, kTo } };
    const Transition after[] = { { proxy, kFrom, kPresent }, { own.image, kTo, kRead } };
    const Transition done[] = { { own.image, kRead, kPresent } };
    transition(m_device, packet.cmd, before);
    copy_image(m_device, packet.cmd, proxy, own.image, m_info.imageExtent);
    transition(m_device, packet.cmd, after);

    packet.generated = m_can_generate && m_compute ? generate(packet, waits) : 0;
    transition(m_device, packet.cmd, done);
    return m_device.EndCommandBuffer(packet.cmd) == VK_SUCCESS;
}

VkResult Swapchain::present(VkQueue queue, const VkPresentInfoKHR& info, uint32_t position, bool wait)
{
    const uint32_t proxy = info.pImageIndices[position];
    const std::span<const VkSemaphore> waits(info.pWaitSemaphores, wait ? info.waitSemaphoreCount : 0);
    if (proxy >= m_proxies.size())
        return VK_ERROR_OUT_OF_DATE_KHR;
    uint32_t family = 0;
    {
        std::lock_guard lock(m_device.queue_mutex);
        const auto it = m_device.queue_families.find(queue);
        family = it != m_device.queue_families.end() ? it->second : m_output.queue_family();
    }
    // The game gets these back when it is done with the semaphores it presents with
    VkFence game_fence = VK_NULL_HANDLE;
    if (const auto* fences = find_struct<VkSwapchainPresentFenceInfoKHR>(info.pNext, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR))
        game_fence = fences->pFences[position];

    m_frames++;
    Packet* const packet = free_packet();
    if (!packet || !ensure_recording(family))
    {
        // Nobody will see it, but the semaphores have to be waited for
        if (!waits.empty() || game_fence)
            submit(queue, waits, VK_NULL_HANDLE, VK_NULL_HANDLE, game_fence);
        release(&proxy, 1);
        return packet ? VK_ERROR_OUT_OF_DEVICE_MEMORY : state();
    }
    const auto& d = m_device;
    d.WaitForFences(d.handle, 1, &packet->fence, VK_TRUE, UINT64_MAX); // passed already, unless the last submit failed
    packet->proxy = proxy;
    packet->generated = 0;
    packet->generator.reset();
    packet->input = -1;
    packet->frame = low_latency::current(handle());
    packet->present_id = 0;
    if (const auto* ids = find_struct<VkPresentIdKHR>(info.pNext, VK_STRUCTURE_TYPE_PRESENT_ID_KHR); ids && ids->pPresentIds)
        packet->present_id = ids->pPresentIds[position];
    if (const auto* ids = find_struct<VkPresentId2KHR>(info.pNext, VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR); ids && ids->pPresentIds)
        packet->present_id = ids->pPresentIds[position];

    const bool recorded = record(*packet, waits);
    // The menu comes last, on all of the frames: nothing is made up from it, and it stays sharp
    const bool draws = m_device.overlay && m_device.overlay->begin_frame(m_info.imageExtent);
    d.ResetFences(d.handle, 1, &packet->fence);
    VkResult result = recorded ? submit(queue, waits, packet->cmd, draws ? packet->recorded : VK_NULL_HANDLE, draws ? VK_NULL_HANDLE : packet->fence)
                               : VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (result == VK_SUCCESS && draws)
    {
        std::vector<VkImage> images;
        for (uint32_t i = 0; i < packet->generated; i++)
            images.push_back(packet->images[i].image);
        images.push_back(packet->images[kMaxGenerated].image);
        const auto drawn = m_device.overlay->draw_frame(queue, handle(), images, packet->recorded);
        result = submit(queue, std::span(drawn ? &drawn : &packet->recorded, 1), VK_NULL_HANDLE, VK_NULL_HANDLE, packet->fence);
    }
    if (game_fence)
        submit(queue, {}, VK_NULL_HANDLE, VK_NULL_HANDLE, game_fence);
    if (result != VK_SUCCESS)
    {
        // The fence would never be signaled
        d.DestroyFence(d.handle, packet->fence, nullptr);
        const VkFenceCreateInfo fence_info { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, VK_FENCE_CREATE_SIGNALED_BIT };
        d.CreateFence(d.handle, &fence_info, nullptr, &packet->fence);
        m_output.inputs().release(packet->input);
        release(&proxy, 1);
        return result;
    }

    update_status(packet->generated);
    {
        std::unique_lock lock(m_mutex);
        m_proxies[proxy].state = Proxy::State::Presented;
        m_busy[size_t(packet - m_packets.data())] = true;
        packet->done = false;
        m_queue.push_back(packet);
        m_on_gpu.push_back(packet);
        m_changed.notify_all();
        m_changed.wait(lock, [&] { return m_queue.size() <= kMaxQueued || m_result < 0; });
        return m_result;
    }
}

void Swapchain::update_status(uint32_t generated)
{
    m_generated += generated;
    // A single frame without, after a cut for example, doesn't change the rhythm of the game
    m_without = generated ? 0 : m_without + 1;
    if (generated || m_without > 2)
        set_presents_per_frame(generated + 1);
    if (std::exchange(m_last_count, generated) != generated)
        LOG_INFO("framegen: %u generated frames for each of the game's, from frame %llu on%s%s", generated,
                 static_cast<unsigned long long>(m_frames), generated ? "" : ": ", generated ? "" : m_why_none);
    Status s;
    s.swapchain = true;
    s.generated = generated;
    s.starting = m_output.generator_starting();
    s.problem = !m_can_generate ? "Frames can't be generated in the format of the game's swapchain, " + std::to_string(int(m_info.imageFormat))
                                : m_output.generator_problem();
    if (s.problem.empty() && m_generate_error_of == settings().generator)
        s.problem = m_generate_error;
    std::lock_guard lock(m_mutex);
    s.timed = m_timed;
    s.capped = generated && m_capped;
    s.timing_problem = m_timing_status;
    s.vsync = !m_timed && (m_mode == VK_PRESENT_MODE_FIFO_KHR || m_mode == VK_PRESENT_MODE_FIFO_LATEST_READY_KHR);
    s.gpu_time = generated ? m_last_gpu_time : 0.0f;
    s.output_fps = generated ? m_output_fps : 0.0f;
    s.uneven = generated ? m_uneven : 0.0f;
    publish(s);
}

// OUR THREAD -----------------------------
void Swapchain::stop()
{
    {
        std::lock_guard lock(m_mutex);
        m_stop = true;
    }
    m_changed.notify_all();
    for (auto* thread : { &m_ready_thread, &m_thread })
        if (thread->joinable())
            thread->join();
    if (!m_copy_pool)
        return;
    // What is still on its way to the driver
    std::vector<VkFence> fences;
    for (const auto& copy : m_copies)
        if (copy.fence)
            fences.push_back(copy.fence);
    if (!fences.empty())
        m_device.WaitForFences(m_device.handle, uint32_t(fences.size()), fences.data(), VK_TRUE, UINT64_MAX);
    auto& queue = m_output.present_queue();
    std::lock_guard lock(queue.mutex);
    m_device.QueueWaitIdle(queue.handle);
}

bool Swapchain::stopping()
{
    std::lock_guard lock(m_mutex);
    return m_stop;
}

// The game hears of it with its next call. An error stays until it makes a new swapchain
void Swapchain::fail(VkResult result)
{
    std::lock_guard lock(m_mutex);
    if (m_result >= 0 && m_result != result)
    {
        LOG_INFO("framegen: the driver's swapchain returned %d", int(result));
        m_result = result;
        m_changed.notify_all();
    }
}

void Swapchain::run_ready()
{
    pthread_setname_np(pthread_self(), "ns-ready");
    for (;;)
    {
        Packet* packet = nullptr;
        {
            std::unique_lock lock(m_mutex);
            m_changed.wait(lock, [&] { return m_stop || !m_on_gpu.empty(); });
            if (m_on_gpu.empty())
                return;
            packet = m_on_gpu.front();
        }
        const auto waited = m_device.WaitForFences(m_device.handle, 1, &packet->fence, VK_TRUE, UINT64_MAX);
        const uint64_t ready = now_ns();
        m_output.inputs().release(packet->input);
        packet->generator.reset();
        release(&packet->proxy, 1);
        if (waited != VK_SUCCESS)
            fail(waited);
        else if (const auto tech = low_latency::get())
            tech->gpu_done(packet->frame, ready);
        {
            std::lock_guard lock(m_mutex);
            packet->ready = ready;
            packet->done = true;
            m_on_gpu.pop_front();
        }
        m_changed.notify_all();
    }
}

void Swapchain::run()
{
    pthread_setname_np(pthread_self(), "ns-present");
    for (;;)
    {
        Packet* packet = nullptr;
        bool skip = false;
        {
            std::unique_lock lock(m_mutex);
            m_changed.wait(lock, [&] { return m_queue.empty() ? m_stop : m_queue.front()->done; });
            if (m_queue.empty())
                return;
            packet = m_queue.front();
            skip = m_stop || m_result < 0;
        }
        if (!skip)
            show(*packet);
        {
            std::lock_guard lock(m_mutex);
            m_queue.pop_front();
            m_busy[size_t(packet - m_packets.data())] = false;
            if (packet->present_id)
                m_shown_id = packet->present_id;
        }
        m_changed.notify_all();
    }
}

void Swapchain::show(Packet& packet)
{
    const uint32_t generated = *packet.skip.value ? 0 : packet.generated; // the GPU found a cut
    const uint32_t count = generated + 1;
    const uint64_t now = now_ns();
    if (generated)
        m_metered_until = now + kSettle;
    const bool metered = now < m_metered_until;
    if (!ensure_driver(packet.generated, metered))
        return;
    if (metered)
    {
        m_pacer.begin_frame(packet.ready, count);
        compare_with_refresh(count);
    }
    else
        m_pacer.reset();

    const auto tech = low_latency::get();
    size_t last_copy = m_copy;
    for (uint32_t i = 0; i < count && !stopping(); i++)
    {
        low_latency::Shown shown;
        shown.frame = packet.frame;
        shown.index = i;
        shown.count = count;
        shown.target = metered ? limited(m_pacer.target(i), count) : 0;
        last_copy = m_copy % kCopies;
        const auto result = present_image(packet.images[i < generated ? i : kMaxGenerated].image, shown, metered && !m_driver.timed, tech.get());
        if (result != VK_SUCCESS)
            fail(result);
        if (result < 0)
            return;
    }
    poll_displayed(tech.get());

    // The images are free again when they are copied
    m_device.WaitForFences(m_device.handle, 1, &m_copies[last_copy % kCopies].fence, VK_TRUE, UINT64_MAX);
    std::lock_guard lock(m_mutex);
    m_shown_at = metered ? m_last_target : 0;
    m_output_fps = rate(m_presented);
    m_uneven = unevenness(m_displayed);
    m_timed = m_driver.timed;
    m_capped = at_refresh_rate(count);
    m_timing_status = m_timing_problem;
    m_mode = m_driver.mode;
}

// The game is held back to the limit (frame_limit.cpp), which makes the right number of frames. This keeps two of them from being closer than
// the limit allows, when the game's frame times vary. Only so much: later ones would queue up, and that is latency
uint64_t Swapchain::limited(uint64_t target, uint32_t count)
{
    if (const auto interval = uint64_t(frame_limit::interval()); interval && m_last_target && target < m_last_target + interval)
        target = std::min(m_last_target + interval, target + interval * count / 2);
    return m_last_target = target;
}

// Too many frames for FIFO queue up, and are shown later and later until we and the game have to wait. The refresh rate isn't asked for:
// some compositors don't know it, with VRR for example
bool Swapchain::at_refresh_rate(uint32_t count) const
{
    return m_driver.timed && m_pacer.frame_time() && m_late > 1.5 * double(m_pacer.frame_time()) / count;
}

// The game slows down then. That is right with V-Sync. Without, the frames are held by waiting and the display leaves some out, until there
// are fewer again
void Swapchain::compare_with_refresh(uint32_t count)
{
    const uint64_t interval = m_pacer.frame_time() / count;
    const bool over = m_over_refresh ? interval < m_refresh + m_refresh / 10 : at_refresh_rate(count);
    if (m_info.presentMode == VK_PRESENT_MODE_FIFO_KHR || over == m_over_refresh)
    {
        m_changing = 0;
        return;
    }
    if (++m_changing < (over ? 30 : 120))
        return;
    m_changing = 0;
    m_over_refresh = over;
    if (over) // as it was showing them one after the other
        m_refresh = m_displayed.size() > 8 ? (m_displayed.back() - m_displayed.front()) / (m_displayed.size() - 1) : interval;
    LOG_INFO("framegen: the output is %s the display's refresh rate of %.0f Hz, %s", over ? "at" : "again below", double(kSecond) / double(m_refresh),
             over ? "V-Sync would slow the game down: holding the frames by waiting" : "the compositor can hold the frames");
}

// A target time only works with FIFO. The driver's swapchain is ours alone, so it can change without the game
bool Swapchain::ensure_driver(uint32_t generated, bool metered)
{
    const bool can_time = m_timing_problem.empty();
    const auto mode = metered && can_time && !m_over_refresh ? VK_PRESENT_MODE_FIFO_KHR : m_info.presentMode;
    const bool timed = can_time && mode == VK_PRESENT_MODE_FIFO_KHR;
    // The frames that are held, the one on the display and one to copy to. And two more: a compositor that draws gives an image back when its
    // own work on the GPU is done, which waits behind the game's. Never less again, a change costs a frame
    const uint32_t images = std::max(m_driver.wanted_images, metered ? generated + 5 : m_info.minImageCount);
    if (m_driver.handle && mode == m_driver.mode && timed == m_driver.timed && images <= std::max<size_t>(m_driver.wanted_images, m_driver.images.size()))
        return true;

    auto old = std::exchange(m_driver, {});
    m_timing.detach();
    {
        auto& queue = m_output.present_queue();
        std::lock_guard lock(queue.mutex);
        m_device.QueueWaitIdle(queue.handle);
    }
    auto result = create_driver(mode, images, timed, old.handle);
    if (result != VK_SUCCESS && timed && result != VK_ERROR_DEVICE_LOST && result != VK_ERROR_SURFACE_LOST_KHR)
    {
        LOG_WARN("framegen: a swapchain with present timing failed: %d, frames are held by waiting", int(result));
        m_timing_problem = "the swapchain can't be created with it";
        result = create_driver(m_info.presentMode, images, false, VK_NULL_HANDLE);
    }
    destroy_driver(old);
    if (result != VK_SUCCESS)
        fail(result);
    return result == VK_SUCCESS;
}

VkResult Swapchain::create_driver(VkPresentModeKHR mode, uint32_t images, bool timed, VkSwapchainKHR old)
{
    const auto& d = m_device;
    VkSurfaceCapabilitiesKHR caps {};
    if (const auto result = d.instance->GetPhysicalDeviceSurfaceCapabilitiesKHR(d.physical_device, m_info.surface, &caps); result != VK_SUCCESS)
        return result;
    VkSwapchainCreateInfoKHR info = m_info;
    info.flags = timed ? PresentTiming::kSwapchainFlags : 0;
    info.minImageCount = std::max(images, caps.minImageCount);
    if (caps.maxImageCount)
        info.minImageCount = std::min(info.minImageCount, caps.maxImageCount);
    info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.queueFamilyIndexCount = 0;
    info.pQueueFamilyIndices = nullptr;
    info.presentMode = mode;
    info.oldSwapchain = old;
    Driver driver;
    if (const auto result = d.CreateSwapchainKHR(d.handle, &info, nullptr, &driver.handle); result != VK_SUCCESS)
        return result;
    uint32_t count = 0;
    d.GetSwapchainImagesKHR(d.handle, driver.handle, &count, nullptr);
    driver.images.resize(count);
    d.GetSwapchainImagesKHR(d.handle, driver.handle, &count, driver.images.data());
    driver.copied.resize(count);
    const VkSemaphoreCreateInfo semaphore { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    for (auto& s : driver.copied)
        d.CreateSemaphore(d.handle, &semaphore, nullptr, &s);
    driver.mode = mode;
    driver.wanted_images = images;
    driver.timed = timed && m_timing.attach(driver.handle);
    if (timed && !driver.timed)
        m_timing_problem = "its clock can't be read";
    m_waiting = {};
    m_displayed.clear();
    m_late = 0;
    m_driver = std::move(driver);
    LOG_INFO("framegen: the driver's swapchain has present mode %d and %u images%s", int(mode), count, m_driver.timed ? ", with present timing" : "");
    std::lock_guard lock(m_mutex);
    m_hdr_changed = m_hdr.has_value();
    return VK_SUCCESS;
}

void Swapchain::destroy_driver(Driver& driver)
{
    m_old_semaphores.insert(m_old_semaphores.end(), driver.copied.begin(), driver.copied.end());
    if (driver.handle && !m_forgotten)
        m_device.DestroySwapchainKHR(m_device.handle, driver.handle, nullptr);
    driver = {};
}

VkResult Swapchain::present_image(VkImage image, const low_latency::Shown& shown, bool wait, low_latency::Tech* tech)
{
    const auto& d = m_device;
    auto& copy = m_copies[m_copy++ % kCopies];
    if (const auto result = d.WaitForFences(d.handle, 1, &copy.fence, VK_TRUE, UINT64_MAX); result != VK_SUCCESS)
        return result;
    std::optional<VkHdrMetadataEXT> hdr;
    {
        std::lock_guard lock(m_mutex);
        if (std::exchange(m_hdr_changed, false))
            hdr = m_hdr;
    }
    if (hdr && d.SetHdrMetadataEXT)
        d.SetHdrMetadataEXT(d.handle, 1, &m_driver.handle, &*hdr);

    uint32_t index = 0;
    VkResult acquired = VK_TIMEOUT;
    while (acquired == VK_TIMEOUT || acquired == VK_NOT_READY) // for long when the window isn't visible
    {
        if (stopping())
            return VK_SUCCESS;
        acquired = d.AcquireNextImageKHR(d.handle, m_driver.handle, std::chrono::nanoseconds(kLook).count(), copy.acquired, VK_NULL_HANDLE, &index);
    }
    if (acquired < 0)
        return acquired;

    const auto target = m_driver.images[index];
    const Transition before[] = { { image, kPresent, kFrom }, { target, kNew, kTo } };
    const Transition after[] = { { target, kTo, kPresent } };
    begin(d, copy.cmd);
    transition(d, copy.cmd, before);
    copy_image(d, copy.cmd, image, target, m_info.imageExtent);
    transition(d, copy.cmd, after);
    d.EndCommandBuffer(copy.cmd);
    d.ResetFences(d.handle, 1, &copy.fence);

    auto& queue = m_output.present_queue();
    const auto copied = m_driver.copied[index];
    {
        std::lock_guard lock(queue.mutex);
        if (const auto result = submit(queue.handle, std::span(&copy.acquired, 1), copy.cmd, copied, copy.fence); result != VK_SUCCESS)
            return result;
    }
    if (wait) // with the copy done already, nothing comes after it that takes time
        wait_until(shown.target);

    VkPresentInfoKHR info { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    info.waitSemaphoreCount = 1;
    info.pWaitSemaphores = &copied;
    info.swapchainCount = 1;
    info.pSwapchains = &m_driver.handle;
    info.pImageIndices = &index;
    PresentTiming::Request request;
    if (m_timing)
    {
        m_timing.add(info, request, ++m_present_id, shown.target);
        m_waiting[m_present_id % m_waiting.size()] = { m_present_id, shown };
    }
    if (tech)
        tech->before_present(shown, info);
    VkResult result;
    {
        std::lock_guard lock(queue.mutex);
        result = d.QueuePresentKHR(queue.handle, &info);
    }
    if (tech)
        tech->after_present(shown, result);
    // With present timing they are all sent at once, the time they are for is the one that counts
    const uint64_t now = now_ns();
    add_shown(shown.target ? std::max(shown.target, now) : 0);
    remember(m_presented, std::max(shown.target, now));
    return result == VK_SUCCESS ? acquired : result;
}

void Swapchain::poll_displayed(low_latency::Tech* tech)
{
    if (!m_timing)
        return;
    m_timing.poll([&](uint64_t id, uint64_t time) {
        auto& [waiting, shown] = m_waiting[id % m_waiting.size()];
        if (waiting != id)
            return;
        remember(m_displayed, time);
        if (shown.target)
            m_late += (double(time) - double(shown.target) - m_late) / 16;
        shown.displayed = time;
        if (tech)
            tech->displayed(shown);
        waiting = 0;
    });
}
} // namespace ns::framegen
