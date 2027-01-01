#include "framegen/dlssg_generator.hpp"
#include "core/custom_providers.hpp"
#include "core/log.hpp"
#include "inputs/ngx_parameters.hpp"
#include "layer/device_features.hpp"
#include "layer/spoofing.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <dlfcn.h>
#include <exception>
#include <limits>
#include <map>
#include <mutex>
#include <string_view>
#include <utility>
#include <vector>

namespace ns::framegen
{
namespace
{
using ngx::Parameter, ngx::Result;
using custom_providers::Kind;

constexpr uint32_t kVendorNvidia = 0x10DE;
constexpr unsigned long long kApplication = 0x1337; // as OptiScaler

// Other than in NVIDIA's header: games get these from the SDK, and the SDK's library and the driver's each have other arguments. These are the ones
// of the driver's feature libraries, NGX_SNIPPET_BUILD in the header
struct Functions
{
    Result (*Init_Ext)(unsigned long long app, const wchar_t* data_path, VkInstance, VkPhysicalDevice, VkDevice, int version, const Parameter*);
    Result (*Init_Ext2)(unsigned long long app, const wchar_t* data_path, VkInstance, VkPhysicalDevice, VkDevice, PFN_vkGetInstanceProcAddr,
                        PFN_vkGetDeviceProcAddr, int version, const Parameter*);
    Result (*Shutdown)();
    Result (*Shutdown1)(VkDevice);
    Result (*CreateFeature)(VkCommandBuffer, int feature, const Parameter*, ngx::Handle**);
    Result (*CreateFeature1)(VkDevice, VkCommandBuffer, int feature, const Parameter*, ngx::Handle**);
    Result (*ReleaseFeature)(ngx::Handle*);
    Result (*EvaluateFeature)(VkCommandBuffer, const ngx::Handle*, const Parameter*, void* progress);
    Result (*PopulateParameters_Impl)(Parameter*);
};

std::string describe(const char* what, Result result)
{
    const char* name = "";
    switch (result)
    {
    case ngx::FailFeatureNotSupported: name = ", feature not supported"; break;
    case ngx::Fail | 2: name = ", platform error"; break;
    case ngx::FailFeatureNotFound: name = ", feature not found"; break;
    case ngx::FailInvalidParameter: name = ", invalid parameter"; break;
    case ngx::FailNotInitialized: name = ", not initialized"; break;
    case ngx::Fail | 10: name = ", missing input"; break;
    case ngx::FailUnableToInitializeFeature: name = ", unable to initialize"; break;
    case ngx::Fail | 13: name = ", out of GPU memory"; break;
    }
    char text[128];
    std::snprintf(text, sizeof(text), "%s failed: %08X%s", what, result, name);
    return text;
}

// Can come from any thread of the library
void log_message(const char* message, int, int)
{
    std::string_view text = message ? message : "";
    while (text.ends_with('\n'))
        text.remove_suffix(1);
    LOG_DEBUG("dlssg: %.*s", int(text.size()), text.data());
}

// LIBRARIES -----------------------------
struct Library
{
    std::once_flag loaded;
    std::string name, error; // why it can't be used
    std::wstring folder = L"./";
    Functions call {};
    std::mutex mutex; // around every call: it may keep its state for itself, and one generator can go while the next is made
    std::atomic<uint32_t> max_generated { kMaxGenerated }; // what it said the last time
    std::vector<VkDevice> devices; // that it is initialized for, with g_mutex
};

// Around the calls. It may link libvulkan, and has to see the real GPU then
class Lock
{
  public:
    explicit Lock(Library& library) : m_lock(library.mutex) { spoofing::begin_skip(); }
    ~Lock() { spoofing::end_skip(); }

