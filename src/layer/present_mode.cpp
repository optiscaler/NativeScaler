#include "layer/present_mode.hpp"
#include "core/config.hpp"
#include "core/log.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>
#include <map>
#include <string_view>
#include <utility>

namespace ns::present_mode
{
namespace
{
// Games that didn't recreate it after this many suboptimal presents ignore those
constexpr uint32_t SuboptimalRequests = 30;

std::atomic<int> g_override { -1 }; // VkPresentModeKHR, -1 for the game's

std::mutex g_mutex;
std::map<std::pair<VkDevice, VkSwapchainKHR>, Swapchain> g_swapchains;
Status g_status;

uint32_t mode_bit(int mode)
{
    for (uint32_t i = 0; i < std::size(PresentModes); i++)
        if (PresentModes[i].mode == mode)
            return 1u << i;
    return 0;
}

// With the current setting, none when the game's mode stays
std::optional<VkPresentModeKHR> mode_to_force(const Swapchain& swapchain)
{
    const int mode = g_override;
    if (swapchain.fixed || (swapchain.supported & mode_bit(mode)) == 0)
        return {};
    if (!swapchain.list && mode == swapchain.game_mode)
        return {};
    return VkPresentModeKHR(mode);
}

// Size of the structs a swapchain's create info and a present info can have, 0 for unknown ones
size_t chain_struct_size(VkStructureType type)
{
    switch (int(type)) // not all of them are in older headers
    {
    // VkSwapchainCreateInfoKHR
    case VK_STRUCTURE_TYPE_DEVICE_GROUP_SWAPCHAIN_CREATE_INFO_KHR: return sizeof(VkDeviceGroupSwapchainCreateInfoKHR);
    case VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_CONTROL_EXT: return sizeof(VkImageCompressionControlEXT);
    case VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO: return sizeof(VkImageFormatListCreateInfo);
    case VK_STRUCTURE_TYPE_SWAPCHAIN_COUNTER_CREATE_INFO_EXT: return sizeof(VkSwapchainCounterCreateInfoEXT);
    case VK_STRUCTURE_TYPE_SWAPCHAIN_LATENCY_CREATE_INFO_NV: return sizeof(VkSwapchainLatencyCreateInfoNV);
    case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_BARRIER_CREATE_INFO_NV: return sizeof(VkSwapchainPresentBarrierCreateInfoNV);
    case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODES_CREATE_INFO_KHR: return sizeof(VkSwapchainPresentModesCreateInfoKHR);
    case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_SCALING_CREATE_INFO_KHR: return sizeof(VkSwapchainPresentScalingCreateInfoKHR);

    // VkPresentInfoKHR
    case VK_STRUCTURE_TYPE_DEVICE_GROUP_PRESENT_INFO_KHR: return sizeof(VkDeviceGroupPresentInfoKHR);
    case VK_STRUCTURE_TYPE_DISPLAY_PRESENT_INFO_KHR: return sizeof(VkDisplayPresentInfoKHR);
    case VK_STRUCTURE_TYPE_FRAME_BOUNDARY_EXT: return sizeof(VkFrameBoundaryEXT);
    case VK_STRUCTURE_TYPE_PRESENT_ID_KHR: return sizeof(VkPresentIdKHR);
    case VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR: return sizeof(VkPresentId2KHR);
    case VK_STRUCTURE_TYPE_PRESENT_REGIONS_KHR: return sizeof(VkPresentRegionsKHR);
    case VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE: return sizeof(VkPresentTimesInfoGOOGLE);
    case VK_STRUCTURE_TYPE_PRESENT_TIMINGS_INFO_EXT: return sizeof(VkPresentTimingsInfoEXT);
    case VkStructureType(1000613000): return sizeof(VkSetPresentConfigNV); // older headers have its name in vulkan_beta.h
    case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR: return sizeof(VkSwapchainPresentFenceInfoKHR);
    case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_KHR: return sizeof(VkSwapchainPresentModeInfoKHR);
    default: return 0;
    }
}

const VkBaseInStructure* find_struct(const void* chain, VkStructureType type)
{
    auto* s = static_cast<const VkBaseInStructure*>(chain);
    while (s && s->sType != type)
        s = s->pNext;
    return s;
}

uint32_t supported_modes(DeviceData& device, VkSurfaceKHR surface)
{
    const auto query = device.instance->GetPhysicalDeviceSurfacePresentModesKHR;
    uint32_t count = 0;
    if (!query || query(device.physical_device, surface, &count, nullptr) != VK_SUCCESS)
        return 0;
    std::vector<VkPresentModeKHR> modes(count);
    if (query(device.physical_device, surface, &count, modes.data()) < 0)
        return 0;
    modes.resize(count);

    uint32_t mask = 0;
    for (const auto mode : modes)
        if (mode != VK_PRESENT_MODE_FIFO_LATEST_READY_KHR || device.fifo_latest_ready)
            mask |= mode_bit(mode);
    return mask;
}
} // namespace

const char* PresentModeName(int mode)
{
    for (const auto& entry : PresentModes)
        if (entry.mode == mode)
            return entry.name;
    return "Unknown";
}

Status status()
{
    std::lock_guard lock(g_mutex);
    return g_status;
}

void apply_config()
{
    const auto& option = config().VulkanPresentMode;
    g_override = option.has_value() ? option.value() : -1;
}

bool has_fifo_latest_ready(const VkDeviceCreateInfo& info)
{
    const auto* features = reinterpret_cast<const VkPhysicalDevicePresentModeFifoLatestReadyFeaturesKHR*>(
        find_struct(info.pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_MODE_FIFO_LATEST_READY_FEATURES_KHR));
    if (!features || !features->presentModeFifoLatestReady)
        return false;
    const auto* const extensions = info.ppEnabledExtensionNames;
    return std::any_of(extensions, extensions + info.enabledExtensionCount, [](std::string_view name) {
        return name == VK_KHR_PRESENT_MODE_FIFO_LATEST_READY_EXTENSION_NAME ||
               name == VK_EXT_PRESENT_MODE_FIFO_LATEST_READY_EXTENSION_NAME;
    });
}

void* ChainCopy::copy(const void* chain, VkStructureType type)
{
    size_t used = 0;
    VkBaseInStructure* last = nullptr;
    for (auto* next = static_cast<const VkBaseInStructure*>(chain); next; next = next->pNext)
    {
        const size_t size = chain_struct_size(next->sType);
        const size_t slot = (size + alignof(std::max_align_t) - 1) & ~(alignof(std::max_align_t) - 1);
        if (size == 0 || used + slot > sizeof(m_storage))
        {
            LOG_DEBUG("present mode: can't copy the pNext chain, struct %d before %d", int(next->sType), int(type));
            break;
        }
        auto* const copy = reinterpret_cast<VkBaseInStructure*>(m_storage + used);
        used += slot;
        std::memcpy(static_cast<void*>(copy), next, size);
        if (last)
            last->pNext = copy;
        else
            m_head = copy;
        last = copy;
        if (next->sType == type)
            return copy;
    }
    m_head = chain;
    return nullptr;
}

Creation::Creation(DeviceData& device, VkSwapchainCreateInfoKHR& info) : m_device(device.handle), m_old(info.oldSwapchain)
{
    m_state.game_mode = info.presentMode;
    m_state.supported = supported_modes(device, info.surface);
    m_state.list = find_struct(info.pNext, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODES_CREATE_INFO_KHR);
    // The game draws into the one image it is showing
    m_state.fixed = info.presentMode == VK_PRESENT_MODE_SHARED_DEMAND_REFRESH_KHR ||
                    info.presentMode == VK_PRESENT_MODE_SHARED_CONTINUOUS_REFRESH_KHR;

    const int wanted = g_override;
    if (wanted >= 0 && (m_state.fixed || (m_state.supported & mode_bit(wanted)) == 0))
        LOG_WARN("present mode: override %d isn't supported, keeping the game's", wanted);

    const auto mode = mode_to_force(m_state);
    if (!mode)
        return;

    if (m_state.list)
    {
        // The list becomes the forced mode only
        auto* const list = m_chain.copy_up_to<VkSwapchainPresentModesCreateInfoKHR>(
            info.pNext, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODES_CREATE_INFO_KHR);
        if (!list)
        {
            LOG_WARN("present mode: can't change the game's list of present modes, keeping its mode");
            m_state.fixed = true;
            return;
        }
        m_list_entry = *mode;
        list->presentModeCount = 1;
        list->pPresentModes = &m_list_entry;
        info.pNext = m_chain.head();
    }

    LOG_INFO("present mode: %s -> %s", PresentModeName(info.presentMode), PresentModeName(*mode));
    m_state.forced = mode;
    info.presentMode = *mode;

    // With two images there is never one to replace, it would be FIFO. Mesa takes more on its own, others may not
    const auto query = device.instance->GetPhysicalDeviceSurfaceCapabilitiesKHR;
    if (VkSurfaceCapabilitiesKHR caps; *mode == VK_PRESENT_MODE_MAILBOX_KHR && info.minImageCount < 3 && query &&
                                       query(device.physical_device, info.surface, &caps) == VK_SUCCESS &&
                                       (caps.maxImageCount == 0 || caps.maxImageCount >= 3))
        info.minImageCount = 3;
}

void Creation::created(VkSwapchainKHR swapchain)
{
    std::lock_guard lock(g_mutex);
    if (const auto old = g_swapchains.find({ m_device, m_old }); old != g_swapchains.end())
        old->second.retired = true;
    g_swapchains[{ m_device, swapchain }] = m_state;
    g_status = { m_state.supported, int(m_state.game_mode) };
}

void on_destroy_swapchain(VkDevice device, VkSwapchainKHR swapchain)
{
    std::lock_guard lock(g_mutex);
    g_swapchains.erase({ device, swapchain });
}

Present::Present(VkDevice device, VkPresentInfoKHR& info) : m_device(device), m_info(info)
{
    // The game picks one of its list for each present, but a swapchain with a forced mode only has that one
    const auto* const picked = reinterpret_cast<const VkSwapchainPresentModeInfoKHR*>(
        find_struct(info.pNext, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_KHR));
    if (!picked)
        return;
    m_modes.assign(picked->pPresentModes, picked->pPresentModes + picked->swapchainCount);
    bool any = false;
    {
        std::lock_guard lock(g_mutex);
        for (uint32_t i = 0; i < std::min(info.swapchainCount, picked->swapchainCount); i++)
        {
            const auto it = g_swapchains.find({ device, info.pSwapchains[i] });
            if (it == g_swapchains.end() || !it->second.forced)
                continue;
            m_modes[i] = *it->second.forced;
            any = true;
        }
    }
    if (!any)
        return;
    if (auto* const copy = m_chain.copy_up_to<VkSwapchainPresentModeInfoKHR>(
            info.pNext, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_KHR))
    {
        copy->pPresentModes = m_modes.data();
        info.pNext = m_chain.head();
        return;
    }
    static std::atomic<bool> warned { false };
    if (!warned.exchange(true))
        LOG_WARN("present mode: can't change the mode of a present, its swapchain has a forced one");
}

// Out of date from acquire crashes Enshrouded, suboptimal after the present doesn't. Path of Exile 2 ignores suboptimal, out of
// date from the present makes it recreate the swapchain. The frame was presented in both cases.
VkResult Present::finish(VkResult result)
{
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
        return result;

    std::lock_guard lock(g_mutex);
    for (uint32_t i = 0; i < m_info.swapchainCount; i++)
    {
        const auto it = g_swapchains.find({ m_device, m_info.pSwapchains[i] });
        if (it == g_swapchains.end() || it->second.retired)
            continue;
        auto& swapchain = it->second;
        if (mode_to_force(swapchain) == swapchain.forced)
        {
            swapchain.requests = 0;
            continue;
        }

        VkResult request = VK_SUBOPTIMAL_KHR;
        if (++swapchain.requests % SuboptimalRequests == 0)
        {
            LOG_INFO("present mode: the game ignores suboptimal presents, returning out of date to get its swapchain recreated");
            request = VK_ERROR_OUT_OF_DATE_KHR;
        }
        else if (swapchain.requests == 1)
            LOG_INFO("present mode: the override changed, asking the game to recreate its swapchain");
        if (m_info.pResults && m_info.pResults[i] >= 0)
            m_info.pResults[i] = request;
        if (result != VK_ERROR_OUT_OF_DATE_KHR)
            result = request;
    }
    return result;
}
} // namespace ns::present_mode
