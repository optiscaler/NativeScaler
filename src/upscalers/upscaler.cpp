#include "upscalers/upscaler.hpp"
#include "core/config.hpp"
#include "core/log.hpp"
#include "framegen/framegen.hpp"
#include "layer/device_features.hpp"
#include "layer/spoofing.hpp"
#include "menu/notifications.hpp"
#include "upscalers/ffx_provider.hpp"
#include "upscalers/gpu_time.hpp"
#include "upscalers/post_process.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <strings.h>
#include <tuple>
#include <utility>
#include <vector>

namespace ns::upscaler
{
namespace
{
using Clock = std::chrono::steady_clock;

// After the GPU has passed a context's last dispatch, for the rest of the command buffer that has it
constexpr auto kReleaseDelay = std::chrono::milliseconds(100);
// Until a dispatch that never finished counts as thrown away without being submitted
constexpr auto kReleaseAnyway = std::chrono::seconds(5);
// Presents and time without a dispatch. Both, as VR frames and those of a mirror window have nothing to do with each other
constexpr uint64_t kFrozenAfter = 10;
constexpr auto kFrozenAfterTime = std::chrono::milliseconds(300);

// FSR 3.1's own settings, with the values a new context has. The keys are FfxApiConfigureUpscaleKey
struct Fsr31Tuning
{
    float velocity = 1.0f, reactive_scale = 1.0f, shading_scale = 1.0f, acc_add_per_frame = 0.333f, min_dis_occ_acc = -0.333f;
};

struct Settings
{
    Choice choice = Choice::Ffx;
    std::string custom; // its name
    int version = 0;    // in the list of the custom one, or the FFX library's
    bool debug_view = false, watermark = false;
    bool non_linear = false, srgb = false, pq = false;
    std::optional<bool> auto_exposure, hdr, depth_inverted, jitter_cancellation, display_resolution;
    bool disable_mask = false, mask_for_transparency = true, mask_for_reactive = false;
    std::optional<float> sharpness;
    Fsr31Tuning fsr31;
    bool use_input_camera = true;
    float camera_near = 0.1f, camera_far = 100000.0f;
    std::optional<float> vertical_fov, horizontal_fov; // degrees
    std::array<float, 6> ratios {}; // by NGX quality value
    post::Settings post;
};

// When a feature was used
struct LastUse
{
    uint64_t present = 0;
    Clock::time_point time {};
};

std::mutex g_mutex; // the settings, the status of every feature and the list of retired contexts
Settings g_settings;
Status g_status; // of the feature that was created or dispatched last
const Feature* g_status_of = nullptr; // only compared, it may be gone
LastUse g_last_use;
std::vector<std::weak_ptr<Feature>> g_features;

std::atomic<uint64_t> g_presents { 0 };
std::atomic<uint32_t> g_generation { 0 }; // of the contexts, a plugin can ask for new ones

// Held around every call into a provider. They link libvulkan and choose by the GPU, so they have to see the real one
class ProviderMutex
{
  public:
    void lock()
    {
        m_mutex.lock();
        spoofing::begin_skip();
    }
    bool try_lock()
    {
        const bool locked = m_mutex.try_lock();
        if (locked)
            spoofing::begin_skip();
        return locked;
    }
    void unlock()
    {
        spoofing::end_skip();
        m_mutex.unlock();
    }

  private:
    std::mutex m_mutex;
};
ProviderMutex g_provider_mutex; // creating a context takes long, never wait for this one while presenting
thread_local bool t_skip_wait_idle = false;
thread_local std::string t_message;

// Tells when the GPU is through with a context's dispatches. Counting presents doesn't: a VR game may never present, and
// its mirror window may present faster than frames go to the headset. So each dispatch ends with an event.
struct Completion
{
    std::vector<VkEvent> events;
    VkEvent last = VK_NULL_HANDLE; // of the newest dispatch, null when nothing was recorded
    bool unknown = false;