  private:
    std::lock_guard<std::mutex> m_lock;
};

// Never destroyed, other threads may still be in one when the game exits. The mutex isn't held during their calls: vkDestroyDevice takes it, with
// the loader's lock, which a library may be waiting for
auto& g_mutex = *new std::mutex;
auto& g_libraries = *new std::map<std::string, Library, custom_providers::NoCase>;

void load(Library& library)
{
    const auto exports = custom_providers::load(Kind::Dlssg, library.name);
    if (!exports || !exports->function)
    {
        library.error = "it can't be loaded: " + (exports ? exports->error : "it isn't there");
        return;
    }
    try
    {
        if (!exports->path.empty())
            library.folder = exports->path.parent_path().wstring() + L"/";
    }
    catch (const std::exception&) // not UTF-8
    {
    }
    auto& call = library.call;
#define NS_NGX(name) call.name = reinterpret_cast<decltype(call.name)>(exports->function("NVSDK_NGX_VULKAN_" #name))
    NS_NGX(Init_Ext);
    NS_NGX(Init_Ext2);
    NS_NGX(Shutdown);
    NS_NGX(Shutdown1);
    NS_NGX(CreateFeature);
    NS_NGX(CreateFeature1);
    NS_NGX(ReleaseFeature);
    NS_NGX(EvaluateFeature);
    NS_NGX(PopulateParameters_Impl);
#undef NS_NGX
    for (const auto& [there, what] : { std::pair(call.Init_Ext || call.Init_Ext2, "Init_Ext2"), std::pair(call.CreateFeature || call.CreateFeature1, "CreateFeature1"),
                                       std::pair(call.EvaluateFeature != nullptr, "EvaluateFeature"), std::pair(call.ReleaseFeature != nullptr, "ReleaseFeature") })
        if (!there && library.error.empty())
            library.error = std::string("it has no NVSDK_NGX_VULKAN_") + what;
}

Library& find_library(const std::string& name)
{
    std::lock_guard lock(g_mutex);
    auto& library = g_libraries[name];
    library.name = name;
    return library;
}

template <typename T> T reported(const Library& library, const char* name, T fallback)
{
    ngx::Parameters params;
    if (!library.call.PopulateParameters_Impl || ngx::failed(library.call.PopulateParameters_Impl(&params)))
        return fallback;
    return ngx::get(params, name, fallback);
}

// With its lock. Empty when it is ready for the device
std::string init(Library& library, const DeviceData& device, VkPhysicalDevice gpu)
{
    {
        std::lock_guard lock(g_mutex);
        if (std::ranges::find(library.devices, device.handle) != library.devices.end())
            return {};
    }

    // The loader's functions and handles, for libraries that also open libvulkan themselves
    void* loader = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_NOLOAD);
    const auto gipa = loader ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(loader, "vkGetInstanceProcAddr")) : nullptr;
    const auto gdpa = loader ? reinterpret_cast<PFN_vkGetDeviceProcAddr>(dlsym(loader, "vkGetDeviceProcAddr")) : nullptr;
    if (loader)
        dlclose(loader); // the game has it
    if (!gipa || !gdpa)
        return "there is no libvulkan.so.1";

    ngx::Parameters params;
    params.Set("Minimum.Logging.Level", 1u);
    params.Set("Log.Callback", reinterpret_cast<void*>(&log_message));
    params.Set("Disable.Other.Logging.Sinks", 1u);
    // NVIDIA's own asks NVIDIA's driver for it, and crashes when there is none. With it, it says that it can't run
    VkPhysicalDeviceProperties props;
    device.instance->GetPhysicalDeviceProperties(device.physical_device, &props);
    if (props.vendorID != kVendorNvidia)
        params.Set("Context.GPU.ArchID", 0x1B0);

    const auto& call = library.call;
    const auto* path = library.folder.c_str();
    const auto result = call.Init_Ext2
                            ? call.Init_Ext2(kApplication, path, device.instance->handle, gpu, device.handle, gipa, gdpa, ngx::SdkVersion, &params)
                            : call.Init_Ext(kApplication, path, device.instance->handle, gpu, device.handle, ngx::SdkVersion, &params);
    if (ngx::failed(result))
        return describe("Init", result);
    std::lock_guard lock(g_mutex);
    library.devices.push_back(device.handle);
    return {};
}

// GENERATOR -----------------------------
using Matrix = std::array<float, 16>; // rows, for row vectors
constexpr Matrix kIdentity { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };

