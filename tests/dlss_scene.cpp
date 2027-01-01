#include "dlss_scene.hpp"
#include "../src/inputs/ngx_types.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

using namespace ns::ngx;

extern "C"
{
Result NVSDK_NGX_VULKAN_Init(unsigned long long, const wchar_t*, VkInstance, VkPhysicalDevice, VkDevice,
                             PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr, const void*, int);
Result NVSDK_NGX_VULKAN_Shutdown1(VkDevice);
Result NVSDK_NGX_VULKAN_GetParameters(Parameter**);
Result NVSDK_NGX_VULKAN_CreateFeature(VkCommandBuffer, int, const Parameter*, Handle**);
Result NVSDK_NGX_VULKAN_ReleaseFeature(Handle*);
Result NVSDK_NGX_VULKAN_EvaluateFeature_C(VkCommandBuffer, const Handle*, const Parameter*, void*);
Result NVSDK_NGX_VULKAN_RequiredExtensions(uint32_t*, const char***, uint32_t*, const char***);
void NVSDK_NGX_Parameter_SetF(Parameter*, const char*, float);
void NVSDK_NGX_Parameter_SetI(Parameter*, const char*, int);
void NVSDK_NGX_Parameter_SetUI(Parameter*, const char*, unsigned);
void NVSDK_NGX_Parameter_SetVoidPointer(Parameter*, const char*, void*);
Result NVSDK_NGX_Parameter_GetUI(Parameter*, const char*, unsigned*);
Result NVSDK_NGX_Parameter_GetVoidPointer(Parameter*, const char*, void**);
}