    void mark(const DeviceData& device, VkCommandBuffer cmd)
    {
        last = VK_NULL_HANDLE;
        for (const auto event : events)
            if (!last && device.GetEventStatus(device.handle, event) == VK_EVENT_SET)
                last = event;
        if (last)
        {
            device.ResetEvent(device.handle, last);
        }
        else if (const VkEventCreateInfo info { VK_STRUCTURE_TYPE_EVENT_CREATE_INFO };
                 events.size() < 16 && device.CreateEvent(device.handle, &info, nullptr, &last) == VK_SUCCESS)
        {
            events.push_back(last);
        }
        unknown = !last; // more dispatches under way than there should be
        if (last)
            device.CmdSetEvent(cmd, last, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    }
    bool finished(const DeviceData& device) const
    {
        return !unknown && (!last || device.GetEventStatus(device.handle, last) != VK_EVENT_RESET);
    }
};

struct Retired
{
    VkDevice device;
    const ffx::Provider* provider; // the one the context is from
    ffxContext context;
    std::shared_ptr<GpuTime> timing; // goes with the last copy of this, like post
    Completion completion;
    Clock::time_point since = Clock::now();
    std::optional<Clock::time_point> finished {};
    std::shared_ptr<post::PostProcess> post {};
};
std::vector<Retired> g_retired;

Settings settings()
{
    std::lock_guard lock(g_mutex);
    return g_settings;
}

void provider_message(uint32_t type, const wchar_t* message)
{
    std::string text; // the messages are ASCII, and wide printf depends on the game's locale
    for (; message && *message; message++)
        text += *message < 0x80 ? char(*message) : '?';
    if (type == FFX_API_MESSAGE_TYPE_ERROR)
        t_message = text;
    static std::string last; // under g_provider_mutex, like every call into the provider
    if (text == last)
        return; // with every frame
    last = text;
    log::write(type == FFX_API_MESSAGE_TYPE_ERROR ? log::Level::Error : log::Level::Warn, "ffx: %s", text.c_str());
}

FfxApiResource resource(const Image& image, uint32_t state)
{
    FfxApiResource r {};
    if (!image)
        return r;
    r.resource = reinterpret_cast<void*>(image.image);
    r.state = state;
    auto& d = r.description;
    d.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
    d.format = image.api_format ? image.api_format : ffx::surface_format(image.format);
    d.width = image.size.width;
    d.height = image.size.height;
    d.depth = 1;
    d.mipCount = 1;
    d.usage = FFX_API_RESOURCE_USAGE_READ_ONLY;
    if (state == FFX_API_RESOURCE_STATE_UNORDERED_ACCESS)
        d.usage |= FFX_API_RESOURCE_USAGE_UAV;
    // The provider picks the view format from these. From the format, games pass depth with a colour aspect
    if (image.format == VK_FORMAT_D32_SFLOAT || image.format == VK_FORMAT_D32_SFLOAT_S8_UINT ||
        image.format == VK_FORMAT_D16_UNORM || image.format == VK_FORMAT_D16_UNORM_S8_UINT ||
        image.format == VK_FORMAT_D24_UNORM_S8_UINT || image.format == VK_FORMAT_X8_D24_UNORM_PACK32)
        d.usage |= FFX_API_RESOURCE_USAGE_DEPTHTARGET;
    if (image.format == VK_FORMAT_D32_SFLOAT_S8_UINT || image.format == VK_FORMAT_D16_UNORM_S8_UINT ||
        image.format == VK_FORMAT_D24_UNORM_S8_UINT)
        d.usage |= FFX_API_RESOURCE_USAGE_STENCILTARGET;
    return r;
}

// fsr4-vk makes R16G16B16A16_SFLOAT views of outputs with any other format, and the GPU then writes past the end of
// images with smaller pixels, which hangs it.
bool provider_writes(const ffx::Version& version, VkFormat format)
{
    return version.major < 4 || format == VK_FORMAT_R16G16B16A16_SFLOAT || format == VK_FORMAT_B10G11R11_UFLOAT_PACK32;
}

bool frozen(const LastUse& last) // with g_mutex
{
    return g_presents > last.present + kFrozenAfter && Clock::now() - last.time > kFrozenAfterTime;
}

bool same(VkExtent2D a, VkExtent2D b) { return a.width == b.width && a.height == b.height; }

void destroy(const DeviceData& device, const Retired& retired)
{
    t_skip_wait_idle = true;
    if (auto context = retired.context)
        retired.provider->DestroyContext(&context, nullptr);
    t_skip_wait_idle = false;
    for (const auto event : retired.completion.events)
        device.DestroyEvent(device.handle, event, nullptr);
    LOG_DEBUG("upscaler: destroyed a context after %lld ms",
              static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - retired.since).count()));
}

// Destroys what the GPU has finished with. From every call that comes by, as there may be no presents
void collect(const DeviceData& device)
{
    std::unique_lock provider_lock(g_provider_mutex, std::try_to_lock);
    if (!provider_lock)
        return;
    std::vector<Retired> ready;
    {
        std::lock_guard lock(g_mutex);
        const auto now = Clock::now();
        std::erase_if(g_retired, [&](Retired& r) {
            if (r.device != device.handle)
                return false;
            if (!r.finished && r.completion.finished(device))
                r.finished = now;
            const bool used = r.completion.last || r.completion.unknown;
            if (used && !(r.finished && now - *r.finished >= kReleaseDelay) && now - r.since < kReleaseAnyway)
                return false;
            ready.push_back(r);
            return true;
        });
    }
    for (const auto& retired : ready)
        destroy(device, retired);
}
} // namespace

class Feature
{
  public:
    Feature(std::shared_ptr<DeviceData> d, VkPhysicalDevice g, const CreateInfo& info)
        : device(std::move(d)), gpu(g), create_info(info)
    {
        m_max_render = info.render;
        target = info.output;
        status.fsr4_problem = ffx::fsr4_problem(*device);
    }

    // Everything a context is created from
    struct Key
    {
        uint32_t flags = 0;
        const void* upscalers = nullptr;
        size_t version = 0; // in upscalers
        uint32_t generation = 0;
        bool watermark = false;
        uint32_t render_width = 0, render_height = 0;
        uint32_t target_width = 0, target_height = 0;
        std::string custom_error; // of the one that is wanted, FSR 2 runs for it
        bool operator==(const Key&) const = default;
    };

    // Whether output scaling runs, and what the upscaler makes for it. From OptiScaler's FFXFeature::InitFlags, where
    // display resolution motion vectors only work with it when that is the render resolution too.
    bool output_scaling(const Settings& s) const
    {
        return s.post.output_scaling && s.post != m_failed_post &&
               (effective.low_res_motion || create_info.render.width == create_info.output.width);
    }
    VkExtent2D wanted_target(const Settings& s, bool fsr4) const
    {
        const auto &render = create_info.render, &display = create_info.output;
        // fsr4-vk moves the image by a pixel or two when the size isn't a multiple of 8. Without output scaling the few
        // pixels more are taken out by the same pass
        const auto whole = [&](uint32_t length) { return fsr4 ? (length + 7) & ~7u : length; };
        if (!output_scaling(s))
            return effective.low_res_motion && s.post != m_failed_post ? VkExtent2D { whole(display.width), whole(display.height) }
                                                                       : display;
        const auto scaled = [&](uint32_t length) { return whole(uint32_t(float(length) * s.post.multiplier)); };
        VkExtent2D size { scaled(display.width), scaled(display.height) };
        if (render.width > display.width || render.height > display.height)
            size = { whole(std::max(size.width, render.width)), whole(std::max(size.height, render.height)) };
        return size;
    }