// From view to clip space as D3D has it, left-handed, and back. All 0 when the input doesn't know the camera
std::pair<Matrix, Matrix> projection(const FrameData& data, float aspect)
{
    Matrix to_clip {}, to_view {};
    if (!(data.camera_near > 0.0f) || !std::isfinite(data.camera_near) || !(data.camera_far > data.camera_near) || !(data.camera_fov > 0.0f) || !(data.camera_fov < 3.1f))
        return { to_clip, to_view };
    const float y = 1.0f / std::tan(data.camera_fov / 2), x = y / aspect;
    // Depth is a + b / z
    const float n = data.camera_near, f = data.camera_far;
    float a = std::isfinite(f) ? f / (f - n) : 1.0f, b = -n * a;
    if (data.depth_inverted)
        a = std::isfinite(f) ? -n / (f - n) : 0.0f, b = -b; // 1 - a loses its digits
    to_clip = { x, 0, 0, 0, 0, y, 0, 0, 0, 0, a, 1, 0, 0, b, 0 };
    to_view = { 1 / x, 0, 0, 0, 0, 1 / y, 0, 0, 0, 0, 0, 1 / b, 0, 0, 1, -a / b };
    return { to_clip, to_view };
}

ngx::Resource image_resource(const Image& image, bool write)
{
    ngx::Resource resource {};
    resource.image = { image.view, image.image, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }, image.format, image.size.width, image.size.height };
    resource.read_write = write;
    return resource;
}

class DlssgGenerator : public Generator
{
  public:
    DlssgGenerator(Library& library, std::shared_ptr<DeviceData> device, const Target& target, uint32_t max_generated)
        : m_library(library), m_device(device), m_handle_of_device(device->handle), m_target(target), m_max(max_generated)
    {
    }
    ~DlssgGenerator() override
    {
        if (!m_handle)
            return;
        const Lock lock(m_library);
        if (const auto result = m_library.call.ReleaseFeature(m_handle); ngx::failed(result))
            LOG_WARN("dlssg: %s: %s", m_library.name.c_str(), describe("ReleaseFeature", result).c_str());
    }
    uint32_t max_generated() const override { return m_max; }
    std::string error() const override { return m_error; }

    Result generate(const GenerateInfo& info) override
    {
        const Lock lock(m_library);
        if (!m_handle && !create(info.cmd))
            return Result::Failed; // not tried again, the error stays

        // They are only looked at during the calls
        auto backbuffer = image_resource(info.backbuffer, false), depth = image_resource(info.data->depth, false), motion = image_resource(info.data->motion, false);
        ngx::Resource output {}, skip {};
        skip.buffer = { info.skip_flag, sizeof(uint32_t) };
        skip.type = 1;
        skip.read_write = true;
        auto [view_to_clip, clip_to_view] = projection(*info.data, float(m_target.size.width) / float(m_target.size.height));
        auto identity = kIdentity;

        const auto pointer = [&](const char* name, void* value) { m_params.Set(name, value); };
        pointer("DLSSG.Backbuffer", &backbuffer);
        pointer("DLSSG.Depth", &depth);
        pointer("DLSSG.MVecs", &motion);
        pointer("DLSSG.OutputInterpolated", &output);
        pointer("DLSSG.OutputDisableInterpolation", &skip);
        for (const char* name : { "DLSSG.HUDLess", "DLSSG.UI", "DLSSG.UIAlpha", "DLSSG.BidirectionalDistortionField", "DLSSG.OutputReal" })
            pointer(name, nullptr);
        pointer("DLSSG.CameraViewToClip", view_to_clip.data());
        pointer("DLSSG.ClipToCameraView", clip_to_view.data());
        for (const char* name : { "DLSSG.ClipToLensClip", "DLSSG.ClipToPrevClip", "DLSSG.PrevClipToClip" })
            pointer(name, identity.data());
        set_frame(info);

        const uint32_t count = uint32_t(info.outputs.size());
        m_params.Set("DLSSG.MultiFrameCount", count);
        for (uint32_t i = 0; i < count; i++)
        {
            output = image_resource(info.outputs[i], true);
            m_params.Set("DLSSG.MultiFrameIndex", i + 1);
            if (const auto result = m_library.call.EvaluateFeature(info.cmd, m_handle, &m_params, nullptr); ngx::failed(result))
            {
                m_error = describe("EvaluateFeature", result);
                m_broken = true; // it may have missed this frame
                return Result::Failed;
            }
        }
        m_error.clear();
        // Most copy the game's frame then, some do nothing
        const bool was_broken = std::exchange(m_broken, false);
        return info.data->reset || was_broken ? Result::Skipped : Result::Generated;
    }

