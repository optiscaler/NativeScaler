#pragma once

#include "layer/vk_dispatch.hpp"
#include "menu/menu_blur.hpp"

#include <array>
#include <chrono>
#include <functional>
#include <vector>

struct ImGuiContext;

namespace ns
{
// Draws the menu onto swapchain images right before they are presented. One per device.
class Overlay
{
  public:
    explicit Overlay(DeviceData& device);
    ~Overlay(); // the device has to be idle, as for vkDestroyDevice

    void on_create_swapchain(VkSwapchainKHR handle, const VkSwapchainCreateInfoKHR& info);
    void on_destroy_swapchain(VkSwapchainKHR handle);
    VkResult present(VkQueue queue, const VkPresentInfoKHR& info);

    // With frame generation, in place of present(): once for each of the game's presents, whether there is anything to draw, and then
    // the same on all of its frames. They are images of framegen::Swapchain in PRESENT_SRC_KHR, which stay until on_destroy_swapchain.
    // Returns what the next one has to wait for, null when nothing was drawn and wait is still to be waited for
    bool begin_frame(VkExtent2D screen);
    VkSemaphore draw_frame(VkQueue queue, VkSwapchainKHR handle, const std::vector<VkImage>& images, VkSemaphore wait);

    DeviceData& device() { return m_device; }
    VkQueue queue() const { return m_queue; }

  private:
    struct Image
    {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        VkSemaphore rendered = VK_NULL_HANDLE; // presented with the image, so free again once it is reacquired
    };
    struct Swapchain
    {
        VkFormat format;
        VkColorSpaceKHR color_space;
        VkExtent2D extent;
        VkPresentModeKHR present_mode;
        std::vector<Image> images; // filled on the first draw
        bool can_blur = false;
        MenuBlur::Target blur {}; // while the menu wants it
        bool shared = false;      // the images belong to all queue families
    };
    struct Frame
    {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        // Only when the presenting queue can't draw: it gives the image away and takes it back
        VkCommandBuffer give = VK_NULL_HANDLE, take = VK_NULL_HANDLE;
        VkSemaphore given = VK_NULL_HANDLE, drawn = VK_NULL_HANDLE;
    };

    // The same on each of the images, the last one's semaphore is signaled. Null when it failed
    VkSemaphore draw_locked(VkQueue queue, VkSwapchainKHR handle, const std::function<bool(Swapchain&, std::vector<uint32_t>&)>& find,
                            uint32_t wait_count, const VkSemaphore* waits);
    bool draw(VkQueue queue, Swapchain& swapchain, const std::vector<uint32_t>& indices, uint32_t wait_count, const VkSemaphore* waits);
    bool ensure_queue(VkQueue queue);
    bool start(VkQueue queue, uint32_t family); // with the first queue that draws
    bool ensure_transfer(uint32_t family);
    bool foreign() const { return m_present_family != m_queue_family; } // drawing on another queue than the presenting one
    void change_owner(VkCommandBuffer cmd, VkImage image, uint32_t from, uint32_t to, VkPipelineStageFlags before,
                      VkPipelineStageFlags after, VkAccessFlags written, VkAccessFlags used);
    bool record_transfer(VkCommandBuffer cmd, VkImage image, uint32_t from, uint32_t to);
    bool ensure_renderer(const Swapchain& swapchain);
    bool ensure_images(VkSwapchainKHR handle, Swapchain& swapchain);
    bool add_image(Swapchain& swapchain, VkImage image);
    void wait_frames();
    void ensure_blur(Swapchain& swapchain); // creates or releases what the menu needs for it
    void destroy_images(Swapchain& swapchain);
    void destroy_blur(Swapchain& swapchain);
    void destroy_renderer();

    DeviceData& m_device;
    VkPhysicalDeviceProperties m_gpu {};
    std::mutex m_mutex;
    ImGuiContext* m_imgui = nullptr;
    std::unordered_map<VkSwapchainKHR, Swapchain> m_swapchains;
    std::vector<VkSemaphore> m_retired_semaphores; // a pending present may still wait on them

    // Draws, also used for ImGui's uploads. The presenting one, or DeviceData::graphics_queue when that one can't
    VkQueue m_queue = VK_NULL_HANDLE;
    uint32_t m_queue_family = 0;
    VkQueue m_present_queue = VK_NULL_HANDLE; // the last one
    uint32_t m_present_family = 0;
    std::vector<VkQueueFamilyProperties> m_families;
    VkCommandPool m_transfer_pool = VK_NULL_HANDLE;
    uint32_t m_transfer_family = VK_QUEUE_FAMILY_IGNORED;
    VkQueue m_rejected_queue = VK_NULL_HANDLE;
    VkCommandPool m_pool = VK_NULL_HANDLE;
    std::array<Frame, 3> m_frames; // in step with the vertex buffer ring of ImGui's backend
    uint32_t m_frame = 0;
    bool m_compute = false; // the queue family can do it
    std::unique_ptr<MenuBlur> m_blur; // from the first time it is needed

    // What the renderer was built for
    VkRenderPass m_render_pass = VK_NULL_HANDLE;
    VkFormat m_format = VK_FORMAT_UNDEFINED;
    VkColorSpaceKHR m_color_space = VK_COLOR_SPACE_MAX_ENUM_KHR;
    std::chrono::steady_clock::time_point m_last_frame {};
};
} // namespace ns
