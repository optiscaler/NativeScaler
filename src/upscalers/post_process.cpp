#include "upscalers/post_process.hpp"
#include "core/log.hpp"
#include "menu/input/input.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <iterator>
#include <span>

namespace ns::post
{
namespace
{
constexpr uint64_t kReleaseDelay = 8; // dispatches of the feature. Games keep two or three frames
constexpr uint64_t kUnusedDelay = 300; // dispatches after which an image nobody needs is given back
constexpr uint32_t kMaxSlots = 32;    // more than kReleaseDelay ever needs
constexpr VkDeviceSize kConstantsSize = 256; // of a pass, and the largest alignment Vulkan allows for them

namespace spv
{
// OptiScaler's shaders, see third_party/optiscaler_shaders. clang-format off
const uint32_t rcas[] = {
#include "rcas.inc"
};
const uint32_t da_rcas[] = {
#include "da_rcas_sharpen.inc"
};
const uint32_t da_das[] = {
#include "da_das_sharpen.inc"
};
const uint32_t baba_neural[] = {
#include "baba_neural_sharpen.inc"
};
const uint32_t opti_natural[] = {
#include "opti_sharpen_fp16p_natural.inc"
};
const uint32_t opti_b50[] = {
#include "opti_sharpen_fp16p_b50.inc"
};
const uint32_t opti_crisp[] = {
#include "opti_sharpen_fp16p_crisp.inc"
};
const uint32_t fsr_easu[] = {
#include "fsr_easu.inc"
};
const uint32_t bcus[] = {
#include "bcus.inc"
};
const uint32_t catmull[] = {
#include "bcds_catmull.inc"
};
const uint32_t lanczos3[] = {
#include "bcds_lanczos3.inc"
};
const uint32_t magic[] = {
#include "bcds_magc.inc"
};
const uint32_t magnifier[] = {
#include "magnifier.inc"
};
// clang-format on
} // namespace spv

enum Shader : size_t
{
    ShaderRcas,
    ShaderDaRcas,
    ShaderDaDas,
    ShaderBaba,
    ShaderOpti,                  // and one for each OptiSharpenModel
    ShaderFsr1 = ShaderOpti + 3, // and the other scalers
    ShaderBicubic,
    ShaderLanczos3,
    ShaderMagic,
    ShaderUpsample, // every scaler but FSR1 when the target is smaller than the display
    ShaderMagnifier,
    ShaderCount
};

struct ShaderInfo
{
    std::span<const uint32_t> code;
    const char* name; // in the menu's list of GPU times and in the log
};
constexpr ShaderInfo kShaders[] = {
    { spv::rcas, "RCAS" },
    { spv::da_rcas, "Depth Aware (RCAS)" },
    { spv::da_das, "Depth Aware (DAS)" },
    { spv::baba_neural, "Neural (BaBa)" },
    { spv::opti_natural, "OptiSharpen (Natural)" },
    { spv::opti_b50, "OptiSharpen (B50-E1)" },
    { spv::opti_crisp, "OptiSharpen (Crisp)" },
    { spv::fsr_easu, "FSR1" },
    { spv::catmull, "Bicubic" }, // Catmull-Rom is one of the bicubic filters
    { spv::lanczos3, "Lanczos3" },
    { spv::magic, "MAGIC" },
    { spv::bcus, "Bicubic upsampling" },
    { spv::magnifier, "Magnifier" },
};
static_assert(std::size(kShaders) == ShaderCount);

// CONSTANTS -----------------------------
// As the shaders declare them, names from OptiScaler's OS_Common.h, ffx_fsr1.h, RCAS_Common.h and Magnifier_Common.h
struct Constants
{
    int32_t srcWidth, srcHeight, destWidth, destHeight;
};

struct UpscaleShaderConstants
{
    uint32_t const0[4], const1[4], const2[4], const3[4];
    uint32_t projCentre[2];
    uint32_t squaredRadius;
    uint32_t _padding;
};

struct InternalConstants
{
    float Sharpness;
    float Contrast;
    int DynamicSharpenEnabled;
    int DisplaySizeMV;
    int Debug;
    int MotionWidth;
    int MotionHeight;
    float MotionSharpness;
    float MvScaleX;
    float MvScaleY;
    float Threshold;
    float ScaleLimit;
    int OutputWidth;
    int OutputHeight;
};

struct InternalConstantsDA
{
    float Sharpness;
    int DepthIsLinear;
    int DepthIsReversed;
    float DepthScale;
    float DepthBias;
    float DepthLinearA;
    float DepthLinearB;
    float DepthLinearC;
    int DynamicSharpenEnabled;
    int DisplaySizeMV;
    int Debug;
    float MotionSharpness;
    float MvScaleX;
    float MvScaleY;
    float MotionThreshold;
    float MotionScaleLimit;
    float DepthTextureScale;
    int ClampOutput;
    int OutputWidth;
    int OutputHeight;
    int MotionWidth;
    int MotionHeight;
    int DepthWidth;
    int DepthHeight;
};

struct InternalConstantsBaba // and OptiSharpen
{
    float Sharpness;
    float EdgeResponse;
    int Model;
    int ViewMode;
    int ClampOutput;
    int DynamicSharpenEnabled;
    int DisplaySizeMV;
    int Debug;
    float MotionSharpness;
    float MvScaleX;
    float MvScaleY;
    float MotionThreshold;
    float MotionScaleLimit;
    int OutputWidth;
    int OutputHeight;
    int MotionWidth;
    int MotionHeight;
    int IsHdr;
    float TextureStrength; // OptiSharpen only
};

struct InternalMagnifierParams
{
    float ResolutionX, ResolutionY;
    int CursorPosX, CursorPosY; // the pixel in the middle of the lens
    float OffsetX, OffsetY;     // of the lens to it
    float Radius;
    int ZoomFactor;
    float BorderThickness;
    float Padding[3];
};

// AMD's FsrEasuCon, for an input that fills its image
UpscaleShaderConstants easu_constants(VkExtent2D source, VkExtent2D destination)
{
    const float sw = float(source.width), sh = float(source.height);
    const float dw = float(destination.width), dh = float(destination.height);
    const auto bits = [](float f) { return std::bit_cast<uint32_t>(f); };
    UpscaleShaderConstants c {
        { bits(sw / dw), bits(sh / dh), bits(0.5f * sw / dw - 0.5f), bits(0.5f * sh / dh - 0.5f) },
        { bits(1.0f / sw), bits(1.0f / sh), bits(1.0f / sw), bits(-1.0f / sh) },
        { bits(-1.0f / sw), bits(2.0f / sh), bits(1.0f / sw), bits(2.0f / sh) },
        { bits(0.0f), bits(4.0f / sh), 0, 0 },
        {},
        0,
        0,
    };
    // EASU only upscales, downscaling stays on the shader's bilinear path
    c.squaredRadius = source.width < destination.width ? UINT32_MAX : 0;
    return c;
}

bool has_depth(VkFormat format)
{
    switch (format)
    {
    case VK_FORMAT_D16_UNORM:
    case VK_FORMAT_X8_D24_UNORM_PACK32:
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_D16_UNORM_S8_UINT:
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT: return true;
    default: return false;
    }
}

// OptiScaler's GetScalerForRatio and what OS_Vk.cpp has for it. The FSR1 shader can only upscale, for downscaling it does a
// single bilinear sample. Above a ratio of 2.0 that would skip texels and look pixelated.
Shader scaler_shader(Scaler scaler, uint32_t target_width, uint32_t display_width)
{
    // Up to 7 pixels of the target can come from rounding it up for FSR 4, a ratio of 2.0 stays one
    if (scaler == Scaler::FSR1 && target_width <= 2 * display_width + 7)
        return ShaderFsr1;
    if (target_width < display_width)
        return ShaderUpsample;
    switch (scaler)
    {
    case Scaler::Lanczos3: return ShaderLanczos3;
    case Scaler::Magic: return ShaderMagic;
    default: return ShaderBicubic;
    }
}

bool wants_sharpening(const Settings& s, const Frame& frame)
{
    // OptiSharpen's texture boost works without sharpness too
    const bool texture = s.shader == SharpenShader::OptiSharpen && s.opti_texture > 0.0f;
    // Motion adaptive sharpening also runs without a method selected, as in OptiScaler
    return ((s.rcas_enabled && (frame.sharpness > 0.0f || texture)) || (s.motion_enabled && s.motion_sharpness > 0.0f)) &&
           frame.motion;
}

bool wants_magnifier(const Settings& s) { return s.magnifier && (s.lens_position || input::menu_visible); }
} // namespace

Settings read_settings(const Config& c)
{
    // Limits of OptiScaler's Config.cpp
    Settings s;
    s.rcas_enabled = c.RcasEnabled.value_or_default();
    s.shader = c.SharpnessShader.value_or_default();
    if (c.ContrastEnabled.value_or_default())
        s.contrast = std::clamp(c.Contrast.value_or_default(), 0.0f, 2.0f);
    if (c.DADepthScale.has_value())
        s.depth_scale = c.DADepthScale.value();
    if (c.DADepthBias.has_value())
        s.depth_bias = c.DADepthBias.value();
    s.clamp_output = c.DAClampOutput.value_or_default();
    s.baba_model = std::clamp(c.BabaNeuralModel.value_or_default(), 0, 1);
    s.baba_edge_response = std::clamp(c.BabaNeuralEdgeResponse.value_or_default(), -1.0f, 1.0f);
    s.baba_view = std::clamp(c.BabaNeuralDebugView.value_or_default(), 0, 2);
    s.opti_model = std::clamp(c.OptiSharpenModel.value_or_default(), 0, 2);
    s.opti_view = std::clamp(c.OptiSharpenDebugView.value_or_default(), 0, 2);
    s.opti_texture = std::clamp(c.OptiSharpenTexture.value_or_default(), 0.0f, 3.0f);
    s.motion_enabled = c.MotionSharpnessEnabled.value_or_default();
    s.motion_debug = c.MotionSharpnessDebug.value_or_default();
    s.motion_sharpness = std::clamp(c.MotionSharpness.value_or_default(), -1.3f, 1.3f);
    s.motion_threshold = std::clamp(c.MotionThreshold.value_or_default(), 0.0f, 100.0f);
    s.motion_scale_limit = std::clamp(c.MotionScaleLimit.value_or_default(), 0.01f, 100.0f);
    s.output_scaling = c.OutputScalingEnabled.value_or_default();
    s.multiplier = std::clamp(c.OutputScalingMultiplier.value_or_default(), 0.5f, 3.0f);
    s.scaler = c.OutputScalingDownscaler.value_or_default();
    s.magnifier = c.MagnifierEnabled.value_or_default();
    s.zoom = std::clamp(c.MagnifierZoomFactor.value_or_default(), 2, 20);
    s.lens_size = std::clamp(c.MagnifierSize.value_or_default(), 0.0f, 100.0f);
    s.lens_border = std::clamp(c.MagnifierBorderSize.value_or_default(), 0.0f, 2.0f);
    s.cursor_offset[0] = std::clamp(c.MagnifierCursorOffsetX.value_or_default(), -1000.0f, 1000.0f);
    s.cursor_offset[1] = std::clamp(c.MagnifierCursorOffsetY.value_or_default(), -1000.0f, 1000.0f);
    if (c.MagnifierStaticPosX.has_value() && c.MagnifierStaticPosY.has_value())
        s.lens_position = { std::clamp(c.MagnifierStaticPosX.value(), 0.0f, 100.0f),
                            std::clamp(c.MagnifierStaticPosY.value(), 0.0f, 100.0f) };
    return s;
}

// SETUP -----------------------------
PostProcess::PostProcess(std::shared_ptr<DeviceData> device)
    : m_device(std::move(device)), m_pipelines(ShaderCount), m_failed_pipelines(ShaderCount)
{
    m_ready = init();
    if (!m_ready)
        LOG_ERROR("post: output scaling, sharpening and magnifier shaders are not available");
}

bool PostProcess::init()
{
    const auto& d = *m_device;
    const auto& instance = *d.instance;

    // DeviceFeatures enables it when it is there
    VkPhysicalDeviceFeatures2 features { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    instance.GetPhysicalDeviceFeatures2(d.physical_device, &features);
    if ((!d.fsr4_ready && !d.fsr31_ready) || !features.features.shaderStorageImageWriteWithoutFormat)
    {
        LOG_WARN("post: the device has no shaderStorageImageWriteWithoutFormat");
        return false;
    }
    VkPhysicalDeviceProperties props;
    instance.GetPhysicalDeviceProperties(d.physical_device, &props);
    m_max_size = props.limits.maxImageDimension2D;

    constexpr auto uniform = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, sampled = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                   storage = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, sampler = VK_DESCRIPTOR_TYPE_SAMPLER;
    const std::vector<VkDescriptorType> layouts[LayoutCount] = {
        { uniform, sampled, storage, sampler },          // source
        { uniform, sampled, sampled, storage },          // source, motion
        { uniform, sampled, sampled, sampled, storage }, // source, motion, depth
        { uniform, sampled, storage },                   // source
    };
    for (size_t i = 0; i < LayoutCount; i++)
    {
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        for (const auto type : layouts[i])
            bindings.push_back({ uint32_t(bindings.size()), type, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr });
        VkDescriptorSetLayoutCreateInfo set_info { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        set_info.bindingCount = uint32_t(bindings.size());
        set_info.pBindings = bindings.data();
        if (d.CreateDescriptorSetLayout(d.handle, &set_info, nullptr, &m_set_layouts[i]) != VK_SUCCESS)
            return false;
        VkPipelineLayoutCreateInfo layout_info { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        layout_info.setLayoutCount = 1;
        layout_info.pSetLayouts = &m_set_layouts[i];
        if (d.CreatePipelineLayout(d.handle, &layout_info, nullptr, &m_layouts[i]) != VK_SUCCESS)
            return false;
    }

    const VkDescriptorPoolSize sizes[] = {
        { uniform, 4 * kMaxSlots }, { sampled, 7 * kMaxSlots }, { storage, 4 * kMaxSlots }, { sampler, kMaxSlots }
    };
    VkDescriptorPoolCreateInfo pool_info { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    pool_info.maxSets = LayoutCount * kMaxSlots;
    pool_info.poolSizeCount = uint32_t(std::size(sizes));
    pool_info.pPoolSizes = sizes;
    if (d.CreateDescriptorPool(d.handle, &pool_info, nullptr, &m_descriptors) != VK_SUCCESS)
        return false;

    VkSamplerCreateInfo sampler_info { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sampler_info.magFilter = sampler_info.minFilter = VK_FILTER_LINEAR;
    sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (d.CreateSampler(d.handle, &sampler_info, nullptr, &m_sampler) != VK_SUCCESS)
        return false;

    VkBufferCreateInfo buffer_info { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    buffer_info.size = kConstantsSize * PassCount * kMaxSlots;
    buffer_info.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if (d.CreateBuffer(d.handle, &buffer_info, nullptr, &m_constants) != VK_SUCCESS)
        return false;
    VkMemoryRequirements requirements;
    d.GetBufferMemoryRequirements(d.handle, m_constants, &requirements);
    const auto type = memory_type(requirements.memoryTypeBits,
                                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo alloc { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    alloc.allocationSize = requirements.size;
    alloc.memoryTypeIndex = type.value_or(0);
    void* data = nullptr;
    if (!type || d.AllocateMemory(d.handle, &alloc, nullptr, &m_constants_memory) != VK_SUCCESS ||
        d.BindBufferMemory(d.handle, m_constants, m_constants_memory, 0) != VK_SUCCESS ||
        d.MapMemory(d.handle, m_constants_memory, 0, VK_WHOLE_SIZE, 0, &data) != VK_SUCCESS)
        return false;
    m_constants_data = static_cast<char*>(data);

    for (auto& time : m_gpu_times)
        time.emplace(m_device);
    m_slots.reserve(kMaxSlots);
    return true;
}

PostProcess::~PostProcess()
{
    const auto& d = *m_device;
    for (const auto& slot : m_slots)
        for (const auto view : slot.views)
            d.DestroyImageView(d.handle, view, nullptr);
    for (const auto& target : m_targets)
        destroy(target);
    for (const auto& target : m_retired)
        destroy(target);
    for (const auto pipeline : m_pipelines)
        d.DestroyPipeline(d.handle, pipeline, nullptr);
    d.DestroyBuffer(d.handle, m_constants, nullptr);
    d.FreeMemory(d.handle, m_constants_memory, nullptr); // unmaps it
    d.DestroySampler(d.handle, m_sampler, nullptr);
    d.DestroyDescriptorPool(d.handle, m_descriptors, nullptr);
    for (const auto layout : m_layouts)
        d.DestroyPipelineLayout(d.handle, layout, nullptr);
    for (const auto layout : m_set_layouts)
        d.DestroyDescriptorSetLayout(d.handle, layout, nullptr);
}

std::optional<uint32_t> PostProcess::memory_type(uint32_t bits, VkMemoryPropertyFlags flags) const
{
    VkPhysicalDeviceMemoryProperties props;
    m_device->instance->GetPhysicalDeviceMemoryProperties(m_device->physical_device, &props);
    for (uint32_t i = 0; i < props.memoryTypeCount; i++)
        if ((bits >> i & 1) && (props.memoryTypes[i].propertyFlags & flags) == flags)
            return i;
    return {};
}

VkPipeline PostProcess::pipeline(size_t shader)
{
    if (m_pipelines[shader] || m_failed_pipelines[shader])
        return m_pipelines[shader];

    const auto& d = *m_device;
    const auto& info = kShaders[shader];
    VkShaderModuleCreateInfo module_info { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    module_info.codeSize = info.code.size_bytes();
    module_info.pCode = info.code.data();
    VkShaderModule module = VK_NULL_HANDLE;
    VkResult result = d.CreateShaderModule(d.handle, &module_info, nullptr, &module);
    if (result == VK_SUCCESS)
    {
        VkComputePipelineCreateInfo pipeline_info { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        pipeline_info.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
        pipeline_info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        pipeline_info.stage.module = module;
        pipeline_info.stage.pName = "CSMain";
        pipeline_info.layout = m_layouts[shader == ShaderMagnifier                          ? MagnifyLayout
                                         : shader >= ShaderFsr1                             ? ScaleLayout
                                         : shader == ShaderDaRcas || shader == ShaderDaDas ? DepthLayout
                                                                                           : SharpenLayout];
        result = d.CreateComputePipelines(d.handle, VK_NULL_HANDLE, 1, &pipeline_info, nullptr, &m_pipelines[shader]);
        d.DestroyShaderModule(d.handle, module, nullptr);
    }
    if (result != VK_SUCCESS)
    {
        LOG_ERROR("post: failed to create the pipeline for %s: %d", info.name, int(result));
        m_pipelines[shader] = VK_NULL_HANDLE;
        m_failed_pipelines[shader] = true; // not again every frame
    }
    return m_pipelines[shader];
}

// IMAGES -----------------------------
bool PostProcess::usable(VkFormat format)
{
    if (format != m_checked_format)
    {
        VkFormatProperties props {};
        m_device->instance->GetPhysicalDeviceFormatProperties(m_device->physical_device, format, &props);
        constexpr VkFormatFeatureFlags wanted = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                                VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        m_checked_format = format;
        m_format_usable = (props.optimalTilingFeatures & wanted) == wanted;
        if (!m_format_usable)
            LOG_WARN("post: no output scaling, sharpening and magnifier, output format %d can't be written by shaders", int(format));
    }
    return m_format_usable;
}

VkImageView PostProcess::create_view(VkImage image, VkFormat format, VkImageAspectFlags aspect, VkImageUsageFlags usage)
{
    // Only what the pass does with it, the format may not allow everything the image has been created for
    VkImageViewUsageCreateInfo usage_info { VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO };
    usage_info.usage = usage;
    VkImageViewCreateInfo info { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, &usage_info };
    info.image = image;
    info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    info.format = format;
    info.subresourceRange = { aspect, 0, 1, 0, 1 };
    VkImageView view = VK_NULL_HANDLE;
    const VkResult result = m_device->CreateImageView(m_device->handle, &info, nullptr, &view);
    if (result != VK_SUCCESS && !m_warned)
    {
        LOG_ERROR("post: vkCreateImageView failed: %d, format %d", int(result), int(format));
        m_warned = true;
    }
    return result == VK_SUCCESS ? view : VK_NULL_HANDLE;
}

// Not kept for the next frame: the game may destroy the image, and a new one can get the same handle
VkImageView PostProcess::slot_view(Slot& slot, const upscaler::Image& image, VkImageUsageFlags usage)
{
    // From the format, games pass depth with a colour aspect
    const auto view = create_view(image.image, image.format,
                                  has_depth(image.format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, usage);
    if (view)
        slot.views.push_back(view);
    return view;
}

bool PostProcess::ensure_target(Target& target, VkExtent2D size, VkFormat format)
{
    if (target.image && target.format == format && target.size.width == size.width && target.size.height == size.height)
        return true;
    retire(target);
    if (size.width > m_max_size || size.height > m_max_size)
        return false;

    const auto& d = *m_device;
    VkImageCreateInfo info { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = { size.width, size.height, 1 };
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    Target made { .format = format, .size = size };
    VkResult result = d.CreateImage(d.handle, &info, nullptr, &made.image);
    if (result == VK_SUCCESS)
    {
        VkMemoryRequirements requirements;
        d.GetImageMemoryRequirements(d.handle, made.image, &requirements);
        VkMemoryAllocateInfo alloc { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        alloc.allocationSize = requirements.size;
        alloc.memoryTypeIndex = memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT).value_or(0);
        result = d.AllocateMemory(d.handle, &alloc, nullptr, &made.memory);
    }
    if (result == VK_SUCCESS)
        result = d.BindImageMemory(d.handle, made.image, made.memory, 0);
    if (result == VK_SUCCESS)
        made.view = create_view(made.image, format, VK_IMAGE_ASPECT_COLOR_BIT,
                                VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    if (!made.view)
    {
        LOG_ERROR("post: no image of %ux%u, format %d: %d", size.width, size.height, int(format), int(result));
        destroy(made);
        return false;
    }
    target = made;
    return true;
}

void PostProcess::retire(Target& target)
{
    if (!target.image)
        return;
    target.last_use = m_frame.dispatch;
    m_retired.push_back(target);
    target = {};
}

void PostProcess::destroy(const Target& target)
{
    const auto& d = *m_device;
    d.DestroyImageView(d.handle, target.view, nullptr);
    d.DestroyImage(d.handle, target.image, nullptr);
    d.FreeMemory(d.handle, target.memory, nullptr);
}

// FRAME -----------------------------
PostProcess::Slot* PostProcess::acquire_slot(uint64_t dispatch)
{
    const auto& d = *m_device;
    auto it = std::min_element(m_slots.begin(), m_slots.end(),
                               [](const Slot& a, const Slot& b) { return a.dispatch < b.dispatch; });
    if ((it == m_slots.end() || dispatch < it->dispatch + kReleaseDelay) && m_slots.size() < kMaxSlots)
    {
        Slot slot;
        VkDescriptorSetAllocateInfo info { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        info.descriptorPool = m_descriptors;
        info.descriptorSetCount = LayoutCount;
        info.pSetLayouts = m_set_layouts.data();
        if (d.AllocateDescriptorSets(d.handle, &info, slot.sets.data()) != VK_SUCCESS)
            return nullptr;
        m_slots.push_back(std::move(slot));
        it = m_slots.end() - 1;
    }

    auto& slot = *it;
    m_slot = size_t(it - m_slots.begin());
    for (const auto view : slot.views)
        d.DestroyImageView(d.handle, view, nullptr);
    slot.views.clear();
    slot.dispatch = dispatch;
    return &slot;
}

void PostProcess::write_set(const Slot& slot, Pass pass, Layout layout, const void* constants, size_t size,
                            std::initializer_list<VkImageView> inputs, VkImageView output)
{
    const VkDeviceSize offset = (m_slot * PassCount + pass) * kConstantsSize;
    std::memcpy(m_constants_data + offset, constants, size);

    const VkDescriptorBufferInfo buffer { m_constants, offset, size };
    std::array<VkDescriptorImageInfo, 5> images;
    std::array<VkWriteDescriptorSet, 5> writes;
    uint32_t count = 0;
    const auto add = [&](VkDescriptorType type, VkDescriptorImageInfo image) {
        images[count] = image;
        auto& w = writes[count] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        w.dstSet = slot.sets[layout];
        w.dstBinding = count;
        w.descriptorCount = 1;
        w.descriptorType = type;
        w.pImageInfo = &images[count];
        w.pBufferInfo = &buffer; // only read for the uniform buffer
        count++;
    };
    add(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, {});
    for (const auto view : inputs)
        add(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, { VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL });
    add(VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, { VK_NULL_HANDLE, output, VK_IMAGE_LAYOUT_GENERAL });
    if (layout == ScaleLayout)
        add(VK_DESCRIPTOR_TYPE_SAMPLER, { m_sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED });
    m_device->UpdateDescriptorSets(m_device->handle, count, writes.data(), 0, nullptr);
}

bool PostProcess::prepare_scaling(Slot& slot, VkImageView output)
{
    const auto& f = m_frame;
    const size_t shader = scaler_shader(m_settings.scaler, f.target.width, f.display.width);
    const bool fsr1 = shader == ShaderFsr1, upsample = shader == ShaderUpsample;
    const auto pipe = pipeline(shader);
    if (!pipe || !ensure_target(m_targets[Scale], f.target, f.target_format))
        return false;

    const auto input = m_targets[Scale].view;
    if (fsr1)
    {
        const auto constants = easu_constants(f.target, f.display);
        write_set(slot, Scale, ScaleLayout, &constants, sizeof(constants), { input }, output);
    }
    else
    {
        const Constants constants { int(f.target.width), int(f.target.height), int(f.display.width), int(f.display.height) };
        write_set(slot, Scale, ScaleLayout, &constants, sizeof(constants), { input }, output);
    }
    const uint32_t group = fsr1 || upsample ? 16 : 8;
    m_passes[Scale] = { pipe, ScaleLayout, m_targets[Scale].image,
                        { (f.display.width + group - 1) / group, (f.display.height + group - 1) / group },
                        kShaders[shader].name };
    return true;
}

bool PostProcess::prepare_sharpening(Slot& slot, VkImageView output, bool convert)
{
    const auto& f = m_frame;
    // RCAS without strength and motion only copies
    const auto s = convert ? Settings {} : m_settings;
    const float sharpness = convert ? 0.0f : f.sharpness;

    size_t shader = ShaderRcas;
    switch (s.shader)
    {
    case SharpenShader::RCAS: break;
    case SharpenShader::DepthAware: shader = ShaderDaRcas; break;
    case SharpenShader::DepthAwareDAS: shader = ShaderDaDas; break;
    case SharpenShader::BabaNeural: shader = ShaderBaba; break;
    case SharpenShader::OptiSharpen: shader = ShaderOpti + size_t(s.opti_model); break;
    }
    bool depth_aware = shader == ShaderDaRcas || shader == ShaderDaDas;
    VkImageView depth = VK_NULL_HANDLE;
    if (depth_aware && f.depth)
        depth = slot_view(slot, f.depth, VK_IMAGE_USAGE_SAMPLED_BIT);
    // Plain RCAS without depth, or when the shader can't run
    if ((depth_aware && !depth) || !pipeline(shader))
    {
        depth_aware = false;
        shader = ShaderRcas;
    }
    const auto pipe = pipeline(shader);
    // The upscaler writes this one when nothing is scaled
    if (!pipe || !ensure_target(m_targets[Sharpen], f.display, f.scale ? f.output.format : f.target_format))
        return false;
    const auto motion = slot_view(slot, f.motion, VK_IMAGE_USAGE_SAMPLED_BIT);
    if (!motion)
        return false;
    const auto input = m_targets[Sharpen].view;

    // OptiScaler's FillMotionConstants
    const auto fill = [&](auto& c) {
        c.OutputWidth = int(f.display.width);
        c.OutputHeight = int(f.display.height);
        c.MotionWidth = int(f.motion_size.width);
        c.MotionHeight = int(f.motion_size.height);
        c.DisplaySizeMV = c.MotionWidth == c.OutputWidth && c.MotionHeight == c.OutputHeight;
        c.DynamicSharpenEnabled = s.motion_enabled;
        c.MotionSharpness = s.motion_sharpness;
        c.MvScaleX = f.motion_scale[0];
        c.MvScaleY = f.motion_scale[1];
        c.Debug = s.motion_debug;
    };
    if (depth_aware)
    {
        InternalConstantsDA c {};
        fill(c);
        c.Sharpness = sharpness * 2.0f;
        c.Debug = s.motion_debug ? 3 : 0;
        c.MotionThreshold = s.motion_threshold;
        c.MotionScaleLimit = s.motion_scale_limit;
        c.DepthIsReversed = f.depth_inverted;
        c.DepthScale = s.depth_scale.value_or(35.0f); // for depth that isn't linear, which no input has so far
        c.DepthBias = s.depth_bias.value_or(0.001f);
        c.DepthLinearA = f.camera_near * f.camera_far;
        c.DepthLinearB = f.camera_far;
        c.DepthLinearC = f.camera_far - f.camera_near;
        c.DepthWidth = int(f.depth_size.width);
        c.DepthHeight = int(f.depth_size.height);
        c.DepthTextureScale = float(c.DepthWidth) / float(c.OutputWidth);
        c.ClampOutput = s.clamp_output;
        write_set(slot, Sharpen, DepthLayout, &c, sizeof(c), { input, motion, depth }, output);
    }
    else if (shader == ShaderRcas)
    {
        InternalConstants c {};
        fill(c);
        c.Sharpness = sharpness;
        c.Contrast = s.contrast;
        c.Threshold = s.motion_threshold;
        c.ScaleLimit = s.motion_scale_limit;
        write_set(slot, Sharpen, SharpenLayout, &c, sizeof(c), { input, motion }, output);
    }
    else
    {
        InternalConstantsBaba c {};
        fill(c);
        // 0.5 strength is the 1.0 Intensity of the ReShade shader and the trained strength of OptiSharpen
        c.Sharpness = sharpness * 2.0f;
        const bool opti = shader != ShaderBaba;
        c.Model = opti ? s.opti_model == 1 || s.opti_model == 2 : s.baba_model; // B50-E1 and Crisp
        c.ViewMode = opti ? s.opti_view : s.baba_view;
        c.EdgeResponse = opti ? 0.0f : s.baba_edge_response;
        c.TextureStrength = opti ? s.opti_texture : 0.0f;
        c.MotionThreshold = s.motion_threshold;
        c.MotionScaleLimit = s.motion_scale_limit;
        c.ClampOutput = s.clamp_output;
        c.IsHdr = f.hdr;
        write_set(slot, Sharpen, SharpenLayout, &c, sizeof(c), { input, motion }, output);
    }
    m_passes[Sharpen] = { pipe, depth_aware ? DepthLayout : SharpenLayout, m_targets[Sharpen].image,
                          { (f.display.width + 15) / 16, (f.display.height + 15) / 16 },
                          convert ? "Format conversion" : kShaders[shader].name };
    return true;
}

bool PostProcess::prepare_magnifier(Slot& slot, VkImageView output)
{
    const auto& f = m_frame;
    const auto& s = m_settings;
    const auto pipe = pipeline(ShaderMagnifier);
    // Without other passes the upscaler writes this one, and then it can write the output's format
    if (!pipe || !ensure_target(m_targets[Magnify], f.display, f.output.format))
        return false;

    InternalMagnifierParams c {};
    c.ResolutionX = float(f.display.width);
    c.ResolutionY = float(f.display.height);
    if (s.lens_position)
    {
        c.CursorPosX = int((*s.lens_position)[0] * c.ResolutionX / 100);
        c.CursorPosY = int((*s.lens_position)[1] * c.ResolutionY / 100);
    }
    else
    {
        const input::MousePosition mouse = input::mouse_position;
        c.CursorPosX = int(std::lround(mouse.x * c.ResolutionX)); // it was divided by the window's size
        c.CursorPosY = int(std::lround(mouse.y * c.ResolutionY));
        c.OffsetX = s.cursor_offset[0];
        c.OffsetY = s.cursor_offset[1];
    }
    c.Radius = s.lens_size * c.ResolutionY / 100;
    c.ZoomFactor = s.zoom;
    c.BorderThickness = s.lens_border * c.ResolutionY / 100;
    write_set(slot, Magnify, MagnifyLayout, &c, sizeof(c), { m_targets[Magnify].view }, output);
    m_passes[Magnify] = { pipe, MagnifyLayout, m_targets[Magnify].image,
                          { (f.display.width + 15) / 16, (f.display.height + 15) / 16 }, kShaders[ShaderMagnifier].name };
    return true;
}

bool PostProcess::needed(const Settings& settings, const Frame& frame)
{
    return frame.scale || frame.target_format != frame.output.format || wants_sharpening(settings, frame) || wants_magnifier(settings);
}

upscaler::Image PostProcess::begin(const Settings& settings, const Frame& frame)
{
    m_settings = settings;
    m_frame = frame;
    m_passes = {};
    m_sharpens = false;
    std::erase_if(m_retired, [&](const Target& target) {
        if (frame.dispatch < target.last_use + kReleaseDelay)
            return false;
        destroy(target);
        return true;
    });

    // Scaling converts as well, its shaders write any format
    const bool convert = frame.target_format != frame.output.format && !frame.scale;
    const upscaler::Image failed = frame.scale || convert ? upscaler::Image {} : frame.output;
    VkImageView output = VK_NULL_HANDLE;
    if (needed(settings, frame) && m_ready && usable(frame.output.format))
        if (auto* slot = acquire_slot(frame.dispatch))
        {
            output = slot_view(*slot, frame.output, VK_IMAGE_USAGE_STORAGE_BIT);
            // From the last pass to the first, each writes to what the next one reads
            if (output && wants_magnifier(settings) && prepare_magnifier(*slot, output))
                output = m_targets[Magnify].view;
            if (output && wants_sharpening(settings, frame) && prepare_sharpening(*slot, output, false))
            {
                output = m_targets[Sharpen].view;
                m_sharpens = true;
            }
            else if (output && convert && !prepare_sharpening(*slot, output, true))
                output = VK_NULL_HANDLE;
            if (output && frame.scale && !prepare_scaling(*slot, output))
                output = VK_NULL_HANDLE;
        }
    if (!output)
    {
        m_passes = {};
        m_sharpens = false;
    }

    for (size_t pass = 0; pass < PassCount; pass++)
    {
        auto& target = m_targets[pass];
        if (m_passes[pass].pipeline)
        {
            target.last_use = frame.dispatch;
            barrier(target.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        }
        else
        {
            if (m_gpu_times[pass])
                m_gpu_times[pass]->clear();
            if (target.image && frame.dispatch > target.last_use + kUnusedDelay)
                retire(target);
        }
    }

    const auto describe = [&](Pass pass) {
        return m_passes[pass].pipeline ? std::string(m_passes[pass].name) : std::string("off");
    };
    std::string text = "output scaling " + describe(Scale);
    if (m_passes[Scale].pipeline)
        text += " " + std::to_string(frame.target.width) + "x" + std::to_string(frame.target.height) + " -> " +
                std::to_string(frame.display.width) + "x" + std::to_string(frame.display.height);
    text += m_sharpens || !m_passes[Sharpen].pipeline ? ", sharpening " + describe(Sharpen) : ", format conversion";
    if (m_passes[Magnify].pipeline)
        text += ", magnifier";
    if (text != m_logged)
        LOG_INFO("post: %s", text.c_str());
    m_logged = std::move(text);

    if (!output)
        return failed;
    for (const auto pass : { Scale, Sharpen, Magnify })
        if (const auto& target = m_targets[pass]; m_passes[pass].pipeline)
            return { target.image, target.format, VK_IMAGE_ASPECT_COLOR_BIT, target.size };
    return frame.output;
}

void PostProcess::barrier(VkImage image, VkImageLayout from, VkImageLayout to)
{
    // The upscaler wrote it, or the previous frame still reads it. The provider may do that with any kind of command
    VkImageMemoryBarrier b { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.srcAccessMask = from == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = to == VK_IMAGE_LAYOUT_GENERAL ? VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT
                                                    : VK_ACCESS_SHADER_READ_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    m_device->CmdPipelineBarrier(m_frame.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                 to == VK_IMAGE_LAYOUT_GENERAL ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT
                                                               : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &b);
}

void PostProcess::run()
{
    const auto& d = *m_device;
    const auto cmd = m_frame.cmd;
    for (size_t i = 0; i < PassCount; i++)
    {
        const auto& pass = m_passes[i];
        if (!pass.pipeline)
            continue;
        const auto& slot = m_slots[m_slot];
        barrier(pass.input, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        m_gpu_times[i]->start(cmd);
        d.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pass.pipeline);
        d.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_layouts[pass.layout], 0, 1, &slot.sets[pass.layout], 0,
                                nullptr);
        d.CmdDispatch(cmd, pass.groups[0], pass.groups[1], 1);
        m_gpu_times[i]->end(cmd, i == Scale ? "Output Scaling" : pass.name);
    }
}

std::vector<upscaler::ShaderTime> PostProcess::times()
{
    std::vector<upscaler::ShaderTime> times;
    for (const auto pass : { Sharpen, Scale, Magnify }) // OptiScaler's order in the menu
        if (const auto time = m_gpu_times[pass] ? m_gpu_times[pass]->read() : GpuTime::Time {}; time.milliseconds > 0.0f)
            times.push_back({ time.name, time.milliseconds, pass == Magnify });
    return times;
}
} // namespace ns::post