#define VK(x)                                                                                                        \
    do                                                                                                               \
    {                                                                                                                \
        if (const VkResult r_ = (x); r_ != VK_SUCCESS)                                                               \
        {                                                                                                            \
            std::fprintf(stderr, "%s:%d: %s = %d\n", __FILE__, __LINE__, #x, r_);                                    \
            std::exit(2);                                                                                            \
        }                                                                                                            \
    } while (0)

namespace scene
{
Options options;

namespace
{
struct SceneTexture
{
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    VkExtent2D size {};
    Resource resource {};
};
struct Buffer
{
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* data = nullptr;
};

Context ctx;
Parameter* params = nullptr;
Handle* feature = nullptr;
VkExtent2D render, output;
SceneTexture color, depth, motion, mask, target;
SceneTexture color_half, target_half; // in between for other formats, the buffers have half floats
Buffer upload, readback;
float motion_x = 0, motion_y = 0, offset_x = 0, offset_y = 0;
int frame = 0;
std::vector<float> last_input;
bool created = false;
const Backend* backend = nullptr;
int eye = 0;

uint16_t half(float f)
{
    if (f <= 0)
        return f < 0 ? uint16_t(half(-f) | 0x8000) : uint16_t(0);
    int e;
    const float m = std::frexp(f, &e);
    if (e < -13)
        return 0;
    return uint16_t(((e + 14) << 10) + int((m * 2 - 1) * 1024 + 0.5f));
}
float unhalf(uint16_t h)
{
    const int e = h >> 10 & 31, m = h & 1023;
    const float v = e ? std::ldexp(1.0f + float(m) / 1024.0f, e - 15) : std::ldexp(float(m), -24);
    return h & 0x8000 ? -v : v;
}

void output_texel(const void* data, size_t index, float rgba[4])
{
    for (size_t c = 0; c < 4; c++)
        rgba[c] = unhalf(static_cast<const uint16_t*>(data)[index * 4 + c]);
}

// Edges at many angles and thin lines, in output pixels
void shade(float x, float y, float rgb[3])
{
    const float cx = x - float(output.width) * 0.5f, cy = y - float(output.height) * 0.5f;
    const float angle = std::atan2(cy, cx), radius = std::sqrt(cx * cx + cy * cy);
    const bool spokes = std::sin(angle * 24.0f) > 0, rings = std::fmod(radius, 40.0f) < 3.0f;
    const bool lines = std::fmod(std::fabs(x + 0.35f * y), 60.0f) < 2.0f;
    rgb[0] = spokes ? 0.8f : 0.15f;
    rgb[1] = rings ? 0.9f : 0.3f;
    rgb[2] = lines ? 1.0f : 0.2f;
    if (options.dark)
        for (int c = 0; c < 3; c++)
            rgb[c] *= 0.3f;
}

uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags flags)
{
    VkPhysicalDeviceMemoryProperties props;
    vkGetPhysicalDeviceMemoryProperties(ctx.gpu, &props);
    for (uint32_t i = 0; i < props.memoryTypeCount; i++)
        if ((bits >> i & 1) && (props.memoryTypes[i].propertyFlags & flags) == flags)
            return i;
    std::exit(2);
}

SceneTexture make_texture(VkFormat format, VkExtent2D size, VkImageUsageFlags usage, VkImageAspectFlags aspect)
{
    SceneTexture t;
    t.format = format;
    t.size = size;
    t.aspect = aspect;
    VkImageCreateInfo info { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = { size.width, size.height, 1 };
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.usage = usage;
    VK(vkCreateImage(ctx.device, &info, nullptr, &t.image));
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(ctx.device, t.image, &req);
    VkMemoryAllocateInfo alloc { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VK(vkAllocateMemory(ctx.device, &alloc, nullptr, &t.memory));
    VK(vkBindImageMemory(ctx.device, t.image, t.memory, 0));
    VkImageViewCreateInfo view { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    view.image = t.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = { aspect, 0, 1, 0, 1 };
    VK(vkCreateImageView(ctx.device, &view, nullptr, &t.view));
    t.resource.image = { t.view, t.image, view.subresourceRange, format, size.width, size.height };
    t.resource.type = 0;
    t.resource.read_write = (usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0;
    return t;
}

Buffer make_buffer(VkDeviceSize size, VkBufferUsageFlags usage)
{
    Buffer b;
    VkBufferCreateInfo info { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    info.size = size;
    info.usage = usage;
    VK(vkCreateBuffer(ctx.device, &info, nullptr, &b.buffer));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(ctx.device, b.buffer, &req);
    VkMemoryAllocateInfo alloc { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex =
        memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VK(vkAllocateMemory(ctx.device, &alloc, nullptr, &b.memory));
    VK(vkBindBufferMemory(ctx.device, b.buffer, b.memory, 0));
    VK(vkMapMemory(ctx.device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.data));
    return b;
}

void destroy(SceneTexture& t)
{
    vkDestroyImageView(ctx.device, t.view, nullptr);
    vkDestroyImage(ctx.device, t.image, nullptr);
    vkFreeMemory(ctx.device, t.memory, nullptr);
    t = {};
}
void destroy(Buffer& b)
{
    vkDestroyBuffer(ctx.device, b.buffer, nullptr);
    vkFreeMemory(ctx.device, b.memory, nullptr);
    b = {};
}

void barrier(const SceneTexture& t, VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier b { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = t.image;
    b.subresourceRange = { t.aspect, 0, 1, 0, 1 };
    if (t.format == VK_FORMAT_D32_SFLOAT_S8_UINT)
        b.subresourceRange.aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;
    vkCmdPipelineBarrier(ctx.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr,
                         0, nullptr, 1, &b);
}

// Same size, from TRANSFER_SRC to TRANSFER_DST
void convert(const SceneTexture& from, const SceneTexture& to)
{
    VkImageBlit blit {};
    blit.srcSubresource = blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    blit.srcOffsets[1] = blit.dstOffsets[1] = { int32_t(from.size.width), int32_t(from.size.height), 1 };
    vkCmdBlitImage(ctx.cmd, from.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                   &blit, VK_FILTER_NEAREST);
}

float halton(int index, int base)
{
    float f = 1, r = 0;
    for (; index > 0; index /= base)
    {
        f /= float(base);
        r += f * float(index % base);
    }
    return r;
}
} // namespace

bool init(const Context& context)
{
    ctx = context;
    if (backend)
        return backend->init(context);
    if (NVSDK_NGX_VULKAN_Init(1234, L"/tmp", ctx.instance, ctx.gpu, ctx.device, nullptr, nullptr, nullptr, 0x15) != Success ||
        NVSDK_NGX_VULKAN_GetParameters(&params) != Success)
        return false;

    // BG3 makes these calls through the vtable itself: slot 12 is Get(int*), slot 11 Get(unsigned*)
    using GetInt = Result (*)(Parameter*, const char*, void*);
    auto** vtable = *reinterpret_cast<void***>(params);
    int available = 0, needs_driver = 1;
    unsigned major = 1;
    return reinterpret_cast<GetInt>(vtable[12])(params, "SuperSampling.NeedsUpdatedDriver", &needs_driver) == Success &&
           reinterpret_cast<GetInt>(vtable[11])(params, "SuperSampling.MinDriverVersionMajor", &major) == Success &&
           reinterpret_cast<GetInt>(vtable[12])(params, "SuperSampling.Available", &available) == Success &&
           needs_driver == 0 && available == 1;
}

static bool create_images();
static VkExtent2D max_render()
{
    return { std::min(uint32_t(float(render.width) * options.max_render), output.width),
             std::min(uint32_t(float(render.height) * options.max_render), output.height) };
}

bool create(VkExtent2D size, int quality)
{
    release();
    output = size;
    if (backend)
        return backend->render_size(output, quality, &render) && backend->create(eye, render, output) && create_images();

    void* callback = nullptr;
    if (NVSDK_NGX_Parameter_GetVoidPointer(params, "DLSSOptimalSettingsCallback", &callback) != Success || !callback)
        return false;
    NVSDK_NGX_Parameter_SetUI(params, "Width", output.width);
    NVSDK_NGX_Parameter_SetUI(params, "Height", output.height);
    NVSDK_NGX_Parameter_SetI(params, "PerfQualityValue", quality);
    if (reinterpret_cast<Result (*)(Parameter*)>(callback)(params) != Success ||
        NVSDK_NGX_Parameter_GetUI(params, "OutWidth", &render.width) != Success ||
        NVSDK_NGX_Parameter_GetUI(params, "OutHeight", &render.height) != Success)
        return false;

    NVSDK_NGX_Parameter_SetUI(params, "Width", max_render().width);
    NVSDK_NGX_Parameter_SetUI(params, "Height", max_render().height);
    NVSDK_NGX_Parameter_SetUI(params, "OutWidth", output.width);
    NVSDK_NGX_Parameter_SetUI(params, "OutHeight", output.height);
    NVSDK_NGX_Parameter_SetI(params, "PerfQualityValue", quality);
    NVSDK_NGX_Parameter_SetI(params, "DLSS.Feature.Create.Flags", options.flags);
    if (NVSDK_NGX_VULKAN_CreateFeature(ctx.cmd, FeatureSuperSampling, params, &feature) != Success)
        return false;
    return create_images();
}

static bool create_images()
{
    const VkImageUsageFlags in = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    const VkExtent2D input = max_render();
    color = make_texture(options.color_format, input, in, VK_IMAGE_ASPECT_COLOR_BIT);
    depth = make_texture(options.depth_format, input, in | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    motion = make_texture(VK_FORMAT_R16G16_SFLOAT, options.flags & 2 ? input : output, in, VK_IMAGE_ASPECT_COLOR_BIT);
    if (options.mask >= 0.0f)
        mask = make_texture(VK_FORMAT_R8_UNORM, input, in, VK_IMAGE_ASPECT_COLOR_BIT);
    // The buffers always have half floats
    const VkFormat half_format = VK_FORMAT_R16G16B16A16_SFLOAT;
    const VkFormat output_format = options.output_format ? options.output_format : options.color_format;
    if (options.color_format != half_format)
        color_half = make_texture(half_format, input, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | in, VK_IMAGE_ASPECT_COLOR_BIT);
    if (output_format != half_format)
        target_half = make_texture(half_format, output, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | in, VK_IMAGE_ASPECT_COLOR_BIT);
    target = make_texture(output_format, output,
                          VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                          VK_IMAGE_ASPECT_COLOR_BIT);
    upload = make_buffer(VkDeviceSize(render.width) * render.height * 12, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    readback = make_buffer(VkDeviceSize(output.width) * output.height * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    frame = 0;
    offset_x = offset_y = 0;
    created = true;
    return true;
}

void set_command_buffer(VkCommandBuffer cmd) { ctx.cmd = cmd; }

void set_motion(float x, float y)
{
    motion_x = x;
    motion_y = y;
}

static bool finish(bool ok, VkImage image, VkExtent2D image_size);

bool record(VkImage image, VkExtent2D image_size)
{
    offset_x += motion_x;
    offset_y += motion_y;
    const auto previous = [](int base) { return frame ? halton((frame - 1) % 32 + 1, base) - 0.5f : 0.0f; };
    // As the FFX samples do it: the scene moves by the jitter, in render pixels
    const float jitter_x = halton(frame % 32 + 1, 2) - 0.5f, jitter_y = halton(frame % 32 + 1, 3) - 0.5f;
    const float sx = float(output.width) / float(render.width), sy = float(output.height) / float(render.height);
    auto* pixels = static_cast<uint16_t*>(upload.data);
    last_input.resize(size_t(render.width) * render.height * 3);
    for (uint32_t y = 0; y < render.height && !(options.still && frame); y++)
        for (uint32_t x = 0; x < render.width; x++)
        {
            float rgb[3];
            shade((float(x) + 0.5f - jitter_x) * sx - offset_x, (float(y) + 0.5f - jitter_y) * sy - offset_y, rgb);
            const size_t i = size_t(y) * render.width + x;
            for (int c = 0; c < 3; c++)
            {
                pixels[i * 4 + size_t(c)] = half(rgb[c]);
                last_input[i * 3 + size_t(c)] = rgb[c];
            }
            pixels[i * 4 + 3] = half(1.0f);
        }

    const auto dst = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    std::vector<const SceneTexture*> inputs { &color, &depth, &motion };
    if (mask.image)
        inputs.push_back(&mask);
    for (const auto* t : inputs)
        barrier(*t, VK_IMAGE_LAYOUT_UNDEFINED, dst);
    VkBufferImageCopy copy {};
    copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    copy.imageExtent = { render.width, render.height, 1 };
    if (color_half.image)
    {
        barrier(color_half, VK_IMAGE_LAYOUT_UNDEFINED, dst);
        vkCmdCopyBufferToImage(ctx.cmd, upload.buffer, color_half.image, dst, 1, &copy);
        barrier(color_half, dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        convert(color_half, color);
    }
    else
    {
        vkCmdCopyBufferToImage(ctx.cmd, upload.buffer, color.image, dst, 1, &copy);
    }
    const VkClearDepthStencilValue far_away { options.flags & 8 ? 0.1f : 0.9f, 0 }; // 8: inverted
    const VkImageSubresourceRange depth_range { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 }, range { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    vkCmdClearDepthStencilImage(ctx.cmd, depth.image, dst, &far_away, 1, &depth_range);
    if (options.depth_edge)
    {
        const size_t texels = size_t(render.width) * render.height;
        auto* near_depth = reinterpret_cast<float*>(static_cast<char*>(upload.data) + texels * 8);
        std::fill_n(near_depth, texels, 0.5f);
        barrier(depth, dst, dst);
        VkBufferImageCopy half_copy = copy;
        half_copy.bufferOffset = texels * 8;
        half_copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        half_copy.imageOffset.x = int32_t(render.width / 2);
        half_copy.imageExtent.width = render.width - render.width / 2;
        vkCmdCopyBufferToImage(ctx.cmd, upload.buffer, depth.image, dst, 1, &half_copy);
    }
    // To where the pixel was in the previous frame, in units of the render size: MV.Scale makes pixels of it
    VkClearColorValue velocity { { -motion_x / float(output.width), -motion_y / float(output.height), 0, 0 } };
    if (options.flags & 4)
    {
        // Rendered with the jitter in both matrices
        velocity.float32[0] += (previous(2) - jitter_x) / float(render.width);
        velocity.float32[1] += (previous(3) - jitter_y) / float(render.height);
    }
    vkCmdClearColorImage(ctx.cmd, motion.image, dst, &velocity, 1, &range);
    const VkClearColorValue bias { { options.mask, 0, 0, 0 } };
    if (mask.image)
        vkCmdClearColorImage(ctx.cmd, mask.image, dst, &bias, 1, &range);
    for (const auto* t : inputs)
        barrier(*t, dst, read);
    barrier(target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);

    if (backend)
    {
        const auto texture = [](const SceneTexture& t) { return Texture { t.image, t.format, t.size }; };
        const Frame f { ctx.cmd, texture(color), texture(depth), texture(motion), texture(target), render, output,
                        { jitter_x, jitter_y }, { float(render.width), float(render.height) }, frame == 0 };
        return finish(backend->evaluate(eye, f), image, image_size);
    }

    NVSDK_NGX_Parameter_SetVoidPointer(params, "Color", &color.resource);
    NVSDK_NGX_Parameter_SetVoidPointer(params, "Output", &target.resource);
    NVSDK_NGX_Parameter_SetVoidPointer(params, "Depth", &depth.resource);
    NVSDK_NGX_Parameter_SetVoidPointer(params, "MotionVectors", &motion.resource);
    NVSDK_NGX_Parameter_SetF(params, "Jitter.Offset.X", jitter_x);
    NVSDK_NGX_Parameter_SetF(params, "Jitter.Offset.Y", jitter_y);
    NVSDK_NGX_Parameter_SetF(params, "Sharpness", options.sharpness);
    NVSDK_NGX_Parameter_SetI(params, "Reset", frame == 0);
    const VkExtent2D motion_size = options.flags & 2 ? render : output;
    NVSDK_NGX_Parameter_SetF(params, "MV.Scale.X", float(motion_size.width));
    NVSDK_NGX_Parameter_SetF(params, "MV.Scale.Y", float(motion_size.height));
    for (const char* name : { "TransparencyMask", "ExposureTexture" })
        NVSDK_NGX_Parameter_SetVoidPointer(params, name, nullptr);
    NVSDK_NGX_Parameter_SetVoidPointer(params, "DLSS.Input.Bias.Current.Color.Mask", mask.image ? &mask.resource : nullptr);
    NVSDK_NGX_Parameter_SetF(params, "FrameTimeDeltaInMsec", 0.0f);
    NVSDK_NGX_Parameter_SetUI(params, "DLSS.Render.Subrect.Dimensions.Width", render.width);
    NVSDK_NGX_Parameter_SetUI(params, "DLSS.Render.Subrect.Dimensions.Height", render.height);
    NVSDK_NGX_Parameter_SetF(params, "DLSS.Pre.Exposure", 1.0f);
    const bool ok = NVSDK_NGX_VULKAN_EvaluateFeature_C(ctx.cmd, feature, params, nullptr) == Success;
    return finish(ok, image, image_size);
}

static bool finish(bool ok, VkImage image, VkExtent2D image_size)
{
    const auto dst = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    frame++;

    barrier(target, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy copy {};
    copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    copy.imageExtent = { output.width, output.height, 1 };
    if (target_half.image)
    {
        barrier(target_half, VK_IMAGE_LAYOUT_UNDEFINED, dst);
        convert(target, target_half);
        barrier(target_half, dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    }
    vkCmdCopyImageToBuffer(ctx.cmd, target_half.image ? target_half.image : target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           readback.buffer, 1, &copy);
    VkImageBlit blit {};
    blit.srcSubresource = blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    blit.srcOffsets[1] = { int32_t(output.width), int32_t(output.height), 1 };
    blit.dstOffsets[1] = { int32_t(image_size.width), int32_t(image_size.height), 1 };
    vkCmdBlitImage(ctx.cmd, target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image, dst, 1, &blit, VK_FILTER_LINEAR);
    return ok;
}

void replace_images()
{
    vkQueueWaitIdle(ctx.queue);
    const int old_frame = frame;
    const float x = offset_x, y = offset_y;
    std::vector<VkImage> before;
    for (auto* t : { &color, &depth, &motion, &mask, &target, &color_half, &target_half })
    {
        before.push_back(t->image);
        vkDestroyImageView(ctx.device, t->view, nullptr);
        vkDestroyImage(ctx.device, t->image, nullptr);
        *t = {};
    }
    destroy(upload);
    destroy(readback);
    create_images();
    frame = old_frame, offset_x = x, offset_y = y;
    int same = 0;
    for (const auto* t : { &color, &depth, &motion, &target })
        same += std::find(before.begin(), before.end(), t->image) != before.end();
    std::printf("new images, %d of 4 have a handle of an old one\n", same);
}

void release()
{
    if (backend)
        backend->release(eye);
    if (feature)
        NVSDK_NGX_VULKAN_ReleaseFeature(feature);
    feature = nullptr;
    if (!created)
        return;
    created = false;
    for (auto* t : { &color, &depth, &motion, &mask, &target, &color_half, &target_half })
        destroy(*t);
    destroy(upload);
    destroy(readback);
}

void shutdown()
{
    release();
    if (backend)
        backend->shutdown();
    else
        NVSDK_NGX_VULKAN_Shutdown1(ctx.device);
}

Quality measure()
{
    double upscaled = 0, bilinear = 0;
    size_t count = 0;
    for (uint32_t y = output.height / 8; y < output.height * 7 / 8; y++)
        for (uint32_t x = output.width / 8; x < output.width * 7 / 8; x++)
        {
            float exact[3] {}; // antialiased
            for (int s = 0; s < 16; s++)
            {
                float rgb[3];
                shade(float(x) + (float(s % 4) + 0.5f) / 4 - offset_x, float(y) + (float(s / 4) + 0.5f) / 4 - offset_y, rgb);
                for (int c = 0; c < 3; c++)
                    exact[c] += rgb[c] / 16;
            }
            const float u = (float(x) + 0.5f) * float(render.width) / float(output.width) - 0.5f;
            const float v = (float(y) + 0.5f) * float(render.height) / float(output.height) - 0.5f;
            const auto u0 = size_t(u), v0 = size_t(v);
            const float fu = u - float(u0), fv = v - float(v0);
            float result[4];
            output_texel(readback.data, size_t(y) * output.width + x, result);
            for (size_t c = 0; c < 3; c++)
            {
                const auto in = [&](size_t px, size_t py) { return last_input[(py * render.width + px) * 3 + c]; };
                const float b = (in(u0, v0) * (1 - fu) + in(u0 + 1, v0) * fu) * (1 - fv) +
                                (in(u0, v0 + 1) * (1 - fu) + in(u0 + 1, v0 + 1) * fu) * fv;
                const float a = result[c];
                upscaled += double(a - exact[c]) * double(a - exact[c]);
                bilinear += double(b - exact[c]) * double(b - exact[c]);
                count++;
            }
        }
    const auto psnr = [&](double sum) { return -10.0 * std::log10(std::max(sum / double(count), 1e-10)); };
    return { psnr(upscaled), psnr(bilinear) };
}

Position position(const uint32_t* pixels, VkExtent2D size, double from, double to)
{
    const auto psnr = [&](double at, uint32_t step) {
        double sum = 0;
        size_t count = 0;
        for (uint32_t y = size.height / 5; y < size.height * 4 / 5; y += step)
            for (uint32_t x = size.width / 5; x < size.width * 4 / 5; x += step, count += 3)
            {
                float exact[3] {};
                for (int s = 0; s < 4; s++)
                {
                    float rgb[3];
                    shade(float(x) + (float(s % 2) + 0.5f) / 2 - offset_x - float(at) * motion_x,
                          float(y) + (float(s / 2) + 0.5f) / 2 - offset_y - float(at) * motion_y, rgb);
                    for (int c = 0; c < 3; c++)
                        exact[c] += rgb[c] / 4;
                }
                const uint32_t p = pixels[size_t(y) * size.width + x];
                for (int c = 0; c < 3; c++)
                {
                    const double d = double(p >> (16 - c * 8) & 255) / 255 - double(exact[c]);
                    sum += d * d;
                }
            }
        return -10.0 * std::log10(std::max(sum / double(count), 1e-10));
    };
    Position best { 0, -100 };
    for (double at = from; at <= to; at += 0.1)
        if (const double q = psnr(at, 7); q > best.psnr)
            best = { at, q };
    const double around = best.frame;
    best.psnr = -100;
    for (double at = around - 0.1; at <= around + 0.1; at += 0.02)
        if (const double q = psnr(at, 3); q > best.psnr)
            best = { at, q };
    return best;
}

bool dump(const char* path)
{
    FILE* f = std::fopen(path, "wb");
    if (!f)
        return false;
    std::vector<float> rgba(size_t(output.width) * output.height * 4);
    for (size_t i = 0; i < rgba.size() / 4; i++)
        output_texel(readback.data, i, &rgba[i * 4]);
    std::fwrite(&output, sizeof(output), 1, f);
    std::fwrite(rgba.data(), sizeof(float), rgba.size(), f);
    return std::fclose(f) == 0;
}

VkExtent2D render_size() { return render; }

void set_backend(const Backend* b) { backend = b; }

void select(int wanted)
{
    if (wanted == eye)
        return;
    static struct Other
    {
        Handle* feature = nullptr;
        VkExtent2D render {}, output {};
        SceneTexture color, depth, motion, mask, target, color_half, target_half;
        Buffer upload, readback;
        float motion_x = 0, motion_y = 0, offset_x = 0, offset_y = 0;
        int frame = 0;
        std::vector<float> last_input;
        bool created = false;
    } other; // the one that isn't selected
    std::swap(feature, other.feature);
    std::swap(render, other.render);
    std::swap(output, other.output);
    std::swap(color, other.color);
    std::swap(depth, other.depth);
    std::swap(motion, other.motion);
    std::swap(mask, other.mask);
    std::swap(target, other.target);
    std::swap(color_half, other.color_half);
    std::swap(target_half, other.target_half);
    std::swap(upload, other.upload);
    std::swap(readback, other.readback);
    std::swap(motion_x, other.motion_x);
    std::swap(motion_y, other.motion_y);
    std::swap(offset_x, other.offset_x);
    std::swap(offset_y, other.offset_y);
    std::swap(frame, other.frame);
    std::swap(last_input, other.last_input);
    std::swap(created, other.created);
    eye = wanted;
}
} // namespace scene
