// A library with the API of libnvidia-ngx-dlssg.so that generates frames, in a simple way: for tests, and as an example of plugin_sdk/DLSSG.md.
// It complains on stdout about everything in the calls that isn't as described there. In $FAKE_DLSSG, separated by commas:
//   max=N                                  generated frames it can do, 5 without it
//   unavailable, no-init, no-create, no-evaluate   fails there
//   cut=N                                  the GPU says so for every Nth frame
//   trace                                  prints the calls
// or in options.txt next to the library, for this copy of it alone.

#include "../src/inputs/ngx_types.hpp"

#include <array>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace ns::ngx;

namespace
{
constexpr uint32_t kShader[] = {
#include "fake_dlssg.inc"
};
constexpr uint32_t kMaxFrames = 5, kSlots = 8 * kMaxFrames; // more evaluates than can be on the GPU

#define FUNCTIONS(X)                                                                                                                                  \
    X(AllocateDescriptorSets) X(CmdBindDescriptorSets) X(CmdBindPipeline) X(CmdDispatch) X(CmdFillBuffer) X(CmdPipelineBarrier) X(CmdPushConstants)    \
    X(CreateComputePipelines) X(CreateDescriptorPool) X(CreateDescriptorSetLayout) X(CreatePipelineLayout) X(CreateSampler) X(CreateShaderModule)      \
    X(DestroyDescriptorPool) X(DestroyDescriptorSetLayout) X(DestroyPipeline) X(DestroyPipelineLayout) X(DestroySampler) X(DestroyShaderModule)        \
    X(UpdateDescriptorSets)

struct Device
{
    VkDevice handle = VK_NULL_HANDLE;
#define X(name) PFN_vk##name name = nullptr;
    FUNCTIONS(X)
#undef X
};
std::map<VkDevice, Device> g_devices;

struct Constants
{
    float to_uv[2];
    float time;
    uint32_t padding;
    uint32_t motion_size[2];
};

struct Feature
{
    uint32_t id, feature; // what the handle points to, in this order
    Device* device;
    uint32_t width, height, format;
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    VkPipeline pipeline;
    VkSampler sampler;
    VkDescriptorPool pool;
    std::array<VkDescriptorSet, kSlots> sets;
    uint32_t slot = 0, next_index = 1, count = 1;
    unsigned long long frame = 0;
};
std::map<const void*, std::unique_ptr<Feature>> g_features;
uint32_t g_last_id = 0;
std::atomic<int> g_inside { 0 };

std::string option(const char* name, const char* missing = "")
{
    static const std::string options = [] {
        Dl_info self {};
        dladdr(reinterpret_cast<const void*>(kShader), &self);
        std::string text;
        if (self.dli_fname && std::getline(std::ifstream(std::filesystem::path(self.dli_fname).parent_path() / "options.txt"), text))
            return text;
        const char* env = std::getenv("FAKE_DLSSG");
        return std::string(env ? env : "");
    }();
    const std::string all = "," + options + ",", key = std::string(",") + name;
    const auto at = all.find(key);
    if (at == std::string::npos || (all[at + key.size()] != ',' && all[at + key.size()] != '='))
        return missing;
    const auto start = at + key.size() + 1;
    return all[start - 1] == '=' ? all.substr(start, all.find(',', start) - start) : "1";
}

__attribute__((format(printf, 1, 2))) void complain(const char* format, ...)
{
    static std::map<std::string, int> said; // once each
    char text[256];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    if (said[text]++ == 0)
        std::printf("FAIL fake_dlssg: %s\n", text), std::fflush(stdout);
}

struct Call // they must not overlap
{
    explicit Call(const char* name)
    {
        if (g_inside++ != 0)
            complain("%s during another call", name);
        static const bool trace = !option("trace").empty();
        if (trace)
            std::printf("fake_dlssg: %s\n", name), std::fflush(stdout);
    }
    ~Call() { g_inside--; }
};

template <typename T> T need(const Parameter* params, const char* name)
{
    T value {};
    if (failed(params->Get(name, &value)))
        complain("there is no %s", name);
    return value;
}

const ImageViewInfo* image(const Parameter* params, const char* name, uint32_t width = 0, uint32_t height = 0, uint32_t format = 0)
{
    void* pointer = nullptr;
    if (failed(params->Get(name, &pointer)) || !pointer)
        return complain("there is no %s", name), nullptr;
    const auto* resource = static_cast<const Resource*>(pointer);
    const auto& info = resource->image;
    if (resource->type != 0 || !info.view || !info.image || !info.width || !info.height || info.range.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT)
        complain("%s isn't a whole image", name);
    if (width && (info.width != width || info.height != height || uint32_t(info.format) != format))
        complain("%s is %ux%u with format %d, not as created", name, info.width, info.height, int(info.format));
    const std::string subrect = std::string(name) + "Subrect";
    const auto used = [&](const char* what) { return need<int>(params, (subrect + what).c_str()); };
    if (used("BaseX") != 0 || used("BaseY") != 0 || used("Width") <= 0 || used("Height") <= 0 || used("Width") > int(info.width) || used("Height") > int(info.height))
        complain("the part of %s that is used isn't in it", name);
    return &info;
}

Result init(unsigned long long, const wchar_t* path, VkInstance instance, VkPhysicalDevice gpu, VkDevice device, PFN_vkGetInstanceProcAddr gipa,
            PFN_vkGetDeviceProcAddr gdpa, int version, const Parameter* params)
{
    if (!path || !*path || path[std::wcslen(path) - 1] != L'/')
        complain("the data path doesn't end with /");
    if (!instance || !gpu || !device || !gipa || !gdpa || !params || version != SdkVersion)
        return complain("Init with wrong arguments"), FailInvalidParameter;
    const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(instance, "vkGetPhysicalDeviceProperties"));
    VkPhysicalDeviceProperties props {};
    properties(gpu, &props); // a handle that isn't the loader's ends here
    void* log = nullptr;
    params->Get("Log.Callback", &log);
    if (log)
        reinterpret_cast<PfnLogCallback>(log)((std::string("fake_dlssg on ") + props.deviceName + "\n").c_str(), 1, FeatureFrameGeneration);
    if (!option("no-init").empty())
        return FailUnableToInitializeFeature;
    auto& d = g_devices[device];
    d.handle = device;
#define X(name)                                                                                                                                       \
    d.name = reinterpret_cast<PFN_vk##name>(gdpa(device, "vk" #name));                                                                                \
    if (!d.name)                                                                                                                                      \
        return complain("there is no vk" #name), FailUnableToInitializeFeature;
    FUNCTIONS(X)
#undef X
    return Success;
}

void destroy(Feature& f)
{
    const auto& d = *f.device;
    d.DestroyDescriptorPool(d.handle, f.pool, nullptr);
    d.DestroyPipeline(d.handle, f.pipeline, nullptr);
    d.DestroyPipelineLayout(d.handle, f.layout, nullptr);
    d.DestroyDescriptorSetLayout(d.handle, f.set_layout, nullptr);
    d.DestroySampler(d.handle, f.sampler, nullptr);
}

bool create_pipeline(Feature& f)
{
    const auto& d = *f.device;
    VkSamplerCreateInfo sampler { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    bool ok = d.CreateSampler(d.handle, &sampler, nullptr, &f.sampler) == VK_SUCCESS;
    const VkDescriptorType types[] = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                       VK_DESCRIPTOR_TYPE_STORAGE_IMAGE };
    std::vector<VkDescriptorSetLayoutBinding> bindings;
    std::vector<VkDescriptorPoolSize> sizes;
    for (const auto type : types)
    {
        bindings.push_back({ uint32_t(bindings.size()), type, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr });
        sizes.push_back({ type, kSlots });
    }
    VkDescriptorSetLayoutCreateInfo set_info { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    set_info.bindingCount = uint32_t(bindings.size());
    set_info.pBindings = bindings.data();
    ok = ok && d.CreateDescriptorSetLayout(d.handle, &set_info, nullptr, &f.set_layout) == VK_SUCCESS;
    const VkPushConstantRange range { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Constants) };
    VkPipelineLayoutCreateInfo layout { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &f.set_layout;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &range;
    ok = ok && d.CreatePipelineLayout(d.handle, &layout, nullptr, &f.layout) == VK_SUCCESS;
    VkDescriptorPoolCreateInfo pool { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    pool.maxSets = kSlots;
    pool.poolSizeCount = uint32_t(sizes.size());
    pool.pPoolSizes = sizes.data();
    ok = ok && d.CreateDescriptorPool(d.handle, &pool, nullptr, &f.pool) == VK_SUCCESS;
    const std::vector<VkDescriptorSetLayout> layouts(kSlots, f.set_layout);
    VkDescriptorSetAllocateInfo sets { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    sets.descriptorPool = f.pool;
    sets.descriptorSetCount = kSlots;
    sets.pSetLayouts = layouts.data();
    ok = ok && d.AllocateDescriptorSets(d.handle, &sets, f.sets.data()) == VK_SUCCESS;
    VkShaderModuleCreateInfo module { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    module.codeSize = sizeof(kShader);
    module.pCode = kShader;
    VkShaderModule shader = VK_NULL_HANDLE;
    ok = ok && d.CreateShaderModule(d.handle, &module, nullptr, &shader) == VK_SUCCESS;
    VkComputePipelineCreateInfo pipeline { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    pipeline.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
    pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline.stage.module = shader;
    pipeline.stage.pName = "main";
    pipeline.layout = f.layout;
    ok = ok && d.CreateComputePipelines(d.handle, VK_NULL_HANDLE, 1, &pipeline, nullptr, &f.pipeline) == VK_SUCCESS;
    d.DestroyShaderModule(d.handle, shader, nullptr);
    return ok;
}
} // namespace

#define API extern "C" __attribute__((visibility("default")))

API Result NVSDK_NGX_VULKAN_Init_Ext2(unsigned long long app, const wchar_t* path, VkInstance instance, VkPhysicalDevice gpu, VkDevice device,
                                      PFN_vkGetInstanceProcAddr gipa, PFN_vkGetDeviceProcAddr gdpa, int version, const Parameter* params)
{
    const Call call("Init_Ext2");
    return init(app, path, instance, gpu, device, gipa, gdpa, version, params);
}

API Result NVSDK_NGX_VULKAN_PopulateParameters_Impl(Parameter* params)
{
    const Call call("PopulateParameters_Impl");
    params->Set("DLSSG.MultiFrameCountMax", unsigned(std::atoi(option("max", "5").c_str())));
    if (!option("unavailable").empty())
        params->Set("FrameGeneration.Available", 0);
    return Success;
}

API Result NVSDK_NGX_VULKAN_CreateFeature1(VkDevice device, VkCommandBuffer cmd, int feature, const Parameter* params, Handle** handle)
{
    const Call call("CreateFeature1");
    const auto d = g_devices.find(device);
    if (d == g_devices.end())
        return complain("CreateFeature1 without Init"), FailNotInitialized;
    if (!cmd || feature != FeatureFrameGeneration || !params || !handle)
        return complain("CreateFeature1 with wrong arguments"), FailInvalidParameter;
    if (!option("no-create").empty())
        return FailUnableToInitializeFeature;
    auto f = std::make_unique<Feature>();
    f->id = ++g_last_id;
    f->feature = FeatureFrameGeneration;
    f->device = &d->second;
    f->width = need<unsigned>(params, "DLSSG.Width");
    f->height = need<unsigned>(params, "DLSSG.Height");
    f->format = need<unsigned>(params, "DLSSG.BackbufferFormat");
    if (need<unsigned>(params, "Width") != f->width || need<unsigned>(params, "Height") != f->height)
        complain("there are two sizes");
    if (!create_pipeline(*f))
        return destroy(*f), FailUnableToInitializeFeature;
    *handle = reinterpret_cast<Handle*>(f.get());
    g_features[*handle] = std::move(f);
    return Success;
}

API Result NVSDK_NGX_VULKAN_ReleaseFeature(Handle* handle)
{
    const Call call("ReleaseFeature");
    const auto f = g_features.find(handle);
    if (f == g_features.end())
        return complain("ReleaseFeature with an unknown handle"), FailFeatureNotFound;
    destroy(*f->second);
    g_features.erase(f);
    return Success;
}

API Result NVSDK_NGX_VULKAN_EvaluateFeature(VkCommandBuffer cmd, const Handle* handle, const Parameter* params, void*)
{
    const Call call("EvaluateFeature");
    const auto found = g_features.find(handle);
    if (found == g_features.end() || !cmd || !params)
        return complain("EvaluateFeature with wrong arguments"), FailInvalidParameter;
    if (!option("no-evaluate").empty())
        return Fail | 10;
    auto& f = *found->second;
    const auto& d = *f.device;

    // A set from start to end, and one frame after the other
    const auto index = need<unsigned>(params, "DLSSG.MultiFrameIndex"), count = need<unsigned>(params, "DLSSG.MultiFrameCount");
    const auto frame = need<unsigned long long>(params, "DLSSG.BackbufferFrameID");
    const bool reset = need<unsigned>(params, "DLSSG.Reset") != 0;
    if (index != f.next_index || count < 1 || count > unsigned(std::atoi(option("max", "5").c_str())) || (index > 1 && (count != f.count || frame != f.frame)))
        complain("frame %u of %u comes at the wrong time", index, count);
    if (index == 1 && frame != f.frame + 1 && !reset)
        complain("no Reset for a frame that doesn't follow the last one");
    f.next_index = index < count ? index + 1 : 1;
    f.count = count;
    f.frame = frame;

    const auto* backbuffer = image(params, "DLSSG.Backbuffer", f.width, f.height, f.format);
    const auto* output = image(params, "DLSSG.OutputInterpolated", f.width, f.height, f.format);
    const auto* motion = image(params, "DLSSG.MVecs");
    const auto* depth = image(params, "DLSSG.Depth");
    if (!backbuffer || !output || !motion || !depth)
        return Fail | 10;
    const auto layout = VkImageLayout(need<unsigned>(params, "OptiScaler.DLSSG.InputLayout"));
    for (const char* name : { "DLSSG.CameraViewToClip", "DLSSG.ClipToCameraView", "DLSSG.ClipToLensClip", "DLSSG.ClipToPrevClip", "DLSSG.PrevClipToClip" })
        if (!need<void*>(params, name))
            complain("%s is null", name);
    for (const char* name : { "DLSSG.HUDLess", "DLSSG.UI", "DLSSG.UIAlpha", "DLSSG.BidirectionalDistortionField", "DLSSG.OutputReal" })
        if (void* value = &f; failed(params->Get(name, &value)) || value)
            complain("%s isn't null", name);
    if (need<unsigned>(params, "DLSSG.EnableInterp") != 1 || need<unsigned>(params, "DLSSG.IsRecording") != 1)
        complain("EnableInterp or IsRecording is off");
    need<unsigned>(params, "DLSSG.DepthInverted");
    need<float>(params, "DLSSG.JitterOffsetX");

    Constants constants {};
    constants.motion_size[0] = uint32_t(need<int>(params, "DLSSG.MVecsSubrectWidth"));
    constants.motion_size[1] = uint32_t(need<int>(params, "DLSSG.MVecsSubrectHeight"));
    constants.to_uv[0] = need<float>(params, "DLSSG.MvecScaleX") / float(constants.motion_size[0]);
    constants.to_uv[1] = need<float>(params, "DLSSG.MvecScaleY") / float(constants.motion_size[1]);
    constants.time = float(index) / float(count + 1);

    const auto set = f.sets[f.slot++ % kSlots];
    const VkDescriptorImageInfo images[] = { { f.sampler, backbuffer->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL }, { VK_NULL_HANDLE, motion->view, layout },
                                             { VK_NULL_HANDLE, depth->view, layout }, { VK_NULL_HANDLE, output->view, VK_IMAGE_LAYOUT_GENERAL } };
    const VkDescriptorType types[] = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                       VK_DESCRIPTOR_TYPE_STORAGE_IMAGE };
    VkWriteDescriptorSet writes[4] {};
    for (uint32_t i = 0; i < 4; i++)
    {
        writes[i] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        writes[i].dstSet = set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = types[i];
        writes[i].pImageInfo = &images[i];
    }
    d.UpdateDescriptorSets(d.handle, 4, writes, 0, nullptr);
    d.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, f.pipeline);
    d.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, f.layout, 0, 1, &set, 0, nullptr);
    d.CmdPushConstants(cmd, f.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
    d.CmdDispatch(cmd, (f.width + 7) / 8, (f.height + 7) / 8, 1);

    const auto* skip = static_cast<const Resource*>(need<void*>(params, "DLSSG.OutputDisableInterpolation"));
    if (!skip || skip->type != 1 || !skip->buffer.buffer || skip->buffer.size < 4)
        complain("OutputDisableInterpolation isn't a buffer");
    else if (const int cut = std::atoi(option("cut", "0").c_str()); cut && index == 1 && frame % unsigned(cut) == 0)
        d.CmdFillBuffer(cmd, skip->buffer.buffer, 0, 4, 1);
    return Success;
}

API Result NVSDK_NGX_VULKAN_Shutdown1(VkDevice device)
{
    const Call call("Shutdown1");
    for (const auto& [handle, f] : g_features)
        if (f->device->handle == device)
            complain("Shutdown1 before ReleaseFeature");
    if (g_devices.erase(device) == 0)
        complain("Shutdown1 for an unknown device");
    std::printf("fake_dlssg: shut down\n"), std::fflush(stdout);
    return Success;
}
