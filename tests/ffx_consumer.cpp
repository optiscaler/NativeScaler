#include "ffx_consumer.hpp"
#include "../src/upscalers/ffx_provider_api.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <memory>
#include <string>
#include <unistd.h>

namespace consumer
{
namespace
{
constexpr const char* kLibrary = "amd_fidelityfx_upscaler_vk.so";

struct Functions
{
    PfnFfxCreateContext create;
    PfnFfxDestroyContext destroy;
    PfnFfxConfigure configure;
    PfnFfxQuery query;
    PfnFfxDispatch dispatch;
};
Functions static_functions; // where most programs have them
Functions* functions = &static_functions;

bool enabled = false, use_module = false, states = false, masks = false, generate_mask = false, exposure = true, layer_gpu = false,
     native_device = false;
uint32_t color_format = FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT;
std::string library = kLibrary, load_at = "instance", wanted_version;
int failed = 0;

void* handle = nullptr;
decltype(&dlopen) open_library = &dlopen;
decltype(&dlsym) find_symbol = &dlsym;

scene::Context ctx;
VkPhysicalDevice api_gpu;
ffxContext contexts[2] {};
uint64_t version_id = 0;

void check(bool ok, const char* what)
{
    if (ok)
        return;
    std::printf("FAIL ffx: %s\n", what);
    failed++;
}

std::string executable_folder()
{
    char path[4096] {};
    if (readlink("/proc/self/exe", path, sizeof(path) - 1) < 0)
        return ".";
    return std::string(path).substr(0, std::string(path).rfind('/'));
}

void message(uint32_t type, const wchar_t* text)
{
    std::printf("ffx %s: %ls\n", type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning", text);
}

[[maybe_unused]] void open_it()
{
    if (use_module)
    {
        void* module = dlopen((executable_folder() + "/libffx_module.so").c_str(), RTLD_NOW);
        open_library = module ? reinterpret_cast<decltype(&dlopen)>(dlsym(module, "module_dlopen")) : nullptr;
        find_symbol = module ? reinterpret_cast<decltype(&dlsym)>(dlsym(module, "module_dlsym")) : nullptr;
        check(open_library && find_symbol, "the module");
        if (!open_library)
            return;
        const auto own = reinterpret_cast<bool (*)()>(dlsym(module, "module_finds_its_library"));
        check(own && own(), "dlopen through the module's RUNPATH");
    }
    handle = library == "handshake" ? open_library("libnativescaler.so", RTLD_NOW | RTLD_NOLOAD)
                                    : open_library(library.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle)
        std::printf("ffx: %s\n", dlerror());
}

[[maybe_unused]] void find_functions()
{
    if (!handle)
        return;
    const auto get = [](const char* name) { return find_symbol(handle, name); };
    functions->create = reinterpret_cast<PfnFfxCreateContext>(get("ffxCreateContext"));
    functions->destroy = reinterpret_cast<PfnFfxDestroyContext>(get("ffxDestroyContext"));
    functions->configure = reinterpret_cast<PfnFfxConfigure>(get("ffxConfigure"));
    functions->query = reinterpret_cast<PfnFfxQuery>(get("ffxQuery"));
    functions->dispatch = reinterpret_cast<PfnFfxDispatch>(get("ffxDispatch"));
    // Everything else has to be answered as if nobody was in between
    check(!get("ffxNoSuchFunction") && dlerror(), "dlsym of an unknown name");
}

#ifdef FFX_LINKED
// A direct call, and an address in a constant table: different relocations
const PfnFfxQuery linked_query[] = { &ffxQuery };
void link_functions()
{
    static_functions = {
        [](ffxContext* c, ffxCreateContextDescHeader* d, const ffxAllocationCallbacks* a) { return ffxCreateContext(c, d, a); },
        [](ffxContext* c, const ffxAllocationCallbacks* a) { return ffxDestroyContext(c, a); },
        [](ffxContext* c, const ffxConfigureDescHeader* d) { return ffxConfigure(c, d); },
        [](ffxContext* c, ffxQueryDescHeader* d) { return linked_query[0](c, d); },
        [](ffxContext* c, const ffxDispatchDescHeader* d) { return ffxDispatch(c, d); },
    };
}
#endif

// What the loader hands to layers is behind the handle of the application. Its own struct, but it has a magic number
VkPhysicalDevice layer_handle(VkPhysicalDevice gpu)
{
    const auto* words = reinterpret_cast<const uint64_t*>(gpu);
    for (int i = 1; i < 4; i++)
        if (words[i] == 0x10ADED020210ADEDull)
            return reinterpret_cast<VkPhysicalDevice>(words[i + 1]);
    check(false, "the loader's struct has changed");
    return gpu;
}

struct DeviceContext // VkDeviceContext of FFX SDK 2.x
{
    VkDevice device;
    VkPhysicalDevice gpu;
    PFN_vkGetDeviceProcAddr get;
};

template <typename T> T desc_of(ffxStructType_t type)
{
    T d {};
    d.header.type = type;
    return d;
}

bool init(const scene::Context& context)
{
    ctx = context;
    api_gpu = layer_gpu ? layer_handle(ctx.gpu) : ctx.gpu;
    if (!functions->create || !functions->destroy || !functions->configure || !functions->query || !functions->dispatch)
        return false;

    DeviceContext device { ctx.device, api_gpu, &vkGetDeviceProcAddr };
    uint64_t count = 0;
    auto versions = desc_of<ffxQueryDescGetVersions>(FFX_API_QUERY_DESC_TYPE_GET_VERSIONS);
    versions.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    versions.device = &device;
    versions.outputCount = &count;
    if (functions->query(nullptr, &versions.header) != FFX_API_RETURN_OK || count == 0 || count > 32)
        return false;
    uint64_t ids[32] {};
    const char* names[32] {};
    versions.versionIds = ids;
    versions.versionNames = names;
    check(functions->query(nullptr, &versions.header) == FFX_API_RETURN_OK, "names of the versions");
    for (uint64_t i = 0; i < count; i++)
    {
        std::printf("ffx version: %s\n", names[i] ? names[i] : "?");
        if (!version_id && !wanted_version.empty() && names[i] && std::strstr(names[i], wanted_version.c_str()))
            version_id = ids[i];
    }

    int32_t phases = 0;
    auto phase = desc_of<ffxQueryDescUpscaleGetJitterPhaseCount>(FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTERPHASECOUNT);
    phase.renderWidth = 960;
    phase.displayWidth = 1920;
    phase.pOutPhaseCount = &phases;
    check(functions->query(nullptr, &phase.header) == FFX_API_RETURN_OK && phases > 0, "jitter phase count");
    std::printf("ffx jitter phases at 2x: %d\n", phases); // 32, times the square of the output scaling ratio
    float x = 0, y = 0;
    auto jitter = desc_of<ffxQueryDescUpscaleGetJitterOffset>(FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTEROFFSET);
    jitter.index = 33; // the second again
    jitter.phaseCount = 32;
    jitter.pOutX = &x;
    jitter.pOutY = &y;
    check(functions->query(nullptr, &jitter.header) == FFX_API_RETURN_OK && std::fabs(x + 0.25f) < 1e-5f &&
              std::fabs(y - 1.0f / 6.0f) < 1e-5f, "jitter offset");
    return true;
}

bool render_size(VkExtent2D output, int quality, VkExtent2D* render)
{
    const uint32_t mode = quality == 5 ? 0 : quality == 2 ? 1 : quality == 1 ? 2 : quality == 0 ? 3 : 4; // from NGX's
    auto q = desc_of<ffxQueryDescUpscaleGetRenderResolutionFromQualityMode>(
        FFX_API_QUERY_DESC_TYPE_UPSCALE_GETRENDERRESOLUTIONFROMQUALITYMODE);
    q.displayWidth = output.width;
    q.displayHeight = output.height;
    q.qualityMode = mode;
    q.pOutRenderWidth = &render->width;
    q.pOutRenderHeight = &render->height;
    float ratio = 0;
    auto r = desc_of<ffxQueryDescUpscaleGetUpscaleRatioFromQualityMode>(
        FFX_API_QUERY_DESC_TYPE_UPSCALE_GETUPSCALERATIOFROMQUALITYMODE);
    r.qualityMode = mode;
    r.pOutUpscaleRatio = &ratio;
    if (functions->query(nullptr, &q.header) != FFX_API_RETURN_OK || functions->query(nullptr, &r.header) != FFX_API_RETURN_OK)
        return false;
    check(std::fabs(float(render->width) * ratio - float(output.width)) < 4.0f, "ratio and render size don't fit");
    r.qualityMode = 99;
    check(functions->query(nullptr, &r.header) != FFX_API_RETURN_OK, "a quality mode that doesn't exist");
    return true;
}

bool create(int eye, VkExtent2D render, VkExtent2D output)
{
    FfxCreateBackendVkDesc backend {};
    backend.header.type = kFfxCreateBackendVk;
    backend.device = ctx.device;
    backend.physicalDevice = api_gpu;
    backend.getDeviceProcAddr = &vkGetDeviceProcAddr;
    auto override_version = desc_of<ffxOverrideVersion>(FFX_API_DESC_TYPE_OVERRIDE_VERSION);
    override_version.versionId = version_id;
    if (version_id)
        backend.header.pNext = &override_version.header;
    auto d = desc_of<ffxCreateContextDescUpscale>(FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE);
    d.header.pNext = &backend.header;
    d.flags = FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE | FFX_UPSCALE_ENABLE_DEPTH_INVERTED |
              (exposure ? uint32_t(FFX_UPSCALE_ENABLE_AUTO_EXPOSURE) : 0u);
    d.maxRenderSize = { render.width, render.height };
    d.maxUpscaleSize = { output.width, output.height };
    d.fpMessage = message;
    if (const auto result = functions->create(&contexts[eye], &d.header, nullptr); result != FFX_API_RETURN_OK)
    {
        std::printf("ffx: ffxCreateContext returned %u\n", result);
        return false;
    }

    auto version = desc_of<ffxQueryGetProviderVersion>(FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION);
    check(functions->query(&contexts[eye], &version.header) == FFX_API_RETURN_OK && version.versionName, "provider version");
    FfxApiEffectMemoryUsage memory {};
    auto usage = desc_of<ffxQueryDescUpscaleGetGPUMemoryUsage>(FFX_API_QUERY_DESC_TYPE_UPSCALE_GPU_MEMORY_USAGE);
    usage.gpuMemoryUsageUpscaler = &memory;
    const auto got_memory = functions->query(&contexts[eye], &usage.header); // fsr4-vk alone has no answer
    std::printf("ffx context %d: %s, memory %llu MB (%u)\n", eye, version.versionName ? version.versionName : "?",
                static_cast<unsigned long long>(memory.totalUsageInBytes >> 20), got_memory);

    float velocity = 0.5f;
    auto value = desc_of<ffxConfigureDescUpscaleKeyValue>(FFX_API_CONFIGURE_DESC_TYPE_UPSCALE_KEYVALUE);
    value.key = FFX_API_CONFIGURE_UPSCALE_KEY_FVELOCITYFACTOR;
    value.ptr = &velocity;
    check(functions->configure(&contexts[eye], &value.header) == FFX_API_RETURN_OK, "configure");

    // Not an upscaler: has to be refused, by whoever it belongs to
    ffxContext none = nullptr;
    ffxApiHeader other { 0x7f0000u, nullptr };
    check(functions->create(&none, &other, nullptr) != FFX_API_RETURN_OK && !none, "a context of an unknown type");
    return true;
}

FfxApiResource resource(const scene::Texture& t, uint32_t format, uint32_t state, uint32_t usage)
{
    FfxApiResource r {};
    r.resource = reinterpret_cast<void*>(t.image);
    r.state = state;
    r.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
    r.description.format = format;
    r.description.width = t.size.width;
    r.description.height = t.size.height;
    r.description.depth = r.description.mipCount = 1;
    r.description.usage = usage;
    return r;
}

void barrier(VkCommandBuffer cmd, const scene::Texture& t, VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier b { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = t.image;
    b.subresourceRange = { VkImageAspectFlags(t.format == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, 1, 0, 1 };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
}

// Masks that mark nothing, one set for the largest size
struct Mask
{
    scene::Texture texture {};
    VkDeviceMemory memory = VK_NULL_HANDLE;
} mask_images[2];

void destroy_masks()
{
    for (auto& mask : mask_images)
    {
        vkDestroyImage(ctx.device, mask.texture.image, nullptr);
        vkFreeMemory(ctx.device, mask.memory, nullptr);
        mask = {};
    }
}

void prepare_masks(VkCommandBuffer cmd, VkExtent2D size)
{
    for (auto& mask : mask_images)
    {
        if (mask.texture.image)
            continue;
        mask.texture = { VK_NULL_HANDLE, VK_FORMAT_R8_UNORM, size };
        VkImageCreateInfo info { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = mask.texture.format;
        info.extent = { size.width, size.height, 1 };
        info.mipLevels = info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | (generate_mask ? VK_IMAGE_USAGE_STORAGE_BIT : 0);
        vkCreateImage(ctx.device, &info, nullptr, &mask.texture.image);
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(ctx.device, mask.texture.image, &req);
        VkMemoryAllocateInfo alloc { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        alloc.allocationSize = req.size;
        while (!(req.memoryTypeBits >> alloc.memoryTypeIndex & 1))
            alloc.memoryTypeIndex++;
        vkAllocateMemory(ctx.device, &alloc, nullptr, &mask.memory);
        vkBindImageMemory(ctx.device, mask.texture.image, mask.memory, 0);
        barrier(cmd, mask.texture, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        const VkClearColorValue zero {};
        const VkImageSubresourceRange range { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        vkCmdClearColorImage(cmd, mask.texture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &range);
        barrier(cmd, mask.texture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
}

bool generate_reactive_mask(int eye, const scene::Frame& f)
{
    barrier(f.cmd, mask_images[0].texture, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    auto d = desc_of<ffxDispatchDescUpscaleGenerateReactiveMask>(FFX_API_DISPATCH_DESC_TYPE_UPSCALE_GENERATEREACTIVEMASK);
    d.commandList = f.cmd;
    d.colorOpaqueOnly = resource(mask_images[1].texture, FFX_API_SURFACE_FORMAT_R8_UNORM, FFX_API_RESOURCE_STATE_COMPUTE_READ, 0);
    d.colorPreUpscale = resource(f.color, color_format, FFX_API_RESOURCE_STATE_COMPUTE_READ, 0);
    d.outReactive = resource(mask_images[0].texture, FFX_API_SURFACE_FORMAT_R8_UNORM, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS,
                             FFX_API_RESOURCE_USAGE_UAV);
    d.renderSize = { f.render.width, f.render.height };
    d.scale = 1.0f;
    d.cutoffThreshold = 0.1f;
    d.binaryValue = 0.9f;
    d.flags = FFX_UPSCALE_AUTOREACTIVEFLAGS_APPLY_THRESHOLD | FFX_UPSCALE_AUTOREACTIVEFLAGS_USE_COMPONENTS_MAX;
    const bool ok = functions->dispatch(&contexts[eye], &d.header) == FFX_API_RETURN_OK;
    barrier(f.cmd, mask_images[0].texture, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return ok;
}

bool evaluate(int eye, const scene::Frame& f)
{
    const auto read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, general = VK_IMAGE_LAYOUT_GENERAL;
    const uint32_t compute = FFX_API_RESOURCE_STATE_COMPUTE_READ;
    const struct { const scene::Texture& texture; VkImageLayout usual, other; } moves[] = {
        { f.color, read, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL },
        { f.depth, read, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL },
        { f.motion, read, general },
        { f.output, general, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL },
    };
    if (states)
        for (const auto& m : moves)
            barrier(f.cmd, m.texture, m.usual, m.other);

    auto d = desc_of<ffxDispatchDescUpscale>(FFX_API_DISPATCH_DESC_TYPE_UPSCALE);
    d.commandList = f.cmd;
    d.color = resource(f.color, color_format,
                       states ? uint32_t(FFX_API_RESOURCE_STATE_COPY_DEST) : compute, 0);
    d.depth = resource(f.depth, FFX_API_SURFACE_FORMAT_R32_FLOAT,
                       states ? uint32_t(FFX_API_RESOURCE_STATE_DEPTH_ATTACHMENT) : compute, FFX_API_RESOURCE_USAGE_DEPTHTARGET);
    d.motionVectors = resource(f.motion, FFX_API_SURFACE_FORMAT_R16G16_FLOAT,
                               states ? uint32_t(FFX_API_RESOURCE_STATE_COMMON) : compute, 0);
    d.output = resource(f.output, FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT,
                        states ? uint32_t(FFX_API_RESOURCE_STATE_COPY_SRC) : uint32_t(FFX_API_RESOURCE_STATE_UNORDERED_ACCESS),
                        FFX_API_RESOURCE_USAGE_UAV);
    if (masks)
    {
        prepare_masks(f.cmd, f.upscale);
        if (generate_mask)
            check(generate_reactive_mask(eye, f), "generating the reactive mask");
        d.reactive = resource(mask_images[0].texture, FFX_API_SURFACE_FORMAT_R8_UNORM, compute, 0);
        d.transparencyAndComposition = resource(mask_images[1].texture, FFX_API_SURFACE_FORMAT_R8_UNORM, compute, 0);
    }
    d.jitterOffset = { f.jitter[0], f.jitter[1] };
    d.motionVectorScale = { f.motion_scale[0], f.motion_scale[1] };
    d.renderSize = { f.render.width, f.render.height };
    d.upscaleSize = { f.upscale.width, f.upscale.height };
    d.frameTimeDelta = 16.6f;
    d.preExposure = 1.0f;
    d.reset = f.reset;
    d.cameraNear = 0.1f;
    d.cameraFar = 1000.0f;
    d.cameraFovAngleVertical = 1.2f;
    d.viewSpaceToMetersFactor = 1.0f;
    const auto result = functions->dispatch(&contexts[eye], &d.header);

    if (states)
        for (const auto& m : moves)
            barrier(f.cmd, m.texture, m.other, m.usual);
    return result == FFX_API_RETURN_OK;
}

void release(int eye)
{
    if (contexts[eye])
        check(functions->destroy(&contexts[eye], nullptr) == FFX_API_RETURN_OK && !contexts[eye], "destroying a context");
    destroy_masks();
}

void shutdown()
{
#ifndef FFX_LINKED
    if (handle && library != "handshake")
        check(dlclose(handle) == 0, "dlclose");
    handle = nullptr;
    // NativeScaler's functions are safe to call still, and a program may do this in any order
    Dl_info info {};
    const char* path = dladdr(reinterpret_cast<void*>(functions->query), &info) ? info.dli_fname : nullptr;
    uint64_t count = 0;
    auto versions = desc_of<ffxQueryDescGetVersions>(FFX_API_QUERY_DESC_TYPE_GET_VERSIONS);
    versions.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    versions.outputCount = &count;
    if (path && std::strstr(path, "libnativescaler.so"))
        check(functions->query(nullptr, &versions.header) == FFX_API_RETURN_OK && count > 0, "a call after dlclose");
#endif
}
} // namespace

bool parse(const char* a)
{
    const auto value = [&](const char* name) { return std::strncmp(a, name, std::strlen(name)) == 0 ? a + std::strlen(name) : nullptr; };
    if (const char* v = value("--ffx="))
        library = v, enabled = true;
    else if (!std::strcmp(a, "--ffx"))
        enabled = true;
    else if (const char* v = value("--ffx-load="))
        load_at = v;
    else if (const char* v = value("--ffx-version="))
        wanted_version = v;
    else if (const char* v = value("--ffx-color="))
        color_format = uint32_t(std::atoi(v));
    else if (!std::strcmp(a, "--ffx-module"))
        use_module = true;
    else if (!std::strcmp(a, "--ffx-generate-mask"))
        masks = generate_mask = true;
    else if (!std::strcmp(a, "--ffx-states"))
        states = true;
    else if (!std::strcmp(a, "--ffx-masks"))
        masks = true;
    else if (!std::strcmp(a, "--ffx-no-exposure"))
        exposure = false;
    else if (!std::strcmp(a, "--ffx-layer-gpu"))
        layer_gpu = true;
    else if (!std::strcmp(a, "--fsr4-device"))
        native_device = true;
    else
        return false;
    return true;
}

bool active() { return enabled; }
bool fsr4_device() { return native_device; }
const scene::Backend* backend()
{
    static const scene::Backend b { init, render_size, create, evaluate, release, shutdown };
    return &b;
}
int failures() { return failed; }

void stage(Stage s)
{
    if (!enabled)
        return;
#ifdef FFX_LINKED
    if (s == Stage::BeforeInstance)
        link_functions();
#else
    const bool early = load_at == "early" || load_at == "heap";
    if (s == Stage::BeforeInstance && load_at == "heap")
        functions = new Functions {};
    if (s == Stage::BeforeInstance ? early || load_at == "handle"
                                   : (s == Stage::BeforeDevice ? load_at == "instance" : load_at == "device"))
        open_it();
    if (s == Stage::BeforeInstance ? early
                                   : (s == Stage::BeforeDevice ? load_at == "instance" || load_at == "handle" : load_at == "device"))
        find_functions();
#endif
    if (s == Stage::AfterDevice)
    {
        Dl_info info {};
#ifdef FFX_LINKED
        void* function = reinterpret_cast<void*>(linked_query[0]);
#else
        void* function = reinterpret_cast<void*>(functions->query);
#endif
        dladdr(function, &info);
        std::printf("ffx functions from %s\n", function && info.dli_fname ? info.dli_fname : "nowhere");
    }
}

void add_device_features(std::vector<const char*>& extensions, const void*& next)
{
    static VkPhysicalDeviceVulkan11Features v11 { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES };
    static VkPhysicalDeviceVulkan12Features v12 { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    static VkPhysicalDeviceVulkan13Features v13 { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    static VkPhysicalDeviceDescriptorBufferFeaturesEXT descriptors { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT };
    static VkPhysicalDeviceCooperativeMatrixFeaturesKHR matrix { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR };
    static VkPhysicalDeviceShaderFloat8FeaturesEXT float8 { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT8_FEATURES_EXT };
    static VkPhysicalDeviceFeatures2 core { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    core.features.shaderInt16 = core.features.shaderInt64 = VK_TRUE;
    core.features.shaderStorageImageReadWithoutFormat = core.features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
    core.features.shaderStorageImageExtendedFormats = VK_TRUE;
    v11.storageBuffer16BitAccess = VK_TRUE;
    v12.storageBuffer8BitAccess = v12.shaderFloat16 = v12.shaderInt8 = v12.bufferDeviceAddress = VK_TRUE;
    v12.vulkanMemoryModel = v12.vulkanMemoryModelDeviceScope = v12.runtimeDescriptorArray = v12.scalarBlockLayout = VK_TRUE;
    v13.synchronization2 = v13.subgroupSizeControl = v13.computeFullSubgroups = v13.maintenance4 = VK_TRUE;
    v13.shaderIntegerDotProduct = VK_TRUE;
    descriptors.descriptorBuffer = VK_TRUE;
    matrix.cooperativeMatrix = VK_TRUE;
    float8.shaderFloat8 = float8.shaderFloat8CooperativeMatrix = VK_TRUE;
    core.pNext = &v11;
    v11.pNext = &v12;
    v12.pNext = &v13;
    v13.pNext = &descriptors;
    descriptors.pNext = &matrix;
    matrix.pNext = &float8;
    float8.pNext = const_cast<void*>(next);
    next = &core;
    for (const char* name : { VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME, VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME,
                              VK_EXT_SHADER_FLOAT8_EXTENSION_NAME })
        extensions.push_back(name);
}
} // namespace consumer
