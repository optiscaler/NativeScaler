#pragma once

// Output scaling, sharpening and the magnifier, between the upscaler and the game's output image. From OptiScaler:
// IFeature_Vk.cpp has the order of the passes, OS_Vk.cpp, RCAS_Vk.cpp and Magnifier_Vk.cpp what is in them.

#include "core/config.hpp"
#include "upscalers/gpu_time.hpp"
#include "upscalers/upscaler.hpp"

#include <array>
#include <optional>

namespace ns::post
{
struct Settings
{
    bool rcas_enabled = false;
    SharpenShader shader = SharpenShader::RCAS;
    float contrast = 0.0f; // 0 also when it is off
    std::optional<float> depth_scale, depth_bias;
    bool clamp_output = false;
    int baba_model = 0, baba_view = 0;
    float baba_edge_response = 0.0f;
    int opti_model = 0, opti_view = 0;
    float opti_texture = 0.0f;
    bool motion_enabled = false, motion_debug = false;
    float motion_sharpness = 0.0f, motion_threshold = 0.0f, motion_scale_limit = 0.0f;

    bool output_scaling = false;
    float multiplier = 1.0f;
    Scaler scaler = Scaler::FSR1;

    // Lengths in % of the output's height
    bool magnifier = false;
    int zoom = 0;
    float lens_size = 0.0f, lens_border = 0.0f, cursor_offset[2] {};
    std::optional<std::array<float, 2>> lens_position; // % of the output, else it follows the cursor in the menu

    bool operator==(const Settings&) const = default;
};
Settings read_settings(const Config& config);

struct Frame
{
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    uint64_t dispatch = 0;        // of this feature, so far
    upscaler::Image output;       // of the game
    upscaler::Image motion, depth;
    VkExtent2D display {};        // the part of the output to fill
    VkExtent2D target {};         // what the upscaler makes
    VkExtent2D motion_size {}, depth_size {}; // the parts of them that are used
    bool scale = false;           // output scaling is on, also when target and display are the same
    VkFormat target_format = VK_FORMAT_UNDEFINED; // what the upscaler can write, usually the output's
    float sharpness = 0.0f;
    float motion_scale[2] {};
    float camera_near = 0.0f, camera_far = 0.0f;
    bool depth_inverted = false, hdr = false;
};

// The passes of one feature with everything they need. Used from the thread that records the feature's commands.
class PostProcess
{
  public:
    explicit PostProcess(std::shared_ptr<DeviceData> device);
    ~PostProcess(); // the GPU has to be done with it
    PostProcess(const PostProcess&) = delete;
    PostProcess& operator=(const PostProcess&) = delete;

    static bool needed(const Settings& settings, const Frame& frame);

    // Prepares the passes and returns what the upscaler has to write to, in GENERAL. That is the game's output when there
    // is nothing to do. Nothing when a pass that can't be left out is impossible: output scaling, or the conversion to
    // the output's format.
    upscaler::Image begin(const Settings& settings, const Frame& frame);
    bool sharpens() const { return m_sharpens; } // else it is left to the upscaler
    void run(); // after the upscaler, leaves the game's output in GENERAL

    std::vector<upscaler::ShaderTime> times(); // of some frames ago, from the thread that records

  private:
    enum Pass { Scale, Sharpen, Magnify, PassCount }; // in the order they run, the second one also just converts
    enum Layout { ScaleLayout, SharpenLayout, DepthLayout, MagnifyLayout, LayoutCount };

    struct Target
    {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkExtent2D size {};
        uint64_t last_use = 0;
    };

    // What a recorded frame uses. Free again some dispatches later. Not presents, a VR game may have none
    struct Slot
    {
        uint64_t dispatch = 0;
        std::array<VkDescriptorSet, LayoutCount> sets {};
        std::vector<VkImageView> views; // of the game's images, which it may destroy at any time
    };

    struct Recorded
    {
        VkPipeline pipeline = VK_NULL_HANDLE; // none: the pass doesn't run
        Layout layout = ScaleLayout;
        VkImage input = VK_NULL_HANDLE;
        uint32_t groups[2] {};
        const char* name = "";
    };

    bool init();
    bool usable(VkFormat format);
    Slot* acquire_slot(uint64_t dispatch);
    VkImageView create_view(VkImage image, VkFormat format, VkImageAspectFlags aspect, VkImageUsageFlags usage);
    VkImageView slot_view(Slot& slot, const upscaler::Image& image, VkImageUsageFlags usage);
    bool ensure_target(Target& target, VkExtent2D size, VkFormat format);
    void retire(Target& target);
    void destroy(const Target& target);
    std::optional<uint32_t> memory_type(uint32_t bits, VkMemoryPropertyFlags flags) const;
    VkPipeline pipeline(size_t shader);
    void write_set(const Slot& slot, Pass pass, Layout layout, const void* constants, size_t size,
                   std::initializer_list<VkImageView> inputs, VkImageView output);
    bool prepare_scaling(Slot& slot, VkImageView output);
    bool prepare_sharpening(Slot& slot, VkImageView output, bool convert);
    bool prepare_magnifier(Slot& slot, VkImageView output);
    void barrier(VkImage image, VkImageLayout from, VkImageLayout to);

    std::shared_ptr<DeviceData> m_device;
    bool m_ready = false;
    uint32_t m_max_size = 0;
    VkFormat m_checked_format = VK_FORMAT_UNDEFINED;
    bool m_format_usable = false;

    std::array<VkDescriptorSetLayout, LayoutCount> m_set_layouts {};
    std::array<VkPipelineLayout, LayoutCount> m_layouts {};
    VkDescriptorPool m_descriptors = VK_NULL_HANDLE;
    VkSampler m_sampler = VK_NULL_HANDLE;
    VkBuffer m_constants = VK_NULL_HANDLE;
    VkDeviceMemory m_constants_memory = VK_NULL_HANDLE;
    char* m_constants_data = nullptr;
    std::vector<VkPipeline> m_pipelines; // by shader, created when first used
    std::vector<bool> m_failed_pipelines;

    std::vector<Slot> m_slots;
    std::array<Target, PassCount> m_targets; // what the pass reads
    std::vector<Target> m_retired;           // last_use tells since when

    Settings m_settings;
    Frame m_frame;
    size_t m_slot = 0;
    std::array<Recorded, PassCount> m_passes;
    std::array<std::optional<GpuTime>, PassCount> m_gpu_times;
    bool m_sharpens = false;
    std::string m_logged;
    bool m_warned = false;
};
} // namespace ns::post
