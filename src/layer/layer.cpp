// Vulkan layer entry points: the way into the process, and the swapchain and present hooks of the overlay.

#include "core/config.hpp"
#include "core/custom_providers.hpp"
#include "core/log.hpp"
#include "core/plugins.hpp"
#include "framegen/framegen.hpp"
#include "framegen/swapchain.hpp"
#include "hooks/dl_hooks.hpp"
#include "inputs/ffx_input.hpp"
#include "inputs/ngx.hpp"
#include "layer/device_features.hpp"
#include "layer/frame_limit.hpp"
#include "layer/low_latency.hpp"
#include "layer/present_mode.hpp"
#include "layer/sampler_overrides.hpp"
#include "layer/spoofing.hpp"
#include "layer/vk_dispatch.hpp"
#include "menu/input/input.hpp"
#include "menu/overlay.hpp"
#include "upscalers/ffx_provider.hpp"
#include "upscalers/upscaler.hpp"

#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <strings.h>
#include <vector>

namespace ns
{
DeviceData::DeviceData() = default;
DeviceData::~DeviceData() = default;

namespace
{
std::shared_mutex g_mutex;
std::unordered_map<void*, std::shared_ptr<InstanceData>> g_instances;
// Never destroyed: a game can exit without destroying its device, and the libraries we would clean up with are gone before us
auto& g_devices = *new std::unordered_map<void*, std::shared_ptr<DeviceData>>;

// Dispatchable handles start with the loader's dispatch table pointer, which a device shares with its queues and an
// instance with its physical devices.
template <typename Handle> void* key(Handle handle) { return *reinterpret_cast<void**>(handle); }

template <typename Map, typename Handle> auto find(Map& map, Handle handle)
{
    std::shared_lock lock(g_mutex);
    const auto it = map.find(key(handle));
    return it != map.end() ? it->second : nullptr;
}

template <typename LinkInfo> LinkInfo* find_link(const void* next, VkStructureType type, VkLayerFunction function)
{
    for (auto* s = static_cast<const VkBaseInStructure*>(next); s; s = s->pNext)
    {
        auto* info = reinterpret_cast<const LinkInfo*>(s);
        if (s->sType == type && info->function == function)
            return const_cast<LinkInfo*>(info);
    }
    return nullptr;
}

// What to create the device with, one after the other when the creation fails
std::vector<std::vector<FeatureUser>> device_attempts()
{
    const auto selected = upscaler::selected_custom();
    std::vector<FeatureUser> wanted, others;
    const auto add_customs = [&](custom_providers::Kind kind, const std::string& name) {
        for (auto& custom : custom_providers::requirements(kind))
            (strcasecmp(custom.name.c_str(), custom_providers::requirements_user(kind, name).c_str()) == 0 ? wanted : others).push_back(std::move(custom));
    };
    add_customs(custom_providers::Kind::FfxVk, selected);
    if (framegen::active())
        add_customs(custom_providers::Kind::Dlssg, framegen::settings().generator);

    std::vector<FeatureUser> basic { feature_users::fsr31, feature_users::textures };
    if (framegen::active())
        basic.push_back(feature_users::framegen);
    std::vector<FeatureUser> fsr4;
    // Also when nothing has asked for an upscaler yet, a program may load the FidelityFX library later
    const bool framegen_without_requirements =
        framegen::active() && custom_providers::requirements(custom_providers::Kind::Dlssg).size() < custom_providers::names(custom_providers::Kind::Dlssg).size();
    if (ffx::fsr4_provider() || ffx::custom_without_requirements() || framegen_without_requirements)
        fsr4.push_back(feature_users::fsr4);

    std::vector<std::vector<FeatureUser>> attempts;
    const auto attempt = [&](std::initializer_list<const std::vector<FeatureUser>*> parts) {
        std::vector<FeatureUser> users;
        for (const auto* part : parts)
            users.insert(users.end(), part->begin(), part->end());
        if (attempts.empty() || attempts.back().size() != users.size()) // each one is the last without some
            attempts.push_back(std::move(users));
    };
    attempt({ &basic, &wanted, &fsr4, &others }); // the first ones go before others they exclude
    attempt({ &basic, &wanted, &fsr4 });
    attempt({ &basic, &fsr4 });
    attempt({ &basic });
    attempt({});
    return attempts;
}

VKAPI_ATTR VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo* info, const VkAllocationCallbacks* allocator,
                                              VkInstance* instance)
{
    auto* link = find_link<VkLayerInstanceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO,
                                                      VK_LAYER_LINK_INFO);
    if (!link)
        return VK_ERROR_INITIALIZATION_FAILED;
    const auto gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    auto* const next_link = link->u.pLayerInfo->pNext;
    link->u.pLayerInfo = next_link;

