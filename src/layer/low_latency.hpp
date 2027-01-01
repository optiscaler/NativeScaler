#pragma once

// Where a low latency technique connects: LatencyFleX 2, Anti-Lag 2, VK_NV_low_latency2 and the like. There is none yet, so nothing
// here does anything: whoever brings one implements Tech and hands it to set().
//
// It works with and without frame generation. A frame is one of the game's, generated ones belong to the game's frame that is shown
// after them. Frames are counted for each swapchain, from 1 and without gaps.

#include <cstdint>
#include <memory>
#include <vulkan/vulkan.h>

namespace ns::low_latency
{
// All times are CLOCK_MONOTONIC in nanoseconds
struct Frame
{
    VkSwapchainKHR swapchain = VK_NULL_HANDLE; // the game's handle, only to tell swapchains apart
    uint64_t id = 0;
};

// One present to the driver. A frame has as many as the multiplier of the frame generation, the game's own is the last
struct Shown
{
    Frame frame;
    uint32_t index = 0, count = 1;
    bool generated() const { return index + 1 < count; }
    uint64_t target = 0;    // when it is meant to be on the display, 0 for as soon as possible
    uint64_t displayed = 0; // when it was, 0 when nobody can tell
};

class Tech
{
  public:
    virtual ~Tech() = default;

    // THE GAME'S THREAD -----------------------------
    // The game's present begins. Everything it submitted since its last one belongs to this frame
    virtual void present_begin(const Frame&) {}
    // The last thing before the game's present returns: waits until the game should start the next frame. It also has to keep the FPS
    // limit then, limit_interval is the time between two of the game's frames or 0. False when it didn't, the usual limiter does
    virtual bool sleep(const Frame& next, uint64_t limit_interval)
    {
        (void) next, (void) limit_interval;
        return false;
    }

    // THE THREAD THAT PRESENTS, only with frame generation -----------------------------
    // The GPU is through with the game's frame and everything generated from it
    virtual void gpu_done(const Frame&, uint64_t time) { (void) time; }
    // Right before vkQueuePresentKHR. Structs put into the chain have to live until after_present: present ids for
    // VK_NV_low_latency2, or the type of the frame for Anti-Lag 2
    virtual void before_present(const Shown&, VkPresentInfoKHR&) {}
    virtual void after_present(const Shown&, VkResult) {}
    // Later and not for every present: only surfaces with VK_EXT_present_timing tell
    virtual void displayed(const Shown&) {}
};

void set(std::shared_ptr<Tech> tech); // null for none. From any thread
std::shared_ptr<Tech> get();          // null when there is none

// FOR THE LAYER AND THE SWAPCHAIN -----------------------------
void present_begin(VkSwapchainKHR swapchain); // the game's present, begins its next frame
Frame current(VkSwapchainKHR swapchain);      // the one that began last
bool sleep(VkSwapchainKHR swapchain, uint64_t limit_interval); // as Tech::sleep, false when there is no technique
void on_destroy_swapchain(VkSwapchainKHR swapchain);
} // namespace ns::low_latency
