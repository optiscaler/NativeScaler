// Plays NVIDIA's NGX for the game: answers that DLSS is available, and hands its frames to upscaler.cpp.

#include "inputs/ngx.hpp"
#include "core/config.hpp"
#include "core/log.hpp"
#include "hooks/dl_hooks.hpp"
#include "inputs/ngx_types.hpp"
#include "upscalers/ffx_provider.hpp"
#include "upscalers/upscaler.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <dlfcn.h>
#include <link.h>
#include <map>
#include <mutex>
#include <string>
#include <strings.h>
#include <unordered_map>
#include <vector>

namespace ns::ngx
{
namespace
{
constexpr uint32_t kVendorNvidia = 0x10DE;

std::atomic<bool> g_emulating { false }, g_seen { false };

// PARAMETERS -----------------------------
class Parameters final : public Parameter
{
  public:
    void Set(const char* name, unsigned long long value) override { store(name, { Kind::Integer, value, 0, nullptr }); }
    void Set(const char* name, float value) override { store(name, { Kind::Float, 0, double(value), nullptr }); }
    void Set(const char* name, double value) override { store(name, { Kind::Float, 0, value, nullptr }); }
    void Set(const char* name, unsigned int value) override { store(name, { Kind::Integer, value, 0, nullptr }); }
    void Set(const char* name, int value) override
    {
        store(name, { Kind::Integer, uint64_t(int64_t(value)), 0, nullptr });
    }
    void SetD3D11(const char* name, void* value) override { Set(name, value); }
    void SetD3D12(const char* name, void* value) override { Set(name, value); }
    void Set(const char* name, void* value) override { store(name, { Kind::Pointer, 0, 0, value }); }

    Result Get(const char* name, unsigned long long* value) const override { return number(name, value); }
    Result Get(const char* name, float* value) const override { return number(name, value); }
    Result Get(const char* name, double* value) const override { return number(name, value); }
    Result Get(const char* name, unsigned int* value) const override { return number(name, value); }
    Result Get(const char* name, int* value) const override { return number(name, value); }
    Result GetD3D11(const char* name, void** value) const override { return Get(name, value); }
    Result GetD3D12(const char* name, void** value) const override { return Get(name, value); }
    Result Get(const char* name, void** value) const override
    {
        std::lock_guard lock(m_mutex);
        const auto* v = find(name);
        if (!v || !value || v->kind != Kind::Pointer)
            return FailUnsupportedParameter;
        *value = v->pointer;
        return Success;
    }

    void Reset() override
    {
        std::lock_guard lock(m_mutex);
        m_values.clear();
    }

  private:
    enum class Kind { Integer, Float, Pointer };
    struct Value
    {
        Kind kind;
        uint64_t integer; // sign extended
        double real;
        void* pointer;
    };

    void store(const char* name, const Value& value)
    {
        if (!name)
            return;
        std::lock_guard lock(m_mutex);
        if (const auto it = m_values.find(std::string_view(name)); it != m_values.end())
            it->second = value;
        else
            m_values.emplace(name, value);
    }

    const Value* find(const char* name) const
    {
        const auto it = name ? m_values.find(std::string_view(name)) : m_values.end();
        return it != m_values.end() ? &it->second : nullptr;
    }

    // Numbers convert into each other, games set a float and read an int and the other way around
    template <typename T> Result number(const char* name, T* value) const
    {
        std::lock_guard lock(m_mutex);
        const auto* v = find(name);
        if (!v || !value || v->kind == Kind::Pointer)
            return FailUnsupportedParameter;
        *value = v->kind == Kind::Float ? T(v->real) : T(int64_t(v->integer));
        return Success;
    }

