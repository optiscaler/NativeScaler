#pragma once

// A game's DLSS integration, with the calls and parameters Baldur's Gate 3 uses, on a scene that is known exactly.

#include <vulkan/vulkan.h>

namespace scene
{
struct Context
{
    VkInstance instance;
    VkPhysicalDevice gpu;
    VkDevice device;
    VkCommandBuffer cmd;
};

// What games do differently. To be set before create
struct Options
{
    int flags = 0x6B; // DLSS.Feature.Create.Flags: HDR 1, low resolution motion 2, jittered motion 4, inverted depth 8,
                      // sharpening 32, auto exposure 64
    VkFormat depth_format = VK_FORMAT_D32_SFLOAT;
    VkFormat color_format = VK_FORMAT_R16G16B16A16_SFLOAT; // and of the output, unless that has its own
    VkFormat output_format = VK_FORMAT_UNDEFINED;
    float mask = -1.0f; // value of a "bias current color" mask, none when negative
    float sharpness = 0.0f;
    float max_render = 1.0f; // the feature and its input images are that much larger than what is rendered, as with dynamic resolution
    bool depth_edge = false; // the right half of the screen is nearer
};
extern Options options;

// All of it returns false when DLSS isn't available.
bool init(const Context& context);
bool create(VkExtent2D output, int quality); // also recreates, records nothing
void set_motion(float x, float y);           // of the scene, in output pixels per frame
// Uploads the next jittered frame, upscales it, and blits the result to the target, which is in TRANSFER_DST
bool record(VkImage target, VkExtent2D target_size);
void release();
void shutdown();

struct Quality
{
    double upscaled, bilinear; // PSNR against the exact image, of the last frame and of one enlarged input frame
};
Quality measure(); // after the last recorded frame has finished
bool dump(const char* path); // the last upscaled image: width and height as uint32, then RGBA as float
VkExtent2D render_size();

// A second scene with everything of its own, for the other eye. All functions above work on the selected one.
void select(int eye);

// Another API in NGX's place, see ffx_consumer.cpp
struct Texture
{
    VkImage image;
    VkFormat format;
    VkExtent2D size;
};
struct Frame
{
    VkCommandBuffer cmd;
    Texture color, depth, motion, output; // inputs in SHADER_READ_ONLY_OPTIMAL, the output in GENERAL
    VkExtent2D render, upscale;
    float jitter[2], motion_scale[2];
    bool reset;
};
struct Backend
{
    bool (*init)(const Context& context);
    bool (*render_size)(VkExtent2D output, int quality, VkExtent2D* render);
    bool (*create)(int eye, VkExtent2D render, VkExtent2D output); // the flags of the DLSS feature
    bool (*evaluate)(int eye, const Frame& frame);
    void (*release)(int eye);
    void (*shutdown)();
};
void set_backend(const Backend* backend);
} // namespace scene
