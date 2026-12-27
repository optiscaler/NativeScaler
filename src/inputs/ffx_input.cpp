// Answers the FidelityFX API for the program, after OptiScaler's inputs/FfxApi_Vk.cpp: upscale contexts become features of
// upscaler.cpp, everything else goes to the program's own library, or to our provider when it has none.

#include "inputs/ffx_input.hpp"
#include "core/config.hpp"
#include "core/log.hpp"
#include "layer/vk_dispatch.hpp"
#include "upscalers/upscaler.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace ns::ffx_input
{
namespace
{
constexpr uint32_t kEffectMask = FFX_API_EFFECT_MASK;

struct Context
{
    std::shared_ptr<upscaler::Feature> feature;
    std::shared_ptr<DeviceData> device;
    ffxApiMessage message = nullptr;
    VkExtent2D max_output {};
    bool reported = false; // the current error, to the program
};

std::mutex g_mutex;
std::unordered_map<ffxContext, std::shared_ptr<Context>> g_contexts;
std::unordered_map<ffxContext, const ffx::Provider*> g_forwarded; // created by another library, which gets their calls

std::shared_ptr<Context> find(const ffxContext* context)
{
    if (!context || !*context)
        return nullptr;
    std::lock_guard lock(g_mutex);
    const auto it = g_contexts.find(*context);
    return it != g_contexts.end() ? it->second : nullptr;
}

const ffx::Provider* other_library()
{
    const auto* library = program_library();
    return library ? library : ffx::provider();
}

// Null for a context nobody knows, handing that to a library would crash
const ffx::Provider* owner(const ffxContext* context)
{
    if (!context || !*context)
        return other_library();
    {
        std::lock_guard lock(g_mutex);
        if (const auto it = g_forwarded.find(*context); it != g_forwarded.end())
            return it->second;
    }
    return program_library(); // created with functions the program looked up before we were there
}

void report(Context& context, const std::string& text)
{
    if (context.reported || !context.message)
        return;
    context.reported = true;
    context.message(FFX_API_MESSAGE_TYPE_ERROR, std::wstring(text.begin(), text.end()).c_str());
}

// GPU -----------------------------
// The provider calls libvulkan and needs the handle a game has. A program that is a Vulkan layer itself has the one the
// loader hands to layers, with which libvulkan aborts.
VkPhysicalDevice application_gpu(const DeviceData& device, VkPhysicalDevice given)
{
    void* vulkan = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_NOLOAD);
    if (!vulkan)
        return given;
    const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(dlsym(vulkan, "vkEnumeratePhysicalDevices"));
    const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(dlsym(vulkan, "vkGetPhysicalDeviceProperties2"));
    dlclose(vulkan);
    if (!enumerate || !properties || !device.instance->GetPhysicalDeviceProperties2)
        return given;

    uint32_t count = 0;
    enumerate(device.instance->handle, &count, nullptr);
    std::vector<VkPhysicalDevice> gpus(count);
    enumerate(device.instance->handle, &count, gpus.data());
    gpus.resize(count);
    if (std::find(gpus.begin(), gpus.end(), given) != gpus.end())
        return given;

    const auto uuid = [](auto function, VkPhysicalDevice gpu) {
        VkPhysicalDeviceIDProperties id { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
        VkPhysicalDeviceProperties2 props { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id };
        function(gpu, &props);
        return std::to_array(id.deviceUUID);
    };
    const auto wanted = uuid(device.instance->GetPhysicalDeviceProperties2, device.physical_device);
    for (const auto gpu : gpus)
        if (uuid(properties, gpu) == wanted)
        {
            LOG_INFO("ffx input: the program has a layer's VkPhysicalDevice, using the application's");
            return gpu;
        }
    return given;
}

// RESOURCES -----------------------------
VkFormat vk_format(const FfxApiResourceDescription& d, bool motion)
{
    const bool depth = d.usage & FFX_API_RESOURCE_USAGE_DEPTHTARGET, stencil = d.usage & FFX_API_RESOURCE_USAGE_STENCILTARGET;
    switch (d.format)
    {
    case FFX_API_SURFACE_FORMAT_R32G32B32A32_TYPELESS:
    case FFX_API_SURFACE_FORMAT_R32G32B32A32_FLOAT: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case FFX_API_SURFACE_FORMAT_R32G32B32A32_UINT: return VK_FORMAT_R32G32B32A32_UINT;
    case FFX_API_SURFACE_FORMAT_R32G32B32_FLOAT: return VK_FORMAT_R32G32B32_SFLOAT;
    case FFX_API_SURFACE_FORMAT_R16G16B16A16_TYPELESS:
    case FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case FFX_API_SURFACE_FORMAT_R32G32_TYPELESS:
    case FFX_API_SURFACE_FORMAT_R32G32_FLOAT: return VK_FORMAT_R32G32_SFLOAT;
    case FFX_API_SURFACE_FORMAT_R32_UINT: return VK_FORMAT_R32_UINT;
    // There are no 16 bit normalized formats with two channels, these stand in for them, see ffx::surface_format
    case FFX_API_SURFACE_FORMAT_R8G8B8A8_SNORM: return motion ? VK_FORMAT_R16G16_SNORM : VK_FORMAT_R8G8B8A8_SNORM;
    case FFX_API_SURFACE_FORMAT_R8G8B8A8_TYPELESS:
    case FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM: return motion ? VK_FORMAT_R16G16_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
    case FFX_API_SURFACE_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_SRGB;
    case FFX_API_SURFACE_FORMAT_B8G8R8A8_TYPELESS:
    case FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
    case FFX_API_SURFACE_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_SRGB;
    case FFX_API_SURFACE_FORMAT_R11G11B10_FLOAT: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case FFX_API_SURFACE_FORMAT_R10G10B10A2_TYPELESS:
    case FFX_API_SURFACE_FORMAT_R10G10B10A2_UNORM: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case FFX_API_SURFACE_FORMAT_R9G9B9E5_SHAREDEXP: return VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
    case FFX_API_SURFACE_FORMAT_R16G16_TYPELESS:
    case FFX_API_SURFACE_FORMAT_R16G16_FLOAT: return VK_FORMAT_R16G16_SFLOAT;
    case FFX_API_SURFACE_FORMAT_R16G16_UINT: return VK_FORMAT_R16G16_UINT;
    case FFX_API_SURFACE_FORMAT_R16G16_SINT: return VK_FORMAT_R16G16_SINT;
    case FFX_API_SURFACE_FORMAT_R16_TYPELESS:
    case FFX_API_SURFACE_FORMAT_R16_FLOAT: return VK_FORMAT_R16_SFLOAT;
    case FFX_API_SURFACE_FORMAT_R16_UINT: return VK_FORMAT_R16_UINT;
    case FFX_API_SURFACE_FORMAT_R16_UNORM: return depth ? VK_FORMAT_D16_UNORM : VK_FORMAT_R16_UNORM;
    case FFX_API_SURFACE_FORMAT_R16_SNORM: return VK_FORMAT_R16_SNORM;
    case FFX_API_SURFACE_FORMAT_R8_TYPELESS:
    case FFX_API_SURFACE_FORMAT_R8_UNORM: return VK_FORMAT_R8_UNORM;
    case FFX_API_SURFACE_FORMAT_R8_UINT: return VK_FORMAT_R8_UINT;
    case FFX_API_SURFACE_FORMAT_R8G8_TYPELESS:
    case FFX_API_SURFACE_FORMAT_R8G8_UNORM: return VK_FORMAT_R8G8_UNORM;
    case FFX_API_SURFACE_FORMAT_R8G8_UINT: return VK_FORMAT_R8G8_UINT;
    case FFX_API_SURFACE_FORMAT_R32_TYPELESS:
    case FFX_API_SURFACE_FORMAT_R32_FLOAT:
        return stencil ? VK_FORMAT_D32_SFLOAT_S8_UINT : depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_R32_SFLOAT;
    default: return VK_FORMAT_UNDEFINED;
    }
}

// As AMD's Vulkan backend reads the states
VkImageLayout layout(uint32_t state)
{
    switch (state)
    {
    case FFX_API_RESOURCE_STATE_COMMON:
    case FFX_API_RESOURCE_STATE_GENERIC_READ:
    case FFX_API_RESOURCE_STATE_UNORDERED_ACCESS: return VK_IMAGE_LAYOUT_GENERAL;
    case FFX_API_RESOURCE_STATE_COMPUTE_READ:
    case FFX_API_RESOURCE_STATE_PIXEL_READ:
    case FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ: return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    case FFX_API_RESOURCE_STATE_COPY_SRC: return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    case FFX_API_RESOURCE_STATE_COPY_DEST: return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    case FFX_API_RESOURCE_STATE_PRESENT: return VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    case FFX_API_RESOURCE_STATE_RENDER_TARGET: return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    case FFX_API_RESOURCE_STATE_DEPTH_ATTACHMENT: return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    default: return VK_IMAGE_LAYOUT_UNDEFINED;
    }
}

// The images of one dispatch, and the barriers to and from the layouts upscaler::Image promises
class Resources
{
  public:
    // False with the reason in error when it can't be passed on
    bool add(const char* name, const FfxApiResource& r, upscaler::Image& out, bool written = false)
    {
        if (!r.resource)
            return true;
        const auto& d = r.description;
        const auto fail = [&](const char* what, uint32_t value) {
            error = std::string(name) + ": " + what + " " + std::to_string(value) + " isn't supported";
            return false;
        };
        if (d.type != FFX_API_RESOURCE_TYPE_TEXTURE2D)
            return fail("resource type", d.type);
        out.image = reinterpret_cast<VkImage>(r.resource);
        out.format = vk_format(d, std::strcmp(name, "motionVectors") == 0);
        out.api_format = d.format;
        out.size = { d.width, d.height };
        const bool depth = d.usage & (FFX_API_RESOURCE_USAGE_DEPTHTARGET | FFX_API_RESOURCE_USAGE_STENCILTARGET);
        out.aspect = depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        if (out.format == VK_FORMAT_UNDEFINED)
            return fail("format", d.format);

        const auto from = layout(r.state);
        const auto to = written ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        if (from == VK_IMAGE_LAYOUT_UNDEFINED)
            return fail("state", r.state);
        for (const auto& [image, other] : m_images) // the same mask twice, for example
            if (image == out.image)
                return other == from ? true : fail("a second state of the same image,", r.state);
        m_images.emplace_back(out.image, from);
        if (from == to)
            return true;

        VkImageMemoryBarrier b { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | (written ? VK_ACCESS_SHADER_WRITE_BIT : 0);
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = out.image;
        b.subresourceRange = { out.aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
        if (d.usage & FFX_API_RESOURCE_USAGE_STENCILTARGET)
            b.subresourceRange.aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;
        m_barriers.push_back(b);
        return true;
    }

    void acquire(const DeviceData& device, VkCommandBuffer cmd) const
    {
        if (!m_barriers.empty())
            device.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0,
                                      nullptr, 0, nullptr, uint32_t(m_barriers.size()), m_barriers.data());
    }
    void restore(const DeviceData& device, VkCommandBuffer cmd)
    {
        for (auto& b : m_barriers)
        {
            std::swap(b.oldLayout, b.newLayout);
            b.srcAccessMask = b.dstAccessMask & VK_ACCESS_SHADER_WRITE_BIT;
            b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        }
        if (!m_barriers.empty())
            device.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0,
                                      nullptr, 0, nullptr, uint32_t(m_barriers.size()), m_barriers.data());
    }

    std::string error;

  private:
    std::vector<std::pair<VkImage, VkImageLayout>> m_images;
    std::vector<VkImageMemoryBarrier> m_barriers;
};

// CONTEXTS -----------------------------
template <typename T> const T* find_desc(const ffxApiHeader* header, ffxStructType_t type)
{
    for (; header; header = header->pNext)
        if (header->type == type)
            return reinterpret_cast<const T*>(header);
    return nullptr;
}

ffxReturnCode_t create(ffxContext* context, ffxApiHeader* desc, const ffxAllocationCallbacks* callbacks)
{
    if (!context || !desc)
        return FFX_API_RETURN_ERROR_PARAMETER;
    *context = nullptr;

    const auto* upscale = find_desc<ffxCreateContextDescUpscale>(desc, FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE);
    const auto* backend = find_desc<FfxCreateBackendVkDesc>(desc, kFfxCreateBackendVk2);
    if (!backend)
        backend = find_desc<FfxCreateBackendVkDesc>(desc, kFfxCreateBackendVk);
    if (upscale && (!backend || !backend->device || !backend->physicalDevice))
        return FFX_API_RETURN_ERROR_PARAMETER;

    auto device = upscale ? find_device(backend->device) : nullptr;
    if (!device)
    {
        // Not ours, that one only works with devices the layer knows
        const auto* library = program_library();
        if (!library)
            library = ffx::fsr4_provider();
        if (!library)
            return FFX_API_RETURN_NO_PROVIDER;
        const auto result = library->CreateContext(context, desc, callbacks);
        LOG_INFO("ffx input: context of type %llx %s, created by %s: %s", static_cast<unsigned long long>(desc->type),
                 upscale ? "for a device the layer doesn't know" : "isn't an upscaler", library->path.c_str(),
                 ffx::result_name(result));
        if (result == FFX_API_RETURN_OK && *context)
        {
            std::lock_guard lock(g_mutex);
            g_forwarded[*context] = library;
        }
        return result;
    }

    upscaler::CreateInfo info;
    info.input = "FFX";
    info.render = { upscale->maxRenderSize.width, upscale->maxRenderSize.height };
    info.output = { upscale->maxUpscaleSize.width, upscale->maxUpscaleSize.height };
    info.hdr = upscale->flags & FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE;
    info.low_res_motion = !(upscale->flags & FFX_UPSCALE_ENABLE_DISPLAY_RESOLUTION_MOTION_VECTORS);
    info.jittered_motion = upscale->flags & FFX_UPSCALE_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION;
    info.depth_inverted = upscale->flags & FFX_UPSCALE_ENABLE_DEPTH_INVERTED;
    info.auto_exposure = upscale->flags & FFX_UPSCALE_ENABLE_AUTO_EXPOSURE;
    info.flags = upscale->flags & ~uint32_t(FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE |
                                            FFX_UPSCALE_ENABLE_DISPLAY_RESOLUTION_MOTION_VECTORS |
                                            FFX_UPSCALE_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION |
                                            FFX_UPSCALE_ENABLE_DEPTH_INVERTED | FFX_UPSCALE_ENABLE_AUTO_EXPOSURE);
    LOG_INFO("ffx input: create upscaler, up to %ux%u -> %ux%u, flags %x", info.render.width, info.render.height,
             info.output.width, info.output.height, upscale->flags);
    if (const auto* version = find_desc<ffxOverrideVersion>(desc, FFX_API_DESC_TYPE_OVERRIDE_VERSION))
        LOG_INFO("ffx input: the program asks for version %llx, the menu's choice is used",
                 static_cast<unsigned long long>(version->versionId)); // as in OptiScaler
    if (!info.render.width || !info.render.height || !info.output.width || !info.output.height)
        return FFX_API_RETURN_ERROR_PARAMETER;

    auto entry = std::make_shared<Context>();
    entry->device = device;
    entry->message = upscale->fpMessage;
    entry->max_output = info.output;
    entry->feature = upscaler::create(device, application_gpu(*device, backend->physicalDevice), info);
    if (!entry->feature)
    {
        report(*entry, "NativeScaler: " + upscaler::last_error());
        return FFX_API_RETURN_ERROR_RUNTIME_ERROR;
    }
    std::lock_guard lock(g_mutex);
    *context = entry.get();
    g_contexts[*context] = std::move(entry);
    return FFX_API_RETURN_OK;
}

ffxReturnCode_t upscale(Context& context, const ffxDispatchDescUpscale& d)
{
    const auto fail = [&](const std::string& text) {
        if (!context.reported)
            LOG_ERROR("ffx input: %s", text.c_str());
        report(context, "NativeScaler: " + text);
        context.reported = true;
        return FFX_API_RETURN_ERROR_PARAMETER;
    };
    upscaler::DispatchInfo info;
    info.cmd = static_cast<VkCommandBuffer>(d.commandList);
    info.render = { d.renderSize.width, d.renderSize.height };
    info.upscale = { d.upscaleSize.width, d.upscaleSize.height };
    if (!info.cmd)
        return fail("no command list");
    if (!info.render.width || !info.render.height)
        return fail("no render size");
    if (info.upscale.width > context.max_output.width || info.upscale.height > context.max_output.height)
        return fail("the upscale size is larger than the context's");

    Resources resources;
    if (!resources.add("color", d.color, info.color) || !resources.add("depth", d.depth, info.depth) ||
        !resources.add("motionVectors", d.motionVectors, info.motion) ||
        !resources.add("exposure", d.exposure, info.exposure) || !resources.add("reactive", d.reactive, info.reactive) ||
        !resources.add("transparencyAndComposition", d.transparencyAndComposition, info.mask) ||
        !resources.add("output", d.output, info.output, true))
        return fail(resources.error);
    if (!info.color || !info.motion || !info.output)
        return fail("color, motion vectors or output are missing");

    info.jitter[0] = d.jitterOffset.x;
    info.jitter[1] = d.jitterOffset.y;
    info.motion_scale[0] = d.motionVectorScale.x;
    info.motion_scale[1] = d.motionVectorScale.y;
    info.sharpness = d.enableSharpening ? d.sharpness : 0.0f;
    info.pre_exposure = d.preExposure;
    info.frame_time = d.frameTimeDelta;
    info.camera_near = d.cameraNear;
    info.camera_far = d.cameraFar;
    info.camera_fov = d.cameraFovAngleVertical;
    info.view_to_meters = d.viewSpaceToMetersFactor;
    info.reset = d.reset;
    info.flags = d.flags;
    info.bias_mask = false;

    resources.acquire(*context.device, info.cmd);
    const bool ok = upscaler::dispatch(*context.feature, info);
    resources.restore(*context.device, info.cmd);
    if (ok)
    {
        context.reported = false;
        return FFX_API_RETURN_OK;
    }
    const auto failure = upscaler::failure(*context.feature);
    report(context, "NativeScaler: " + failure.text);
    return failure.code;
}

// QUERIES -----------------------------
// As FFX's quality modes, 0 for others
float quality_ratio(uint32_t mode)
{
    static constexpr struct { float ratio; int ngx; } modes[] = { { 1.0f, 5 }, { 1.5f, 2 }, { 1.7f, 1 }, { 2.0f, 0 }, { 3.0f, 3 } };
    if (mode >= std::size(modes))
        return 0.0f;
    const float override_ratio = upscaler::ratio_override(modes[mode].ngx);
    return override_ratio > 0.0f ? override_ratio : modes[mode].ratio;
}

ffxReturnCode_t get_versions(const ffxQueryDescGetVersions& q)
{
    if (!q.outputCount)
        return FFX_API_RETURN_ERROR_PARAMETER;
    std::vector<ffx::Version> versions; // of every provider, in the order of the menu's list. The names stay where they are
    std::vector<const char*> names;
    for (const auto* provider : { ffx::fsr4_provider(), ffx::built_in_provider() })
        for (size_t i = 0; provider && i < provider->versions.size(); i++)
        {
            versions.push_back(provider->versions[i]);
            names.push_back(provider->versions[i].name.c_str());
        }
    if (*q.outputCount == 0 || (!q.versionIds && !q.versionNames))
    {
        *q.outputCount = versions.size();
        return FFX_API_RETURN_OK;
    }
    const uint64_t count = std::min<uint64_t>(*q.outputCount, versions.size());
    for (uint64_t i = 0; i < count; i++)
    {
        if (q.versionIds)
            q.versionIds[i] = versions[i].id;
        if (q.versionNames)
            q.versionNames[i] = names[i];
    }
    *q.outputCount = count;
    return FFX_API_RETURN_OK;
}

float halton(int32_t index, int32_t base)
{
    float f = 1.0f, result = 0.0f;
    for (; index > 0; index /= base)
    {
        f /= float(base);
        result += f * float(index % base);
    }
    return result;
}

// fsr4-vk doesn't tell. The same estimate as for NGX
ffxReturnCode_t estimate_memory(FfxApiEffectMemoryUsage* out, uint64_t width, uint64_t height)
{
    if (!out)
        return FFX_API_RETURN_ERROR_PARAMETER;
    *out = { width * height * 31, 0 };
    return FFX_API_RETURN_OK;
}

ffxReturnCode_t query(ffxContext* handle, ffxApiHeader* desc)
{
    if (!desc)
        return FFX_API_RETURN_ERROR_PARAMETER;
    const auto context = find(handle);

    switch (desc->type)
    {
    case FFX_API_QUERY_DESC_TYPE_GET_VERSIONS:
    {
        const auto& q = *reinterpret_cast<const ffxQueryDescGetVersions*>(desc);
        if ((q.createDescType & kEffectMask) == FFX_API_EFFECT_ID_UPSCALE)
            return get_versions(q);
        break;
    }
    case FFX_API_QUERY_DESC_TYPE_UPSCALE_GETRENDERRESOLUTIONFROMQUALITYMODE:
    {
        const auto& q = *reinterpret_cast<const ffxQueryDescUpscaleGetRenderResolutionFromQualityMode*>(desc);
        const float ratio = quality_ratio(q.qualityMode);
        if (!(ratio > 0.0f))
            return FFX_API_RETURN_ERROR_PARAMETER;
        if (q.pOutRenderWidth)
            *q.pOutRenderWidth = uint32_t(float(q.displayWidth) / ratio);
        if (q.pOutRenderHeight)
            *q.pOutRenderHeight = uint32_t(float(q.displayHeight) / ratio);
        return FFX_API_RETURN_OK;
    }
    case FFX_API_QUERY_DESC_TYPE_UPSCALE_GETUPSCALERATIOFROMQUALITYMODE:
    {
        const auto& q = *reinterpret_cast<const ffxQueryDescUpscaleGetUpscaleRatioFromQualityMode*>(desc);
        const float ratio = quality_ratio(q.qualityMode);
        if (!(ratio > 0.0f) || !q.pOutUpscaleRatio)
            return FFX_API_RETURN_ERROR_PARAMETER;
        *q.pOutUpscaleRatio = ratio;
        return FFX_API_RETURN_OK;
    }
    case FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTERPHASECOUNT:
    {
        // OptiScaler takes the sizes of the running upscaler, for its output scaling. With several contexts, or before a
        // change of the size, those can be the wrong ones
        const auto& q = *reinterpret_cast<const ffxQueryDescUpscaleGetJitterPhaseCount*>(desc);
        if (!q.renderWidth || !q.pOutPhaseCount)
            return FFX_API_RETURN_ERROR_PARAMETER;
        const float ratio = float(q.displayWidth) / float(q.renderWidth) * upscaler::output_scaling_ratio();
        *q.pOutPhaseCount = int32_t(std::ceil(ratio * ratio * 8.0f));
        return FFX_API_RETURN_OK;
    }
    case FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTEROFFSET:
    {
        const auto& q = *reinterpret_cast<const ffxQueryDescUpscaleGetJitterOffset*>(desc);
        const bool valid = q.phaseCount > 0 && q.index >= 0;
        if (q.pOutX)
            *q.pOutX = valid ? halton(q.index % q.phaseCount + 1, 2) - 0.5f : 0.0f;
        if (q.pOutY)
            *q.pOutY = valid ? halton(q.index % q.phaseCount + 1, 3) - 0.5f : 0.0f;
        return FFX_API_RETURN_OK;
    }
    case FFX_API_QUERY_DESC_TYPE_UPSCALE_GPU_MEMORY_USAGE:
        if (context)
        {
            const auto result = upscaler::query(*context->feature, desc);
            if (result == FFX_API_RETURN_OK)
                return result;
            return estimate_memory(reinterpret_cast<ffxQueryDescUpscaleGetGPUMemoryUsage*>(desc)->gpuMemoryUsageUpscaler,
                                   context->max_output.width, context->max_output.height);
        }
        break;
    case FFX_API_QUERY_DESC_TYPE_UPSCALE_GPU_MEMORY_USAGE_V2:
    {
        const auto& q = *reinterpret_cast<const ffxQueryDescUpscaleGetGPUMemoryUsageV2*>(desc);
        if (const auto* library = ffx::fsr4_provider(); library && library->Query(nullptr, desc) == FFX_API_RETURN_OK)
            return FFX_API_RETURN_OK;
        return estimate_memory(q.gpuMemoryUsageUpscaler, q.maxUpscaleSize.width, q.maxUpscaleSize.height);
    }
    default: break;
    }

    // The provider's version, its required resources and what else it may know
    if (context)
        return upscaler::query(*context->feature, desc);
    const auto* library = owner(handle);
    return library ? library->Query(handle, desc) : ffxReturnCode_t(FFX_API_RETURN_ERROR_PARAMETER);
}
} // namespace
} // namespace ns::ffx_input

