#include "framegen/framegen.hpp"
#include "core/config.hpp"
#include "core/log.hpp"
#include "framegen/dlssg_generator.hpp"
#include "framegen/swapchain.hpp"
#include "menu/notifications.hpp"

#include <algorithm>
#include <chrono>
#include <pthread.h>
#include <string_view>
#include <strings.h>
#include <utility>

namespace ns::framegen
{
namespace
{
bool g_active = false;
std::mutex g_mutex;
Settings g_settings;
Status g_status;
std::vector<float> g_intervals;
uint64_t g_last_shown = 0;
std::atomic<uint32_t> g_presents_per_frame { 1 };
std::atomic<bool> g_generators_changed { false };
std::string g_missing; // the generator in the config that isn't there
bool g_missing_reported = true;
std::weak_ptr<DeviceData> g_device; // of the last swapchain

bool is(const std::string& value, const char* name) { return strcasecmp(value.c_str(), name) == 0; }
} // namespace

void decide()
{
    static std::once_flag once;
    std::call_once(once, [] {
        const auto& c = config();
        g_active = is(c.FGInput.value_or_default(), "upscaler") && is(c.FGOutput.value_or_default(), "flipmeter");
        if (g_active)
            LOG_INFO("framegen: on for this game, generator %s", c.FGNvngxReplacement.value_or_default().c_str());
    });
}

bool active() { return g_active; }

void apply_config()
{
    const auto& c = config();
    Settings s;
    s.enabled = c.FGEnabled.value_or_default();
    s.count = uint32_t(std::clamp(c.FGFlipMeterInterpolationCount.value_or_default(), 1, int(kMaxGenerated)));
    s.generator = c.FGNvngxReplacement.value_or_default();
    const auto* found = find_generator(s.generator);
    const auto missing = !found && c.FGNvngxReplacement.has_value() ? s.generator : std::string();
    if (!found)
        found = &fallback_generator();
    const auto& entry = *found;
    s.generator = entry.name;
    for (size_t i = 0; i < entry.options.size(); i++)
        s.options |= option(entry, entry.options[i]) ? 1u << i : 0;
    s.fixed_inputs = entry.fixed_inputs;
    s.skip_reset = c.FGSkipReset.value_or_default();
    std::lock_guard lock(g_mutex);
    g_settings = s;
    if (g_missing != missing)
    {
        g_missing = missing;
        g_missing_reported = missing.empty();
    }
}

void generators_changed() { g_generators_changed = true; }

Settings settings()
{
    std::lock_guard lock(g_mutex);
    return g_settings;
}

Status status()
{
    std::lock_guard lock(g_mutex);
    return g_status;
}

uint32_t presents_per_frame() { return g_presents_per_frame; }
void set_presents_per_frame(uint32_t count) { g_presents_per_frame = count; }

std::vector<float> take_intervals()
{
    std::lock_guard lock(g_mutex);
    return std::exchange(g_intervals, {});
}

void add_shown(uint64_t time)
{
    std::lock_guard lock(g_mutex);
    if (time && g_last_shown && time > g_last_shown && time - g_last_shown < kSecond && g_intervals.size() < 512)
        g_intervals.push_back(float(double(time - g_last_shown) / double(kMillisecond)));
    g_last_shown = time ? std::max(time, g_last_shown) : 0;
}

void publish(const Status& status)
{
    std::lock_guard lock(g_mutex);
    g_status = status;
}

std::string problem(const GeneratorEntry& entry)
{
    std::unique_lock lock(g_mutex);
    const auto device = g_device.lock();
    lock.unlock();
    return device ? entry.problem(*device) : "";
}

// DEVICE CREATION -----------------------------
MoreQueues::MoreQueues(const InstanceData& instance, VkPhysicalDevice gpu, const VkDeviceCreateInfo& game)
    : m_info(game), m_queues(game.pQueueCreateInfos, game.pQueueCreateInfos + game.queueCreateInfoCount)
{
    uint32_t count = 0;
    instance.GetPhysicalDeviceQueueFamilyProperties(gpu, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    instance.GetPhysicalDeviceQueueFamilyProperties(gpu, &count, families.data());

    const auto used = [&](uint32_t family) {
        uint32_t queues = 0;
        for (const auto& info : m_queues)
            queues += info.queueFamilyIndex == family ? info.queueCount : 0;
        return queues;
    };
    uint32_t best = 0;
    for (uint32_t i = 0; i < count; i++)
    {
        const auto flags = families[i].queueFlags;
        const uint32_t left = families[i].queueCount - std::min(families[i].queueCount, used(i));
        if (left == 0 || !(flags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)))
            continue;
        const uint32_t score = (flags & VK_QUEUE_GRAPHICS_BIT ? 1 : 3) + (left > 1 ? 1 : 0);
        if (score > best)
        {
            best = score;
            m_choice = QueueChoice { i };
        }
    }
    if (!m_choice)
        return;

    const uint32_t family = m_choice->family;
    auto entry = std::ranges::find_if(m_queues, [&](const auto& info) { return info.queueFamilyIndex == family && info.flags == 0; });
    if (entry == m_queues.end())
    {
        VkDeviceQueueCreateInfo info { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
        info.queueFamilyIndex = family;
        m_queues.push_back(info);
        entry = m_queues.end() - 1;
    }
    const uint32_t more = std::min(families[family].queueCount - used(family), 2u);
    m_choice->present = entry->queueCount;
    m_choice->signal = entry->queueCount + more - 1;
    m_priorities.assign(entry->pQueuePriorities, entry->pQueuePriorities + entry->queueCount);
    m_priorities.resize(entry->queueCount + more, 1.0f);
    entry->queueCount += more;
    entry->pQueuePriorities = m_priorities.data();
    m_info.queueCreateInfoCount = uint32_t(m_queues.size());
    m_info.pQueueCreateInfos = m_queues.data();
}

std::string unsupported_extension(const VkDeviceCreateInfo& game)
{
    static constexpr std::string_view names[] = {
        VK_EXT_DISPLAY_CONTROL_EXTENSION_NAME,     VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME, VK_EXT_PRESENT_TIMING_EXTENSION_NAME,
        VK_NV_LOW_LATENCY_2_EXTENSION_NAME,        VK_NV_PRESENT_BARRIER_EXTENSION_NAME,    VK_AMD_DISPLAY_NATIVE_HDR_EXTENSION_NAME,
        VK_KHR_SHARED_PRESENTABLE_IMAGE_EXTENSION_NAME,
    };
    for (uint32_t i = 0; i < game.enabledExtensionCount; i++)
        if (std::ranges::find(names, std::string_view(game.ppEnabledExtensionNames[i])) != std::end(names))
            return game.ppEnabledExtensionNames[i];
    return {};
}

// DEVICE -----------------------------
namespace
{
std::vector<uint32_t> with(std::vector<uint32_t> families, const std::optional<QueueChoice>& queues)
{
    if (queues)
        families.push_back(queues->family);
    std::ranges::sort(families);
    const auto rest = std::ranges::unique(families);
    families.erase(rest.begin(), rest.end());
    return families;
}
} // namespace

Output::Output(std::shared_ptr<DeviceData> device, const std::optional<QueueChoice>& queues, std::vector<uint32_t> game_families, std::string problem)
    : m_device(*device), m_shared(device), m_families(with(std::move(game_families), queues)), m_problem(std::move(problem)),
      m_inputs(*device, m_families)
{
    if (!queues)
    {
        if (m_problem.empty())
            m_problem = "The game uses all queues of the GPU, there is none left to present with";
        return;
    }
    m_family = queues->family;
    m_signal_is_present = queues->signal == queues->present;
    for (auto [queue, index] : { std::pair(&m_present, queues->present), std::pair(&m_signal, queues->signal) })
    {
        m_device.GetDeviceQueue(m_device.handle, m_family, index, &queue->handle);
        m_device.SetDeviceLoaderData(m_device.handle, queue->handle); // the loader does it for the game's
    }
    LOG_INFO("framegen: presenting from queue family %u%s", m_family, m_signal_is_present ? ", with a single queue" : "");
}

Output::~Output()
{
    {
        std::lock_guard lock(m_mutex);
        // Those the game forgot. Without us nobody would destroy them either
        for (auto& [handle, swapchain] : m_swapchains)
            swapchain->forget_driver();
        m_swapchains.clear();
    }
    // Only when it forgot one. The loader has its lock here, in vkDestroyDevice, and a library that is starting may be waiting for it
    if (m_starting)
        LOG_ERROR("framegen: the device is destroyed while %s is starting", m_name.c_str());
    if (m_worker.joinable())
        m_starting ? m_worker.detach() : m_worker.join();
    m_generator.reset();
    if (!m_starting)
        shutdown_dlssg(m_device);
    for (auto& image : m_images)
        destroy_image(m_device, image);
    for (auto& flag : m_flags)
        destroy_flag(m_device, flag);
}

void Output::capture(const CaptureInfo& info)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_swapchains.empty())
            return;
    }
    if (settings().enabled)
        m_inputs.capture(info);
}