    bool ensure_context(const Settings& s, VkExtent2D render, bool has_exposure)
    {
        m_max_render.width = std::max(m_max_render.width, render.width);
        m_max_render.height = std::max(m_max_render.height, render.height);
        effective = create_info;
        effective.auto_exposure = s.auto_exposure.value_or(create_info.auto_exposure) || !has_exposure;
        effective.hdr = s.hdr.value_or(create_info.hdr);
        effective.depth_inverted = s.depth_inverted.value_or(create_info.depth_inverted);
        effective.jittered_motion = s.jitter_cancellation.value_or(create_info.jittered_motion);
        effective.low_res_motion = !s.display_resolution.value_or(!create_info.low_res_motion);
        effective.low_res_motion |= output_scaling(s); // the same size then, and smaller than the target

        const auto &library = ffx::library_upscalers(*device), &built_in = ffx::built_in_upscalers(*device);
        // Not loaded when it can't run on this device
        const auto* base = s.choice == Choice::Custom ? device->find_set(s.custom, kBaseSet) : nullptr;
        const bool can_run = !base || base->missing.empty();
        const auto* custom = s.choice == Choice::Custom && can_run ? ffx::custom(s.custom) : nullptr;
        const std::string custom_error = !can_run ? "This device can't run " + s.custom + ", missing: " + base->missing
                                         : custom ? custom->error
                                                  : std::string();
        // A custom one that isn't there is the same as FFX
        const bool ffx = custom_error.empty() && s.choice != Choice::Fsr31 && s.choice != Choice::Fsr2;
        upscalers = custom && !custom->upscalers.empty() ? &custom->upscalers : (ffx && !library.empty()) || built_in.empty() ? &library : &built_in;
        if (upscalers->empty())
        {
            retire();
            m_tried = false;
            error = !custom_error.empty() ? custom_error : "There is no upscaler this device can run";
            return false;
        }

        Key key;
        key.upscalers = upscalers;
        key.generation = g_generation;
        const auto* fsr2 = ffx::find(built_in, 2);
        if (upscalers != &built_in) // as OptiScaler: one that isn't there means the first
            key.version = s.version >= 0 && size_t(s.version) < upscalers->size() ? size_t(s.version) : 0;
        else if (const auto* one = s.choice == Choice::Fsr2 || !custom_error.empty() ? fsr2 : ffx::find(built_in, 3))
            key.version = size_t(one - built_in.data());
        const bool fsr4 = (*upscalers)[key.version].version->major >= 4;
        const auto wanted = wanted_target(s, fsr4);
        const auto flag = [&](bool on, uint32_t bit) { key.flags |= on ? bit : 0; };
        flag(effective.hdr, FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE);
        flag(!effective.low_res_motion, FFX_UPSCALE_ENABLE_DISPLAY_RESOLUTION_MOTION_VECTORS);
        flag(effective.jittered_motion, FFX_UPSCALE_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION);
        flag(effective.depth_inverted, FFX_UPSCALE_ENABLE_DEPTH_INVERTED);
        flag(effective.auto_exposure, FFX_UPSCALE_ENABLE_AUTO_EXPOSURE);
        // Not used by older ones, which don't have to be created again for them
        flag(fsr4 && (s.non_linear || s.srgb || s.pq), FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE);
        flag(fsr4 && s.debug_view, FFX_UPSCALE_ENABLE_DEBUG_VISUALIZATION);
        key.flags |= create_info.flags;
        key.watermark = fsr4 && s.watermark;
        key.render_width = m_max_render.width;
        key.render_height = m_max_render.height;
        key.target_width = wanted.width;
        key.target_height = wanted.height;
        key.custom_error = custom_error;
        const bool same_key = m_tried && key == m_key;
        const bool failed = std::exchange(m_dispatch_failed, false) && same_key;
        if (same_key && !failed)
            return m_context != nullptr; // no new attempt until something changes

        retire();
        m_tried = true;
        m_key = key;
        target = wanted;
        notice.clear();
        fallback = custom_error;
        if (s.choice == Choice::Custom && !custom && can_run)
            LOG_WARN("upscaler: there is no custom upscaler %s", s.custom.c_str());
        if (fsr2 && !custom_error.empty())
            notifications::insert(notifications::Type::Warning, 10000, "Falling back to FSR " + fsr2->version->name);
        const auto& selected = (*upscalers)[key.version];
        if (!failed && create_context(key, selected))
            return true;
        if (!failed && !same(target, create_info.output))
        {
            // Below the render size, above the upscaler's limits or out of memory
            notice = "The upscaler can't make " + std::to_string(target.width) + "x" + std::to_string(target.height) +
                     " for output scaling, the display size is used";
            LOG_WARN("upscaler: %s", notice.c_str());
            target = create_info.output;
            if (create_context(key, selected))
                return true;
        }
        // As OptiScaler does
        if (!fsr2 || fsr2->version == selected.version)
            return false;
        fallback = error;
        LOG_WARN("upscaler: falling back to FSR %s", fsr2->version->name.c_str());
        notifications::insert(notifications::Type::Warning, 10000, "Falling back to FSR " + fsr2->version->name);
        target = wanted_target(s, false);
        notice.clear();
        return create_context(key, *fsr2);
    }

    // After a dispatch that failed: whether the next one will be with FSR 2
    bool fall_back()
    {
        const auto* fsr2 = ffx::find(ffx::built_in_upscalers(*device), 2);
        m_dispatch_failed = fsr2 && version.id != fsr2->version->id;
        return m_dispatch_failed;
    }

    // Returns what the upscaler has to write to, and takes output scaling back when it turns out to be impossible
    Image begin_post(const Settings& s, const DispatchInfo& info, float sharpness)
    {
        if (m_failed_post && *m_failed_post != s.post)
        {
            m_failed_post.reset();
            post_notice.clear();
        }
        post::Frame frame;
        frame.cmd = info.cmd;
        frame.dispatch = frames;
        frame.output = info.output;
        frame.motion = info.motion;
        frame.depth = info.depth;
        frame.display = info.upscale.width && info.upscale.height ? info.upscale : create_info.output;
        // A FidelityFX program may use less than it created the context for
        frame.target = same(frame.display, create_info.output)
                           ? target
                           : VkExtent2D { uint32_t(uint64_t(frame.display.width) * target.width / create_info.output.width),
                                          uint32_t(uint64_t(frame.display.height) * target.height / create_info.output.height) };
        dispatch_target = frame.target;
        // The used part, as far as the image goes
        const auto used = [](const Image& image, VkExtent2D size) {
            return VkExtent2D { std::min(image.size.width, size.width), std::min(image.size.height, size.height) };
        };
        frame.motion_size = used(info.motion, effective.low_res_motion ? info.render : frame.display);
        frame.depth_size = used(info.depth, info.render);
        frame.scale = output_scaling(s) || !same(target, create_info.output);
        frame.target_format = provider_writes(version, info.output.format) ? info.output.format : VK_FORMAT_R16G16B16A16_SFLOAT;
        frame.sharpness = sharpness;
        std::copy_n(info.motion_scale, 2, frame.motion_scale);
        // The shaders want the nearer one first, programs swap them with inverted depth. An endless one is FLT_MAX
        const bool camera = s.use_input_camera && info.camera_near > 0.0f && info.camera_far > 0.0f;
        frame.camera_near = camera ? std::min(info.camera_near, info.camera_far) : s.camera_near;
        frame.camera_far = std::min(camera ? std::max(info.camera_near, info.camera_far) : s.camera_far, 1e9f);
        frame.depth_inverted = effective.depth_inverted;
        frame.hdr = effective.hdr;

        if (!post)
        {
            if (!post::PostProcess::needed(s.post, frame))
                return info.output;
            post = std::make_shared<post::PostProcess>(device);
        }
        const Image output = post->begin(s.post, frame);
        if (!output)
        {
            m_failed_post = s.post; // until the settings change
            post_notice = "Output scaling isn't possible with this game's output, see the log";
        }
        return output;
    }