// ENTRY POINTS -----------------------------
#define NS_EXPORT extern "C" __attribute__((visibility("default")))
using namespace ns;

NS_EXPORT ffxReturnCode_t ffxCreateContext(ffxContext* context, ffxCreateContextDescHeader* desc,
                                           const ffxAllocationCallbacks* callbacks)
{
    if (!ffx_input::enabled())
        return FFX_API_RETURN_NO_PROVIDER;
    ffx_input::set_seen("called ffxCreateContext");
    return ffx_input::create(context, desc, callbacks);
}

NS_EXPORT ffxReturnCode_t ffxDestroyContext(ffxContext* handle, const ffxAllocationCallbacks* callbacks)
{
    if (!ffx_input::enabled())
        return FFX_API_RETURN_NO_PROVIDER;
    if (!handle || !*handle)
        return FFX_API_RETURN_OK; // as OptiScaler
    std::shared_ptr<ffx_input::Context> context;
    {
        std::lock_guard lock(ffx_input::g_mutex);
        if (auto node = ffx_input::g_contexts.extract(*handle); !node.empty())
            context = std::move(node.mapped());
    }
    if (context)
    {
        upscaler::release(context->feature, true);
        *handle = nullptr;
        return FFX_API_RETURN_OK;
    }
    const auto* library = ffx_input::owner(handle);
    if (!library)
        return FFX_API_RETURN_ERROR_PARAMETER;
    {
        std::lock_guard lock(ffx_input::g_mutex);
        ffx_input::g_forwarded.erase(*handle);
    }
    return library->DestroyContext(handle, callbacks);
}

