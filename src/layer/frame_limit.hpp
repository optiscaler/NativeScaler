#pragma once

#include <vulkan/vulkan.h>

// OptiScaler's FPS limit (misc/FrameLimit), the "Fallback" method: it holds the game back after a present.
namespace ns::frame_limit
{
void apply_config(); // after FramerateLimit may have changed, on the presenting thread

int64_t interval(); // nanoseconds between two frames on the display, 0 without a limit
// After the driver's present, on whatever thread that was. Without any lock held. The limit is for what is shown: presents is how many
// frames there are for one of the game's with frame generation
void sleep(VkDevice device, const VkPresentInfoKHR& info, uint32_t presents);
void on_destroy_swapchain(VkDevice device, VkSwapchainKHR swapchain);
} // namespace ns::frame_limit