std::shared_ptr<Generator> Output::generator(const Target& target)
{
    if (m_starting)
        return nullptr;
    if (g_generators_changed.exchange(false))
    {
        apply_config();
        return nullptr; // the target may have the options of another one, with the next frame it is right
    }
    report_missing();
    std::lock_guard lock(m_generator_mutex);
    if (std::exchange(m_new_error, false))
    {
        if (go_back(m_name, m_generator_error))
        {
            m_name.clear();
            return nullptr; // the same
        }
        notifications::insert(notifications::Type::Error, 10000, "Frame generation failed to start\n" + m_generator_error);
    }
    const auto name = settings().generator;
    if (m_target == target && m_name == name)
        return m_generator; // or null, no new attempt until something changes
    const auto* entry = find_generator(name);
    auto problem = entry ? entry->problem(m_device) : std::string("It isn't there");
    if (!problem.empty() && m_name != name)
    {
        LOG_WARN("framegen: %s can't be used: %s", name.c_str(), problem.c_str());
        if (go_back(name, problem)) // the one before never stopped
            return m_target == target ? m_generator : nullptr;
    }
    if (m_worker.joinable())
        m_worker.join();
    m_generator.reset(); // frames that are still on their way keep it
    {
        // What it knew can go now
        std::lock_guard pool_lock(m_pool_mutex);
        m_generator_number++;
        for (auto& image : m_images)
            destroy_image(m_device, image);
        m_images.clear();
    }
    m_inputs.generator_gone();
    m_target = target;
    m_name = name;
    m_generator_error.clear();
    const auto device = m_shared.lock();
    if (!problem.empty() || !device)
    {
        m_generator_error = std::move(problem);
        return nullptr;
    }
    m_starting = true;
    m_worker = std::thread([this, entry, device, target] {
        pthread_setname_np(pthread_self(), "ns-framegen");
        const auto start = std::chrono::steady_clock::now();
        std::string error;
        auto made = entry->create(device, target, error);
        const auto time = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        if (made)
            LOG_INFO("framegen: %s for %ux%u, format %d, ready after %lld ms", entry->name.c_str(), target.size.width, target.size.height,
                     int(target.format), static_cast<long long>(time));
        else
            LOG_ERROR("framegen: %s failed: %s", entry->name.c_str(), error.c_str());
        {
            std::lock_guard worker_lock(m_generator_mutex);
            m_new_error = !made;
            m_generator = std::move(made);
            m_generator_error = std::move(error);
        }
        m_starting = false;
    });
    return nullptr;
}