    bool sharpens() const { return post && post->sharpens(); }

    // With the passes when the feature goes, they stay when only the context is made again
    void retire(bool idle = false, bool with_post = false)
    {
        if (!m_context && !m_timing && !(with_post && post))
            return;
        // The last dispatch was with a context that is retired already, and nothing tells when that is through
        if (with_post && post && frames && !completion.last)
            completion.unknown = true;
        std::lock_guard lock(g_mutex);
        g_retired.push_back({ device->handle, m_provider, m_context, std::move(m_timing), std::move(completion) });
        if (auto& retired = g_retired.back(); idle && retired.completion.finished(*device))
            retired.finished = retired.since - kReleaseDelay;
        m_context = nullptr;
        completion = {};
        if (with_post)
            g_retired.back().post = std::move(post);
    }

    ffxContext& context() { return m_context; }
    const ffx::Provider& provider() const { return *m_provider; }
    size_t selected() const { return m_key.version; }
    bool is_fsr31() const { return version.major == 3 && version.minor >= 1; }

    // Before a dispatch, with the provider's lock
    void configure(const Fsr31Tuning& wanted)
    {
        if (!is_fsr31() || !m_provider->Configure)
            return;
        const auto set = [&](uint64_t key, float& current, float value) {
            if (current == value)
                return;
            current = value;
            ffxConfigureDescUpscaleKeyValue desc {};
            desc.header.type = FFX_API_CONFIGURE_DESC_TYPE_UPSCALE_KEYVALUE;
            desc.key = key;
            desc.ptr = &current;
            if (const auto result = m_provider->Configure(&m_context, &desc.header); result != FFX_API_RETURN_OK)
                LOG_WARN("upscaler: ffxConfigure of key %d failed: %s", int(key), ffx::result_name(result));
        };
        set(FFX_API_CONFIGURE_UPSCALE_KEY_FVELOCITYFACTOR, m_tuning.velocity, wanted.velocity);
        set(FFX_API_CONFIGURE_UPSCALE_KEY_FREACTIVENESSSCALE, m_tuning.reactive_scale, wanted.reactive_scale);
        set(FFX_API_CONFIGURE_UPSCALE_KEY_FSHADINGCHANGESCALE, m_tuning.shading_scale, wanted.shading_scale);
        set(FFX_API_CONFIGURE_UPSCALE_KEY_FACCUMULATIONADDEDPERFRAME, m_tuning.acc_add_per_frame, wanted.acc_add_per_frame);
        set(FFX_API_CONFIGURE_UPSCALE_KEY_FMINDISOCCLUSIONACCUMULATION, m_tuning.min_dis_occ_acc, wanted.min_dis_occ_acc);
    }

    void begin_timing(VkCommandBuffer cmd)
    {
        if (!m_timing)
            m_timing = std::make_shared<GpuTime>(device);
        m_timing->start(cmd);
    }

    void end_timing(VkCommandBuffer cmd)
    {
        m_timing->end(cmd);
        // The last one stays until a new context has its first
        if (const auto time = m_timing->read(); time.milliseconds > 0.0f)
            gpu_time = time.milliseconds;
    }

    float frame_time()
    {
        const auto now = std::chrono::steady_clock::now();
        const float ms = std::chrono::duration<float, std::milli>(now - m_last).count();
        m_last = now;
        return std::clamp(ms, 0.1f, 200.0f);
    }

    std::shared_ptr<DeviceData> device;
    VkPhysicalDevice gpu;   // the game's handle
    CreateInfo create_info; // as the game asked for
    CreateInfo effective;   // with the overrides of the menu
    const std::vector<ffx::Upscaler>* upscalers = nullptr; // the custom one's, or ours
    std::string short_name; // FSR, or the name of the custom one
    std::string name;
    ffx::Version version;
    std::string error;
    std::string fallback;
    std::string notice, post_notice; // it works, but not with the wanted settings
    uint64_t frames = 0;
    float gpu_time = 0.0f;
    VkExtent2D target {}; // of the upscaler, differs from create_info.output with output scaling
    VkExtent2D dispatch_target {}; // what is used of it
    std::shared_ptr<post::PostProcess> post; // null until it is needed
    std::set<std::pair<float, float>> jitters;

    // With g_mutex, for status()
    Status status;
    LastUse last_use;    // that worked
    uint64_t number = 0; // in the order of their first use, 0 before it

    // What the input configured, each new context gets it again
    struct Value
    {
        uint64_t integer = 0;
        std::optional<float> number;
    };
    std::map<uint64_t, Value> values;
    ffxReturnCode_t apply_value(uint64_t key, const Value& value)
    {
        // FSR 3.1's have the menu's values, see configure(). OptiScaler ignores the program's as well
        if (!m_context || is_fsr31() || !m_provider->Configure)
            return FFX_API_RETURN_OK;
        float number = value.number.value_or(0.0f);
        ffxConfigureDescUpscaleKeyValue desc {};
        desc.header.type = FFX_API_CONFIGURE_DESC_TYPE_UPSCALE_KEYVALUE;
        desc.key = key;
        desc.u64 = value.integer;
        desc.ptr = value.number ? &number : nullptr;
        return m_provider->Configure(&m_context, &desc.header);
    }

    Completion completion;
    bool one_mask = false;     // the provider refuses two
    uint32_t last_result = FFX_API_RETURN_OK;