    mutable std::mutex m_mutex;
    std::map<std::string, Value, std::less<>> m_values;
};

template <typename T> T get(const Parameter& params, const char* name, T fallback)
{
    T value {};
    return params.Get(name, &value) == Success ? value : fallback;
}

// Render sizes as OptiScaler and the FSR presets have them
float default_ratio(Quality quality)
{
    switch (quality)
    {
    case Quality::UltraPerformance: return 3.0f;
    case Quality::Performance: return 2.0f;
    case Quality::Balanced: return 1.7f;
    case Quality::Quality: return 1.5f;
    case Quality::UltraQuality: return 1.3f;
    case Quality::DLAA: return 1.0f;
    }
    return 1.7f;
}

Result optimal_settings(Parameter* params)
{
    if (!params)
        return FailInvalidParameter;
    const uint32_t width = get(*params, "Width", 0u), height = get(*params, "Height", 0u);
    const int quality = get(*params, "PerfQualityValue", int(Quality::Balanced));
    float ratio = upscaler::ratio_override(quality);
    if (!(ratio > 0.0f))
        ratio = default_ratio(Quality(quality));

    const auto scaled = [](uint32_t size, float r) { return uint32_t(float(size) / r); };
    const uint32_t out_width = scaled(width, ratio), out_height = scaled(height, ratio);
    params->Set("OutWidth", out_width);
    params->Set("OutHeight", out_height);
    params->Set("Scale", 1.0f / ratio);
    params->Set("SuperSampling.ScaleFactor", 1.0f / ratio);
    // The range for dynamic resolution, NVIDIA's is 0.5 to 1.0. None above the output size, which needs ExtendedLimits
    params->Set("DLSS.Get.Dynamic.Min.Render.Width", out_width > width ? out_width : std::min(out_width, width / 2));
    params->Set("DLSS.Get.Dynamic.Min.Render.Height", out_width > width ? out_height : std::min(out_height, height / 2));
    params->Set("DLSS.Get.Dynamic.Max.Render.Width", std::max(out_width, width));
    params->Set("DLSS.Get.Dynamic.Max.Render.Height", std::max(out_height, height));
    params->Set("SizeInBytes", (unsigned long long) width * height * 31);
    LOG_DEBUG("ngx: optimal settings for %ux%u, quality %d: %ux%u", width, height, quality, out_width, out_height);
    return Success;
}

Result get_stats(Parameter* params)
{
    if (!params)
        return FailInvalidParameter;
    params->Set("SizeInBytes", (unsigned long long) get(*params, "Width", 1920u) * get(*params, "Height", 1080u) * 31);
    return Success;
}

void populate(Parameters& p)
{
    p.Set("SuperSampling.Available", 1);
    p.Set("SuperSampling.NeedsUpdatedDriver", 0);
    p.Set("SuperSampling.MinDriverVersionMajor", 0u);
    p.Set("SuperSampling.MinDriverVersionMinor", 0u);
    p.Set("SuperSampling.FeatureInitResult", int(Success));
    for (const std::string feature : { "SuperSamplingDenoising", "FrameInterpolation", "FrameGeneration" })
    {
        p.Set((feature + ".Available").c_str(), 0);
        p.Set((feature + ".NeedsUpdatedDriver").c_str(), 0);
        p.Set((feature + ".FeatureInitResult").c_str(), int(FailFeatureNotSupported));
    }
    p.Set("DLSSOptimalSettingsCallback", reinterpret_cast<void*>(&optimal_settings));
    p.Set("DLSSGetStatsCallback", reinterpret_cast<void*>(&get_stats));
    p.Set("Sharpness", 0.0f);
    p.Set("MV.Scale.X", 1.0f);
    p.Set("MV.Scale.Y", 1.0f);
    p.Set("DLSS.Exposure.Scale", 1.0f);
    p.Set("PerfQualityValue", 0);
}

// FEATURES -----------------------------
struct Entry
{
    Handle handle; // what the game gets
    VkDevice device;
    std::shared_ptr<upscaler::Feature> feature;
    VkExtent2D render;
};

std::mutex g_mutex;
std::vector<std::shared_ptr<DeviceData>> g_devices; // initialized ones, the last is used when a call doesn't name one
VkPhysicalDevice g_gpu = VK_NULL_HANDLE; // the game's handle, not the one layers get, see upscaler::create
std::unordered_map<uint32_t, std::unique_ptr<Entry>> g_entries;
uint32_t g_next_id = 1;

std::shared_ptr<DeviceData> current_device()
{
    std::lock_guard lock(g_mutex);
    return g_devices.empty() ? nullptr : g_devices.back();
}

Result init(VkPhysicalDevice gpu, VkDevice handle, const char* application)
{
    const auto device = find_device(handle);
    if (!device || !ffx::available(*device))
    {
        LOG_ERROR("ngx: Init from %s refused, %s", application,
                  device ? "the device lacks what the upscalers need" : "the layer doesn't know the device");
        return FailFeatureNotSupported;
    }
    std::lock_guard lock(g_mutex);
    std::erase(g_devices, device);
    g_devices.push_back(device);
    g_gpu = gpu;
    LOG_INFO("ngx: initialized (application %s), DLSS is handled by FSR", application);
    return Success;
}

// Of one device or, without one, of all. Returns how many are left
int shutdown(VkDevice device)
{
    std::vector<std::unique_ptr<Entry>> entries;
    int left;
    {
        std::lock_guard lock(g_mutex);
        std::erase_if(g_devices, [&](const auto& data) { return !device || data->handle == device; });
        std::erase_if(g_entries, [&](auto& entry) {
            if (device && entry.second->device != device)
                return false;
            entries.push_back(std::move(entry.second));
            return true;
        });
        left = int(g_devices.size());
    }
    for (const auto& entry : entries)
        upscaler::release(entry->feature);
    LOG_INFO("ngx: shut down, %d devices left", left);
    return left;
}

Result create(std::shared_ptr<DeviceData> device, int feature, const Parameter* params, Handle** handle)
{
    if (!device)
        return FailNotInitialized;
    if (!params || !handle)
        return FailInvalidParameter;
    if (feature != FeatureSuperSampling)
    {
        LOG_WARN("ngx: feature %d isn't supported", feature);
        return FailFeatureNotSupported;
    }

    const auto flags = uint32_t(get(*params, "DLSS.Feature.Create.Flags", 0));
    upscaler::CreateInfo info;
    info.render = { get(*params, "Width", 0u), get(*params, "Height", 0u) };
    info.output = { get(*params, "OutWidth", 0u), get(*params, "OutHeight", 0u) };
    info.hdr = flags & IsHDR;
    info.low_res_motion = flags & MVLowRes;
    info.jittered_motion = flags & MVJittered;
    info.depth_inverted = flags & DepthInverted;
    info.auto_exposure = flags & AutoExposure;
    LOG_INFO("ngx: create DLSS %ux%u -> %ux%u, quality %d, flags %x", info.render.width, info.render.height,
             info.output.width, info.output.height, get(*params, "PerfQualityValue", -1), flags);
    if (!info.render.width || !info.render.height || !info.output.width || !info.output.height)
        return FailInvalidParameter;

    auto entry = std::make_unique<Entry>();
    entry->render = info.render;
    entry->device = device->handle;
    VkPhysicalDevice gpu;
    {
        std::lock_guard lock(g_mutex);
        gpu = g_gpu;
    }
    entry->feature = upscaler::create(std::move(device), gpu, info);
    if (!entry->feature)
        return FailUnableToInitializeFeature;
    std::lock_guard lock(g_mutex);
    entry->handle.id = g_next_id++;
    *handle = &entry->handle;
    g_entries[entry->handle.id] = std::move(entry);
    return Success;
}

upscaler::Image image(const Parameter& params, const char* name)
{
    void* pointer = nullptr;
    if (params.Get(name, &pointer) != Success || !pointer)
        return {};
    const auto& r = *static_cast<const Resource*>(pointer);
    if (r.type != 0)
        return {};
    return { r.image.image, r.image.format, r.image.range.aspectMask, { r.image.width, r.image.height } };
}

Result evaluate(VkCommandBuffer cmd, const Handle* handle, const Parameter* params)
{
    if (!cmd || !handle || !params)
        return FailInvalidParameter;
    std::shared_ptr<upscaler::Feature> feature;
    upscaler::DispatchInfo info;
    {
        std::lock_guard lock(g_mutex);
        const auto it = g_entries.find(handle->id);
        if (it == g_entries.end())
            return FailFeatureNotFound;
        feature = it->second->feature;
        info.render = it->second->render;
    }

    const auto& p = *params;
    info.cmd = cmd;
    info.color = image(p, "Color");
    info.depth = image(p, "Depth");
    info.motion = image(p, "MotionVectors");
    info.output = image(p, "Output");
    info.exposure = image(p, "ExposureTexture");
    info.mask = image(p, "DLSS.Input.Bias.Current.Color.Mask");
    if (const uint32_t w = get(p, "DLSS.Render.Subrect.Dimensions.Width", 0u),
        h = get(p, "DLSS.Render.Subrect.Dimensions.Height", 0u); w && h)
        info.render = { w, h };
    info.jitter[0] = get(p, "Jitter.Offset.X", 0.0f);
    info.jitter[1] = get(p, "Jitter.Offset.Y", 0.0f);
    info.motion_scale[0] = get(p, "MV.Scale.X", 1.0f);
    info.motion_scale[1] = get(p, "MV.Scale.Y", 1.0f);
    info.sharpness = get(p, "Sharpness", 0.0f);
    info.pre_exposure = get(p, "DLSS.Pre.Exposure", 1.0f);
    info.frame_time = get(p, "FrameTimeDeltaInMsec", 0.0f);
    info.reset = get(p, "Reset", 0) != 0;
    if (!info.color || !info.motion || !info.output)
        return FailInvalidParameter;

    // The FFX API has no offsets into its resources. OptiScaler copies the parts out, not needed so far
    static std::atomic<bool> warned { false };
    for (const char* name : { "DLSS.Input.Color.Subrect.Base.X", "DLSS.Input.Color.Subrect.Base.Y",
                              "DLSS.Input.Depth.Subrect.Base.X", "DLSS.Input.Depth.Subrect.Base.Y",
                              "DLSS.Input.MV.Subrect.Base.X", "DLSS.Input.MV.Subrect.Base.Y",
                              "DLSS.Output.Subrect.Base.X", "DLSS.Output.Subrect.Base.Y" })
        if (const uint32_t base = get(p, name, 0u); base && !warned.exchange(true))
            LOG_ERROR("ngx: %s is %u, offsets aren't supported and the image will be wrong", name, base);

    return upscaler::dispatch(*feature, info) ? Success : Fail;
}

// ENTRY POINTS -----------------------------
// As libnvsdk_ngx declares them. The parameters behind the device differ between SDK versions, they aren't read.
Result Init(unsigned long long app, const wchar_t*, VkInstance, VkPhysicalDevice gpu, VkDevice device)
{
    return init(gpu, device, std::to_string(app).c_str());
}
Result Init_with_ProjectID(const char* project, int, const char*, const wchar_t*, VkInstance, VkPhysicalDevice gpu,
                           VkDevice device)
{
    return init(gpu, device, project ? project : "");
}
Result Shutdown()
{
    shutdown(VK_NULL_HANDLE);
    return Success;
}
Result Shutdown1(VkDevice device)
{
    shutdown(device);
    return Success;
}

Result GetParameters(Parameter** out)
{
    if (!out)
        return FailInvalidParameter;
    static Parameters* shared = [] { // the game never frees it
        auto* p = new Parameters;
        populate(*p);
        return p;
    }();
    *out = shared;
    return Success;
}
Result AllocateParameters(Parameter** out)
{
    if (!out)
        return FailInvalidParameter;
    *out = new Parameters;
    return Success;
}
Result GetCapabilityParameters(Parameter** out)
{
    if (!out)
        return FailInvalidParameter;
    auto* p = new Parameters;
    populate(*p);
    *out = p;
    return Success;
}
Result DestroyParameters(Parameter* params)
{
    if (!params)
        return FailInvalidParameter;
    delete static_cast<Parameters*>(params);
    return Success;
}
Result GetScratchBufferSize(int, const Parameter*, size_t* size)
{
    if (!size)
        return FailInvalidParameter;
    *size = 0;
    return Success;
}

Result CreateFeature(VkCommandBuffer, int feature, const Parameter* params, Handle** handle)
{
    return create(current_device(), feature, params, handle);
}
Result CreateFeature1(VkDevice device, VkCommandBuffer, int feature, const Parameter* params, Handle** handle)
{
    auto data = find_device(device);
    return create(data && ffx::available(*data) ? std::move(data) : nullptr, feature, params, handle);
}
Result ReleaseFeature(Handle* handle)
{
    if (!handle)
        return FailInvalidParameter;
    std::unique_ptr<Entry> entry;
    {
        std::lock_guard lock(g_mutex);
        auto node = g_entries.extract(handle->id);
        if (node.empty())
            return FailFeatureNotFound;
        entry = std::move(node.mapped());
    }
    upscaler::release(entry->feature);
    return Success;
}
Result EvaluateFeature(VkCommandBuffer cmd, const Handle* handle, const Parameter* params, void*)
{
    return evaluate(cmd, handle, params);
}

Result RequiredExtensions(uint32_t* instance_count, const char*** instance, uint32_t* device_count, const char*** device)
{
    // The layer adds what is needed itself
    static const char* none[] = { nullptr };
    if (instance_count)
        *instance_count = 0;
    if (instance)
        *instance = none;
    if (device_count)
        *device_count = 0;
    if (device)
        *device = none;
    return Success;
}
Result GetFeatureRequirements(VkInstance, VkPhysicalDevice, const FeatureDiscoveryInfo* info, FeatureRequirement* out)
{
    if (!info || !out)
        return FailInvalidParameter;
    *out = {};
    if (info->feature == FeatureSuperSampling)
        return Success;
    out->unsupported = AdapterUnsupported;
    return FailFeatureNotSupported;
}
Result GetFeatureInstanceExtensionRequirements(const FeatureDiscoveryInfo*, uint32_t* count, VkExtensionProperties** out)
{
    static VkExtensionProperties none {};
    if (!count)
        return FailInvalidParameter;
    *count = 0;
    if (out)
        *out = &none;
    return Success;
}
Result GetFeatureDeviceExtensionRequirements(VkInstance, VkPhysicalDevice, const FeatureDiscoveryInfo* info,
                                             uint32_t* count, VkExtensionProperties** out)
{
    return GetFeatureInstanceExtensionRequirements(info, count, out);
}

} // namespace

// THE DRIVER'S LIBRARY -----------------------------
// The SDK itself, a static library in most games, only opens libnvidia-ngx.so.1 and calls its functions. They have the
// SDK's names, but where the SDK's own take the version last, these have it in front of the feature info. Read from
// the SDK 2.4.0, 3.7.20 and 310.9.16.
#define NS_CORE extern "C" __attribute__((visibility("default"))) Result
#define NS_CORE_FORWARD(name, parameters, arguments)                                                                 \
    NS_CORE NVSDK_NGX_VULKAN_##name parameters { return name arguments; }

NS_CORE NVSDK_NGX_VULKAN_Init(unsigned long long app, const wchar_t* path, VkInstance instance, VkPhysicalDevice gpu,
                              VkDevice device, int version)
{
    LOG_DEBUG("ngx: SDK version %x", version);
    return Init(app, path, instance, gpu, device);
}
NS_CORE NVSDK_NGX_VULKAN_Init_Ext(unsigned long long app, const wchar_t* path, VkInstance instance, VkPhysicalDevice gpu,
                                  VkDevice device, int version, const void* /*info*/)
{
    return NVSDK_NGX_VULKAN_Init(app, path, instance, gpu, device, version);
}
NS_CORE NVSDK_NGX_VULKAN_Init_Ext2(unsigned long long app, const wchar_t* path, VkInstance instance, VkPhysicalDevice gpu,
                                   VkDevice device, PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr, int version,
                                   const void* /*info*/)
{
    return NVSDK_NGX_VULKAN_Init(app, path, instance, gpu, device, version);
}
NS_CORE NVSDK_NGX_VULKAN_Init_ProjectID(const char* project, int engine, const char* engine_version, const wchar_t* path,
                                        VkInstance instance, VkPhysicalDevice gpu, VkDevice device, int version,
                                        const void* /*info*/)
{
    LOG_DEBUG("ngx: SDK version %x", version);
    return Init_with_ProjectID(project, engine, engine_version, path, instance, gpu, device);
}
NS_CORE NVSDK_NGX_VULKAN_Init_ProjectID_Ext(const char* project, int engine, const char* engine_version, const wchar_t* path,
                                            VkInstance instance, VkPhysicalDevice gpu, VkDevice device,
                                            PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr, int version, const void* info)
{
    return NVSDK_NGX_VULKAN_Init_ProjectID(project, engine, engine_version, path, instance, gpu, device, version, info);
}
NS_CORE_FORWARD(Shutdown, (), ())
// With none left the SDK forgets all functions and looks them up again at the next Init
NS_CORE NVSDK_NGX_VULKAN_Shutdown1(VkDevice device, int* left)
{
    const int devices = shutdown(device);
    if (left)
        *left = devices;
    return Success;
}
NS_CORE_FORWARD(GetParameters, (Parameter** out), (out))
NS_CORE_FORWARD(AllocateParameters, (Parameter** out), (out))
NS_CORE_FORWARD(GetCapabilityParameters, (Parameter** out), (out))
NS_CORE_FORWARD(DestroyParameters, (Parameter* params), (params))
NS_CORE_FORWARD(GetScratchBufferSize, (int feature, const Parameter* params, size_t* size), (feature, params, size))
NS_CORE_FORWARD(CreateFeature, (VkCommandBuffer cmd, int feature, const Parameter* params, Handle** handle),
                (cmd, feature, params, handle))
NS_CORE_FORWARD(CreateFeature1, (VkDevice device, VkCommandBuffer cmd, int feature, const Parameter* params, Handle** handle),
                (device, cmd, feature, params, handle))
NS_CORE_FORWARD(ReleaseFeature, (Handle* handle), (handle))
NS_CORE_FORWARD(EvaluateFeature, (VkCommandBuffer cmd, const Handle* handle, const Parameter* params, void* callback),
                (cmd, handle, params, callback))
// The SDK answers this one itself, with a fixed list. Here for programs that load the driver's library on their own
NS_CORE_FORWARD(RequiredExtensions, (uint32_t* instance_count, const char*** instance, uint32_t* device_count, const char*** device),
                (instance_count, instance, device_count, device))
NS_CORE_FORWARD(GetFeatureRequirements,
                (VkInstance instance, VkPhysicalDevice gpu, const FeatureDiscoveryInfo* info, FeatureRequirement* out),
                (instance, gpu, info, out))
NS_CORE_FORWARD(GetFeatureInstanceExtensionRequirements,
                (const FeatureDiscoveryInfo* info, uint32_t* count, VkExtensionProperties** out), (info, count, out))
NS_CORE_FORWARD(GetFeatureDeviceExtensionRequirements,
                (VkInstance instance, VkPhysicalDevice gpu, const FeatureDiscoveryInfo* info, uint32_t* count, VkExtensionProperties** out),
                (instance, gpu, info, count, out))
NS_CORE NVSDK_NGX_UpdateFeature(const void* /*application*/, int feature)
{
    LOG_DEBUG("ngx: update of feature %d", feature);
    return Success;
}
#undef NS_CORE_FORWARD
#undef NS_CORE

namespace
{
#define NS_NGX(name) { "NVSDK_NGX_VULKAN_" #name, reinterpret_cast<void*>(&NVSDK_NGX_VULKAN_##name) }
const dl::Function kCoreFunctions[] = {
    NS_NGX(Init),
    NS_NGX(Init_Ext),
    NS_NGX(Init_Ext2),
    NS_NGX(Init_ProjectID),
    NS_NGX(Init_ProjectID_Ext),
    NS_NGX(Shutdown),
    NS_NGX(Shutdown1),
    NS_NGX(GetParameters),
    NS_NGX(AllocateParameters),
    NS_NGX(GetCapabilityParameters),
    NS_NGX(DestroyParameters),
    NS_NGX(GetScratchBufferSize),
    NS_NGX(CreateFeature),
    NS_NGX(CreateFeature1),
    NS_NGX(ReleaseFeature),
    NS_NGX(EvaluateFeature),
    NS_NGX(RequiredExtensions),
    NS_NGX(GetFeatureRequirements),
    NS_NGX(GetFeatureInstanceExtensionRequirements),
    NS_NGX(GetFeatureDeviceExtensionRequirements),
    { "NVSDK_NGX_UpdateFeature", reinterpret_cast<void*>(&NVSDK_NGX_UpdateFeature) },
};
#undef NS_NGX

// What a game with a shared libnvsdk_ngx.so imports. NVSDK_NGX_Parameter_* aren't here: they only call through the vtable
// of the object they get
#define NS_NGX(name, function) { "NVSDK_NGX_VULKAN_" name, reinterpret_cast<void*>(&function) }
const dl::Function kSdkFunctions[] = {
    NS_NGX("Init", Init),
    NS_NGX("Init_with_ProjectID", Init_with_ProjectID),
    NS_NGX("Shutdown", Shutdown),
    NS_NGX("Shutdown1", Shutdown1),
    NS_NGX("GetParameters", GetParameters),
    NS_NGX("AllocateParameters", AllocateParameters),
    NS_NGX("GetCapabilityParameters", GetCapabilityParameters),
    NS_NGX("DestroyParameters", DestroyParameters),
    NS_NGX("GetScratchBufferSize", GetScratchBufferSize),
    NS_NGX("CreateFeature", CreateFeature),
    NS_NGX("CreateFeature1", CreateFeature1),
    NS_NGX("ReleaseFeature", ReleaseFeature),
    NS_NGX("EvaluateFeature", EvaluateFeature),
    NS_NGX("EvaluateFeature_C", EvaluateFeature),
    NS_NGX("RequiredExtensions", RequiredExtensions),
    NS_NGX("GetFeatureRequirements", GetFeatureRequirements),
    NS_NGX("GetFeatureInstanceExtensionRequirements", GetFeatureInstanceExtensionRequirements),
    NS_NGX("GetFeatureDeviceExtensionRequirements", GetFeatureDeviceExtensionRequirements),
};
#undef NS_NGX

// Not the features, libnvidia-ngx-dlss.so.*
bool is_core(const char* path)
{
    const auto name = dl::file_name(path);
    return name == "libnvidia-ngx.so" || name.starts_with("libnvidia-ngx.so.");
}

std::vector<uintptr_t> excluded_modules()
{
    std::vector<uintptr_t> excluded;
    dl_iterate_phdr([](dl_phdr_info* info, size_t, void* user) {
        if (dl::file_name(info->dlpi_name).starts_with("libnvidia-ngx"))
            for (int i = 0; i < info->dlpi_phnum; i++)
                if (info->dlpi_phdr[i].p_type == PT_LOAD)
                    static_cast<std::vector<uintptr_t>*>(user)->push_back(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
        return 0;
    }, &excluded);
    return excluded;
}

const dl::Library kLibrary {
    .log = "ngx",
    .functions = kCoreFunctions,
    .imports = kSdkFunctions,
    .matches = is_core,
    // A global NVSDK_NGX_VULKAN_Init is the SDK's, with other parameters
    .in_global_scope = [] { return false; },
    .excluded = excluded_modules,
    .seen = [](const char* how, const char*) {
        if (!g_seen.exchange(true))
            LOG_INFO("ngx: the game uses DLSS (%s)", how);
    },
};
} // namespace

bool decide(const InstanceData& instance)
{
    static std::mutex mutex;
    static bool decided = false;
    std::lock_guard lock(mutex);
    if (decided)
        return g_emulating;

    if (!config().EnableDlssInputs.value_or_default())
    {
        LOG_INFO("ngx: off in the config, the game's DLSS is left alone");
        decided = true;
        return false;
    }
    const auto& wanted = config().VulkanUpscaler;
    if (wanted.has_value() && strcasecmp(wanted.value().c_str(), "dlss") == 0)
    {
        LOG_INFO("ngx: VulkanUpscaler is dlss, the game's DLSS is left alone");
        decided = true;
        return false;
    }
    if (!wanted.has_value() && instance.EnumeratePhysicalDevices)
    {
        uint32_t count = 0;
        instance.EnumeratePhysicalDevices(instance.handle, &count, nullptr);
        std::vector<VkPhysicalDevice> gpus(count);
        instance.EnumeratePhysicalDevices(instance.handle, &count, gpus.data());
        for (uint32_t i = 0; i < count; i++)
        {
            VkPhysicalDeviceProperties props;
            instance.GetPhysicalDeviceProperties(gpus[i], &props);
            if (props.vendorID != kVendorNvidia)
                continue;
            LOG_INFO("ngx: %s runs DLSS itself, set VulkanUpscaler to ffx to replace it", props.deviceName);
            decided = true;
            return false;
        }
    }
    decided = true;
    g_emulating = true;
    return true;
}

bool emulating() { return g_emulating; }
bool seen() { return g_seen; }

void install_hooks()
{
    if (!g_emulating)
        return;
    static std::once_flag once;
    std::call_once(once, [] {
        dl::add(kLibrary);
        dl::install();
        LOG_INFO("ngx: hooked, %d dlopen and dlsym slots, %d import slots", dl::slots(), dl::import_slots(kLibrary));
        // The SDK opens the driver's library before there is an instance when the game calls NVSDK_NGX_UpdateFeature. It
        // keeps that function for good, while handles from before are caught in dlsym.
        for (const auto& path : dl::loaded(is_core))
            if (void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_NOLOAD))
                LOG_INFO("ngx: %s was loaded before us, %d saved function pointers replaced", path.c_str(),
                         dl::replace_saved(kLibrary, handle));
    });
}
} // namespace ns::ngx
