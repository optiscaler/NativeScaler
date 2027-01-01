#pragma once

// Presents that are shown at a given time, held by whoever owns the display: VK_EXT_present_timing. On Wayland Mesa passes the time on
// with wp_commit_timing_v1, gamescope has an implementation of its own. It only works with FIFO.

#include "layer/vk_dispatch.hpp"

#include <functional>

namespace ns::framegen
{
class PresentTiming
{
  public:
    explicit PresentTiming(DeviceData& device) : m_device(device) {}

    // Empty when the surface can show a present at an absolute time, otherwise why not. The relative times of X11 are too coarse
    static std::string problem(const DeviceData& device, VkSurfaceKHR surface);
    static constexpr VkSwapchainCreateFlagsKHR kSwapchainFlags =
        VK_SWAPCHAIN_CREATE_PRESENT_TIMING_BIT_EXT | VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR;

    bool attach(VkSwapchainKHR swapchain); // that was created with those flags. False when it can't be used
    void detach() { m_swapchain = VK_NULL_HANDLE; }
    explicit operator bool() const { return m_swapchain != VK_NULL_HANDLE; }

    // For one present, has to live until it is done
    struct Request
    {
        uint64_t id;
        VkPresentId2KHR present_id;
        VkPresentTimingInfoEXT timing;
        VkPresentTimingsInfoEXT timings;
    };
    // id counts up. A target of 0 is for as soon as possible
    void add(VkPresentInfoKHR& info, Request& request, uint64_t id, uint64_t target);
    // Calls shown(id, time) for presents that have reached the display since the last time
    void poll(const std::function<void(uint64_t, uint64_t)>& shown);

  private:
    void calibrate();

    DeviceData& m_device;
    VkSwapchainKHR m_swapchain = VK_NULL_HANDLE;
    VkTimeDomainKHR m_domain = VK_TIME_DOMAIN_PRESENT_STAGE_LOCAL_EXT;
    uint64_t m_domain_id = 0;
    VkPresentStageFlagsEXT m_stage = 0; // that times are for
    int64_t m_offset = 0;               // from CLOCK_MONOTONIC to the swapchain's clock
    uint64_t m_calibrated = 0;
};
} // namespace ns::framegen