    const auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!create)
        return VK_ERROR_INITIALIZATION_FAILED;

    spoofing::apply_config();
    framegen::decide();
    plugins::load();     // before anything asks for upscalers, a plugin may register one
    ffx_input::decide(); // before the provider is loaded

    // FSR 4 needs Vulkan 1.3 and games often ask for less. The version is only an upper limit for what they may use.
    const bool replaced = config().VulkanUpscaler.value_or_default() != "dlss";
    auto customs = replaced ? custom_providers::requirements(custom_providers::Kind::FfxVk) : std::vector<FeatureUser>();
    if (replaced && framegen::active())
        for (auto& user : custom_providers::requirements(custom_providers::Kind::Dlssg))
            customs.push_back(std::move(user));
    const auto has_surface = [&] {
        return std::any_of(info->ppEnabledExtensionNames, info->ppEnabledExtensionNames + info->enabledExtensionCount,
                           [](const char* name) { return std::strcmp(name, VK_KHR_SURFACE_EXTENSION_NAME) == 0; });
    };
    if (replaced && framegen::active() && has_surface())
        customs.push_back(feature_users::framegen);
    const uint32_t wanted_version = std::max(VK_API_VERSION_1_3, needed_api_version(customs));
    VkInstanceCreateInfo modified = *info;
    VkApplicationInfo app_info { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO };
    if (info->pApplicationInfo)
        app_info = *info->pApplicationInfo;
    if (app_info.apiVersion < wanted_version && replaced)
    {
        app_info.apiVersion = wanted_version;
        modified.pApplicationInfo = &app_info;
    }
    std::vector<const char*> extensions(info->ppEnabledExtensionNames, info->ppEnabledExtensionNames + info->enabledExtensionCount);
    const auto more_extensions = needed_instance_extensions(customs, *info);
    for (const auto& name : more_extensions)
        extensions.push_back(name.c_str());
    modified.enabledExtensionCount = uint32_t(extensions.size());
    modified.ppEnabledExtensionNames = extensions.data();
    VkResult result = create(&modified, allocator, instance);
    if (result != VK_SUCCESS && !more_extensions.empty())
    {
        LOG_ERROR("instance: creation with the extensions of custom upscalers failed: %d, trying without", int(result));
        extensions.resize(info->enabledExtensionCount);
        modified.enabledExtensionCount = info->enabledExtensionCount;
        link->u.pLayerInfo = next_link; // the layers below advance it as well
        result = create(&modified, allocator, instance);
    }
    if (result != VK_SUCCESS)
        return result;

    auto data = std::make_shared<InstanceData>();
    data->handle = *instance;
    data->api_version = app_info.apiVersion ? app_info.apiVersion : VK_API_VERSION_1_0;
    data->extensions.assign(extensions.begin(), extensions.end());
    data->GetInstanceProcAddr = gipa;
#define X(name) data->name = reinterpret_cast<PFN_vk##name>(gipa(*instance, "vk" #name));
    NS_INSTANCE_FUNCTIONS(X)
