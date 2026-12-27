// Games that present without a window (VK_EXT_headless_surface), for the frame limit and the present mode override: nothing else
// limits their frame rate, and nobody has to look at them. Driven by a script on the command line:
//
//   fps:N                   the frame rate has to be N, 0 only prints it
//   mode:N                  the VkPresentModeKHR the driver really got, see latency_checks.hpp
//   set:SECTION.KEY=VALUE   as in testapp.cpp
//   wait:FRAMES  pause:MS   the second without presenting
//   recreate:N              new swapchains N times, with a few frames each
//
// Options before the script: --mode-list (names its mode at every present, VK_KHR_swapchain_maintenance1),
// --ignore=suboptimal|all (what a present returns), --windows=2 (one after the other), --one-present (both in one call),
// --threads (one for each, on queues of two families).
//
// Mesa's headless surfaces only have the modes 1 and 2. An unsupported one means the game's, which is 2: "auto" doesn't replace
// an earlier value in the file.

#include "latency_checks.hpp"

#include <vulkan/vulkan.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#define CHECK(x)                                                                                                     \
    do                                                                                                               \
    {                                                                                                                \
        if (const VkResult r_ = (x); r_ < 0)                                                                         \
        {                                                                                                            \
            std::fprintf(stderr, "%s:%d: %s = %d\n", __FILE__, __LINE__, #x, r_);                                    \
            std::exit(2);                                                                                            \
        }                                                                                                            \
    } while (0)

static VkInstance instance;
static VkPhysicalDevice gpu;
static VkDevice device;
static constexpr VkPresentModeKHR game_mode = VK_PRESENT_MODE_FIFO_KHR;
static bool mode_list = false, ignore_suboptimal = false, ignore_all = false;

struct Window
{
    VkQueue queue;
    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    std::vector<VkImage> images;
    std::vector<VkSemaphore> rendered;
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkSemaphore acquired;
    VkFence fence;
    uint32_t index = 0;

    void create_swapchain()
    {
        VkSurfaceCapabilitiesKHR caps;
        CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps));
        const VkSwapchainKHR old = swapchain;
        VkSwapchainCreateInfoKHR info { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
        info.surface = surface;
        info.minImageCount = caps.minImageCount;
        info.imageFormat = VK_FORMAT_B8G8R8A8_UNORM;
        info.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        info.imageExtent = { 640, 360 };
        info.imageArrayLayers = 1;
        info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        info.preTransform = caps.currentTransform;
        info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        info.presentMode = game_mode;
        info.oldSwapchain = old;
        // In static memory, as games have it, and behind another struct
        static const VkSwapchainPresentModesCreateInfoKHR list { VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODES_CREATE_INFO_KHR, nullptr, 1,
                                                                 &game_mode };
        static const VkFormat formats[] = { VK_FORMAT_B8G8R8A8_UNORM };
        static const VkImageFormatListCreateInfo format_list { VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, &list, 1, formats };
        if (mode_list)
            info.pNext = &format_list;
        CHECK(vkCreateSwapchainKHR(device, &info, nullptr, &swapchain));
        if (old)
        {
            vkQueueWaitIdle(queue);
            vkDestroySwapchainKHR(device, old, nullptr);
            for (auto s : rendered)
                vkDestroySemaphore(device, s, nullptr);
        }
        uint32_t count = 0;
        CHECK(vkGetSwapchainImagesKHR(device, swapchain, &count, nullptr));
        images.resize(count);
        CHECK(vkGetSwapchainImagesKHR(device, swapchain, &count, images.data()));
        rendered.resize(count);
        for (auto& s : rendered)
        {
            VkSemaphoreCreateInfo semaphore { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
            CHECK(vkCreateSemaphore(device, &semaphore, nullptr, &s));
        }
    }

    void init(uint32_t family)
    {
        vkGetDeviceQueue(device, family, 0, &queue);
        VkHeadlessSurfaceCreateInfoEXT info { VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT };
        const auto create =
            reinterpret_cast<PFN_vkCreateHeadlessSurfaceEXT>(vkGetInstanceProcAddr(instance, "vkCreateHeadlessSurfaceEXT"));
        CHECK(create(instance, &info, nullptr, &surface));
        VkBool32 supported = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(gpu, family, surface, &supported);
        if (!supported)
            std::printf("FAIL queue family %u can't present\n", family), std::exit(2);

        VkCommandPoolCreateInfo pool_info { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pool_info.queueFamilyIndex = family;
        CHECK(vkCreateCommandPool(device, &pool_info, nullptr, &pool));
        VkCommandBufferAllocateInfo cmd_info { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        cmd_info.commandPool = pool;
        cmd_info.commandBufferCount = 1;
        CHECK(vkAllocateCommandBuffers(device, &cmd_info, &cmd));
        VkSemaphoreCreateInfo semaphore { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        CHECK(vkCreateSemaphore(device, &semaphore, nullptr, &acquired));
        VkFenceCreateInfo fence_info { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        CHECK(vkCreateFence(device, &fence_info, nullptr, &fence));
        create_swapchain();
    }

    void draw()
    {
        CHECK(vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, acquired, VK_NULL_HANDLE, &index));
        VkCommandBufferBeginInfo begin { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        CHECK(vkBeginCommandBuffer(cmd, &begin));
        VkImageMemoryBarrier barrier { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = images[index];
        barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        const auto all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        vkCmdPipelineBarrier(cmd, all, all, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        const VkClearColorValue color { { 0.1f, 0.2f, 0.4f, 1.0f } };
        vkCmdClearColorImage(cmd, images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &barrier.subresourceRange);
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = 0;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        vkCmdPipelineBarrier(cmd, all, all, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        CHECK(vkEndCommandBuffer(cmd));
        const VkPipelineStageFlags stage = all;
        VkSubmitInfo submit { VK_STRUCTURE_TYPE_SUBMIT_INFO };
        submit.waitSemaphoreCount = submit.signalSemaphoreCount = submit.commandBufferCount = 1;
        submit.pWaitSemaphores = &acquired;
        submit.pWaitDstStageMask = &stage;
        submit.pCommandBuffers = &cmd;
        submit.pSignalSemaphores = &rendered[index];
        CHECK(vkQueueSubmit(queue, 1, &submit, fence));
        CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX));
        vkResetFences(device, 1, &fence);
    }

    void presented(VkResult result)
    {
        if (ignore_all || (ignore_suboptimal && result == VK_SUBOPTIMAL_KHR))
            return;
        if (result == VK_SUBOPTIMAL_KHR || result == VK_ERROR_OUT_OF_DATE_KHR)
            create_swapchain();
        else
            CHECK(result);
    }

    void destroy()
    {
        vkQueueWaitIdle(queue);
        vkDestroySwapchainKHR(device, swapchain, nullptr);
        for (auto s : rendered)
            vkDestroySemaphore(device, s, nullptr);
        vkDestroySemaphore(device, acquired, nullptr);
        vkDestroyFence(device, fence, nullptr);
        vkDestroyCommandPool(device, pool, nullptr);
        vkDestroySurfaceKHR(instance, surface, nullptr);
    }
};

// Of windows on the same queue
static void present(Window* windows, uint32_t count)
{
    VkSwapchainKHR swapchains[2];
    VkSemaphore waits[2];
    uint32_t indices[2];
    VkResult results[2];
    for (uint32_t i = 0; i < count; i++)
    {
        windows[i].draw();
        swapchains[i] = windows[i].swapchain;
        waits[i] = windows[i].rendered[windows[i].index];
        indices[i] = windows[i].index;
    }
    VkPresentInfoKHR info { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    info.waitSemaphoreCount = info.swapchainCount = count;
    info.pWaitSemaphores = waits;
    info.pSwapchains = swapchains;
    info.pImageIndices = indices;
    info.pResults = results;
    static const VkPresentModeKHR modes[] = { game_mode, game_mode };
    const VkSwapchainPresentModeInfoKHR mode_info { VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_KHR, nullptr, count, modes };
    if (mode_list)
        info.pNext = &mode_info;
    const VkResult result = vkQueuePresentKHR(windows[0].queue, &info);
    if (result < 0 && result != VK_ERROR_OUT_OF_DATE_KHR)
        CHECK(result);
    for (uint32_t i = 0; i < count; i++)
        windows[i].presented(results[i]);
}

int main(int argc, char** argv)
{
    int arg = 1;
    uint32_t count = 1;
    bool one_present = false, threads = false;
    for (; arg < argc && std::strncmp(argv[arg], "--", 2) == 0; arg++)
    {
        const std::string option = argv[arg];
        if (option == "--windows=2")
            count = 2;
        mode_list |= option == "--mode-list";
        ignore_suboptimal |= option == "--ignore=suboptimal";
        ignore_all |= option == "--ignore=all";
        one_present |= option == "--one-present";
        threads |= option == "--threads";
    }
    if (one_present || threads)
        count = 2;

    std::vector<const char*> extensions { VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME };
    if (mode_list)
        extensions.insert(extensions.end(), { VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME, VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME });
    VkApplicationInfo app { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "NativeScaler latency test";
    app.apiVersion = VK_API_VERSION_1_2;
    VkInstanceCreateInfo info { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = uint32_t(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    CHECK(vkCreateInstance(&info, nullptr, &instance));
    uint32_t gpus = 1;
    CHECK(vkEnumeratePhysicalDevices(instance, &gpus, &gpu));
    uint32_t families = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &families, nullptr);
    std::vector<VkQueueFamilyProperties> family_info(families);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &families, family_info.data());

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queues[2] { { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO }, { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO } };
    for (uint32_t i = 0; i < 2; i++) // graphics is family 0 and compute 1 with RADV
    {
        queues[i].queueFamilyIndex = i;
        queues[i].queueCount = 1;
        queues[i].pQueuePriorities = &priority;
    }
    std::vector<const char*> device_extensions { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR maintenance { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR,
                                                                   nullptr, VK_TRUE };
    VkDeviceCreateInfo device_info { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    if (mode_list)
        device_extensions.push_back(VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME), device_info.pNext = &maintenance;
    device_info.queueCreateInfoCount = threads ? 2 : 1;
    device_info.pQueueCreateInfos = queues;
    device_info.enabledExtensionCount = uint32_t(device_extensions.size());
    device_info.ppEnabledExtensionNames = device_extensions.data();
    CHECK(vkCreateDevice(gpu, &device_info, nullptr, &device));

    Window windows[2];
    for (uint32_t i = 0; i < count; i++)
        windows[i].init(threads ? i : 0);

    const auto frame = [&] {
        for (uint32_t i = 0; i < count; i += one_present ? 2 : 1)
            present(&windows[i], one_present ? 2 : 1);
    };
    int failures = 0;
    frame(), frame(), frame();
    for (; arg < argc; arg++)
    {
        const std::string step = argv[arg];
        const auto colon = step.find(':');
        const std::string op = step.substr(0, colon), value = colon == std::string::npos ? "" : step.substr(colon + 1);
        if (op == "fps" && threads)
        {
            bool ok[2];
            std::thread other([&] { ok[1] = checks::check_fps(std::atof(value.c_str()), [&] { present(&windows[1], 1); }, "thread 2: "); });
            ok[0] = checks::check_fps(std::atof(value.c_str()), [&] { present(&windows[0], 1); }, "thread 1: ");
            other.join();
            failures += !ok[0] + !ok[1];
        }
        else if (op == "fps")
            failures += !checks::check_fps(std::atof(value.c_str()), frame);
        if (op == "mode")
            failures += !checks::check_mode(std::atoi(value.c_str()));
        if (op == "pause")
            std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(value.c_str())));
        for (int i = 0; op == "wait" && i < std::atoi(value.c_str()); i++)
            frame();
        for (int i = 0; op == "recreate" && i < std::atoi(value.c_str()); i++)
        {
            for (uint32_t w = 0; w < count; w++)
                windows[w].create_swapchain();
            frame(), frame();
        }
        if (op == "set")
        {
            const auto dot = value.find('.');
            const char* path = std::getenv("NATIVESCALER_CONFIG");
            FILE* f = path && dot != std::string::npos ? std::fopen(path, "a") : nullptr;
            if (!f)
                return std::printf("FAIL %s\n", step.c_str()), 1;
            std::fprintf(f, "\n[%s]\n%s\n", value.substr(0, dot).c_str(), value.substr(dot + 1).c_str());
            std::fclose(f);
            frame(), frame(), frame();
        }
        std::fflush(stdout);
    }
    for (uint32_t i = 0; i < count; i++)
        windows[i].destroy();
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    return failures ? 1 : 0;
}
