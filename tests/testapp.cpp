// Stand-in for a native SDL2 game: clears a swapchain and handles input the way Baldur's Gate 3 does (SDL_PollEvent,
// SDL_GetGlobalMouseState). Driven by a script on the command line, so the layer can be tested without a game:
//
//   key:NAME  down:NAME  up:NAME  move:X,Y  click:X,Y  drag:X,Y,X2,Y2  text:STRING  wait:FRAMES  resize:W,H
//   shot:FILE.ppm           what was last presented, overlay included
//   (text: only with a real SDL2; sdl2-compat crashes on a pushed SDL_TEXTINPUT, with or without the layer)
//   dlss:QUALITY            create or recreate the DLSS feature (0 performance, 2 quality, 5 DLAA)
//   scene:X,Y               move the scene by that many pixels per frame
//   quality:DB              the upscaled image has to be that much closer to the exact one than bilinear (PSNR)
//   nodlss                  release the feature
//   images:N                replace the images the feature gets, then N frames
//   recreate:N              create the feature N times, with a few frames each
//   use:N                   with --eyes: only the first N features are used from now on, the others stay
//   dump:FILE               the upscaled image, see scene::dump
//   set:SECTION.KEY=VALUE   appended to $NATIVESCALER_CONFIG, needs NATIVESCALER_RELOAD=1 to be read
//   depth:0|1               a depth edge in the middle of the screen
//   expect:keys=N,buttons=N,motion=N,text=N   events the "game" received since the last expect
//   relative:0|1            the game's relative mouse mode
//   mouse:relative=N        what is really set in SDL, past the layer
//   cursor:0|1              the game hides or shows the cursor
//   visible:0|1             whether SDL really shows it
//   button:N  axis:N,VALUE  hat:VALUE   the virtual gamepad of --pad. button:N,0 releases it
//   press:X,Y  release:X,Y  the left mouse button. cost: prints how long one round of asking SDL for everything takes
//   ctrl:NAME  ctrlclick:X,Y  copy:TEXT  clipboard:TEXT    Ctrl and a key; sets or checks the clipboard, which is the desktop's: run it with
//                           SDL_VIDEO_DRIVER=offscreen
//   othersdl:PATH           like --other-sdl, but only now
//   asks:RV                 what the game is told: relative mode and visible cursor, as 0 or 1
//   filtered:N              events the filter of --filter has kept back since the last time, one is pushed for it
//   watched:...             like expect, for an event watch that was there before the layer
//   view:keys=N,pad=N,axis=N,joy=N,joyaxis=N,hat=N    what the game thinks is pressed, from the events alone: keys, bits
//                           of gamepad and joystick buttons, the first axis of both
//   state:keys=N,pad=N,axis=N,joy=N,joyaxis=N,hat=N    the same, from what SDL tells when asked
//   fg:N                    frame generation at N times the frame rate: looks at what the driver really gets, every image has to be 1/N of a
//                           frame after the one before it. Needs scene: with some pixels of motion, and the probe layer
//   cut:0                   another picture from one frame to the next, which the game doesn't tell: nothing may be generated in between, and it has to
//                           go on a few frames later. The same needs as fg:
//   fgshot:PREFIX           saves the images fg: looked at
//   fps:N                   the frame rate has to be N, 0 only prints it. A hidden window has 15 to 25 at most
//   mode:N                  the VkPresentModeKHR the driver really got, see latency_checks.hpp
//
// Input: --events=peep (SDL_PumpEvents and SDL_PeepEvents, with a look at the queue first), --events=wait (SDL_WaitEventTimeout),
// --events=block (one SDL_WaitEvent for each frame, with a mouse that keeps moving), --event-worker (another thread takes the
// program's own events from the queue all the time), --sdl-table (SDL's functions through a table that is filled before there is an instance, as in Source 2; with
// --events=peep this is what Half-Life: Alyx does), --render-thread (draws on another thread, the events stay on the main one),
// --second-window (hidden, relative: is for it), --filter (an event filter of its own), --pad (a virtual gamepad), --other-sdl=PATH (a second SDL in the process, which only has gamepads and polls its events).
// testapp_sdl3_* is the same with SDL3, *_dl opens the library instead of linking it: there --sdl-heap keeps the functions
// where the layer doesn't find them.
//
// Options before the script: --srgb (sRGB swapchain format), --swapchain=FORMAT,COLORSPACE (any other, as Vulkan's numbers; shot:
// only knows 8 bit, 10 bit and half float ones), --no-transfer-src (the swapchain isn't created for shot:, the layer adds it), --size=WxH (fixed, so tiling compositors keep it),
// --interactive (no script, runs until closed), --dlss (upscale with DLSS, as Baldur's Gate 3 does it: only works when the
// layer answers in place of the fake NGX), --ffx and more (upscale through the FidelityFX API, see ffx_consumer.hpp), --eyes
// (two features that take turns, as in VR), --present-compute (presents from a queue without graphics, while another thread uses the
// graphics queue, as BeamNG.drive), --present-wait (waits for the frame before last with VK_KHR_present_wait), --no-present (never presents, as a VR game may), --dl-check (dlopen and dlsym
// still know who calls them), --register-plugin (a menu tab of its own through plugin_sdk/nativescaler_plugin.h).
// With --dlss: --flags=N (the create flags, see dlss_scene.hpp), --stencil (depth is D32_SFLOAT_S8_UINT),
// --r11g11b10 (color and output, Baldur's Gate 3 has this and --stencil), --mask=V (a bias mask with that value), --sharpness=V,
// --late-present (with --in-flight: every fifth frame is presented after the next one was submitted, as BeamNG.drive does now and then),
// --forget-swapchain (closes the window at the end and never destroys the swapchain, also BeamNG.drive), --gpu-load=N (N large blits in each frame, for a GPU that is busy. The scene then stays as it is), --in-flight=N (goes on with the next frame while the GPU still has up to
// N, as games do; what quality: and fg: measure isn't exact then),
// --max-render=F (the feature is made for F times the size that is rendered, as with dynamic resolution),
// --output=rgba8|rgba16f|b10g11r11 (only the output), --display-mv (motion vectors in the output size),
// --no-fsr4 (the device has an extension that rules out FSR 4), --nvidia-only (DLSS only with an NVIDIA GPU that lists the
// extensions for it, which the device then enables: needs spoofing), --ngx-check and more (the rest of NGX, see ngx_checks.hpp).
// testapp_static_* and testapp_sdk_* have the NGX SDK linked statically, see CMakeLists.txt.

#include "../plugin_sdk/nativescaler_plugin.h"
#include "dlss_scene.hpp"
#include "ngx_checks.hpp"
#include "ffx_consumer.hpp"
#include "latency_checks.hpp"

#include <vulkan/vulkan.h>

#include "sdl_layer.hpp" // SDL2 or SDL3

#include <algorithm>
#include <bitset>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <future>
#include <string>
#include <mutex>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