// As OptiScaler: to the one that worked before, and when there is none yet to the fallback. Without either it stays as it is. On the
// presenting thread like the menu, so the config can be changed
bool Output::go_back(const std::string& failed, const std::string& why)
{
    const auto& last = fallback_generator();
    const bool back = !m_working_name.empty() && m_working_name != failed;
    const bool fallback = m_working_name.empty() && failed != last.name && last.problem(m_device).empty();
    if (settings().generator != failed || (!back && !fallback))
        return false;
    auto& option = config().FGNvngxReplacement;
    const bool chosen = option.has_value(); // not the default, which needs files that not everyone has
    std::string text;
    if (back)
    {
        text = "Can't switch to " + failed + ".\n" + why + "\nStaying on " + m_working_name + ".";
        option = m_working_option;
    }
    else
    {
        text = failed + " is not available.\n" + why + "\nFalling back to " + last.name + ".";
        option.set_volatile_value(last.name);
    }
    LOG_WARN("framegen: %s takes over", back ? m_working_name.c_str() : last.name.c_str());
    if (back || chosen)
        notifications::insert(notifications::Type::Warning, 20000, text);
    apply_config();
    return true;
}

void Output::report_missing()
{
    std::string missing, used;
    {
        std::lock_guard lock(g_mutex);
        if (std::exchange(g_missing_reported, true))
            return;
        missing = g_missing;
        used = g_settings.generator;
    }
    const auto* entry = find_generator(used);
    const bool works = entry && entry->problem(m_device).empty();
    LOG_WARN("framegen: %s isn't there, %s", missing.c_str(), works ? ("falling back to " + used).c_str() : "and there is nothing to fall back to");
    notifications::insert(works ? notifications::Type::Warning : notifications::Type::Error, 20000,
                          missing + (works ? " is not available.\nFalling back to " + used + "." : " is not available and can't fallback"));
}