  private:
    bool create_context(const Key& key, const ffx::Upscaler& upscaler)
    {
        const auto* provider = upscaler.provider;
        // Read by fsr4-vk on every dispatch or when it creates a context, depending on the build
        setenv("FSR4_VK_WATERMARK", key.watermark ? "1" : "0", 1);

        ffxOverrideVersion override_version {};
        override_version.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
        override_version.versionId = upscaler.version->id;
        const auto label = provider->custom.empty() ? "FSR " : provider->custom + " ";
        const bool built_in = provider == ffx::built_in_provider();
        FfxEnabledFeaturesVkDesc features { { kFfxEnabledFeaturesVk, &override_version.header }, device->fsr31_fp16 };
        FfxCreateBackendVkDesc backend {};
        backend.header = { provider->backend_v2 ? kFfxCreateBackendVk2 : kFfxCreateBackendVk,
                           built_in ? &features.header : &override_version.header };
        backend.device = device->handle;
        backend.physicalDevice = built_in ? device->physical_device : gpu; // the others go through libvulkan
        backend.getDeviceProcAddr = device->GetDeviceProcAddr;
        ffxCreateContextDescUpscale desc {};
        desc.header = { FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, &backend.header };
        desc.flags = key.flags;
        desc.maxRenderSize = { key.render_width, key.render_height };
        desc.maxUpscaleSize = { target.width, target.height };
        desc.fpMessage = provider_message;

        std::lock_guard lock(g_provider_mutex);
        t_message.clear();
        const auto start = std::chrono::steady_clock::now();
        auto result = provider->CreateContext(&m_context, &desc.header, nullptr);
        if (result != FFX_API_RETURN_OK && provider->backend_v2)
        {
            // OptiScaler promises custom upscalers the new type, fsr4-vk only takes the old one
            LOG_INFO("upscaler: %s doesn't take the backend of FFX SDK 2.x (%s), trying the older one", provider->custom.c_str(),
                     ffx::result_name(result));
            backend.header.type = kFfxCreateBackendVk;
            t_message.clear();
            result = provider->CreateContext(&m_context, &desc.header, nullptr);
        }
        if (result != FFX_API_RETURN_OK)
        {
            m_context = nullptr;
            error = label + upscaler.version->name + ": ffxCreateContext failed: " + ffx::result_name(result) +
                    (!t_message.empty() ? ", " + t_message : provider == ffx::fsr4_provider() ? ", see fsr4-vk.log" : "");
            LOG_ERROR("upscaler: %s", error.c_str());
            notifications::insert(notifications::Type::Error, 10000, "Couldn't create FFX context\n" + error);
            return false;
        }

        m_provider = provider;
        m_tuning = {};
        version = *upscaler.version;
        name = label + version.name;
        short_name = provider->custom.empty() ? "FSR" : provider->custom;
        ffxQueryGetProviderVersion query {};
        query.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
        if (provider->Query(&m_context, &query.header) == FFX_API_RETURN_OK && query.versionName)
            name = label + query.versionName; // what "Auto" chose
        error.clear();
        one_mask = false;
        for (const auto& [value_key, value] : values)
            apply_value(value_key, value);
        LOG_INFO("upscaler: %s, %ux%u -> %ux%u, flags %x, created in %lld ms", name.c_str(), key.render_width,
                 key.render_height, target.width, target.height, key.flags,
                 static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::steady_clock::now() - start).count()));
        return true;
    }

    const ffx::Provider* m_provider = nullptr; // of m_context
    ffxContext m_context = nullptr;
    Fsr31Tuning m_tuning; // what m_context has
    Key m_key;
    bool m_tried = false;
    bool m_dispatch_failed = false; // with m_key, see fall_back()
    std::optional<post::Settings> m_failed_post;
    VkExtent2D m_max_render {};
    std::shared_ptr<GpuTime> m_timing; // of m_context, null before its first dispatch
    std::chrono::steady_clock::time_point m_last {};
};

namespace
{
void publish(Feature& feature, const DispatchInfo* info, float sharpness, bool worked = false)
{
    std::lock_guard lock(g_mutex);
    auto& s = feature.status;
    s.active = true;
    s.name = feature.name;
    s.version = feature.version;
    s.upscalers = feature.upscalers;
    s.library = &ffx::library_upscalers(*feature.device);
    s.built_in = &ffx::built_in_upscalers(*feature.device);
    s.short_name = feature.short_name;
    s.selected = feature.selected();
    s.fallback = feature.fallback;
    s.input = feature.create_info.input;
    s.render = info ? info->render : feature.create_info.render;
    s.output = info ? feature.dispatch_target : feature.target;
    s.display = info && info->upscale.width ? info->upscale : feature.create_info.output;
    s.frames = feature.frames;
    s.sharpness = sharpness;
    s.gpu_time = feature.gpu_time;
    s.shader_times.clear();
    if (feature.gpu_time > 0.0f)
        s.shader_times.push_back({ feature.short_name, feature.gpu_time });
    if (feature.post)
        for (auto& time : feature.post->times())
        {
            s.gpu_time += time.extra ? 0.0f : time.milliseconds;
            s.shader_times.push_back(std::move(time));
        }
    s.jitter_count = feature.jitters.size();
    s.hdr = feature.effective.hdr;
    s.depth_inverted = feature.effective.depth_inverted;
    s.low_res_motion = feature.effective.low_res_motion;
    s.jittered_motion = feature.effective.jittered_motion;
    s.auto_exposure = feature.effective.auto_exposure;
    s.has_mask = info && (info->mask || info->reactive);
    s.camera_near = info ? info->camera_near : 0.0f;
    s.camera_far = info ? info->camera_far : 0.0f;
    s.error = feature.error;
    s.notice = feature.notice.empty() ? feature.post_notice : feature.notice;
    g_status = s;
    g_status_of = &feature;
    if (!info)
        return;
    g_last_use = { g_presents, Clock::now() };
    if (!worked)
        return;
    feature.last_use = g_last_use;
    static uint64_t count = 0;
    if (!feature.number)
        feature.number = ++count;
}
} // namespace

std::shared_ptr<Feature> create(std::shared_ptr<DeviceData> device, VkPhysicalDevice gpu, const CreateInfo& info)
{
    if (!ffx::available(*device))
        return nullptr;
    collect(*device);
    auto feature = std::make_shared<Feature>(std::move(device), gpu, info);
    // Now and not on the first dispatch, games create the feature while something is loading. Whether there will be an
    // exposure texture isn't known yet, the game's flag tells.
    const bool ok = feature->ensure_context(settings(), info.render, true);
    publish(*feature, nullptr, 0.0f);
    std::lock_guard lock(g_mutex);
    if (!ok)
    {
        g_status.active = false; // until the next dispatch, when there is another feature
        return nullptr;
    }
    g_last_use = { g_presents, Clock::now() };
    std::erase_if(g_features, [](const auto& f) { return f.expired(); });
    g_features.push_back(feature);
    return feature;
}