#undef X
    {
        std::unique_lock lock(g_mutex);
        g_instances[key(*instance)] = data;
    }

    static std::once_flag key_once;
    std::call_once(key_once, [] {
        const auto& c = config();
        input::set_shortcuts(c.ShortcutKey.value_or_default(), c.FGShortcutKey.value_or_default(), c.FpsShortcutKey.value_or_default(),
                             c.FpsCycleShortcutKey.value_or_default());
        upscaler::apply_config();
        framegen::apply_config();
        frame_limit::apply_config();
        present_mode::apply_config();
        sampler_overrides::apply_config();
    });

    const auto* app = info->pApplicationInfo;
    LOG_INFO("NativeScaler %s in %s: instance created (application '%s', engine '%s')", NATIVESCALER_VERSION,
             executable_name().c_str(), app && app->pApplicationName ? app->pApplicationName : "",
             app && app->pEngineName ? app->pEngineName : "");

    // Games initialize NGX after creating their instance
    if (ngx::decide(*data))
        ngx::install_hooks();
    ffx_input::install_hooks();
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL DestroyInstance(VkInstance instance, const VkAllocationCallbacks* allocator)
{
    if (!instance)
        return;
    std::shared_ptr<InstanceData> data;
    {
        std::unique_lock lock(g_mutex);
        auto node = g_instances.extract(key(instance));
        data = node.mapped();
    }
    data->DestroyInstance(instance, allocator);
}

VKAPI_ATTR VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice physical_device, const VkDeviceCreateInfo* info,
                                            const VkAllocationCallbacks* allocator, VkDevice* device)
{
    const auto instance = find(g_instances, physical_device);
    if (!instance)
        return VK_ERROR_INITIALIZATION_FAILED;
    const spoofing::DeviceInfo without_spoofed(*instance, physical_device, *info);
    info = without_spoofed.get(); // first, the loader's structs below may be copies

    auto* link = find_link<VkLayerDeviceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO,
                                                    VK_LAYER_LINK_INFO);
    auto* callback = find_link<VkLayerDeviceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO,
                                                        VK_LOADER_DATA_CALLBACK);
    if (!link || !callback)
        return VK_ERROR_INITIALIZATION_FAILED;

    const auto gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    const auto gdpa = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    auto* const next_link = link->u.pLayerInfo->pNext;
    link->u.pLayerInfo = next_link;

    const auto create = reinterpret_cast<PFN_vkCreateDevice>(gipa(instance->handle, "vkCreateDevice"));
    if (!create)
        return VK_ERROR_INITIALIZATION_FAILED;

    // Always off with an NVIDIA GPU, unless the config or the program's use of the FidelityFX API says otherwise
    dl::install(); // modules loaded since the instance was created
    bool created = false, fsr31_ready = false, fsr31_fp16 = false, buffer_device_address = false, memory_device_address = false;
    std::vector<FeatureSet> feature_sets;
    std::optional<framegen::QueueChoice> queue_choice;
    bool sampler_anisotropy = sampler_overrides::has_anisotropy(*info);
    if (ngx::emulating() || ffx_input::seen())
    {
        const auto attempts = device_attempts();
        std::optional<framegen::MoreQueues> more_queues;
        if (framegen::active())
            more_queues.emplace(*instance, physical_device, *info);
        for (const auto& users : attempts)
        {
            const bool with_queues = more_queues && !users.empty(); // the last attempt is what the game asks for
            const DeviceFeatures features(*instance, physical_device, with_queues ? more_queues->info() : *info, users);
            link->u.pLayerInfo = next_link; // the layers below advance it as well
            const VkResult result = create(physical_device, &features.info(), allocator, device);
            if (result == VK_SUCCESS)
            {
                created = true;
                if (with_queues)
                    queue_choice = more_queues->choice();
                feature_sets = features.sets();
                fsr31_ready = features.fsr31();
                fsr31_fp16 = features.fsr31_fp16();
                buffer_device_address = features.buffer_device_address();
                memory_device_address = features.memory_device_address();
                sampler_anisotropy = sampler_overrides::has_anisotropy(features.info());
                break;
            }
            if (users.empty())
                return result;
            LOG_ERROR("device: creation with the features of %s and %zu more failed: %d, trying with less", users.back().name.c_str(),
                      users.size() - 1, int(result));
        }
        // Those that were left out
        for (const auto& user : attempts.front())
            for (const auto& set : user.sets)
                if (std::ranges::none_of(feature_sets, [&](const auto& s) { return s.user == user.name && s.set == set.name; }))
                    feature_sets.push_back({ user.name, set.name, "the device can't be created with it" });
        for (const auto& [user, set, missing] : feature_sets)
            if (!missing.empty())
                log::write(set == kBaseSet ? log::Level::Warn : log::Level::Debug, "device: %s [%s] is off, missing: %s", user.c_str(), set.c_str(),
                           missing.c_str());
    }
    if (!created)
    {
        if (const VkResult result = create(physical_device, info, allocator, device); result != VK_SUCCESS)
            return result;
    }

    auto data = std::make_shared<DeviceData>();
    data->handle = *device;
    data->physical_device = physical_device;
    data->instance = instance;
    data->GetDeviceProcAddr = gdpa;
    data->SetDeviceLoaderData = callback->u.pfnSetDeviceLoaderData;
    data->feature_sets = std::move(feature_sets);
    const auto* fsr4 = data->find_set(feature_users::fsr4.name, kBaseSet);
    data->fsr4_ready = fsr4 && fsr4->missing.empty();
    data->fsr31_ready = fsr31_ready;
    data->fsr31_fp16 = fsr31_fp16;
    data->buffer_device_address = buffer_device_address;
    data->memory_device_address = memory_device_address;
    data->sampler_anisotropy = sampler_anisotropy;
    data->fifo_latest_ready = present_mode::has_fifo_latest_ready(*info);