NS_EXPORT ffxReturnCode_t ffxConfigure(ffxContext* handle, const ffxConfigureDescHeader* desc)
{
    if (!ffx_input::enabled())
        return FFX_API_RETURN_NO_PROVIDER;
    if (!desc)
        return FFX_API_RETURN_ERROR_PARAMETER;
    if (const auto context = ffx_input::find(handle))
        return upscaler::configure(*context->feature, desc);
    const auto* library = ffx_input::owner(handle);
    return library && library->Configure ? library->Configure(handle, desc) : ffxReturnCode_t(FFX_API_RETURN_ERROR_PARAMETER);
}

NS_EXPORT ffxReturnCode_t ffxQuery(ffxContext* handle, ffxQueryDescHeader* desc)
{
    if (!ffx_input::enabled())
        return FFX_API_RETURN_NO_PROVIDER;
    ffx_input::set_seen("called ffxQuery");
    return ffx_input::query(handle, desc);
}

NS_EXPORT ffxReturnCode_t ffxDispatch(ffxContext* handle, const ffxDispatchDescHeader* desc)
{
    if (!ffx_input::enabled())
        return FFX_API_RETURN_NO_PROVIDER;
    if (!handle || !desc)
        return FFX_API_RETURN_ERROR_PARAMETER;
    if (const auto context = ffx_input::find(handle))
        return desc->type == FFX_API_DISPATCH_DESC_TYPE_UPSCALE
                   ? ffx_input::upscale(*context, *reinterpret_cast<const ffxDispatchDescUpscale*>(desc))
                   : upscaler::dispatch_other(*context->feature, desc);
    const auto* library = ffx_input::owner(handle);
    return library ? library->Dispatch(handle, desc) : ffxReturnCode_t(FFX_API_RETURN_ERROR_PARAMETER);
}