bool Output::generator_ran(bool worked)
{
    std::lock_guard lock(m_generator_mutex);
    if (m_working_name == m_name || !m_generator)
        return false;
    if (worked && settings().generator == m_name)
    {
        m_working_name = m_name;
        m_working_option = config().FGNvngxReplacement;
    }
    if (worked || !go_back(m_name, m_generator->error()))
        return false;
    m_name.clear();
    return true;
}

bool Output::take_image(OwnedImage& image, VkFormat format, VkExtent2D size, VkImageUsageFlags usage)
{
    {
        std::lock_guard lock(m_pool_mutex);
        const auto it = std::ranges::find_if(
            m_images, [&](const auto& known) { return known.format == format && known.size == size && known.usage == usage; });
        if (it != m_images.end())
        {
            image = *it;
            m_images.erase(it);
            return true;
        }
    }
    return create_image(m_device, image, format, size, usage, m_families);
}

void Output::give_back(OwnedImage& image)
{
    if (!image)
        return;
    std::lock_guard lock(m_pool_mutex);
    if (image.seen_by == m_generator_number)
        m_images.push_back(image);
    else
        destroy_image(m_device, image);
    image = {};
}

bool Output::take_flag(OwnedFlag& flag)
{
    std::lock_guard lock(m_pool_mutex);
    if (m_flags.empty())
        return create_flag(m_device, flag, m_families);
    flag = m_flags.back();
    m_flags.pop_back();
    return true;
}

void Output::give_back(OwnedFlag& flag)
{
    std::lock_guard lock(m_pool_mutex);
    if (flag.buffer)
        m_flags.push_back(flag);
    flag = {};
}

std::string Output::generator_problem() const
{
    std::lock_guard lock(m_generator_mutex);
    return m_name == settings().generator ? m_generator_error : "";
}

bool Output::create_swapchain(const VkSwapchainCreateInfoKHR& info, VkSwapchainKHR& swapchain, VkResult& result)
{
    {
        std::lock_guard lock(g_mutex);
        g_device = m_shared;
    }
    const auto problem = !m_problem.empty() ? m_problem : Swapchain::problem(*this, info);
    if (!problem.empty())
    {
        LOG_WARN("framegen: this swapchain stays the driver's: %s", problem.c_str());
        Status s;
        s.problem = problem;
        publish(s);
        return false;
    }
    const auto old = retire(info.oldSwapchain);
    const auto created = std::make_shared<Swapchain>(*this, info);
    result = created->create(old);
    if (result != VK_SUCCESS)
        return true;
    swapchain = created->handle();
    std::lock_guard lock(m_mutex);
    m_swapchains[swapchain] = created;
    return true;
}

std::shared_ptr<Swapchain> Output::find(VkSwapchainKHR swapchain)
{
    std::lock_guard lock(m_mutex);
    const auto it = m_swapchains.find(swapchain);
    return it != m_swapchains.end() ? it->second : nullptr;
}

bool Output::destroy_swapchain(VkSwapchainKHR swapchain)
{
    std::unique_lock lock(m_mutex);
    auto node = m_swapchains.extract(swapchain);
    const bool last = m_swapchains.empty();
    lock.unlock();
    const bool found = !node.empty();
    if (found)
        node.mapped().reset(); // without the lock
    // The device may be next, see ~Output
    if (found && last && m_worker.joinable())
    {
        m_worker.join();
        m_worker = {};
    }
    return found;
}

VkSwapchainKHR Output::retire(VkSwapchainKHR swapchain)
{
    const auto ours = swapchain ? find(swapchain) : nullptr;
    return ours ? ours->retire() : swapchain;
}

std::pair<std::unique_lock<std::mutex>, std::unique_lock<std::mutex>> Output::lock_queues()
{
    return { std::unique_lock(m_present.mutex), std::unique_lock(m_signal.mutex) };
}