#define X(name) data->name = reinterpret_cast<PFN_vk##name>(gdpa(*device, "vk" #name));
    NS_DEVICE_FUNCTIONS(X)
#undef X

    uint32_t count = 0, others = 0;
    instance->GetPhysicalDeviceQueueFamilyProperties(physical_device, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    instance->GetPhysicalDeviceQueueFamilyProperties(physical_device, &count, families.data());
    for (uint32_t i = 0; i < info->queueCreateInfoCount; i++)
        if (const uint32_t family = info->pQueueCreateInfos[i].queueFamilyIndex; family < std::min(count, 32u))
            (families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT ? data->graphics_families : others) |= 1u << family;
    if (!others)
        data->graphics_families = 0;

    if (data->QueuePresentKHR && data->CreateSwapchainKHR)
        data->overlay = std::make_unique<Overlay>(*data);

    if (framegen::active() && data->overlay)
    {
        std::vector<uint32_t> used;
        for (uint32_t i = 0; i < info->queueCreateInfoCount; i++)
            used.push_back(info->pQueueCreateInfos[i].queueFamilyIndex);
        const auto extension = framegen::unsupported_extension(*info);
        const std::string problem = !created          ? "No upscaler is replaced in this game"
                                    : !extension.empty() ? "The game uses " + extension + ", which needs the driver's swapchain"
                                                         : "";
        data->framegen = std::make_unique<framegen::Output>(data, queue_choice, std::move(used), problem);
    }

    VkPhysicalDeviceProperties props;
    instance->GetPhysicalDeviceProperties(physical_device, &props);
    LOG_INFO("device created on %s%s%s%s", props.deviceName, data->overlay ? "" : " (no swapchain extension)",
             data->fsr4_ready ? ", ready for FSR 4" : "",
             !fsr31_ready ? "" : fsr31_fp16 ? ", ready for FSR 3.1" : ", ready for FSR 3.1 (without 16 bit types)");

    std::unique_lock lock(g_mutex);
    g_devices[key(*device)] = std::move(data);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL DestroyDevice(VkDevice device, const VkAllocationCallbacks* allocator)
{
    if (!device)
        return;
    const auto data = find(g_devices, device); // libraries clean up through the hooks, so it is known until they are done
    if (data->overlay && data->framegen)
        data->overlay.reset(); // has views of the swapchain's images
    data->framegen.reset();
    upscaler::on_destroy_device(*data);
    data->overlay.reset();
    {
        std::unique_lock lock(g_mutex);
        g_devices.erase(key(device));
    }
    data->DestroyDevice(device, allocator);
}

// The game has to keep other threads from a queue it uses, but knows nothing of the overlay's
VKAPI_ATTR VkResult VKAPI_CALL DeviceWaitIdle(VkDevice device)
{
    if (upscaler::skip_wait_idle())
        return VK_SUCCESS;
    const auto data = find(g_devices, device);
    const GraphicsQueueLock lock(*data, data->graphics_queue);
    if (!data->framegen)
        return data->DeviceWaitIdle(device);
    const auto queues = data->framegen->lock_queues();
    return data->DeviceWaitIdle(device);
}
VKAPI_ATTR VkResult VKAPI_CALL QueueWaitIdle(VkQueue queue)
{
    const auto data = find(g_devices, queue);
    const GraphicsQueueLock lock(*data, queue);
    return data->QueueWaitIdle(queue);
}
VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* submits, VkFence fence)
{
    const auto data = find(g_devices, queue);
    const GraphicsQueueLock lock(*data, queue);
    if (data->framegen)
        for (uint32_t i = 0; i < count; i++)
            data->framegen->inputs().submitted({ submits[i].pCommandBuffers, submits[i].commandBufferCount },
                                               { submits[i].pSignalSemaphores, submits[i].signalSemaphoreCount });
    return data->QueueSubmit(queue, count, submits, fence);
}
void note_submits(DeviceData& data, uint32_t count, const VkSubmitInfo2* submits)
{
    if (!data.framegen)
        return;
    for (uint32_t i = 0; i < count; i++)
    {
        std::vector<VkCommandBuffer> buffers;
        std::vector<VkSemaphore> signals;
        for (uint32_t j = 0; j < submits[i].commandBufferInfoCount; j++)
            buffers.push_back(submits[i].pCommandBufferInfos[j].commandBuffer);
        for (uint32_t j = 0; j < submits[i].signalSemaphoreInfoCount; j++)
            signals.push_back(submits[i].pSignalSemaphoreInfos[j].semaphore);
        data.framegen->inputs().submitted(buffers, signals);
    }
}
VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2* submits, VkFence fence)
{
    const auto data = find(g_devices, queue);
    const GraphicsQueueLock lock(*data, queue);
    note_submits(*data, count, submits);
    return data->QueueSubmit2(queue, count, submits, fence);
}
VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit2KHR(VkQueue queue, uint32_t count, const VkSubmitInfo2* submits, VkFence fence)
{
    const auto data = find(g_devices, queue);
    const GraphicsQueueLock lock(*data, queue);
    note_submits(*data, count, submits);
    return data->QueueSubmit2KHR(queue, count, submits, fence);
}
VKAPI_ATTR VkResult VKAPI_CALL QueueBindSparse(VkQueue queue, uint32_t count, const VkBindSparseInfo* binds, VkFence fence)
{
    const auto data = find(g_devices, queue);
    const GraphicsQueueLock lock(*data, queue);
    return data->QueueBindSparse(queue, count, binds, fence);
}

