#pragma once

#include <vulkan/vulkan.h>

struct ImGuiIO;

namespace ns::menu
{
struct FrameInfo
{
    const VkPhysicalDeviceProperties* gpu;
    VkExtent2D extent;
    VkFormat format;
    VkColorSpaceKHR color_space;
    VkPresentModeKHR present_mode;
    uint32_t image_count;
    // The background blur: whether it is possible, and the blurred image when it is on
    bool can_blur = false;
    VkDescriptorSet blur_texture = VK_NULL_HANDLE;
    float blur_uv_scale[2] { 1.0f, 1.0f }; // the part of it that covers the screen
    float blur_uv_offset = 0.0f;           // for ui.frag
};

// With the new ImGui context current. The menu has only one, returns false when another device already took it.
bool init();
void shutdown();

// On every present, also when nothing is drawn. Returns whether anything has to be: the overlay costs nothing when not.
bool present(VkExtent2D screen);

// Around ImGui::NewFrame, with io.DisplaySize set
void before_frame(const ImGuiIO& io);
bool draw(const FrameInfo& info); // whether it used the blurred image

bool blurs_background(); // after before_frame: the menu is open and can be seen through
float blur_strength();
} // namespace ns::menu
