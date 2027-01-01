#include "layer/low_latency.hpp"

#include <map>
#include <mutex>
#include <utility>

namespace ns::low_latency
{
namespace
{
std::mutex g_mutex;
std::shared_ptr<Tech> g_tech;
std::map<VkSwapchainKHR, uint64_t> g_frames; // the last one of each
} // namespace

void set(std::shared_ptr<Tech> tech)
{
    std::lock_guard lock(g_mutex);
    g_tech.swap(tech);
}

std::shared_ptr<Tech> get()
{
    std::lock_guard lock(g_mutex);
    return g_tech;
}

void present_begin(VkSwapchainKHR swapchain)
{
    Frame frame { swapchain };
    std::shared_ptr<Tech> tech;
    {
        std::lock_guard lock(g_mutex);
        frame.id = ++g_frames[swapchain];
        tech = g_tech;
    }
    if (tech)
        tech->present_begin(frame);
}

Frame current(VkSwapchainKHR swapchain)
{
    std::lock_guard lock(g_mutex);
    return { swapchain, g_frames[swapchain] };
}

bool sleep(VkSwapchainKHR swapchain, uint64_t limit_interval)
{
    const auto tech = get();
    return tech && tech->sleep({ swapchain, current(swapchain).id + 1 }, limit_interval);
}

void on_destroy_swapchain(VkSwapchainKHR swapchain)
{
    std::lock_guard lock(g_mutex);
    g_frames.erase(swapchain);
}
} // namespace ns::low_latency