void remember_queue(DeviceData& device, VkQueue queue, uint32_t family)
{
    std::lock_guard lock(device.queue_mutex);
    device.queue_families[queue] = family;
    if (!device.graphics_queue && family < 32 && (device.graphics_families >> family & 1))
        device.graphics_queue = queue;
}

VKAPI_ATTR void VKAPI_CALL GetDeviceQueue(VkDevice device, uint32_t family, uint32_t index, VkQueue* queue)
{
    const auto data = find(g_devices, device);
    data->GetDeviceQueue(device, family, index, queue);
    remember_queue(*data, *queue, family);
}

VKAPI_ATTR void VKAPI_CALL GetDeviceQueue2(VkDevice device, const VkDeviceQueueInfo2* info, VkQueue* queue)
{
    const auto data = find(g_devices, device);
    data->GetDeviceQueue2(device, info, queue);
    if (*queue)
        remember_queue(*data, *queue, info->queueFamilyIndex);
}

VKAPI_ATTR VkResult VKAPI_CALL CreateSampler(VkDevice device, const VkSamplerCreateInfo* info,
                                             const VkAllocationCallbacks* allocator, VkSampler* sampler)
{
    const auto data = find(g_devices, device);
    VkSamplerCreateInfo modified = *info;
    if (!spoofing::skipping()) // the upscaler's
        sampler_overrides::apply(*data, modified);
    return data->CreateSampler(device, &modified, allocator, sampler);
}

