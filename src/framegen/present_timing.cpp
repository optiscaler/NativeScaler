#include "framegen/present_timing.hpp"
#include "core/log.hpp"
#include "framegen/clock.hpp"
#include "layer/device_features.hpp"

#include <array>
#include <cstdlib>

namespace ns::framegen
{
namespace
{
constexpr uint32_t kQueueSize = 64; // presents whose times are kept until poll()
constexpr uint32_t kStages = 4;     // that exist

VkPresentTimingSurfaceCapabilitiesEXT capabilities(const DeviceData& device, VkSurfaceKHR surface)
{
    VkPresentTimingSurfaceCapabilitiesEXT timing { VK_STRUCTURE_TYPE_PRESENT_TIMING_SURFACE_CAPABILITIES_EXT };
    VkSurfaceCapabilities2KHR caps { VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR, &timing };
    VkPhysicalDeviceSurfaceInfo2KHR info { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR };
    info.surface = surface;
    const auto query = device.instance->GetPhysicalDeviceSurfaceCapabilities2KHR;
    if (!query || query(device.physical_device, &info, &caps) != VK_SUCCESS)
        timing.presentTimingSupported = VK_FALSE;
    return timing;
}
} // namespace

std::string PresentTiming::problem(const DeviceData& device, VkSurfaceKHR surface)
{
    if (const char* forced = std::getenv("NATIVESCALER_FLIP_METER"); forced && std::string_view(forced) == "cpu") // for tests
        return "turned off by NATIVESCALER_FLIP_METER";
    const auto* set = device.find_set(feature_users::framegen.name, kPresentTimingSet);
    if (!set || !set->missing.empty())
        return set ? "missing: " + set->missing : "the device was created without it";
    const auto caps = capabilities(device, surface);
    if (!caps.presentTimingSupported)
        return "the window system doesn't support it";
    return caps.presentAtAbsoluteTimeSupported ? "" : "the window system has no absolute times";
}

bool PresentTiming::attach(VkSwapchainKHR swapchain)
{
    detach();
    const auto& d = m_device;
    if (!d.SetSwapchainPresentTimingQueueSizeEXT || !d.GetSwapchainTimeDomainPropertiesEXT || !d.GetPastPresentationTimingEXT)
        return false;
    if (const auto result = d.SetSwapchainPresentTimingQueueSizeEXT(d.handle, swapchain, kQueueSize); result != VK_SUCCESS)
    {
        LOG_WARN("framegen: vkSetSwapchainPresentTimingQueueSizeEXT failed: %d", int(result));
        return false;
    }

    VkSwapchainTimeDomainPropertiesEXT properties { VK_STRUCTURE_TYPE_SWAPCHAIN_TIME_DOMAIN_PROPERTIES_EXT };
    uint64_t counter = 0;
    if (d.GetSwapchainTimeDomainPropertiesEXT(d.handle, swapchain, &properties, &counter) < 0)
        return false;
    std::vector<VkTimeDomainKHR> domains(properties.timeDomainCount);
    std::vector<uint64_t> ids(properties.timeDomainCount);
    properties.pTimeDomains = domains.data();
    properties.pTimeDomainIds = ids.data();
    if (d.GetSwapchainTimeDomainPropertiesEXT(d.handle, swapchain, &properties, &counter) < 0 || properties.timeDomainCount == 0)
        return false;
    // Ours, if it is there. Mesa only has the other one, which then is the same clock
    size_t chosen = 0;
    for (size_t i = 0; i < properties.timeDomainCount; i++)
        if (domains[i] == VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR)
            chosen = i;
    m_domain = domains[chosen];
    m_domain_id = ids[chosen];
    m_stage = VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT;
    m_swapchain = swapchain;
    m_offset = 0;
    m_calibrated = 0;
    calibrate();
    if (!m_calibrated)
        detach();
    return m_calibrated != 0;
}

// Once a second, in case the clocks drift apart
void PresentTiming::calibrate()
{
    const uint64_t now = now_ns();
    if (m_calibrated && now - m_calibrated < kSecond)
        return;
    if (m_domain == VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR)
    {
        m_calibrated = now;
        return;
    }
    VkSwapchainCalibratedTimestampInfoEXT of_swapchain { VK_STRUCTURE_TYPE_SWAPCHAIN_CALIBRATED_TIMESTAMP_INFO_EXT };
    of_swapchain.swapchain = m_swapchain;
    of_swapchain.presentStage = m_stage;
    of_swapchain.timeDomainId = m_domain_id;
    VkCalibratedTimestampInfoKHR infos[2] {};
    infos[0] = { VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR, nullptr, VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR };
    infos[1] = { VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR, m_domain == VK_TIME_DOMAIN_PRESENT_STAGE_LOCAL_EXT ? &of_swapchain : nullptr,
                 m_domain };
    uint64_t times[2] {}, deviation = 0;
    const auto& d = m_device;
    if (!d.GetCalibratedTimestampsKHR || d.GetCalibratedTimestampsKHR(d.handle, 2, infos, times, &deviation) != VK_SUCCESS)
        return;
    const int64_t offset = int64_t(times[1] - times[0]);
    // The same clock read twice: what is between them is the time it took
    m_offset = std::abs(offset) < 100'000 ? 0 : offset;
    if (!m_calibrated)
        LOG_INFO("framegen: present timing with time domain %d, %lld ns from ours", int(m_domain), static_cast<long long>(m_offset));
    m_calibrated = now;
}

void PresentTiming::add(VkPresentInfoKHR& info, Request& request, uint64_t id, uint64_t target)
{
    calibrate();
    request.id = id;
    request.present_id = { VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR, info.pNext, 1, &request.id };
    request.timing = { VK_STRUCTURE_TYPE_PRESENT_TIMING_INFO_EXT };
    request.timing.targetTime = target ? uint64_t(int64_t(target) + m_offset) : 0;
    request.timing.timeDomainId = m_domain_id;
    request.timing.presentStageQueries = m_stage;
    request.timing.targetTimeDomainPresentStage = m_stage;
    request.timings = { VK_STRUCTURE_TYPE_PRESENT_TIMINGS_INFO_EXT, &request.present_id, 1, &request.timing };
    info.pNext = &request.timings;
}

void PresentTiming::poll(const std::function<void(uint64_t, uint64_t)>& shown)
{
    std::array<std::array<VkPresentStageTimeEXT, kStages>, kQueueSize> stages {};
    std::array<VkPastPresentationTimingEXT, kQueueSize> timings {};
    for (size_t i = 0; i < timings.size(); i++)
    {
        timings[i].sType = VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_EXT;
        timings[i].presentStageCount = kStages;
        timings[i].pPresentStages = stages[i].data();
    }
    VkPastPresentationTimingInfoEXT info { VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_INFO_EXT };
    info.swapchain = m_swapchain;
    VkPastPresentationTimingPropertiesEXT properties { VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_PROPERTIES_EXT };
    properties.presentationTimingCount = kQueueSize;
    properties.pPresentationTimings = timings.data();
    if (m_device.GetPastPresentationTimingEXT(m_device.handle, &info, &properties) < 0)
        return;
    for (uint32_t i = 0; i < properties.presentationTimingCount; i++)
        for (uint32_t stage = 0; stage < timings[i].presentStageCount; stage++)
            if (const auto& s = stages[i][stage]; s.stage == m_stage && s.time) // 0: it was never shown
                shown(timings[i].presentId, uint64_t(int64_t(s.time) - m_offset));
}
} // namespace ns::framegen
