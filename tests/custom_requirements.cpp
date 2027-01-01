// Custom upscalers and frame generation with a vulkan_requirements.ini: creates devices as games do and compares what the driver gets. Needs no window, but
// the layer and the probe below it, see docs/DEVELOPMENT.md. Each case runs in a process of its own, the files are only read once.

#include "latency_checks.hpp"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

static std::filesystem::path folder;
static int failures = 0;

// Where a game has its features
enum class Chain { None, Core, Separate, Combined };

static VkResult create_device(Chain chain, uint32_t api_version)
{
    VkApplicationInfo app { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.apiVersion = api_version;
    VkInstanceCreateInfo instance_info { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    instance_info.pApplicationInfo = &app;
    VkInstance instance;
    if (const auto result = vkCreateInstance(&instance_info, nullptr, &instance); result != VK_SUCCESS)
        return result;
    uint32_t count = 1;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    vkEnumeratePhysicalDevices(instance, &count, &gpu);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;

    VkPhysicalDeviceHostQueryResetFeatures reset { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES };
    reset.hostQueryReset = VK_TRUE;
    VkPhysicalDeviceVulkan13Features v13 { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    VkPhysicalDeviceVulkan12Features v12 { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &v13 };
    v12.hostQueryReset = VK_TRUE;
    VkPhysicalDeviceFeatures2 features { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &v12 };
    features.features.geometryShader = VK_TRUE;

    VkDeviceCreateInfo info { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    if (chain == Chain::Core)
        info.pEnabledFeatures = &features.features;
    else if (chain == Chain::Separate)
        info.pNext = &reset;
    else if (chain == Chain::Combined)
        info.pNext = &features;
    const auto before = std::pair(v12, features);
    VkDevice device = VK_NULL_HANDLE;
    const auto result = vkCreateDevice(gpu, &info, nullptr, &device);
    if (std::memcmp(&before.first, &v12, sizeof(v12)) || std::memcmp(&before.second, &features, sizeof(features)))
        std::printf("     the game's structs have changed\n"), std::fflush(stdout), _exit(1);
    if (device)
        vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    return result;
}

struct Case
{
    std::vector<std::pair<std::string, std::string>> upscalers; // name and vulkan_requirements.ini
    std::vector<std::string> wanted, unwanted;                  // extensions and Struct::member
    std::string selected {};
    int failing = 0;  // attempts to create the device that fail
    int attempts = 1; // expected ones
    uint32_t api_version = VK_API_VERSION_1_1;
    std::vector<std::string> instance {};
    std::vector<std::pair<std::string, std::string>> generators {}; // as upscalers, in the folder for frame generation
    std::string generator {};                                       // the selected one, frame generation is off without it
};

static bool run(const Case& c, Chain chain)
{
    std::filesystem::remove_all(folder / "opti");
    for (const auto& [list, kind] : { std::pair(&c.upscalers, "ffx_vk"), std::pair(&c.generators, "dlssg") })
        for (const auto& [name, text] : *list)
        {
            const auto path = folder / "opti/custom" / name / kind;
            std::filesystem::create_directories(path);
            std::filesystem::copy_file(std::filesystem::read_symlink("/proc/self/exe").parent_path() / "test_plugins/test_plugin.so", path / "upscaler.so");
            std::ofstream(path / "vulkan_requirements.ini") << text;
        }
    const auto config = folder / "NativeScaler.ini";
    std::ofstream(config) << "[Libraries]\nOptiDllPath=" << (folder / "opti").string() << "\nFfxVkSRPath=" << (folder / "none.so").string()
                          << "\n[Upscalers]\nVulkanUpscaler=" << (c.selected.empty() ? "auto" : c.selected) << "\n";
    if (!c.generator.empty())
        std::ofstream(config, std::ios::app) << "[FrameGen]\nFGInput=upscaler\nFGOutput=flipmeter\nFGNvngxReplacement=" << c.generator << "\n";
    setenv("NATIVESCALER_CONFIG", config.c_str(), 1);
    setenv("HOME", folder.c_str(), 1); // not the upscalers installed there
    if (c.failing)
        setenv("NS_PROBE_FAIL", std::to_string(c.failing).c_str(), 1);

    const auto result = create_device(chain, c.api_version);
    std::ifstream maps("/proc/self/maps");
    const std::string mapped { std::istreambuf_iterator<char>(maps), {} };
    bool ok = result == VK_SUCCESS;
    if (!ok)
        std::printf("     vkCreateDevice: %d\n", result);
    if (mapped.find("upscaler.so") != std::string::npos)
        ok = false, std::printf("     the library was loaded\n");

    const auto* probe = checks::probe();
    if (!probe)
        return std::printf("     the probe layer isn't loaded\n"), false;
    const auto has = [](const auto& list, const std::string& name) { return std::ranges::find(list, name) != list.end(); };
    if (probe->devices != c.attempts)
        ok = false, std::printf("     %d attempts\n", probe->devices);
    for (const auto& name : c.wanted)
        if (!has(probe->device, name))
            ok = false, std::printf("     without %s\n", name.c_str());
    for (const auto& name : c.unwanted)
        if (has(probe->device, name))
            ok = false, std::printf("     with %s\n", name.c_str());
    for (const auto& name : c.instance)
        if (!has(probe->instance, name))
            ok = false, std::printf("     instance without %s\n", name.c_str());
    if (chain == Chain::Combined || chain == Chain::Separate)
        if (!has(probe->device, "VkPhysicalDeviceHostQueryResetFeatures::hostQueryReset"))
            ok = false, std::printf("     without the game's own feature\n");
    return ok;
}

static void test(const char* name, const Case& c, const std::vector<Chain>& chains = { Chain::None, Chain::Core, Chain::Separate, Chain::Combined })
{
    static constexpr const char* names[] = { "no features", "core features", "separate structs", "combined structs" };
    for (const auto chain : chains)
    {
        std::fflush(stdout);
        const auto child = fork();
        if (child == 0)
        {
            const bool ok = run(c, chain);
            std::fflush(stdout);
            _exit(!ok);
        }
        int status = 1;
        waitpid(child, &status, 0);
        std::printf("%s %s, a game with %s\n", status == 0 ? "ok  " : "FAIL", name, names[int(chain)]);
        failures += status != 0;
    }
}

int main()
{
    char name[] = "/tmp/testcustom-XXXXXX";
    if (!mkdtemp(name))
        return 2;
    folder = name;

    const std::string timeline = "VkPhysicalDeviceTimelineSemaphoreFeatures::timelineSemaphore", inline_block = "VkPhysicalDeviceInlineUniformBlockFeatures::inlineUniformBlock",
                      robust = "VkPhysicalDeviceFeatures::robustBufferAccess", atomics = "VK_EXT_shader_image_atomic_int64",
                      atomics_feature = "VkPhysicalDeviceShaderImageAtomicInt64FeaturesEXT::shaderImageInt64Atomics",
                      int64 = "VkPhysicalDeviceFeatures::shaderInt64", fsr31 = "VkPhysicalDeviceFeatures::shaderStorageImageExtendedFormats",
                      address = "VkPhysicalDeviceBufferDeviceAddressFeatures::bufferDeviceAddress",
                      address_ext = "VkPhysicalDeviceBufferDeviceAddressFeaturesEXT::bufferDeviceAddress";
    const std::string all = "[Base]\nApiVersion=1.3\nFeatures=" + timeline + "," + inline_block + "\nFeatures=" + robust + "\n[Atomics]\nDeviceExtensions=" + atomics +
                            "\nFeatures=" + atomics_feature + "," + int64 + "\n";
    const std::vector<std::string> everything { timeline, inline_block, robust, atomics, atomics_feature, int64 };
    const auto with = [](std::vector<std::string> list, const std::string& more) { return list.push_back(more), list; };

    test("all sets", { .upscalers = { { "One", all } }, .wanted = with(everything, fsr31) });
    test("the old names", { .upscalers = { { "One", "[Base]\nFeatures=VkPhysicalDeviceTimelineSemaphoreFeaturesKHR::timelineSemaphore\n"
                                                    "Features=VkPhysicalDeviceVulkan13Features::inlineUniformBlock\n" } },
                            .wanted = { timeline, inline_block } });
    test("a set that can't be used", { .upscalers = { { "One", all + "Features=VkPhysicalDeviceNewFeaturesEXT::new\n" } },
                                       .wanted = { timeline, robust }, .unwanted = { atomics, atomics_feature, int64 } });
    test("an extension that isn't there", { .upscalers = { { "One", all + "DeviceExtensions=VK_EXT_none\n" } },
                                            .wanted = { timeline, robust }, .unwanted = { atomics, atomics_feature, int64 } });
    test("nothing without [Base]", { .upscalers = { { "One", "[Atomics]\nDeviceExtensions=" + atomics + "\n[base]\nApiVersion=1.900\nFeatures=" + timeline + "\n" } },
                                     .wanted = { fsr31 }, .unwanted = { timeline, atomics } });

    // No separate struct has these
    const std::string indirect = "VkPhysicalDeviceVulkan12Features::drawIndirectCount";
    test("a feature that is an extension", { .upscalers = { { "One", "[Base]\nFeatures=" + indirect + "\n" } }, .wanted = { "VK_KHR_draw_indirect_count" } },
         { Chain::None, Chain::Core, Chain::Separate });
    test("a feature of the combined struct", { .upscalers = { { "One", "[Base]\nFeatures=" + indirect + "\n" } }, .wanted = { indirect } }, { Chain::Combined });
    test("an extension with a feature", { .upscalers = { { "One", "[Base]\nDeviceExtensions=VK_KHR_draw_indirect_count,VK_EXT_descriptor_indexing\n" } },
                                          .wanted = { "VK_KHR_draw_indirect_count", indirect, "VkPhysicalDeviceVulkan12Features::descriptorIndexing" } }, { Chain::Combined });

    // They exclude each other
    const std::pair<std::string, std::string> old_address { "One", "[Base]\nDeviceExtensions=VK_EXT_buffer_device_address\nFeatures=" + address_ext + "\n" },
        new_address { "Two", "[Base]\nFeatures=" + address + "\n" };
    test("the selected one goes first", { .upscalers = { old_address, new_address }, .wanted = { address }, .unwanted = { address_ext, "VK_EXT_buffer_device_address" }, .selected = "two" });
    test("whichever it is", { .upscalers = { old_address, new_address }, .wanted = { address_ext, "VK_EXT_buffer_device_address" }, .unwanted = { address }, .selected = "One" });

    // Drivers that refuse a device
    const std::pair<std::string, std::string> one { "One", "[Base]\nFeatures=" + timeline + "\n" }, two { "Two", "[Base]\nFeatures=" + inline_block + "\n" };
    test("first without the others", { .upscalers = { one, two }, .wanted = { inline_block, fsr31 }, .unwanted = { timeline }, .selected = "Two", .failing = 1, .attempts = 2 });
    test("then without custom ones", { .upscalers = { one, two }, .wanted = { fsr31 }, .unwanted = { timeline, inline_block }, .selected = "Two", .failing = 2, .attempts = 3 });
    test("then as the game wants it", { .upscalers = { one, two }, .unwanted = { timeline, inline_block, fsr31 }, .selected = "Two", .failing = 3, .attempts = 4 });
    test("one that isn't selected", { .upscalers = { one, two }, .wanted = { fsr31 }, .unwanted = { timeline, inline_block }, .failing = 1, .attempts = 2 }, { Chain::Combined });

    // Frame generation, also under the name of an upscaler
    test("both kinds", { .upscalers = { one }, .wanted = { timeline, inline_block }, .generators = { { "One", two.second } }, .generator = "one" });
    test("no frame generation", { .upscalers = { one }, .wanted = { timeline }, .unwanted = { inline_block }, .generators = { two } });
    test("the selected generator goes first", { .wanted = { address }, .unwanted = { address_ext }, .generators = { old_address, new_address }, .generator = "two" });
    test("and stays longer", { .wanted = { inline_block }, .unwanted = { timeline }, .failing = 1, .attempts = 2, .generators = { one, two }, .generator = "Two" });

    test("instance extensions", { .upscalers = { { "One", "[Base]\nInstanceExtensions=VK_KHR_surface,VK_KHR_get_surface_capabilities2\nFeatures=" + timeline + "\n" } },
                                  .wanted = { timeline }, .instance = { "VK_KHR_surface", "VK_KHR_get_surface_capabilities2" } });
    test("one that isn't there", { .upscalers = { { "One", "[Base]\nInstanceExtensions=VK_KHR_surface,VK_EXT_none\nFeatures=" + timeline + "\n" } }, .unwanted = { timeline } },
         { Chain::None });
    test("Vulkan 1.0", { .upscalers = { { "One", all } }, .wanted = everything, .api_version = VK_API_VERSION_1_0 }, { Chain::None, Chain::Core });

    std::filesystem::remove_all(folder);
    std::printf("%d failed\n", failures);
    return failures != 0;
}