VKAPI_ATTR VkResult VKAPI_CALL CreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR* info,
                                                  const VkAllocationCallbacks* allocator, VkSwapchainKHR* swapchain)
{
    const auto data = find(g_devices, device);

    // The game's window exists by now, so its windowing library is loaded.
    input::install_hooks();
    dl::install();

    // Every surface has to support this usage; the game may just not have asked for it.
    VkSwapchainCreateInfoKHR modified = *info;
    modified.imageUsage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    // The menu's background blur copies the image, which not every surface allows
    VkSurfaceCapabilitiesKHR caps {};
    if (data->overlay && data->instance->GetPhysicalDeviceSurfaceCapabilitiesKHR &&
        data->instance->GetPhysicalDeviceSurfaceCapabilitiesKHR(data->physical_device, info->surface, &caps) == VK_SUCCESS)
        modified.imageUsage |= caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    present_mode::Creation mode(*data, modified);
    VkResult result = VK_SUCCESS;
    const bool ours = data->framegen && data->framegen->create_swapchain(modified, *swapchain, result);
    if (!ours)
    {
        if (data->framegen)
            modified.oldSwapchain = data->framegen->retire(info->oldSwapchain);
        result = data->CreateSwapchainKHR(device, &modified, allocator, swapchain);
    }
    else
    {
        // What the menu is drawn on
        modified.imageFormat = framegen::without_srgb(modified.imageFormat);
        modified.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
    }
    if (result == VK_SUCCESS)
        mode.created(*swapchain);
    if (result == VK_SUCCESS && data->overlay)
        data->overlay->on_create_swapchain(*swapchain, modified);
    return result;
}

VKAPI_ATTR void VKAPI_CALL DestroySwapchainKHR(VkDevice device, VkSwapchainKHR swapchain,
                                               const VkAllocationCallbacks* allocator)
{
    const auto data = find(g_devices, device);
    if (data->overlay)
        data->overlay->on_destroy_swapchain(swapchain);
    present_mode::on_destroy_swapchain(device, swapchain);
    frame_limit::on_destroy_swapchain(device, swapchain);
    low_latency::on_destroy_swapchain(swapchain);
    if (!data->framegen || !data->framegen->destroy_swapchain(swapchain))
        data->DestroySwapchainKHR(device, swapchain, allocator);
}