  private:
    bool create(VkCommandBuffer cmd)
    {
        if (m_failed)
            return false;
        for (const char* name : { "Width", "DLSSG.Width" })
            m_params.Set(name, m_target.size.width);
        for (const char* name : { "Height", "DLSSG.Height" })
            m_params.Set(name, m_target.size.height);
        m_params.Set("DLSSG.BackbufferFormat", uint32_t(m_target.format));
        m_params.Set("CreationNodeMask", 1u);
        m_params.Set("VisibilityNodeMask", 1u);
        const auto device = m_device.lock();
        if (!device)
            return false;
        const spoofing::WithoutNvidiaDriver drivers(*device);
        const auto& call = m_library.call;
        const auto result = call.CreateFeature1 ? call.CreateFeature1(m_handle_of_device, cmd, ngx::FeatureFrameGeneration, &m_params, &m_handle)
                                                : call.CreateFeature(cmd, ngx::FeatureFrameGeneration, &m_params, &m_handle);
        if (!ngx::failed(result) && m_handle)
            return true;
        m_handle = nullptr;
        m_failed = true;
        m_error = describe("CreateFeature", result);
        return false;
    }

    void set_subrect(const std::string& name, VkExtent2D size)
    {
        m_params.Set((name + "SubrectBaseX").c_str(), 0u);
        m_params.Set((name + "SubrectBaseY").c_str(), 0u);
        m_params.Set((name + "SubrectWidth").c_str(), size.width);
        m_params.Set((name + "SubrectHeight").c_str(), size.height);
    }

    void set_frame(const GenerateInfo& info)
    {
        const auto& data = *info.data;
        auto& p = m_params;
        for (const char* name : { "DLSSG.Backbuffer", "DLSSG.InputBackbuffer", "DLSSG.OutputInterpolated" })
            set_subrect(name, m_target.size);
        set_subrect("DLSSG.Depth", data.depth_size);
        set_subrect("DLSSG.MVecs", data.motion_size);
        // OptiScaler's: what depth and motion vectors are in, its own are in TRANSFER_DST_OPTIMAL
        p.Set("OptiScaler.DLSSG.InputLayout", uint32_t(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));

        p.Set("DLSSG.BackbufferFrameID", static_cast<unsigned long long>(info.frame));
        p.Set("DLSSG.Reset", data.reset || m_broken ? 1u : 0u);
        // To pixels of the motion vectors' image. NVIDIA's header says to [-1, 1], but its library divides by the size itself
        p.Set("DLSSG.MvecScaleX", data.motion_scale[0]);
        p.Set("DLSSG.MvecScaleY", data.motion_scale[1]);
        p.Set("DLSSG.MvecDilated", data.motion_size == m_target.size && !(data.depth_size == m_target.size) ? 1u : 0u);
        p.Set("DLSSG.MvecJittered", data.jittered_motion ? 1u : 0u);
        p.Set("DLSSG.CameraMotionIncluded", 1u);
        p.Set("DLSSG.DepthInverted", data.depth_inverted ? 1u : 0u);
        p.Set("DLSSG.JitterOffsetX", data.jitter[0]);
        p.Set("DLSSG.JitterOffsetY", data.jitter[1]);
        p.Set("DLSSG.ColorBuffersHDR", 
              m_target.color_space == VK_COLOR_SPACE_HDR10_ST2084_EXT || m_target.color_space == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT ? 1u : 0u);
        p.Set("DLSSG.OrthoProjection", 0u);
        p.Set("DLSSG.NotRenderingGameFrames", 0u);
        // Not in NVIDIA's library. Nukem's dlssg-to-fsr3 does nothing without the first and takes over the command buffer without the other
        p.Set("DLSSG.EnableInterp", 1u);
        p.Set("DLSSG.IsRecording", 1u);

        p.Set("DLSSG.CameraNear", data.camera_near);
        // Programs with the FidelityFX API have the largest float for an endless one
        p.Set("DLSSG.CameraFar", data.camera_far > 1e30f ? std::numeric_limits<float>::infinity() : data.camera_far);
        p.Set("DLSSG.CameraFOV", data.camera_fov);
        p.Set("DLSSG.CameraAspectRatio", float(m_target.size.width) / float(m_target.size.height));
        p.Set("DLSSG.CameraPinholeOffsetX", 0.0f);
        p.Set("DLSSG.CameraPinholeOffsetY", 0.0f);
        // OptiScaler's for inputs without a camera
        const auto vector = [&](const std::string& name, float x, float y, float z) {
            p.Set(("DLSSG.Camera" + name + "X").c_str(), x);
            p.Set(("DLSSG.Camera" + name + "Y").c_str(), y);
            p.Set(("DLSSG.Camera" + name + "Z").c_str(), z);
        };
        vector("Pos", 0, 0, 0);
        vector("Up", 0, 0, 1);
        vector("Right", 0, 1, 0);
        vector("Fwd", 1, 0, 0);
    }