namespace
{
// FSR 3.1 gets the distance of a pixel from these, FSR 4 doesn't use them. As OptiScaler has it, NGX has no camera values
void set_camera(ffxDispatchDescUpscale& desc, const Settings& s, const DispatchInfo& info, bool depth_inverted)
{
    const auto radians = [](float degrees) { return degrees * 3.14159265f / 180.0f; };
    const bool use_input = s.use_input_camera;
    desc.cameraNear = use_input ? info.camera_near : 0.0f;
    desc.cameraFar = use_input ? info.camera_far : 0.0f;
    if (!(desc.cameraNear > 0.0f))
        desc.cameraNear = depth_inverted ? s.camera_far : s.camera_near;
    if (!(desc.cameraFar > 0.0f))
        desc.cameraFar = depth_inverted ? s.camera_near : s.camera_far;

    if (use_input && info.camera_fov > 0.0f)
        desc.cameraFovAngleVertical = info.camera_fov;
    else if (s.vertical_fov)
        desc.cameraFovAngleVertical = radians(*s.vertical_fov);
    else if (s.horizontal_fov && *s.horizontal_fov > 0.0f)
        desc.cameraFovAngleVertical = 2.0f * std::atan(std::tan(radians(*s.horizontal_fov) * 0.5f) *
                                                       float(desc.upscaleSize.height) / float(desc.upscaleSize.width));
    else
        desc.cameraFovAngleVertical = radians(60.0f);
    desc.viewSpaceToMetersFactor = use_input && info.view_to_meters > 0.0f ? info.view_to_meters : 1.0f;
}
} // namespace

namespace
{
void hand_to_framegen(Feature& feature, const DispatchInfo& info)
{
    if (!feature.device->framegen)
        return;
    const auto image = [](const Image& i) { return framegen::Image { i.image, VK_NULL_HANDLE, i.format, i.size }; };
    const auto used = [](const Image& i, VkExtent2D size) {
        return VkExtent2D { std::min(i.size.width, size.width), std::min(i.size.height, size.height) };
    };
    const auto display = info.upscale.width ? info.upscale : feature.create_info.output;
    framegen::CaptureInfo capture;
    capture.cmd = info.cmd;
    capture.depth = image(info.depth);
    capture.motion = image(info.motion);
    // From the format, games pass depth with a colour aspect
    const auto depth = info.depth.format;
    capture.depth_aspect = depth == VK_FORMAT_D32_SFLOAT || depth == VK_FORMAT_D32_SFLOAT_S8_UINT || depth == VK_FORMAT_D16_UNORM ||
                                   depth == VK_FORMAT_D16_UNORM_S8_UINT || depth == VK_FORMAT_D24_UNORM_S8_UINT || depth == VK_FORMAT_X8_D24_UNORM_PACK32
                               ? VK_IMAGE_ASPECT_DEPTH_BIT
                               : VK_IMAGE_ASPECT_COLOR_BIT;
    auto& data = capture.data;
    data.depth_size = used(info.depth, info.render);
    data.motion_size = used(info.motion, feature.effective.low_res_motion ? info.render : display);
    std::copy_n(info.motion_scale, 2, data.motion_scale);
    std::copy_n(info.jitter, 2, data.jitter);
    if (info.camera_near > 0.0f && info.camera_far > 0.0f)
        std::tie(data.camera_near, data.camera_far) = std::minmax(info.camera_near, info.camera_far);
    data.camera_fov = info.camera_fov;
    data.depth_inverted = feature.effective.depth_inverted;
    data.jittered_motion = feature.effective.jittered_motion;
    data.reset = info.reset;
    data.gpu = feature.gpu;
    feature.device->framegen->capture(capture);
}
} // namespace

