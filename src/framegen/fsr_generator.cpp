#include "framegen/fsr_generator.hpp"
#include "core/config.hpp"
#include "core/log.hpp"
#include "layer/device_features.hpp"
#include "upscalers/built_in_fsr.hpp"

#define __declspec(x) // the functions are only used through built_in_function()
#include <fidelityfx-fsr3/api/include/vk/ffx_api_vk.h>
#include <fidelityfx-fsr3/framegeneration/include/ffx_framegeneration.h>
#undef __declspec

#include <algorithm>
#include <chrono>
#include <numbers>
#include <utility>

namespace ns::framegen
{
namespace
{
struct Functions
{
    PfnFfxCreateContext CreateContext = reinterpret_cast<PfnFfxCreateContext>(ffx::built_in_function("ffxCreateContext"));
    PfnFfxDestroyContext DestroyContext = reinterpret_cast<PfnFfxDestroyContext>(ffx::built_in_function("ffxDestroyContext"));
    PfnFfxConfigure Configure = reinterpret_cast<PfnFfxConfigure>(ffx::built_in_function("ffxConfigure"));
    PfnFfxQuery Query = reinterpret_cast<PfnFfxQuery>(ffx::built_in_function("ffxQuery"));
    PfnFfxDispatch Dispatch = reinterpret_cast<PfnFfxDispatch>(ffx::built_in_function("ffxDispatch"));
};
const Functions& api()
{
    static const Functions functions;
    return functions;
}

uint32_t surface_format(VkFormat format) // 0 for those it doesn't know
{
    switch (format)
    {
    case VK_FORMAT_R8G8B8A8_UNORM: return FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_UNORM: return FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return FFX_API_SURFACE_FORMAT_R10G10B10A2_UNORM;
    case VK_FORMAT_R16G16B16A16_SFLOAT: return FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT;
    case VK_FORMAT_R32_SFLOAT: return FFX_API_SURFACE_FORMAT_R32_FLOAT;
    case VK_FORMAT_R16G16_SFLOAT: return FFX_API_SURFACE_FORMAT_R16G16_FLOAT;
    default: return FFX_API_SURFACE_FORMAT_UNKNOWN;
    }
}

FfxApiResource resource(const Image& image, VkExtent2D size, FfxApiResourceUsage usage, FfxApiResourceState state)
{
    FfxApiResource r {};
    r.resource = image.image;
    r.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
    r.description.format = surface_format(image.format);
    r.description.width = size.width;
    r.description.height = size.height;
    r.description.depth = r.description.mipCount = 1;
    r.description.usage = usage;
    r.state = state;
    return r;
}

FfxApiResource read(const Image& image, VkExtent2D size) { return resource(image, size, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ); }

class FsrGenerator : public Generator
{
  public:
    FsrGenerator(ffxContext context, const Target& target) : m_context(context), m_target(target) {}
    ~FsrGenerator() override { api().DestroyContext(&m_context, nullptr); }
    uint32_t max_generated() const override { return 1; }
    std::string error() const override { return m_error; }

