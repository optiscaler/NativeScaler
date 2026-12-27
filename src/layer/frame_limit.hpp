#pragma once

#include <vulkan/vulkan.h>

// OptiScaler's FPS limit (misc/FrameLimit), the "Fallback" method: it holds the game back after a present.
namespace ns::frame_limit
{
void apply_config(); // after FramerateLimit may have changed, on the presenting thread

// After the driver's present, on whatever thread that was. Without any lock held
void sleep(VkDevice device, const VkPresentInfoKHR& info);
void on_destroy_swapchain(VkDevice device, VkSwapchainKHR swapchain);
} // namespace ns::frame_limit
