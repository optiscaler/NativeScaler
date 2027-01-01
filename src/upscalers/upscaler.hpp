#pragma once

// Runs the FFX provider in place of the game's upscaler. Knows nothing about where the call came from: the inputs are
// ngx.cpp and ffx_input.cpp.

#include "layer/vk_dispatch.hpp"
#include "upscalers/ffx_provider.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct ffxApiHeader;

namespace ns
{
struct Config;
}

namespace ns::upscaler
{
struct Image
{
    VkImage image = VK_NULL_HANDLE; // inputs in SHADER_READ_ONLY_OPTIMAL, the output in GENERAL
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageAspectFlags aspect = 0;
    VkExtent2D size {};
    uint32_t api_format = 0; // FfxApiSurfaceFormat when the input has one, otherwise it comes from the format
    explicit operator bool() const { return image != VK_NULL_HANDLE; }
};

struct CreateInfo
{
    VkExtent2D render {}, output {};
    bool hdr = false, depth_inverted = false, low_res_motion = false, jittered_motion = false, auto_exposure = false;
    const char* input = "DLSS"; // shown in the menu
    uint32_t flags = 0;         // more of FfxApiCreateContextUpscaleFlags, for what isn't above
};

struct DispatchInfo
{
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    Image color, depth, motion, output;
    Image exposure, mask; // optional
    Image reactive;       // optional, FSR's other mask. DLSS has only one
    bool bias_mask = true; // mask is DLSS's, the menu says what FSR uses it for
    VkExtent2D render {};
    VkExtent2D upscale {}; // 0: the output size the feature was created with
    float jitter[2] {};
    float motion_scale[2] { 1.0f, 1.0f };
    float sharpness = 0.0f;
    float pre_exposure = 1.0f;
    float frame_time = 0.0f; // milliseconds, measured when it is 0
    float camera_near = 0.0f, camera_far = 0.0f, camera_fov = 0.0f; // 0: the input doesn't have them
    float view_to_meters = 0.0f;
    uint32_t flags = 0; // of FfxApiDispatchFsrUpscaleFlags, the menu can add to them
    bool reset = false;
};

class Feature;

// Null when the provider refuses, the reason is logged and in status(). The GPU is the handle the game has: the provider
// calls libvulkan like a game, and the loader hands layers another one.
std::shared_ptr<Feature> create(std::shared_ptr<DeviceData> device, VkPhysicalDevice gpu, const CreateInfo& info);
// Records into the command buffer. Changed settings recreate the provider's context first.
bool dispatch(Feature& feature, const DispatchInfo& info);
// The GPU may still be using it, unless the input's API says that the program has waited for it
void release(const std::shared_ptr<Feature>& feature, bool idle = false);

// For an input that speaks the FFX API itself: hands the call to the provider's context. FfxApiReturnCodes.
uint32_t query(Feature& feature, ffxApiHeader* desc);
uint32_t configure(Feature& feature, const ffxApiHeader* desc); // values are kept for the contexts that follow
uint32_t dispatch_other(Feature& feature, const ffxApiHeader* desc);
struct Failure
{
    uint32_t code = 0; // of the last dispatch
    std::string text;
};
Failure failure(const Feature& feature);

void on_present(DeviceData& device);
void on_destroy_device(DeviceData& device); // idle, as for vkDestroyDevice
// While a context is destroyed whose work has finished: the provider's vkDeviceWaitIdle isn't needed then, and would
// need all of the game's queues to be idle.
bool skip_wait_idle();

// The config belongs to the presenting thread, this hands a copy of the relevant part to the game's.
void apply_config();
void reinit(); // every context is made again with the next dispatch. From any thread
std::string custom_upscaler(const Config& config); // the name in VulkanUpscaler, empty for OptiScaler's own upscalers
std::string selected_custom(); // the same from that copy, from any thread
// What VulkanUpscaler stands for. FSR 3.1 and 2 are ours, FFX is what amd_fidelityfx_upscaler_vk.so has, or FSR 3.1 without it
enum class Choice { Ffx, Fsr31, Fsr2, Custom };
Choice choice(const Config& config);
float output_scaling_ratio(); // 1 without output scaling
float ratio_override(int quality); // for an NGX quality value, 0 without one

struct ShaderTime
{
    std::string name;
    float milliseconds = 0.0f;
    bool extra = false; // not counted as the upscaler's
    uint32_t instance = 0; // number of the upscaler it belongs to, 0 when there is only one
};

// One of the upscalers that a game runs at the same time, for each eye or for a minimap for example
struct Instance
{
    std::string name;
    VkExtent2D render {}, output {};
    float gpu_time = 0.0f; // 0: there is none yet
};

struct Status
{
    bool active = false; // a feature exists
    bool frozen = false; // but the game hasn't used it for some frames
    std::string name;    // FSR 4.1.1 Vulkan FP8
    ffx::Version version;
    std::string short_name;                                // FSR, or the name of a custom upscaler
    const std::vector<ffx::Upscaler>* upscalers = nullptr; // where the one that was asked for is from: one of these or a custom one's
    const std::vector<ffx::Upscaler>*library = nullptr, *built_in = nullptr; // that the device can run
    std::string fsr4_problem;                              // why FSR 4 can't be selected, empty when it can
    size_t selected = 0;                                   // in upscalers
    std::string input;
    VkExtent2D render {}, output {}, display {}; // output is what the upscaler makes, before output scaling
    uint64_t frames = 0;
    float sharpness = 0.0f;
    float gpu_time = 0.0f; // milliseconds, with the shaders below. Of all instances together
    std::vector<ShaderTime> shader_times; // the upscaler, sharpening and output scaling, those that run
    size_t jitter_count = 0;              // different offsets so far
    bool hdr = false, depth_inverted = false, low_res_motion = false, jittered_motion = false, auto_exposure = false;
    bool has_mask = false;
    float camera_near = 0.0f, camera_far = 0.0f; // from the input
    std::string fallback; // why another upscaler than the selected one runs
    std::string error; // of the last create or dispatch, empty when it worked
    std::string notice; // it works, but without output scaling as it was asked for
    std::vector<Instance> instances; // those in use, the one that the rest is about is the first
};
// Of the one that most likely makes the game's image, which with several isn't always the last one that ran: it has the size of
// the swapchain, or is the largest. Without one in use of the last one there was
Status status(VkExtent2D swapchain = {});
std::string last_error(); // of the last create or dispatch
} // namespace ns::upscaler
