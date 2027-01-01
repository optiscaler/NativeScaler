#pragma once

// What makes the frames. The swapchain (swapchain.hpp) is the same for all of them: it takes the game's frame, asks the selected
// generator for frames before it, and shows them in time. To add one, implement Generator and put it into the list in generator.cpp.
// Libraries with DLSSG's API get there by themselves, see dlssg_generator.cpp.

#include "layer/vk_dispatch.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace ns::framegen
{
inline constexpr uint32_t kMaxGenerated = 5; // for each of the game's frames, as OptiScaler's Flip Meter output

// Never the game's own. They outlive every generator that got them: libraries keep what they made for an image by its handle, and write
// to freed memory when another image gets the same one
struct Image
{
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent2D size {};
    explicit operator bool() const { return image != VK_NULL_HANDLE; }
};

// What is known about a game frame besides its image, from an input like the upscaler's
struct FrameData
{
    Image depth, motion;                   // in SHADER_READ_ONLY_OPTIMAL
    VkExtent2D depth_size {}, motion_size {}; // the part of them that is used, from the top left corner
    float motion_scale[2] { 1.0f, 1.0f }; // motion times this is in pixels of motion_size, to where a pixel was in the last frame
    float jitter[2] {};
    float camera_near = 0.0f, camera_far = 0.0f; // the nearer one first, 0 when the input doesn't know them
    float camera_fov = 0.0f;                     // vertical, radians
    bool depth_inverted = false, jittered_motion = false;
    bool reset = false;
    VkPhysicalDevice gpu = VK_NULL_HANDLE; // the handle the game has, for libraries that go through libvulkan
};

// What doesn't change from frame to frame, or only seldom
struct FixedInputs
{
    VkExtent2D max_render {}; // no depth_size is larger
    bool depth_inverted = false, jittered_motion = false;
    bool display_motion = false; // motion_size isn't depth_size
    bool operator==(const FixedInputs&) const = default;
};

// What a generator is made for. Another one is made when any of it changes
struct Target
{
    VkExtent2D size {};
    VkFormat format = VK_FORMAT_UNDEFINED; // of the images it reads and writes, never an sRGB one
    VkColorSpaceKHR color_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    VkPhysicalDevice gpu = VK_NULL_HANDLE; // as in FrameData
    uint32_t options = 0;                  // bit i: GeneratorEntry::options[i] is on
    FixedInputs inputs;                    // empty without GeneratorEntry::fixed_inputs
    bool operator==(const Target&) const = default;
};
inline bool operator==(const VkExtent2D& a, const VkExtent2D& b) { return a.width == b.width && a.height == b.height; }

struct GenerateInfo
{
    VkCommandBuffer cmd = VK_NULL_HANDLE; // of a queue with compute, nothing in it has to be kept
    uint64_t frame = 0;                   // counts up by one for every frame that is generated from
    const FrameData* data = nullptr;
    Image backbuffer;            // the game's newest frame with its HUD, in SHADER_READ_ONLY_OPTIMAL
    std::span<const Image> outputs; // the frames between the last one and this one in their order, in GENERAL
    // 4 bytes, 0, that the GPU can change: nothing could be generated, after a cut for example. The frames are then skipped
    VkBuffer skip_flag = VK_NULL_HANDLE;
};

class Generator
{
  public:
    virtual ~Generator() = default; // the GPU is through with it
    virtual uint32_t max_generated() const = 0;
    enum class Result
    {
        Generated,
        Skipped, // nothing to generate here, after a cut. Only the game's frame is shown
        Failed,  // error() says why
    };
    // Records all of the frames. On the thread that presents, which the game waits for
    virtual Result generate(const GenerateInfo& info) = 0;
    virtual std::string error() const = 0;
};

struct GeneratorOption // on or off, in the menu and in the ini
{
    const char *key, *label, *tooltip;
    bool on; // by default
    const char* section = nullptr; // another one than the generator's name
};

struct GeneratorEntry
{
    std::string name; // in the menu and FGNvngxReplacement
    std::string tooltip;
    // Why it can't be selected and what to do about it, empty when it can. Asked often, it doesn't load anything
    std::function<std::string(const DeviceData&)> problem;
    std::function<uint32_t()> max_generated; // as far as it is known, a library only tells when it runs
    std::span<const GeneratorOption> options;
    // May take seconds, it runs on a thread of its own. Null when it fails, with the reason
    std::function<std::unique_ptr<Generator>(std::shared_ptr<DeviceData>, const Target&, std::string& error)> create;
    bool fixed_inputs = false; // it needs Target::inputs
};
// The built-in ones and then the custom ones, never empty. More can come while the game runs, the entries stay for good. From any thread
std::vector<const GeneratorEntry*> generators();
const GeneratorEntry& fallback_generator(); // what takes over when another one isn't there or fails
bool option(const GeneratorEntry& entry, const GeneratorOption& option); // as it is set
void set_option(const GeneratorEntry& entry, const GeneratorOption& option, bool on);
const GeneratorEntry* find_generator(const std::string& name); // ignores the case. Null for unknown ones
} // namespace ns::framegen