// HOOKS -----------------------------
// Only for swapchains, everything else is in layer.cpp
namespace
{
std::shared_ptr<Swapchain> ours(const std::shared_ptr<DeviceData>& device, VkSwapchainKHR swapchain)
{
    return device->framegen ? device->framegen->find(swapchain) : nullptr;
}

VKAPI_ATTR VkResult VKAPI_CALL GetSwapchainImagesKHR(VkDevice device, VkSwapchainKHR swapchain, uint32_t* count, VkImage* images)
{
    const auto data = find_device(device);
    const auto s = ours(data, swapchain);
    return s ? s->images(count, images) : data->GetSwapchainImagesKHR(device, swapchain, count, images);
}

VKAPI_ATTR VkResult VKAPI_CALL AcquireNextImageKHR(VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout, VkSemaphore semaphore, VkFence fence,
                                                   uint32_t* index)
{
    const auto data = find_device(device);
    const auto s = ours(data, swapchain);
    return s ? s->acquire(timeout, semaphore, fence, index) : data->AcquireNextImageKHR(device, swapchain, timeout, semaphore, fence, index);
}

VKAPI_ATTR VkResult VKAPI_CALL AcquireNextImage2KHR(VkDevice device, const VkAcquireNextImageInfoKHR* info, uint32_t* index)
{
    const auto data = find_device(device);
    const auto s = ours(data, info->swapchain);
    return s ? s->acquire(info->timeout, info->semaphore, info->fence, index) : data->AcquireNextImage2KHR(device, info, index);
}

VKAPI_ATTR VkResult VKAPI_CALL WaitForPresentKHR(VkDevice device, VkSwapchainKHR swapchain, uint64_t id, uint64_t timeout)
{
    const auto data = find_device(device);
    const auto s = ours(data, swapchain);
    return s ? s->wait_for_present(id, timeout) : data->WaitForPresentKHR(device, swapchain, id, timeout);
}

VKAPI_ATTR VkResult VKAPI_CALL WaitForPresent2KHR(VkDevice device, VkSwapchainKHR swapchain, const VkPresentWait2InfoKHR* info)
{
    const auto data = find_device(device);
    const auto s = ours(data, swapchain);
    return s ? s->wait_for_present(info->presentId, info->timeout) : data->WaitForPresent2KHR(device, swapchain, info);
}

VKAPI_ATTR VkResult VKAPI_CALL GetSwapchainStatusKHR(VkDevice device, VkSwapchainKHR swapchain)
{
    const auto data = find_device(device);
    const auto s = ours(data, swapchain);
    return s ? s->state() : data->GetSwapchainStatusKHR(device, swapchain);
}

VKAPI_ATTR VkResult VKAPI_CALL ReleaseSwapchainImagesKHR(VkDevice device, const VkReleaseSwapchainImagesInfoKHR* info)
{
    const auto data = find_device(device);
    if (const auto s = ours(data, info->swapchain))
    {
        s->release(info->pImageIndices, info->imageIndexCount);
        return VK_SUCCESS;
    }
    return data->ReleaseSwapchainImagesKHR ? data->ReleaseSwapchainImagesKHR(device, info) : data->ReleaseSwapchainImagesEXT(device, info);
}

VKAPI_ATTR void VKAPI_CALL SetHdrMetadataEXT(VkDevice device, uint32_t count, const VkSwapchainKHR* swapchains, const VkHdrMetadataEXT* metadata)
{
    const auto data = find_device(device);
    for (uint32_t i = 0; i < count; i++)
        if (const auto s = ours(data, swapchains[i]))
            s->set_hdr_metadata(metadata[i]);
        else
            data->SetHdrMetadataEXT(device, 1, &swapchains[i], &metadata[i]);
}
} // namespace

PFN_vkVoidFunction find_hook(const char* name)
{
    if (!g_active)
        return nullptr;
    struct Hook
    {
        std::string_view name;
        PFN_vkVoidFunction function;
    };
#define NS_HOOK(name) Hook { "vk" #name, reinterpret_cast<PFN_vkVoidFunction>(name) }
    static const Hook hooks[] = {
        NS_HOOK(GetSwapchainImagesKHR), NS_HOOK(AcquireNextImageKHR),   NS_HOOK(AcquireNextImage2KHR),
        NS_HOOK(WaitForPresentKHR),     NS_HOOK(WaitForPresent2KHR),    NS_HOOK(GetSwapchainStatusKHR),
        NS_HOOK(SetHdrMetadataEXT),     NS_HOOK(ReleaseSwapchainImagesKHR),
        { "vkReleaseSwapchainImagesEXT", reinterpret_cast<PFN_vkVoidFunction>(ReleaseSwapchainImagesKHR) },
    };
#undef NS_HOOK
    for (const auto& hook : hooks)
        if (hook.name == name)
            return hook.function;
    return nullptr;
}
} // namespace ns::framegen