    Result generate(const GenerateInfo& info) override
    {
        const auto& data = *info.data;
        const auto& c = config();
        const auto now = std::chrono::steady_clock::now();
        const float frame_time = std::clamp(std::chrono::duration<float, std::milli>(now - std::exchange(m_last, now)).count(), 1.0f, 100.0f);

        // For each frame: one that wasn't configured counts as a cut
        ffxConfigureDescFrameGeneration configure {};
        configure.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
        configure.frameGenerationEnabled = true;
        configure.flags = FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY; // it has none, the frames go to ours
        constexpr uint32_t debug[] = { FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_VIEW, FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_RESET_INDICATORS,
                                       FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_TEAR_LINES };
        static_assert(std::size(debug) == std::size(fsr_options));
        for (uint32_t i = 0; i < std::size(debug); i++)
            configure.flags |= m_target.options & (1u << i) ? debug[i] : 0;
        configure.frameID = info.frame;

        ffxDispatchDescFrameGenerationPrepareV2 prepare {};
        prepare.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
        prepare.frameID = info.frame;
        prepare.commandList = info.cmd;
        prepare.renderSize = { data.depth_size.width, data.depth_size.height };
        prepare.jitterOffset = { data.jitter[0], data.jitter[1] };
        prepare.motionVectorScale = { data.motion_scale[0], data.motion_scale[1] };
        prepare.frameTimeDelta = frame_time;
        prepare.reset = data.reset;
        // As OptiScaler: the menu's values when the input has none
        const bool camera = c.FsrUseFsrInputValues.value_or_default() && data.camera_near > 0.0f && data.camera_far > 0.0f;
        prepare.cameraNear = camera ? data.camera_near : c.FsrCameraNear.value_or_default();
        prepare.cameraFar = std::min(camera ? data.camera_far : c.FsrCameraFar.value_or_default(), 1e9f);
        prepare.cameraFovAngleVertical = camera && data.camera_fov > 0.0f
                                             ? data.camera_fov
                                             : std::clamp(c.FsrVerticalFov.value_or_default(), 1.0f, 179.0f) * std::numbers::pi_v<float> / 180.0f;
        prepare.viewSpaceToMetersFactor = 1.0f;
        prepare.depth = read(data.depth, data.depth.size);
        prepare.motionVectors = read(data.motion, data.motion_size); // the used part, it takes the scale from that

        ffxDispatchDescFrameGenerationSkipFlag skip {};
        skip.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_SKIP_FLAG;
        skip.flag.resource = info.skip_flag;
        skip.flag.description.type = FFX_API_RESOURCE_TYPE_BUFFER;
        skip.flag.description.size = skip.flag.description.stride = sizeof(uint32_t);
        skip.flag.description.usage = FFX_API_RESOURCE_USAGE_UAV;
        skip.flag.state = FFX_API_RESOURCE_STATE_COPY_DEST;
        ffxDispatchDescFrameGeneration dispatch {};
        dispatch.header = { FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION, &skip.header };
        dispatch.commandList = info.cmd;
        dispatch.presentColor = read(info.backbuffer, info.backbuffer.size);
        dispatch.outputs[0] = resource(info.outputs[0], info.outputs[0].size, FFX_API_RESOURCE_USAGE_UAV, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
        dispatch.numGeneratedFrames = 1;
        dispatch.reset = data.reset;
        dispatch.backbufferTransferFunction = m_target.color_space == VK_COLOR_SPACE_HDR10_ST2084_EXT           ? FFX_API_BACKBUFFER_TRANSFER_FUNCTION_PQ
                                              : m_target.color_space == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT ? FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SCRGB
                                                                                                                : FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
        dispatch.minMaxLuminance[1] = 1000.0f; // nits, only for finding motion in HDR images
        dispatch.frameID = info.frame;

        if (!run("ffxConfigure", api().Configure(&m_context, &configure.header)) || !run("ffxDispatch (prepare)", api().Dispatch(&m_context, &prepare.header)) ||
            !run("ffxDispatch", api().Dispatch(&m_context, &dispatch.header)))
            return Result::Failed;
        m_error.clear();
        return data.reset ? Result::Skipped : Result::Generated; // after a cut that only the GPU finds it sets the flag
    }

  private:
    bool run(const char* what, ffxReturnCode_t result)
    {
        if (result != FFX_API_RETURN_OK)
            m_error = std::string(what) + " failed: " + std::to_string(result);
        return result == FFX_API_RETURN_OK;
    }

    ffxContext m_context;
    Target m_target;
    std::chrono::steady_clock::time_point m_last {};
    std::string m_error;
};
} // namespace

std::string fsr_problem(const DeviceData& device)
{
    const auto* set = device.find_set(feature_users::framegen.name, kFsrFramegenSet);
    if (!device.fsr31_ready || !set || !set->missing.empty())
        return "This GPU or driver can't run it" + (set && !set->missing.empty() ? ", missing: " + set->missing : std::string());
    return "";
}

std::unique_ptr<Generator> create_fsr_generator(std::shared_ptr<DeviceData> device, const Target& target, std::string& error)
{
    if (!surface_format(target.format))
    {
        error = "it doesn't know the format of the game's images, " + std::to_string(int(target.format));
        return nullptr;
    }
    const auto& inputs = target.inputs;
    if (std::min({ target.size.width, target.size.height, inputs.max_render.width, inputs.max_render.height }) < 64)
    {
        error = "the image is too small";
        return nullptr;
    }

    ffxCreateContextDescEnabledFeaturesVK features {};
    features.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_ENABLED_FEATURES_VK;
    features.shaderFloat16 = device->fsr31_fp16;
    ffxCreateBackendVKDesc backend {};
    backend.header = { FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK, &features.header };
    backend.deviceContext = { device->handle, device->physical_device, device->GetDeviceProcAddr };
    ffxCreateContextDescFrameGeneration desc {};
    desc.header = { FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION, &backend.header };
    desc.flags = (inputs.display_motion ? FFX_FRAMEGENERATION_ENABLE_DISPLAY_RESOLUTION_MOTION_VECTORS : 0) |
                 (inputs.jittered_motion ? FFX_FRAMEGENERATION_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION : 0) |
                 (inputs.depth_inverted ? FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED : 0) |
                 (target.color_space != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR ? FFX_FRAMEGENERATION_ENABLE_HIGH_DYNAMIC_RANGE : 0);
    desc.displaySize = { target.size.width, target.size.height };
    desc.maxRenderSize = { inputs.max_render.width, inputs.max_render.height };
    desc.backBufferFormat = surface_format(target.format);
    ffxContext context = nullptr;
    if (const auto result = api().CreateContext(&context, &desc.header, nullptr); result != FFX_API_RETURN_OK)
    {
        error = "ffxCreateContext failed: " + std::to_string(result);
        return nullptr;
    }
    FfxApiEffectMemoryUsage memory {};
    ffxQueryDescFrameGenerationGetGPUMemoryUsage query {};
    query.header.type = FFX_API_QUERY_DESC_TYPE_FRAMEGENERATION_GPU_MEMORY_USAGE;
    query.gpuMemoryUsageFrameGeneration = &memory;
    if (api().Query(&context, &query.header) == FFX_API_RETURN_OK)
        LOG_INFO("fsr fg: up to %ux%u, flags %x, %.1f MB", inputs.max_render.width, inputs.max_render.height, desc.flags, double(memory.totalUsageInBytes) / 1e6);
    return std::make_unique<FsrGenerator>(context, target);
}
} // namespace ns::framegen
