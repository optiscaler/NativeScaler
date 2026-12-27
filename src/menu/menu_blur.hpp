#pragma once

// Blurs what the game presents, for the background of the menu. From OptiScaler's MenuBlur_Vk.

#include "layer/vk_dispatch.hpp"

#include <array>

namespace ns
{
class MenuBlur
{
  public:
    struct Image
    {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
    };
    // What one swapchain needs
    struct Target
    {
        VkExtent2D extent {};
        // The images of a swapchain usually can't be sampled, the blur reads a copy. Its result is in the first of the others
        Image copy, blur_a, blur_b;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        std::array<VkDescriptorSet, 3> sets {};   // of the passes
        VkDescriptorSet texture = VK_NULL_HANDLE; // blur_a for ImGui
        float uv_scale[2] { 1.0f, 1.0f };         // the part of it that the swapchain's image covers
        explicit operator bool() const { return texture != VK_NULL_HANDLE; }
    };

    explicit MenuBlur(DeviceData& device);
    ~MenuBlur(); // after its targets
    MenuBlur(const MenuBlur&) = delete;
    MenuBlur& operator=(const MenuBlur&) = delete;

    // Both with ImGui's context current and its backend running. The GPU has to be done with a target to destroy it
    bool create(Target& target, VkFormat format, VkExtent2D extent);
    void destroy(Target& target);
    // Outside of a render pass. The image is in PRESENT_SRC before and after, what comes before has to be finished for
    // the transfer stage. What draws the menu can use the texture and the image then.
    void record(VkCommandBuffer cmd, const Target& target, VkImage image, float strength);

  private:
    bool init();
    bool create_image(Image& image, VkFormat format, VkExtent2D extent, VkImageUsageFlags usage);
    void destroy_image(Image& image);

    DeviceData& m_device;
    bool m_ready = false;
    VkSampler m_sampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_set_layout = VK_NULL_HANDLE;
    VkPipelineLayout m_layout = VK_NULL_HANDLE;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
};
} // namespace ns