    Library& m_library;
    std::weak_ptr<DeviceData> m_device; // it has us
    VkDevice m_handle_of_device;
    Target m_target;
    uint32_t m_max;
    ngx::Parameters m_params;
    ngx::Handle* m_handle = nullptr;
    bool m_failed = false, m_broken = false;
    std::string m_error;
};

std::unique_ptr<Generator> create(Library& library, const std::shared_ptr<DeviceData>& device, const Target& target, std::string& error)
{
    const spoofing::WithoutNvidiaDriver drivers(*device);
    std::call_once(library.loaded, [&] { load(library); });
    error = library.error;
    if (!error.empty())
        return nullptr;
    const Lock lock(library);
    const auto available = [&] { return reported(library, "FrameGeneration.Available", 1) != 0; };
    constexpr const char* kUnavailable = "it says that it can't run here";
    error = available() ? init(library, *device, target.gpu) : kUnavailable;
    if (error.empty() && !available()) // it knows the GPU now
        error = kUnavailable;
    if (!error.empty())
        return nullptr;
    // NVIDIA's only knows the real number now
    const uint32_t max = std::clamp(reported(library, "DLSSG.MultiFrameCountMax", 1u), 1u, kMaxGenerated);
    library.max_generated = max;
    LOG_INFO("dlssg: %s is initialized, up to %uX", library.name.c_str(), max + 1);
    return std::make_unique<DlssgGenerator>(library, device, target, max);
}
} // namespace

GeneratorEntry dlssg_entry(const std::string& name)
{
    GeneratorEntry entry;
    entry.name = name;
    entry.tooltip = "Custom DLSSG from custom/" + name + "/dlssg";
    entry.problem = [user = custom_providers::requirements_user(Kind::Dlssg, name)](const DeviceData& device) {
        const auto* base = device.find_set(user, kBaseSet);
        return base && !base->missing.empty() ? "This GPU or driver can't run it, missing: " + base->missing : std::string();
    };
    auto& library = find_library(name);
    entry.max_generated = [&library] { return library.max_generated.load(); };
    entry.create = [&library](const std::shared_ptr<DeviceData>& device, const Target& target, std::string& error) { return create(library, device, target, error); };
    return entry;
}

void shutdown_dlssg(const DeviceData& device)
{
    std::vector<std::pair<Library*, bool>> libraries; // and whether it was the last device
    {
        std::lock_guard lock(g_mutex);
        for (auto& [name, library] : g_libraries)
            if (std::erase(library.devices, device.handle) != 0)
                libraries.emplace_back(&library, library.devices.empty());
    }
    for (const auto& [library, last] : libraries)
    {
        const Lock lock(*library);
        const auto& call = library->call;
        // The one for all devices only when this was the last
        const auto result = call.Shutdown1 ? call.Shutdown1(device.handle) : call.Shutdown && last ? call.Shutdown() : ngx::Success;
        if (ngx::failed(result))
            LOG_WARN("dlssg: %s: %s", library->name.c_str(), describe("Shutdown", result).c_str());
    }
}
} // namespace ns::framegen
