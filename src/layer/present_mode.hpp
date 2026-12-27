#pragma once

#include "layer/vk_dispatch.hpp"

#include <cstddef>
#include <optional>
#include <vector>

// The present mode override (VulkanPresentMode), as OptiScaler's Vulkan_Hooks.cpp does it: a swapchain is created with the
// chosen mode, and when the choice changes, the game's presents ask it to recreate its swapchain.
namespace ns::present_mode
{
// Present modes the override offers, bit i of Status::supported is entry i.
// The shared presentable image modes only work with a single image, they're left out.
struct PresentModeEntry
{
    VkPresentModeKHR mode;
    const char* name;
};
inline constexpr PresentModeEntry PresentModes[] = {
    { VK_PRESENT_MODE_IMMEDIATE_KHR, "Immediate (V-Sync Off)" },
    { VK_PRESENT_MODE_MAILBOX_KHR, "Mailbox" },
    { VK_PRESENT_MODE_FIFO_KHR, "FIFO (V-Sync On)" },
    { VK_PRESENT_MODE_FIFO_RELAXED_KHR, "FIFO Relaxed (Adaptive)" },
    { VK_PRESENT_MODE_FIFO_LATEST_READY_KHR, "FIFO Latest Ready" },
};
const char* PresentModeName(int mode);

// For the menu, of the swapchain that was created last
struct Status
{
    uint32_t supported = 0;
    int game_mode = -1; // what the game asked for, -1 without a swapchain
};
Status status();

void apply_config(); // after VulkanPresentMode may have changed, on the presenting thread

// Whether the game enabled VK_PRESENT_MODE_FIFO_LATEST_READY_KHR
bool has_fifo_latest_ready(const VkDeviceCreateInfo& info);

// Changes a struct of a pNext chain that belongs to the game: its structs up to that one are copied here, the copies link to
// the rest of the game's chain, which stays untouched
class ChainCopy
{
  public:
    // The copy of the struct, null when the chain doesn't have it or a struct before it has an unknown size
    template <typename T> T* copy_up_to(const void* chain, VkStructureType type)
    {
        return static_cast<T*>(copy(chain, type));
    }
    const void* head() const { return m_head; }

  private:
    void* copy(const void* chain, VkStructureType type);

    alignas(std::max_align_t) std::byte m_storage[1024];
    const void* m_head = nullptr;
};

struct Swapchain
{
    VkPresentModeKHR game_mode = VK_PRESENT_MODE_FIFO_KHR;
    std::optional<VkPresentModeKHR> forced; // none: the game's mode is used
    uint32_t supported = 0;
    bool list = false;    // the game chooses from a list of modes at every present (VK_KHR_swapchain_maintenance1)
    bool fixed = false;   // the mode can't be changed
    bool retired = false; // there is a newer one
    uint32_t requests = 0;
};

// Around the creation of one swapchain, changes the create info
class Creation
{
  public:
    Creation(DeviceData& device, VkSwapchainCreateInfoKHR& info);
    Creation(const Creation&) = delete;
    void created(VkSwapchainKHR swapchain); // call when it succeeded

  private:
    VkDevice m_device;
    VkSwapchainKHR m_old;
    VkPresentModeKHR m_list_entry = VK_PRESENT_MODE_FIFO_KHR;
    ChainCopy m_chain;
    Swapchain m_state;
};
void on_destroy_swapchain(VkDevice device, VkSwapchainKHR swapchain);

// Around one present, changes the present info
class Present
{
  public:
    Present(VkDevice device, VkPresentInfoKHR& info);
    Present(const Present&) = delete;
    // The result for the game, which may ask it to recreate its swapchain
    VkResult finish(VkResult result);

  private:
    VkDevice m_device;
    const VkPresentInfoKHR& m_info;
    ChainCopy m_chain;
    std::vector<VkPresentModeKHR> m_modes;
};
} // namespace ns::present_mode