// With frame generation. Usually there is one swapchain, and it is ours
VkResult present_ours(DeviceData& data, VkQueue queue, const VkPresentInfoKHR& info)
{
    VkResult result = VK_SUCCESS;
    bool waited = false;
    for (uint32_t i = 0; i < info.swapchainCount; i++)
    {
        VkResult one;
        if (const auto ours = data.framegen->find(info.pSwapchains[i]))
            one = ours->present(queue, info, i, !waited);
        else if (info.swapchainCount == 1)
            one = data.overlay->present(queue, info);
        else
        {
            VkPresentInfoKHR single { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
            single.waitSemaphoreCount = waited ? 0 : info.waitSemaphoreCount;
            single.pWaitSemaphores = info.pWaitSemaphores;
            single.swapchainCount = 1;
            single.pSwapchains = &info.pSwapchains[i];
            single.pImageIndices = &info.pImageIndices[i];
            one = data.QueuePresentKHR(queue, &single);
        }
        waited = true;
        if (info.pResults)
            info.pResults[i] = one;
        if (one != VK_SUCCESS && result >= 0)
            result = one;
    }
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL QueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* info)
{
    const auto data = find(g_devices, queue);
    dl::install();
    input::on_present();
    upscaler::on_present(*data);

    VkPresentInfoKHR modified = *info;
    present_mode::Present mode(data->handle, modified);
    const VkSwapchainKHR swapchain = info->swapchainCount ? info->pSwapchains[0] : VK_NULL_HANDLE;
    low_latency::present_begin(swapchain);
    const VkResult result = data->framegen  ? present_ours(*data, queue, modified)
                            : data->overlay ? data->overlay->present(queue, modified)
                                            : data->QueuePresentKHR(queue, &modified);
    const uint32_t presents = framegen::presents_per_frame();
    if (!low_latency::sleep(swapchain, uint64_t(frame_limit::interval()) * presents))
        frame_limit::sleep(data->handle, modified, presents); // after the driver's present, as OptiScaler does it
    return mode.finish(result);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetDeviceProcAddr(VkDevice device, const char* name);
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetInstanceProcAddr(VkInstance instance, const char* name);

struct Hook
{
    const char* name;
    PFN_vkVoidFunction function;
};
#define NS_HOOK(name) Hook { "vk" #name, reinterpret_cast<PFN_vkVoidFunction>(name) }

const Hook g_instance_hooks[] = {
    NS_HOOK(GetInstanceProcAddr), NS_HOOK(CreateInstance), NS_HOOK(DestroyInstance), NS_HOOK(CreateDevice),
};
const Hook g_device_hooks[] = {
    NS_HOOK(GetDeviceProcAddr),  NS_HOOK(DestroyDevice),       NS_HOOK(GetDeviceQueue),  NS_HOOK(GetDeviceQueue2),
    NS_HOOK(CreateSwapchainKHR), NS_HOOK(DestroySwapchainKHR), NS_HOOK(QueuePresentKHR), NS_HOOK(DeviceWaitIdle),
    NS_HOOK(QueueWaitIdle),      NS_HOOK(QueueSubmit),         NS_HOOK(QueueSubmit2),    NS_HOOK(QueueSubmit2KHR),
    NS_HOOK(QueueBindSparse),    NS_HOOK(CreateSampler),
};
#undef NS_HOOK

template <size_t N> PFN_vkVoidFunction find_hook(const Hook (&hooks)[N], const char* name)
{
    for (const auto& hook : hooks)
        if (std::strcmp(hook.name, name) == 0)
            return hook.function;
    return nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetDeviceProcAddr(VkDevice device, const char* name)
{
    const auto data = find(g_devices, device);
    const auto next = data ? data->GetDeviceProcAddr(device, name) : nullptr;
    // Null means the game did not enable the extension; hooking must not make the function appear.
    if (!next)
        return nullptr;
    if (const auto hook = framegen::find_hook(name))
        return hook;
    const auto hook = find_hook(g_device_hooks, name);
    return hook ? hook : next;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetInstanceProcAddr(VkInstance instance, const char* name)
{
    if (const auto hook = find_hook(g_instance_hooks, name))
        return hook;
    const auto data = instance ? find(g_instances, instance) : nullptr;
    const auto next = data ? data->GetInstanceProcAddr(instance, name) : nullptr;
    if (!next)
        return nullptr;
    if (const auto hook = spoofing::find_hook(name))
        return hook;
    if (const auto hook = framegen::find_hook(name))
        return hook;
    const auto hook = find_hook(g_device_hooks, name);
    return hook ? hook : next;
}
} // namespace

std::shared_ptr<InstanceData> find_instance(VkPhysicalDevice gpu) { return find(g_instances, gpu); }
std::shared_ptr<DeviceData> find_device(VkDevice device) { return device ? find(g_devices, device) : nullptr; }
} // namespace ns

extern "C" __attribute__((visibility("default"))) VKAPI_ATTR VkResult VKAPI_CALL
vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* negotiate)
{
    if (negotiate->loaderLayerInterfaceVersion < 2)
        return VK_ERROR_INITIALIZATION_FAILED;
    negotiate->loaderLayerInterfaceVersion = 2;
    negotiate->pfnGetInstanceProcAddr = ns::GetInstanceProcAddr;
    negotiate->pfnGetDeviceProcAddr = ns::GetDeviceProcAddr;
    negotiate->pfnGetPhysicalDeviceProcAddr = nullptr;
    return VK_SUCCESS;
}