bool dispatch(Feature& feature, const DispatchInfo& info)
{
    collect(*feature.device);
    const Settings s = settings();
    const float frame_time = feature.frame_time();
    const float sharpness = std::clamp(s.sharpness.value_or(info.sharpness), 0.0f, 1.0f);
    if (feature.jitters.size() < 350) // like OptiScaler
        feature.jitters.emplace(info.jitter[0], info.jitter[1]);

    bool ready = feature.ensure_context(s, info.render, bool(info.exposure));
    hand_to_framegen(feature, info); // also when the upscaler fails, it only needs what goes into it
    Image output;
    if (ready && !(output = feature.begin_post(s, info, sharpness)))
    {
        ready = feature.ensure_context(s, info.render, bool(info.exposure)); // without output scaling now
        if (ready && !(output = feature.begin_post(s, info, sharpness)))
        {
            feature.error = "The upscaler can't write the game's output, format " + std::to_string(int(info.output.format));
            ready = false;
        }
    }
    if (!ready)
    {
        feature.last_result = FFX_API_RETURN_ERROR_RUNTIME_ERROR;
        publish(feature, &info, sharpness);
        return false;
    }

    ffxDispatchDescUpscale desc {};
    desc.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    desc.commandList = info.cmd;
    desc.color = resource(info.color, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    desc.depth = resource(info.depth, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    desc.motionVectors = resource(info.motion, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    if (!feature.effective.auto_exposure)
        desc.exposure = resource(info.exposure, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    if (!s.disable_mask) // as OptiScaler's default: DLSS's bias mask fits FSR's transparency mask best
    {
        // The menu's choice is about DLSS's mask, a FidelityFX program says itself what its masks are
        const bool transparency = !info.bias_mask || s.mask_for_transparency;
        if (transparency && !(feature.one_mask && info.reactive))
            desc.transparencyAndComposition = resource(info.mask, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        if (info.reactive)
            desc.reactive = resource(info.reactive, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        else if (info.bias_mask && s.mask_for_reactive && (feature.version.major < 4 || !transparency)) // fsr4-vk only takes one
            desc.reactive = resource(info.mask, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    }
    desc.output = resource(output, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    desc.jitterOffset = { info.jitter[0], info.jitter[1] };
    desc.motionVectorScale = { info.motion_scale[0], info.motion_scale[1] };
    desc.renderSize = { info.render.width, info.render.height };
    desc.upscaleSize = { feature.dispatch_target.width, feature.dispatch_target.height };
    desc.enableSharpening = sharpness > 0.0f && !feature.sharpens();
    desc.sharpness = desc.enableSharpening ? sharpness : 0.0f;
    desc.frameTimeDelta = info.frame_time >= 1.0f ? info.frame_time : frame_time;
    desc.preExposure = info.pre_exposure;
    desc.reset = info.reset;
    set_camera(desc, s, info, feature.effective.depth_inverted);
    desc.flags = info.flags;
    if (s.debug_view)
        desc.flags |= FFX_UPSCALE_FLAG_DRAW_DEBUG_VIEW;
    if (s.pq || s.srgb) // the menu's choice replaces the program's
        desc.flags &= ~uint32_t(FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_PQ | FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB);
    if (s.pq)
        desc.flags |= FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_PQ;
    else if (s.srgb)
        desc.flags |= FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;

    if (feature.frames == 0)
        LOG_INFO("upscaler: first dispatch, render %ux%u, formats: color %d, depth %d, motion %d, output %d, "
                 "motion scale %g %g, exposure %s, mask %s", info.render.width, info.render.height, int(info.color.format),
                 int(info.depth.format), int(info.motion.format), int(info.output.format), double(info.motion_scale[0]),
                 double(info.motion_scale[1]), info.exposure ? "yes" : "no",
                 info.mask && info.reactive ? "both" : info.mask || info.reactive ? "yes" : "no");

    ffxReturnCode_t result;
    {
        std::lock_guard lock(g_provider_mutex);
        t_message.clear();
        feature.configure(s.fsr31);
        feature.begin_timing(info.cmd);
        result = feature.provider().Dispatch(&feature.context(), &desc.header);
        if (result == FFX_API_RETURN_ERROR_PARAMETER && desc.reactive.resource && desc.transparencyAndComposition.resource)
        {
            // fsr4-vk takes one mask and checks before it records anything. The reactive one matters more to FSR
            desc.transparencyAndComposition = {};
            t_message.clear();
            result = feature.provider().Dispatch(&feature.context(), &desc.header);
            feature.one_mask = result == FFX_API_RETURN_OK;
            if (feature.one_mask)
                LOG_WARN("upscaler: %s doesn't take two masks, the transparency mask is left out", feature.name.c_str());
        }
        feature.end_timing(info.cmd);
        if (result == FFX_API_RETURN_OK && feature.post)
            feature.post->run();
        feature.completion.mark(*feature.device, info.cmd); // after everything that uses the context or the passes
    }
    feature.last_result = result;
    std::string error;
    if (result != FFX_API_RETURN_OK)
        error = std::string("ffxDispatch failed: ") + ffx::result_name(result) + (t_message.empty() ? "" : ", " + t_message);
    if (!error.empty() && error != feature.error)
    {
        LOG_ERROR("upscaler: %s", error.c_str());
        notifications::insert(notifications::Type::Error, 10000, "Upscaler failed to run!");
    }
    feature.error = std::move(error);
    feature.frames++;
    publish(feature, &info, sharpness, result == FFX_API_RETURN_OK);
    // As OptiScaler: FSR 2 takes over with the next frame, and the game isn't told, it might turn its DLSS off. A FidelityFX
    // program that made a wrong call has to know
    if (result != FFX_API_RETURN_OK && (info.bias_mask || result != FFX_API_RETURN_ERROR_PARAMETER) && feature.fall_back())
        return true;
    return result == FFX_API_RETURN_OK;
}

void release(const std::shared_ptr<Feature>& feature, bool idle)
{
    feature->retire(idle, true);
    LOG_INFO("upscaler: released after %llu frames", static_cast<unsigned long long>(feature->frames));
    {
        std::lock_guard lock(g_mutex);
        std::erase_if(g_features, [&](const auto& f) { return f.expired() || f.lock() == feature; });
        if (g_features.empty() || g_status_of == feature.get())
        {
            g_status = {};
            g_status_of = nullptr;
        }
    }
    if (idle) // there may be no other call to do it
        collect(*feature->device);
}

uint32_t query(Feature& feature, ffxApiHeader* desc)
{
    std::lock_guard lock(g_provider_mutex);
    return feature.context() ? feature.provider().Query(&feature.context(), desc)
                             : ffxReturnCode_t(FFX_API_RETURN_ERROR_RUNTIME_ERROR);
}

uint32_t configure(Feature& feature, const ffxApiHeader* desc)
{
    std::lock_guard lock(g_provider_mutex);
    if (desc->type == FFX_API_CONFIGURE_DESC_TYPE_UPSCALE_KEYVALUE)
    {
        const auto& kv = *reinterpret_cast<const ffxConfigureDescUpscaleKeyValue*>(desc);
        if (kv.key <= FFX_API_CONFIGURE_UPSCALE_KEY_FMINDISOCCLUSIONACCUMULATION) // the pointers of these are to a float
        {
            auto& value = feature.values[kv.key];
            value = { kv.u64, kv.ptr ? std::optional(*static_cast<const float*>(kv.ptr)) : std::nullopt };
            return feature.apply_value(kv.key, value);
        }
    }
    if (!feature.context() || !feature.provider().Configure)
        return FFX_API_RETURN_ERROR_UNKNOWN_DESCTYPE;
    return feature.provider().Configure(&feature.context(), desc);
}

uint32_t dispatch_other(Feature& feature, const ffxApiHeader* desc)
{
    std::lock_guard lock(g_provider_mutex);
    if (!feature.context())
        return FFX_API_RETURN_ERROR_RUNTIME_ERROR;
    const auto result = feature.provider().Dispatch(&feature.context(), desc);
    if (desc->type == FFX_API_DISPATCH_DESC_TYPE_UPSCALE_GENERATEREACTIVEMASK && result == FFX_API_RETURN_OK)
        feature.completion.mark(*feature.device, static_cast<VkCommandBuffer>(
            reinterpret_cast<const ffxDispatchDescUpscaleGenerateReactiveMask*>(desc)->commandList));
    return result;
}

Failure failure(const Feature& feature) { return { feature.last_result, feature.error }; }

void on_present(DeviceData& device)
{
    ++g_presents;
    collect(device);
}

void on_destroy_device(DeviceData& device)
{
    std::vector<std::shared_ptr<Feature>> features;
    {
        std::lock_guard lock(g_mutex);
        for (const auto& weak : g_features)
            if (auto feature = weak.lock(); feature && feature->device->handle == device.handle)
                features.push_back(std::move(feature));
    }
    for (const auto& feature : features) // the game forgot these
        release(feature);

    std::vector<Retired> retired;
    {
        std::lock_guard lock(g_mutex);
        std::erase_if(g_retired, [&](const Retired& r) {
            if (r.device != device.handle)
                return false;
            retired.push_back(r);
            return true;
        });
    }
    std::lock_guard provider_lock(g_provider_mutex);
    for (const auto& r : retired)
        destroy(device, r);
}

bool skip_wait_idle() { return t_skip_wait_idle; }

void reinit() { g_generation++; }

std::string custom_upscaler(const Config& config)
{
    static constexpr const char* regular[] = { "", "auto", "xess", "xess_12", "fsr21", "fsr21_12", "fsr22", "fsr22_12", "fsr31",
                                               "fsr31_12", "ffx", "ffx_12", "dlss", "dlss_12", "dlssd" };
    const auto& value = config.VulkanUpscaler.value_or_default();
    for (const char* name : regular)
        if (strcasecmp(value.c_str(), name) == 0)
            return {};
    return value;
}

std::string selected_custom()
{
    std::lock_guard lock(g_mutex);
    return g_settings.custom;
}

Choice choice(const Config& config)
{
    if (!custom_upscaler(config).empty())
        return Choice::Custom;
    const auto& value = config.VulkanUpscaler.value_or_default();
    const auto is = [&](std::initializer_list<const char*> names) {
        return std::any_of(names.begin(), names.end(), [&](const char* name) { return strcasecmp(value.c_str(), name) == 0; });
    };
    // FSR 2.3 stands in for OptiScaler's 2.1 and 2.2
    return is({ "fsr31", "fsr31_12" }) ? Choice::Fsr31 : is({ "fsr21", "fsr21_12", "fsr22", "fsr22_12" }) ? Choice::Fsr2 : Choice::Ffx;
}

void apply_config()
{
    const auto& c = config();
    const auto optional = [](const auto& option) {
        return option.has_value() ? std::optional(option.value()) : std::nullopt;
    };
    Settings s;
    s.custom = custom_upscaler(c);
    s.choice = choice(c);
    s.version = c.FfxUpscalerIndex.value_or_default();
    if (s.choice == Choice::Custom)
        s.version = std::atoi(ini::get(s.custom, "UpscalerIndex").value_or("0").c_str());
    s.debug_view = c.FsrDebugView.value_or_default();
    s.watermark = c.Fsr4EnableWatermark.value_or_default();
    s.non_linear = c.FsrNonLinearColorSpace.value_or_default();
    s.srgb = c.FsrNonLinearSRGB.value_or_default();
    s.pq = c.FsrNonLinearPQ.value_or_default();
    s.auto_exposure = optional(c.AutoExposure);
    s.hdr = optional(c.HDR);
    s.depth_inverted = optional(c.DepthInverted);
    s.jitter_cancellation = optional(c.JitterCancellation);
    s.display_resolution = optional(c.DisplayResolution);
    s.disable_mask = c.DisableReactiveMask.value_or_default();
    s.mask_for_transparency = c.FsrUseMaskForTransparency.value_or_default();
    s.mask_for_reactive = c.DlssReactiveMaskBias.value_or_default() > 0.0f;
    s.fsr31 = { c.FsrVelocity.value_or_default(), c.FsrReactiveScale.value_or_default(), c.FsrShadingScale.value_or_default(),
                c.FsrAccAddPerFrame.value_or_default(), c.FsrMinDisOccAcc.value_or_default() };
    s.use_input_camera = c.FsrUseFsrInputValues.value_or_default();
    s.camera_near = c.FsrCameraNear.value_or_default();
    s.camera_far = c.FsrCameraFar.value_or_default();
    s.vertical_fov = optional(c.FsrVerticalFov);
    s.horizontal_fov = optional(c.FsrHorizontalFov);
    s.post = post::read_settings(c);
    if (c.OverrideSharpness.value_or_default())
        s.sharpness = c.Sharpness.value_or_default();
    // As OptiScaler's GetQualityOverrideRatio: one below the limit isn't used, 0 is the preset's own
    const auto ratio = [limit = c.ExtendedLimits.value_or_default() ? 0.1f : 1.0f](const Option<float>& option) {
        return option.value_or_default() >= limit ? option.value_or_default() : 0.0f;
    };
    if (c.UpscaleRatioOverrideEnabled.value_or_default() && ratio(c.UpscaleRatioOverrideValue) > 0.0f)
        s.ratios.fill(ratio(c.UpscaleRatioOverrideValue));
    else if (c.QualityRatioOverrideEnabled.value_or_default())
        s.ratios = { ratio(c.QualityRatio_Performance),  ratio(c.QualityRatio_Balanced),
                     ratio(c.QualityRatio_Quality),      ratio(c.QualityRatio_UltraPerformance),
                     ratio(c.QualityRatio_UltraQuality), ratio(c.QualityRatio_DLAA) };
    std::lock_guard lock(g_mutex);
    g_settings = s;
}

float output_scaling_ratio()
{
    const auto s = settings();
    return s.post.output_scaling ? s.post.multiplier : 1.0f;
}

float ratio_override(int quality)
{
    const auto s = settings();
    return quality >= 0 && size_t(quality) < s.ratios.size() ? s.ratios[size_t(quality)] : 0.0f;
}

// From OptiScaler's UpscalerInstances: the primary one first, prefers the one matching the swapchain, then the biggest output
// and then the oldest. One that isn't used anymore doesn't count, games may keep it or release it late
Status status(VkExtent2D swapchain)
{
    std::vector<std::shared_ptr<Feature>> active; // before the lock, this may be the last one to let go of a feature
    std::lock_guard lock(g_mutex);
    for (const auto& weak : g_features)
        if (auto feature = weak.lock(); feature && feature->number && !frozen(feature->last_use))
            active.push_back(std::move(feature));
    if (active.empty())
    {
        Status s = g_status;
        s.frozen = s.active && frozen(g_last_use);
        return s;
    }

    const auto key = [swapchain](const std::shared_ptr<Feature>& feature) {
        const auto display = feature->status.display;
        return std::make_tuple(!same(display, swapchain), ~(uint64_t(display.width) * display.height), feature->number);
    };
    std::sort(active.begin(), active.end(), [&](const auto& a, const auto& b) { return key(a) < key(b); });

    Status s = active[0]->status;
    s.gpu_time = 0.0f;
    s.shader_times.clear();
    for (const auto& feature : active)
    {
        const auto& one = feature->status;
        s.instances.push_back({ one.short_name, one.render, one.output, one.gpu_time });
        s.gpu_time += one.gpu_time;
        for (auto time : one.shader_times)
        {
            time.instance = active.size() > 1 ? uint32_t(s.instances.size()) : 0;
            s.shader_times.push_back(std::move(time));
        }
    }
    return s;
}

std::string last_error()
{
    std::lock_guard lock(g_mutex);
    return g_status.error;
}
} // namespace ns::upscaler