#define CHECK(x)                                                                                                     \
    do                                                                                                               \
    {                                                                                                                \
        if (const VkResult r_ = (x); r_ != VK_SUCCESS && r_ != VK_SUBOPTIMAL_KHR)                                    \
        {                                                                                                            \
            std::fprintf(stderr, "%s:%d: %s = %d\n", __FILE__, __LINE__, #x, r_);                                    \
            std::exit(2);                                                                                            \
        }                                                                                                            \
    } while (0)

static SDL_Window* window;
static SDL_Window* relative_window; // the second one with --second-window
static VkInstance instance;
static VkPhysicalDevice gpu;
static VkDevice device;
static VkQueue queue;
static VkQueue compute_queue; // with --present-compute, presents
static uint32_t compute_family = UINT32_MAX;
static VkCommandPool compute_pool;
static VkCommandBuffer compute_cmd;
static std::vector<VkSemaphore> handed_over;
static bool present_compute = false;
static bool present_wait = false; // --present-wait
static bool late_present = false, forget_swapchain = false; // --late-present, --forget-swapchain
static int gpu_load = 0;          // --gpu-load
struct InFlight                   // what a frame needs of its own with --in-flight
{
    VkCommandBuffer cmd, compute_cmd;
    VkFence fence;
    VkSemaphore acquired;
};
static std::vector<InFlight> in_flight;
static VkImage load_images[2];
static VkDeviceMemory load_memory[2];
static uint64_t presents = 0; // the id of the last one
static int present_wait_failures = 0;
static std::mutex queue_mutex; // the program's own, it knows nothing of the layer's use of the queue
static uint32_t family = UINT32_MAX;
static VkSurfaceKHR surface;
static VkSwapchainKHR swapchain;
static VkExtent2D extent;
static VkFormat format = VK_FORMAT_B8G8R8A8_UNORM;
static VkColorSpaceKHR color_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
static bool transfer_src = true;
static std::vector<VkImage> images;
static std::vector<VkSemaphore> rendered;
static VkSemaphore acquired;
static VkCommandPool pool;
static VkCommandBuffer cmd;
static VkFence fence;
static bool dlss = false, dlss_ok = false, no_fsr4 = false, nvidia_only = false;
static bool eyes = false, no_present = false;
static int used_eyes = 2;
static bool register_plugin = false; // --register-plugin: through plugin_sdk/nativescaler_plugin.h
static VkImage offscreen; // in place of the swapchain's images
static VkDeviceMemory offscreen_memory;

// fake_ngx.cpp has one as well, which is the next in line
extern "C" __attribute__((visibility("default"))) int ns_probe() { return 1; }

static int check_dl()
{
    int failures = 0;
    const auto test = [&](const char* what, void* handle, int expected) {
        const auto probe = reinterpret_cast<int (*)()>(dlsym(handle, "ns_probe"));
        const bool ok = probe && probe() == expected;
        std::printf("%s dlsym(%s)\n", ok ? "ok  " : "FAIL", what);
        failures += !ok;
    };
    test("RTLD_DEFAULT", RTLD_DEFAULT, 1);
    test("RTLD_NEXT", RTLD_NEXT, 2);
    void* self = dlopen(nullptr, RTLD_NOW);
    test("dlopen(nullptr)", self, 1);
    dlclose(self);
    const bool missing = !dlopen("libns_does_not_exist.so", RTLD_NOW) && dlerror();
    std::printf("%s dlopen of a missing library\n", missing ? "ok  " : "FAIL");
    return failures + !missing;
}

static void create_swapchain()
{
    VkSurfaceCapabilitiesKHR caps;
    CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps));
    int w, h;
    SDL_GetWindowSize(window, &w, &h);
    extent = caps.currentExtent.width != UINT32_MAX ? caps.currentExtent : VkExtent2D { uint32_t(w), uint32_t(h) };

    const VkSwapchainKHR old = swapchain;
    VkSwapchainCreateInfoKHR info { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    info.surface = surface;
    info.minImageCount = caps.minImageCount + 1;
    info.imageFormat = format;
    info.imageColorSpace = color_space;
    info.imageExtent = extent;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT; // no colour attachment
    if (transfer_src)
        info.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    info.preTransform = caps.currentTransform;
    info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    info.oldSwapchain = old;
    CHECK(vkCreateSwapchainKHR(device, &info, nullptr, &swapchain));
    if (old)
    {
        {
            std::lock_guard lock(queue_mutex);
            vkDeviceWaitIdle(device);
        }
        for (auto s : handed_over)
            vkDestroySemaphore(device, s, nullptr);
        vkDestroySwapchainKHR(device, old, nullptr);
        for (auto s : rendered)
            vkDestroySemaphore(device, s, nullptr);
    }
    uint32_t count = 0;
    vkGetSwapchainImagesKHR(device, swapchain, &count, nullptr);
    images.resize(count);
    vkGetSwapchainImagesKHR(device, swapchain, &count, images.data());
    rendered.resize(count);
    for (auto& s : rendered)
    {
        VkSemaphoreCreateInfo semaphore { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        CHECK(vkCreateSemaphore(device, &semaphore, nullptr, &s));
    }
    handed_over.assign(present_compute ? count : 0, VK_NULL_HANDLE);
    for (auto& s : handed_over)
    {
        VkSemaphoreCreateInfo semaphore { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        CHECK(vkCreateSemaphore(device, &semaphore, nullptr, &s));
    }
}

static void add_nvidia_extensions(std::vector<const char*>& enabled)
{
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(gpu, &props);
    uint32_t count = 0;
    vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> list(count);
    vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, list.data());
    bool ok = props.vendorID == 0x10DE;
    for (const char* name : { "VK_NVX_binary_import", "VK_NVX_image_view_handle", "VK_KHR_push_descriptor", "VK_EXT_buffer_device_address" })
    {
        ok = ok && std::any_of(list.begin(), list.end(), [&](const auto& e) { return !std::strcmp(e.extensionName, name); });
        enabled.push_back(name);
    }
    std::printf("%s %s can run DLSS\n", ok ? "ok  " : "FAIL", props.deviceName);
    if (!ok)
        std::exit(1);
}

static void init_vulkan()
{
    const std::vector<const char*> extensions = sdlx::vulkan_extensions(window);
    VkApplicationInfo app { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "NativeScaler test";
    app.apiVersion = consumer::fsr4_device() ? VK_API_VERSION_1_3 : VK_API_VERSION_1_1;
    VkInstanceCreateInfo info { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = uint32_t(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();

    consumer::stage(consumer::Stage::BeforeInstance);
    ngx_checks::before_instance();

    // A throwaway instance first, as engines do when probing: the layer is dlclosed and opened again.
    CHECK(vkCreateInstance(&info, nullptr, &instance));
    vkDestroyInstance(instance, nullptr);
    CHECK(vkCreateInstance(&info, nullptr, &instance));

    if (!sdlx::create_surface(window, instance, &surface))
        std::exit(2);
    uint32_t gpus = 1;
    vkEnumeratePhysicalDevices(instance, &gpus, &gpu);
    uint32_t families = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &families, nullptr);
    std::vector<VkQueueFamilyProperties> props(families);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &families, props.data());
    for (uint32_t i = 0; i < families && (family == UINT32_MAX || (present_compute && compute_family == UINT32_MAX)); i++)
    {
        VkBool32 present = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(gpu, i, surface, &present);
        if (present && family == UINT32_MAX && (props[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
            family = i;
        if (present && !(props[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (props[i].queueFlags & VK_QUEUE_COMPUTE_BIT))
            compute_family = i;
    }
    if (present_compute && compute_family == UINT32_MAX)
    {
        std::printf("FAIL no compute queue that can present\n");
        std::exit(2);
    }

    consumer::stage(consumer::Stage::BeforeDevice);
    if (register_plugin)
    {
        // As a library that is there on its own does it, another layer for example
        const auto init = [](const OptiPluginApi* api, OptiPlugin* plugin) {
            static const OptiPluginApi* a;
            a = api;
            std::printf("ok   plugin API %u, Value is %d\n", api->version, api->GetInt(plugin, "Value", -1));
            return api->RegisterTab(plugin, "Registered", "from the program", [](void*) { a->Section("Registered"), a->Text("by the program itself"); }, nullptr);
        };
        const bool first = OptiRegisterWithNativeScaler("Registered", init);
        const bool second = OptiRegisterWithNativeScaler("Registered", init);
        std::printf("%s registered: %d, again: %d\n", first && !second ? "ok  " : "FAIL", first, second);
    }
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    queue_info.queueFamilyIndex = family;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceQueueCreateInfo queue_infos[] = { queue_info, queue_info };
    queue_infos[1].queueFamilyIndex = compute_family;
    std::vector<const char*> device_extensions { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    VkDeviceCreateInfo device_info { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    device_info.queueCreateInfoCount = present_compute ? 2 : 1;
    device_info.pQueueCreateInfos = queue_infos;
    if (consumer::fsr4_device())
        consumer::add_device_features(device_extensions, device_info.pNext);
    ngx_checks::add_device_extensions(gpu, device_extensions);
    VkPhysicalDeviceBufferDeviceAddressFeaturesEXT address { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_EXT };
    if (no_fsr4) // rules out what FSR 4 needs
    {
        address.bufferDeviceAddress = VK_TRUE;
        address.pNext = const_cast<void*>(device_info.pNext);
        device_info.pNext = &address;
        device_extensions.push_back(VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);
    }
    if (nvidia_only)
        add_nvidia_extensions(device_extensions);
    VkPhysicalDevicePresentWaitFeaturesKHR wait_feature { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR, nullptr, VK_TRUE };
    VkPhysicalDevicePresentIdFeaturesKHR id_feature { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR, &wait_feature, VK_TRUE };
    if (present_wait)
    {
        wait_feature.pNext = const_cast<void*>(device_info.pNext);
        device_info.pNext = &id_feature;
        device_extensions.push_back(VK_KHR_PRESENT_ID_EXTENSION_NAME);
        device_extensions.push_back(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
    }
    device_info.enabledExtensionCount = uint32_t(device_extensions.size());
    device_info.ppEnabledExtensionNames = device_extensions.data();
    CHECK(vkCreateDevice(gpu, &device_info, nullptr, &device));
    consumer::stage(consumer::Stage::AfterDevice);
    vkGetDeviceQueue(device, family, 0, &queue);

    VkSemaphoreCreateInfo semaphore { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    CHECK(vkCreateSemaphore(device, &semaphore, nullptr, &acquired));
    VkFenceCreateInfo fence_info { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    CHECK(vkCreateFence(device, &fence_info, nullptr, &fence));
    VkCommandPoolCreateInfo pool_info { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = family;
    CHECK(vkCreateCommandPool(device, &pool_info, nullptr, &pool));
    VkCommandBufferAllocateInfo cmd_info { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cmd_info.commandPool = pool;
    cmd_info.commandBufferCount = 1;
    CHECK(vkAllocateCommandBuffers(device, &cmd_info, &cmd));
    if (present_compute)
    {
        vkGetDeviceQueue(device, compute_family, 0, &compute_queue);
        pool_info.queueFamilyIndex = compute_family;
        CHECK(vkCreateCommandPool(device, &pool_info, nullptr, &compute_pool));
        cmd_info.commandPool = compute_pool;
        CHECK(vkAllocateCommandBuffers(device, &cmd_info, &compute_cmd));
        // Another thread that keeps using the graphics queue, as a game that renders the next frame already
        std::thread([] {
            for (;; std::this_thread::sleep_for(std::chrono::microseconds(50)))
            {
                std::lock_guard lock(queue_mutex);
                if (!device)
                    return;
                CHECK(vkQueueSubmit(queue, 0, nullptr, VK_NULL_HANDLE));
            }
        }).detach();
    }
    create_swapchain();
}

static void barrier(VkImage image, VkImageLayout from, VkImageLayout to, VkCommandBuffer cmd = ::cmd, uint32_t from_family = VK_QUEUE_FAMILY_IGNORED,
                    uint32_t to_family = VK_QUEUE_FAMILY_IGNORED)
{
    VkImageMemoryBarrier b { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = from_family;
    b.dstQueueFamilyIndex = to_family;
    b.image = image;
    b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
}

static void record_load()
{
    const VkExtent2D size { 2560, 1440 };
    for (int i = 0; i < 2 && !load_images[i]; i++)
    {
        VkImageCreateInfo info { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        info.extent = { size.width, size.height, 1 };
        info.mipLevels = info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        CHECK(vkCreateImage(device, &info, nullptr, &load_images[i]));
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(device, load_images[i], &req);
        VkMemoryAllocateInfo alloc { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        alloc.allocationSize = req.size;
        while (!(req.memoryTypeBits >> alloc.memoryTypeIndex & 1))
            alloc.memoryTypeIndex++;
        CHECK(vkAllocateMemory(device, &alloc, nullptr, &load_memory[i]));
        CHECK(vkBindImageMemory(device, load_images[i], load_memory[i], 0));
    }
    for (const auto image : load_images)
        barrier(image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    VkImageBlit blit {};
    blit.srcSubresource = blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    blit.srcOffsets[1] = blit.dstOffsets[1] = { int32_t(size.width), int32_t(size.height), 1 };
    for (int i = 0; i < gpu_load; i++)
    {
        vkCmdBlitImage(cmd, load_images[i % 2], VK_IMAGE_LAYOUT_GENERAL, load_images[1 - i % 2], VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_LINEAR);
        barrier(load_images[1 - i % 2], VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
    }
}

static void record_scene(VkImage target)
{
    if (gpu_load > 0)
    {
        scene::options.still = true;
        record_load();
    }
    // The upscaled image comes over what is there
    dlss_ok = true;
    for (int eye = 0; eye <= int(eyes) && eye < used_eyes; eye++)
    {
        scene::select(eye);
        barrier(target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        dlss_ok = scene::record(target, extent) && dlss_ok;
    }
    scene::select(0);
}

static bool create_features(int quality)
{
    bool ok = true;
    for (int eye = int(eyes); eye >= 0; eye--)
    {
        scene::select(eye);
        ok = scene::create(extent, quality) && ok;
    }
    return ok;
}

static void render_offscreen()
{
    if (!offscreen)
    {
        VkImageCreateInfo info { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = format;
        info.extent = { extent.width, extent.height, 1 };
        info.mipLevels = info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        CHECK(vkCreateImage(device, &info, nullptr, &offscreen));
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(device, offscreen, &req);
        VkMemoryAllocateInfo alloc { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        alloc.allocationSize = req.size;
        while (!(req.memoryTypeBits >> alloc.memoryTypeIndex & 1))
            alloc.memoryTypeIndex++;
        CHECK(vkAllocateMemory(device, &alloc, nullptr, &offscreen_memory));
        CHECK(vkBindImageMemory(device, offscreen, offscreen_memory, 0));
    }
    VkCommandBufferBeginInfo begin { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK(vkBeginCommandBuffer(cmd, &begin));
    barrier(offscreen, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (dlss)
        record_scene(offscreen);
    CHECK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    CHECK(vkQueueSubmit(queue, 1, &submit, fence));
    CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX));
    vkResetFences(device, 1, &fence);
}

static bool ten_bit() { return format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || format == VK_FORMAT_A2R10G10B10_UNORM_PACK32; }
static size_t pixel_size() { return format == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 4; }

// The values as they are in the swapchain, whatever the colour space
static void read_pixel(const uint8_t* data, size_t i, uint8_t rgb[3])
{
    if (ten_bit())
    {
        uint32_t v;
        std::memcpy(&v, data + i * 4, 4);
        for (int c = 0; c < 3; c++)
            rgb[format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ? c : 2 - c] = uint8_t((v >> (c * 10) & 1023) * 255 / 1023);
    }
    else if (format == VK_FORMAT_R16G16B16A16_SFLOAT)
    {
        uint16_t v[3];
        std::memcpy(v, data + i * 8, 6);
        for (int c = 0; c < 3; c++)
        {
            const float f = v[c] >> 15 ? 0.0f : std::ldexp(1.0f + float(v[c] & 1023) / 1024.0f, (v[c] >> 10 & 31) - 15);
            rgb[c] = uint8_t(std::min(f, 1.0f) * 255.0f + 0.5f);
        }
    }
    else
        for (int c = 0; c < 3; c++)
            rgb[c] = data[i * 4 + (format == VK_FORMAT_R8G8B8A8_UNORM || format == VK_FORMAT_R8G8B8A8_SRGB ? c : 2 - c)];
}

// Where the scene is in an image the driver got, see scene::position
static scene::Position position(const checks::Presented& image, double from, double to)
{
    std::vector<uint32_t> pixels(size_t(image.width) * image.height);
    for (size_t i = 0; i < pixels.size(); i++)
    {
        uint8_t rgb[3];
        read_pixel(image.pixels.data(), i, rgb);
        pixels[i] = uint32_t(rgb[0] << 16 | rgb[1] << 8 | rgb[2]);
    }
    return scene::position(pixels.data(), { image.width, image.height }, from, to);
}

static void write_ppm(const char* path, const uint8_t* data)
{
    FILE* f = std::fopen(path, "wb");
    std::fprintf(f, "P6\n%u %u\n255\n", extent.width, extent.height);
    for (size_t i = 0; i < size_t(extent.width) * extent.height; i++)
    {
        uint8_t rgb[3];
        read_pixel(data, i, rgb);
        std::fwrite(rgb, 1, 3, f);
    }
    std::fclose(f);
}

// With a path, first saves the acquired image: it still holds what was presented from it some frames ago.
static void render(const char* shot = nullptr)
{
    if (no_present)
        return render_offscreen();
    if (!in_flight.empty() && !shot)
    {
        const auto& own = in_flight[presents % in_flight.size()];
        CHECK(vkWaitForFences(device, 1, &own.fence, VK_TRUE, UINT64_MAX));
        vkResetFences(device, 1, &own.fence);
        cmd = own.cmd, compute_cmd = own.compute_cmd, fence = own.fence, acquired = own.acquired;
        scene::set_command_buffer(cmd);
    }
    uint32_t index = 0;
    VkResult result = vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, acquired, VK_NULL_HANDLE, &index);
    if (result == VK_ERROR_OUT_OF_DATE_KHR)
        return create_swapchain();
    CHECK(result);

    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkCommandBufferBeginInfo begin { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK(vkBeginCommandBuffer(cmd, &begin));
    if (shot)
    {
        VkBufferCreateInfo info { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        info.size = VkDeviceSize(extent.width) * extent.height * pixel_size();
        info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        CHECK(vkCreateBuffer(device, &info, nullptr, &buffer));
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(device, buffer, &req);
        VkPhysicalDeviceMemoryProperties mem;
        vkGetPhysicalDeviceMemoryProperties(gpu, &mem);
        VkMemoryAllocateInfo alloc { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        alloc.allocationSize = req.size;
        const auto flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        while (!(req.memoryTypeBits >> alloc.memoryTypeIndex & 1) ||
               (mem.memoryTypes[alloc.memoryTypeIndex].propertyFlags & flags) != flags)
            alloc.memoryTypeIndex++;
        CHECK(vkAllocateMemory(device, &alloc, nullptr, &memory));
        CHECK(vkBindBufferMemory(device, buffer, memory, 0));

        barrier(images[index], VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy copy {};
        copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        copy.imageExtent = { extent.width, extent.height, 1 };
        vkCmdCopyImageToBuffer(cmd, images[index], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &copy);
    }
    barrier(images[index], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkClearColorValue color { { 0.1f, 0.2f, 0.4f, 1.0f } };
    const VkImageSubresourceRange range { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    vkCmdClearColorImage(cmd, images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
    if (dlss)
        record_scene(images[index]);
    const uint32_t from_family = present_compute ? family : VK_QUEUE_FAMILY_IGNORED;
    const uint32_t to_family = present_compute ? compute_family : VK_QUEUE_FAMILY_IGNORED;
    barrier(images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, cmd, from_family, to_family);
    CHECK(vkEndCommandBuffer(cmd));

    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo submit { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &acquired;
    submit.pWaitDstStageMask = &stage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &rendered[index];
    {
        std::lock_guard lock(queue_mutex);
        CHECK(vkQueueSubmit(queue, 1, &submit, present_compute ? VK_NULL_HANDLE : fence));
    }
    if (present_compute)
    {
        CHECK(vkBeginCommandBuffer(compute_cmd, &begin));
        barrier(images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, compute_cmd, from_family, to_family);
        CHECK(vkEndCommandBuffer(compute_cmd));
        submit.pWaitSemaphores = &rendered[index];
        submit.pCommandBuffers = &compute_cmd;
        submit.pSignalSemaphores = &handed_over[index];
        CHECK(vkQueueSubmit(compute_queue, 1, &submit, fence));
    }

    // The next frame is submitted before this one is presented
    static int held_back = -1;
    if (late_present && !shot && held_back < 0 && presents % 5 == 4 && in_flight.size() > 1)
    {
        held_back = int(index);
        presents++;
        return;
    }
    if (held_back >= 0)
    {
        const uint32_t held = uint32_t(std::exchange(held_back, -1));
        VkPresentInfoKHR late { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
        late.waitSemaphoreCount = 1;
        late.pWaitSemaphores = present_compute ? &handed_over[held] : &rendered[held];
        late.swapchainCount = 1;
        late.pSwapchains = &swapchain;
        late.pImageIndices = &held;
        vkQueuePresentKHR(present_compute ? compute_queue : queue, &late);
    }

    VkPresentInfoKHR present { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = present_compute ? &handed_over[index] : &rendered[index];
    present.swapchainCount = 1;
    present.pSwapchains = &swapchain;
    present.pImageIndices = &index;
    const uint64_t id = ++presents;
    const VkPresentIdKHR present_id { VK_STRUCTURE_TYPE_PRESENT_ID_KHR, nullptr, 1, &id };
    if (present_wait)
        present.pNext = &present_id;
    result = vkQueuePresentKHR(present_compute ? compute_queue : queue, &present);
    if (present_wait && id > 2)
    {
        static const auto wait = reinterpret_cast<PFN_vkWaitForPresentKHR>(vkGetDeviceProcAddr(device, "vkWaitForPresentKHR"));
        if (const auto waited = wait(device, swapchain, id - 2, 1'000'000'000); waited != VK_SUCCESS)
            std::printf("FAIL vkWaitForPresentKHR of %llu: %d\n", static_cast<unsigned long long>(id - 2), waited), present_wait_failures++;
    }

    if (in_flight.empty() || shot)
    {
        CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX));
        if (in_flight.empty())
            vkResetFences(device, 1, &fence);
    }
    if (shot)
    {
        void* data;
        CHECK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &data));
        write_ppm(shot, static_cast<uint8_t*>(data));
        vkDestroyBuffer(device, buffer, nullptr);
        vkFreeMemory(device, memory, nullptr);
    }
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR)
        create_swapchain();
    else
        CHECK(result);
}

// How the game gets at SDL: its imports, or what it looked up itself. Filled at run time, so that nothing but the addresses
// in it tells what it is
static struct SdlTable
{
#define SDL_TABLE(X) X(PollEvent) X(PumpEvents) X(PeepEvents) X(WaitEventTimeout) X(GetGlobalMouseState)
#define X(name) std::decay_t<decltype(SDL_##name)> name;
    SDL_TABLE(X)
#undef X
} sdl;
enum class Events { Poll, Peep, Wait, Block };
static Events events_mode = Events::Poll;
static int input_failures = 0;

static void fill_table(bool imports)
{
#define X(name) sdl.name = imports ? [](auto... a) { return SDL_##name(a...); } : sdlx::direct<std::decay_t<decltype(SDL_##name)>>("SDL_" #name);
    SDL_TABLE(X)
#undef X
}

static bool next_event(SDL_Event& e)
{
    if (events_mode == Events::Poll)
        return sdl.PollEvent(&e);
    if (events_mode == Events::Wait)
        return sdl.WaitEventTimeout(&e, 1);
    const auto get = [&](int count) { return sdl.PeepEvents(&e, count, SDL_GETEVENT, SDL_FIRSTEVENT, SDL_LASTEVENT) == 1; };
    // What is seen in the queue must then be there
    const auto look_and_get = [&] {
        SDL_Event seen;
        const bool any = sdl.PeepEvents(&seen, 1, SDL_PEEKEVENT, SDL_FIRSTEVENT, SDL_LASTEVENT) == 1;
        const bool got = get(1);
        if (any && !got)
            std::printf("FAIL event 0x%x was in the queue, but didn't come\n", seen.type), input_failures++;
        return got;
    };
    if (look_and_get())
        return true;
    sdl.PumpEvents();
    return look_and_get();
}

static bool synthetic = true; // scripted: count only our own events, somebody may be typing or move the mouse
static const uint8_t* game_keys = nullptr; // asked for once, as games do
struct Received
{
    int keys = 0, buttons = 0, motion = 0, text = 0;
    // What is pressed, as far as the events tell
    std::bitset<512> down {};
    unsigned pad = 0, joy = 0;
    int axis = 0, joyaxis = 0, hat = 0;

    void add(const SDL_Event& e)
    {
        const auto press = [](unsigned& buttons, int button, bool is_down) {
            buttons = is_down ? buttons | 1u << button : buttons & ~(1u << button);
        };
        switch (e.type)
        {
        case SDL_KEYDOWN:
        case SDL_KEYUP:
            keys += !synthetic || e.key.windowID == 77;
            if (e.key.windowID == 77)
                down.set(size_t(sdlx::scancode(e)), e.type == SDL_KEYDOWN);
            break;
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP: buttons += !synthetic || e.button.which == 77; break;
        case SDL_MOUSEMOTION: motion += !synthetic || e.motion.which == 77; break;
        case SDL_TEXTINPUT: text += !synthetic || e.text.windowID == 77; break;
        case SDL_CONTROLLERBUTTONDOWN:
        case SDL_CONTROLLERBUTTONUP: press(pad, SDLX_PAD_BUTTON(e).button, e.type == SDL_CONTROLLERBUTTONDOWN); break;
        case SDL_CONTROLLERAXISMOTION:
            if (SDLX_PAD_AXIS(e).axis == 0)
                axis = SDLX_PAD_AXIS(e).value;
            break;
        case SDL_JOYBUTTONDOWN:
        case SDL_JOYBUTTONUP: press(joy, e.jbutton.button, e.type == SDL_JOYBUTTONDOWN); break;
        case SDL_JOYAXISMOTION:
            if (e.jaxis.axis == 0)
                joyaxis = e.jaxis.value;
            break;
        case SDL_JOYHATMOTION: hat = e.jhat.value; break;
        }
    }
    void reset() { keys = buttons = motion = text = 0; }
    std::string counts() const
    {
        char got[128];
        std::snprintf(got, sizeof(got), "keys=%d,buttons=%d,motion=%d,text=%d", keys, buttons, motion, text);
        return got;
    }
};
static Received received, watched;
static sdlx::Pad* pad = nullptr;

static SDLX_FILTER_RESULT SDLCALL watch(void*, SDL_Event* e)
{
    watched.add(*e);
    return true;
}
static int filtered = 0;
static SDLX_FILTER_RESULT SDLCALL own_filter(void*, SDL_Event* e)
{
    filtered += e->type == SDL_USEREVENT;
    return e->type != SDL_USEREVENT;
}

static bool check(const std::string& step, const std::string& expected, const std::string& got)
{
    const bool ok = expected == got;
    std::printf("%s %s %s%s%s\n", ok ? "ok  " : "FAIL", step.c_str(), expected.c_str(), ok ? "" : ", got ", ok ? "" : got.c_str());
    return ok;
}

static std::string state();
static bool poll()
{
    SDL_Event e;
    bool waited = false;
    const auto start = std::chrono::steady_clock::now();
    while (events_mode == Events::Block ? !std::exchange(waited, true) && SDL_WaitEvent(&e) : next_event(e))
    {
        if (std::chrono::steady_clock::now() - start > std::chrono::milliseconds(500))
            std::printf("FAIL no event for half a second, and so no frame\n"), input_failures++;
        if (e.type == SDL_QUIT)
            return false;
        received.add(e);
        if (!synthetic && e.type != SDL_MOUSEMOTION)
            std::printf("game got event 0x%x\n", e.type);
    }
    sdl.GetGlobalMouseState(nullptr, nullptr);
    state(); // games ask all the time
    return true;
}

static void push_key(const std::string& name, bool down, bool ctrl = false)
{
    SDL_Event e = sdlx::key(name, down); // window 77: ours, see Received
    if (ctrl)
        sdlx::set_ctrl(e);
    // A pushed event doesn't change what SDL knows about the keyboard, a real key does. It is SDL's own array
    const auto* keys = sdlx::real->GetKeyboardState(nullptr);
    const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(keys))[sdlx::scancode(e)] = down;
    SDL_PushEvent(&e);
}

static void push_motion(int x, int y)
{
    SDL_Event e {};
    e.type = SDL_MOUSEMOTION;
    e.motion.windowID = SDL_GetWindowID(window);
    e.motion.which = 77;
    e.motion.x = x;
    e.motion.y = y;
    SDL_PushEvent(&e);
}

static void push_button(int x, int y, bool down)
{
    SDL_Event e {};
    e.type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
    e.button.windowID = SDL_GetWindowID(window);
    e.button.which = 77;
    e.button.button = SDL_BUTTON_LEFT;
    sdlx::set_down(e, down);
    e.button.x = x;
    e.button.y = y;
    SDL_PushEvent(&e);
}

static bool render_thread = false;
static void frames(int n)
{
    for (int i = 0; i < n; i++)
    {
        poll();
        if (!render_thread)
        {
            render();
            continue;
        }
        auto frame = std::async(std::launch::async, [] { render(); });
        while (frame.wait_for(std::chrono::milliseconds(1)) != std::future_status::ready)
            poll();
    }
}

static std::string view()
{
    char got[128];
    std::snprintf(got, sizeof(got), "keys=%zu,pad=%u,axis=%d,joy=%u,joyaxis=%d,hat=%d", received.down.count(), received.pad,
                  received.axis, received.joy, received.joyaxis, received.hat);
    return got;
}
static std::string state()
{
    if (!game_keys)
        return {};
    int keys = 0, pressed = 0, joy = 0;
    for (int i = 0; i < 512; i++)
        keys += game_keys[i];
    for (int i = 0; pad && i < 15; i++)
        pressed |= sdlx::pad_button(pad, i) << i, joy |= sdlx::stick_button(sdlx::stick_of(pad), i) << i;
    char got[128];
    std::snprintf(got, sizeof(got), "keys=%d,pad=%d,axis=%d,joy=%d,joyaxis=%d,hat=%d", keys, pressed, pad ? sdlx::pad_axis(pad, 0) : 0,
                  joy, pad ? sdlx::stick_axis(sdlx::stick_of(pad), 0) : 0, pad ? sdlx::stick_hat(sdlx::stick_of(pad)) : 0);
    return got;
}

// Another library with an SDL of its own, which uses it for gamepads
static void start_other_sdl(const char* path)
{
    void* library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!library)
        std::printf("FAIL %s\n", dlerror()), std::exit(2);
    static auto poll_other = reinterpret_cast<int (*)(void*)>(dlsym(library, "SDL_PollEvent")); // a pointer the layer finds
    reinterpret_cast<int (*)(uint32_t)>(dlsym(library, "SDL_Init"))(0x200 | 0x4000); // joystick and events
    std::thread([] {
        for (alignas(16) char event[256];; std::this_thread::sleep_for(std::chrono::milliseconds(5)))
            while (poll_other(event) & 0xFF) {}
    }).detach();
}

int main(int argc, char** argv)
{
    int arg = 1;
    int width = 1280, height = 720;
    bool dl_check = false, event_worker = false, resizable = true, second_window = false, with_pad = false, with_filter = false;
    const char* other_sdl = nullptr;
    sdlx::load_library(std::any_of(argv, argv + argc, [](const char* a) { return !std::strcmp(a, "--sdl-heap"); }));
    fill_table(true);
    for (; arg < argc && std::strncmp(argv[arg], "--", 2) == 0; arg++)
    {
        if (!std::strcmp(argv[arg], "--srgb"))
            format = VK_FORMAT_B8G8R8A8_SRGB;
        else if (int f, s; std::sscanf(argv[arg], "--swapchain=%d,%d", &f, &s) == 2)
            format = VkFormat(f), color_space = VkColorSpaceKHR(s);
        else if (!std::strcmp(argv[arg], "--no-transfer-src"))
            transfer_src = false;
        else if (!std::strcmp(argv[arg], "--interactive"))
            synthetic = false;
        else if (!std::strcmp(argv[arg], "--dlss"))
            dlss = true;
        else if (!std::strcmp(argv[arg], "--eyes"))
            eyes = true;
        else if (!std::strcmp(argv[arg], "--present-compute"))
            present_compute = true;
        else if (!std::strcmp(argv[arg], "--present-wait"))
            present_wait = true;
        else if (!std::strcmp(argv[arg], "--late-present"))
            late_present = true;
        else if (!std::strcmp(argv[arg], "--forget-swapchain"))
            forget_swapchain = true;
        else if (!std::strcmp(argv[arg], "--no-present"))
            no_present = true;
        else if (!std::strcmp(argv[arg], "--events=peep"))
            events_mode = Events::Peep;
        else if (!std::strcmp(argv[arg], "--events=wait"))
            events_mode = Events::Wait;
        else if (!std::strcmp(argv[arg], "--events=block"))
            events_mode = Events::Block;
        else if (!std::strcmp(argv[arg], "--event-worker"))
            event_worker = true;
        else if (!std::strcmp(argv[arg], "--sdl-table"))
            fill_table(false);
        else if (!std::strcmp(argv[arg], "--render-thread"))
            render_thread = true;
        else if (!std::strcmp(argv[arg], "--second-window"))
            second_window = true;
        else if (!std::strcmp(argv[arg], "--pad"))
            with_pad = true;
        else if (!std::strcmp(argv[arg], "--filter"))
            with_filter = true;
        else if (!std::strncmp(argv[arg], "--other-sdl=", 12))
            other_sdl = argv[arg] + 12;
        else if (!std::strcmp(argv[arg], "--register-plugin"))
            register_plugin = true;
        else if (!std::strcmp(argv[arg], "--dl-check"))
            dl_check = true;
        else if (consumer::parse(argv[arg]))
            dlss = consumer::active();
        else if (ngx_checks::parse(argv[arg]))
            continue;
        else if (!std::strcmp(argv[arg], "--no-fsr4"))
            no_fsr4 = true;
        else if (!std::strcmp(argv[arg], "--nvidia-only"))
            nvidia_only = true;
        else if (!std::strcmp(argv[arg], "--r11g11b10"))
            scene::options.color_format = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
        else if (!std::strcmp(argv[arg], "--stencil"))
            scene::options.depth_format = VK_FORMAT_D32_SFLOAT_S8_UINT;
        else if (std::sscanf(argv[arg], "--flags=%i", &scene::options.flags) == 1 ||
                 std::sscanf(argv[arg], "--mask=%f", &scene::options.mask) == 1 || std::sscanf(argv[arg], "--gpu-load=%d", &gpu_load) == 1 ||
                 std::sscanf(argv[arg], "--max-render=%f", &scene::options.max_render) == 1 ||
                 std::sscanf(argv[arg], "--sharpness=%f", &scene::options.sharpness) == 1)
            continue;
        else if (int n = 0; std::sscanf(argv[arg], "--in-flight=%d", &n) == 1)
            in_flight.resize(size_t(std::max(n, 0)));
        else if (!std::strcmp(argv[arg], "--output=rgba8"))
            scene::options.output_format = VK_FORMAT_R8G8B8A8_UNORM;
        else if (!std::strcmp(argv[arg], "--output=rgba16f"))
            scene::options.output_format = VK_FORMAT_R16G16B16A16_SFLOAT;
        else if (!std::strcmp(argv[arg], "--output=b10g11r11"))
            scene::options.output_format = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
        else if (!std::strcmp(argv[arg], "--display-mv"))
            scene::options.flags &= ~2;
        else if (std::sscanf(argv[arg], "--size=%dx%d", &width, &height) == 2)
            resizable = false;
    }

    SDL_SetHint("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1"); // the window has no focus
    if (!sdlx::init())
        return 2;
    window = sdlx::create_window(width, height, resizable, false);
    relative_window = second_window ? sdlx::create_window(320, 200, false, true) : window;
    game_keys = reinterpret_cast<const uint8_t*>(SDL_GetKeyboardState(nullptr));
    SDL_AddEventWatch(watch, nullptr);
    if (with_filter)
        SDL_SetEventFilter(own_filter, nullptr);
    if (with_pad && !(pad = sdlx::attach_pad()))
        std::printf("FAIL no virtual gamepad, this SDL may be built without\n"), std::exit(2);
    if (other_sdl)
        start_other_sdl(other_sdl);
    init_vulkan();
    std::printf("video driver %s, %ux%u\n", SDL_GetCurrentVideoDriver(), extent.width, extent.height);

    if (!in_flight.empty()) // each of them has its own
    {
        vkDestroySemaphore(device, acquired, nullptr);
        vkDestroyFence(device, fence, nullptr);
    }
    for (auto& own : in_flight)
    {
        VkCommandBufferAllocateInfo info { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        info.commandPool = pool;
        info.commandBufferCount = 1;
        const VkFenceCreateInfo fence_info { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, VK_FENCE_CREATE_SIGNALED_BIT };
        const VkSemaphoreCreateInfo semaphore { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        CHECK(vkAllocateCommandBuffers(device, &info, &own.cmd));
        info.commandPool = compute_pool;
        if (present_compute)
            CHECK(vkAllocateCommandBuffers(device, &info, &own.compute_cmd));
        CHECK(vkCreateFence(device, &fence_info, nullptr, &own.fence));
        CHECK(vkCreateSemaphore(device, &semaphore, nullptr, &own.acquired));
    }

    if (!ngx_checks::run({ instance, gpu, device, cmd }))
        return ngx_checks::failures() ? 1 : 0;

    const bool ngx = dlss;
    if (ngx)
    {
        if (consumer::active())
            scene::set_backend(consumer::backend());
        dlss = scene::init({ instance, gpu, device, cmd, queue }) && create_features(2);
        if (!dlss)
        {
            std::printf("FAIL DLSS is not available\n");
            return 1;
        }
        std::printf("DLSS at %ux%u\n", scene::render_size().width, scene::render_size().height);
    }

    if (!synthetic)
    {
        while (poll())
            render();
        return 0;
    }

    if (events_mode == Events::Block)
    {
        alarm(30); // ends the program when a wait never returns
        std::thread([] {
            for (;; std::this_thread::sleep_for(std::chrono::milliseconds(100))) // slower than the frames, each takes one
            {
                SDL_Event e {};
                e.type = SDL_MOUSEMOTION; // not counted, see poll()
                e.motion.windowID = SDL_GetWindowID(window);
                SDL_PushEvent(&e);
            }
        }).detach();
    }
    if (event_worker)
        std::thread([] {
            for (SDL_Event e;;)
                sdl.PeepEvents(&e, 1, SDL_GETEVENT, SDL_USEREVENT, SDL_LASTEVENT);
        }).detach();
    int failures = dl_check ? check_dl() : 0;
    frames(10);
    received.reset();
    watched.reset();
    for (; arg < argc; arg++)
    {
        const std::string step = argv[arg];
        const auto colon = step.find(':');
        const std::string op = step.substr(0, colon), value = colon == std::string::npos ? "" : step.substr(colon + 1);
        int x = 0, y = 0;
        std::sscanf(value.c_str(), "%d,%d", &x, &y);

        if (op == "key" || op == "down")
            push_key(value, true), frames(2);
        if (op == "key" || op == "up")
            push_key(value, false), frames(2);
        if (op == "move" || op == "click")
            push_motion(x, y), frames(2);
        if (int x2 = 0, y2 = 0; op == "drag" && std::sscanf(value.c_str(), "%d,%d,%d,%d", &x, &y, &x2, &y2) == 4)
        {
            push_motion(x, y), frames(2), push_button(x, y, true), frames(2);
            push_motion(x2, y2), frames(2), push_button(x2, y2, false), frames(2);
        }
        if (op == "click")
            push_button(x, y, true), frames(2), push_button(x, y, false), frames(2);
        if (op == "press" || op == "release") // the left mouse button
            push_button(x, y, op == "press"), frames(2);
        if (op == "cost") // of a call that finds nothing
        {
            const auto start = std::chrono::steady_clock::now();
            for (int i = 0; i < 10000; i++)
                poll();
            const std::chrono::duration<double, std::micro> time = std::chrono::steady_clock::now() - start;
            std::printf("a poll of everything takes %.2f us\n", time.count() / 10000);
        }
        if (op == "text")
        {
            SDL_Event e {};
            e.type = SDL_TEXTINPUT;
            e.text.windowID = 77; // ours, see Received
            sdlx::set_text(e, value.c_str());
            SDL_PushEvent(&e);
            frames(2);
        }
        if (op == "relative")
            sdlx::set_relative(relative_window, x != 0), frames(2);
        if (op == "mouse")
            failures += !check(op, value, sdlx::really_relative(relative_window) ? "relative=1" : "relative=0");
        if (op == "asks") // what the layer tells the game about both
            failures += !check(op, value, std::to_string(sdlx::game_relative(relative_window)) + std::to_string(sdlx::game_visible()));
        if (op == "cursor")
            sdlx::show_cursor(x != 0), frames(2);
        if (op == "visible")
            failures += !check(op, value, sdlx::really_visible() ? "1" : "0");
        if (op == "button" && pad)
            sdlx::set_button(sdlx::stick_of(pad), x, value.find(",0") == std::string::npos), frames(3);
        if (op == "axis" && pad)
            sdlx::set_axis(sdlx::stick_of(pad), x, y), frames(3);
        if (op == "hat" && pad)
            sdlx::set_hat(sdlx::stick_of(pad), x), frames(3);
        if (op == "watched")
            failures += !check(op, value, watched.counts()), watched.reset();
        if (op == "view")
            failures += !check(op, value, view());
        if (op == "state")
            failures += !check(op, value, state());
        if (op == "filtered") // events the program's own filter has kept back
        {
            SDL_Event e {};
            e.type = SDL_USEREVENT;
            SDL_PushEvent(&e);
            failures += !check(op, value, std::to_string(std::exchange(filtered, 0)));
        }
        if (op == "ctrl")
            push_key(value, true, true), frames(2), push_key(value, false), frames(2);
        if (op == "ctrlclick")
            push_key("Left Ctrl", true, true), push_motion(x, y), frames(2), push_button(x, y, true), frames(2),
                push_button(x, y, false), frames(2), push_key("Left Ctrl", false), frames(2);
        if (op == "copy")
            sdlx::real->SetClipboardText(value.c_str());
        if (op == "clipboard")
            failures += !check(op, value, sdlx::real->GetClipboardText());
        if (op == "othersdl")
            start_other_sdl(value.c_str()), frames(5);
        if (op == "wait")
            frames(x);
        if (op == "resize")
        {
            SDL_SetWindowSize(window, x, y);
            frames(5);
            create_swapchain();
            frames(5);
        }
        if (op == "dlss")
        {
            dlss = create_features(x);
            std::printf("%s DLSS quality %d at %ux%u\n", dlss ? "ok  " : "FAIL", x, scene::render_size().width,
                        scene::render_size().height);
            failures += !dlss;
            frames(2);
        }
        if (op == "images")
            scene::replace_images(), frames(x);
        if (op == "nodlss")
        {
            for (int eye = int(eyes); eye >= 0; eye--)
                scene::select(eye), scene::release();
            dlss = false;
            frames(2);
        }
        if (op == "recreate")
            for (int i = 0; i < x; i++)
                failures += !create_features(2), frames(3);
        if (op == "scene")
        {
            float mx = 0, my = 0;
            std::sscanf(value.c_str(), "%f,%f", &mx, &my);
            scene::set_motion(mx, my);
            if (eyes) // another way, so mixed up histories show
                scene::select(1), scene::set_motion(-my, mx), scene::select(0);
            frames(2);
        }
        for (int eye = 0; op == "quality" && eye <= int(eyes); eye++)
        {
            scene::select(eye);
            const auto q = scene::measure();
            scene::select(0);
            const bool ok = dlss_ok && q.upscaled >= q.bilinear + std::atof(value.c_str());
            std::printf("%s upscaled %.2f dB, bilinear %.2f dB%s\n", ok ? "ok  " : "FAIL", q.upscaled, q.bilinear,
                        dlss_ok ? "" : ", the evaluate call failed");
            failures += !ok;
        }
        if (op == "dump")
            failures += !scene::dump(value.c_str());
        if (op == "use")
            used_eyes = x, frames(2);
        if (op == "depth")
            scene::options.depth_edge = x != 0, frames(2);
        if (op == "set")
        {
            const auto dot = value.find('.');
            const char* path = std::getenv("NATIVESCALER_CONFIG");
            FILE* f = path && dot != std::string::npos ? std::fopen(path, "a") : nullptr;
            if (!f)
                std::printf("FAIL %s\n", step.c_str()), failures++;
            else
            {
                // The last value of a key counts
                std::fprintf(f, "\n[%s]\n%s\n", value.substr(0, dot).c_str(), value.substr(dot + 1).c_str());
                std::fclose(f);
            }
            frames(3);
        }
        if (op == "fg")
        {
            const auto* probe = checks::probe();
            const int images = 4 * x + 1;
            if (!probe)
                std::printf("FAIL the probe layer isn't loaded\n"), failures++;
            else
            {
                probe->captured.clear();
                probe->capture = images;
                for (int i = 0; i < 40 && probe->capture > 0; i++)
                    frames(1);
                double last = 0, worst = 0, lowest = 100;
                std::string list;
                const auto& captured = probe->captured;
                for (size_t i = 0; i < captured.size(); i++)
                {
                    const auto& c = captured[i];
                    const auto p = position(c, i ? last - 0.5 : -12, i ? last + 1.5 : 1);
                    const double step = p.frame - last;
                    worst = i ? std::max(worst, std::abs(step - 1.0 / x)) : 0;
                    lowest = std::min(lowest, p.psnr);
                    last = p.frame;
                    char text[80];
                    const double after = i && c.target && captured[i - 1].target ? double(c.target - captured[i - 1].target) / 1e6 : 0;
                    std::snprintf(text, sizeof(text), " %.2f (%.1f dB%s", p.frame, p.psnr, after > 0 ? ", " : ")");
                    list += text;
                    if (after > 0)
                        std::snprintf(text, sizeof(text), "+%.1f ms)", after), list += text;
                }
                const bool ok = int(captured.size()) == images && worst < 0.15;
                std::printf("%s %zu images, off by %.2f frames at most, worst %.1f dB:%s\n", ok ? "ok  " : "FAIL", captured.size(), worst, lowest,
                            list.c_str());
                failures += !ok;
            }
        }
        if (op == "cut" && checks::probe())
        {
            const auto* probe = checks::probe();
            probe->captured.clear();
            probe->capture = 20;
            frames(2);
            scene::options.dark = !scene::options.dark;
            for (int i = 0; i < 40 && probe->capture > 0; i++)
                frames(1);
            // An image between the two pictures fits neither
            double last = 0, worst = 100;
            int whole = 0, halves = 0, others = 0;
            bool after = false;
            std::string list;
            for (size_t i = 0; i < probe->captured.size(); i++)
            {
                const auto now = position(probe->captured[i], i ? last - 0.5 : -20, i ? last + 1.5 : 1);
                scene::options.dark = !scene::options.dark;
                const auto before = position(probe->captured[i], i ? last - 0.5 : -20, i ? last + 1.5 : 1);
                scene::options.dark = !scene::options.dark;
                const auto& p = now.psnr > before.psnr ? now : before;
                const double step = p.frame - last;
                if (now.psnr > before.psnr && !std::exchange(after, true))
                    list += " |";
                if (after && std::abs(step - 1) < 0.15)
                    whole++;
                else if (i && std::abs(step - 0.5) < 0.15)
                    halves += after;
                else if (i)
                    others++;
                worst = std::min(worst, p.psnr);
                last = p.frame;
                char text[40];
                std::snprintf(text, sizeof(text), " %.2f (%.1f dB)", p.frame, p.psnr);
                list += text;
            }
            const bool ok = after && whole && halves && !others && worst > 20;
            std::printf("%s %d frames without a generated one after the cut, then %d steps of half a frame, %d others, worst %.1f dB:%s\n", ok ? "ok  " : "FAIL", whole,
                        halves, others, worst, list.c_str());
            failures += !ok;
        }
        if (op == "fgshot")
            for (size_t i = 0; checks::probe() && i < checks::probe()->captured.size(); i++)
                write_ppm((value + std::to_string(i) + ".ppm").c_str(), checks::probe()->captured[i].pixels.data());
        if (op == "fps")
            failures += !checks::check_fps(std::atof(value.c_str()), [] { frames(1); });
        if (op == "mode")
            failures += !checks::check_mode(x);
        if (op == "shot")
            frames(8), render(value.c_str());
        if (op == "expect")
            failures += !check(op, value, received.counts()), received.reset();
    }

    {
        std::lock_guard lock(queue_mutex);
        vkDeviceWaitIdle(device);
    }
    if (ngx)
    {
        scene::select(1);
        scene::release();
        scene::select(0);
        scene::shutdown();
        failures += consumer::failures();
    }
    vkDestroyImage(device, offscreen, nullptr);
    vkFreeMemory(device, offscreen_memory, nullptr);
    for (auto s : rendered)
        vkDestroySemaphore(device, s, nullptr);
    for (const auto& own : in_flight)
    {
        vkDestroySemaphore(device, own.acquired, nullptr);
        vkDestroyFence(device, own.fence, nullptr);
    }
    if (in_flight.empty())
    {
        vkDestroySemaphore(device, acquired, nullptr);
        vkDestroyFence(device, fence, nullptr);
    }
    for (int i = 0; i < 2; i++)
    {
        vkDestroyImage(device, load_images[i], nullptr);
        vkFreeMemory(device, load_memory[i], nullptr);
    }
    vkDestroyCommandPool(device, pool, nullptr);
    if (forget_swapchain)
    {
        SDL_DestroyWindow(window);
        SDL_Quit(); // the connection to the compositor is gone
        vkDestroyDevice(device, nullptr);
        std::printf("ok   the device is destroyed\n");
        std::fflush(stdout);
        _exit(failures ? 1 : 0);
    }
    vkDestroySwapchainKHR(device, swapchain, nullptr);
    if (present_compute)
    {
        std::lock_guard lock(queue_mutex);
        vkDestroyCommandPool(device, compute_pool, nullptr);
        for (auto s : handed_over)
            vkDestroySemaphore(device, s, nullptr);
        vkDestroyDevice(device, nullptr);
        device = VK_NULL_HANDLE;
    }
    else
        vkDestroyDevice(device, nullptr);
    vkDestroySurfaceKHR(instance, surface, nullptr);
    vkDestroyInstance(instance, nullptr);
    SDL_PumpEvents(); // through a patched slot with the layer's instance gone
    SDL_Event e;
    SDL_PollEvent(&e);
    SDL_DestroyWindow(window);
    SDL_Quit();
    failures += input_failures + present_wait_failures + ngx_checks::failures();
    return failures ? 1 : 0;
}
