// The mipmap bias and anisotropy overrides: creates samplers as a game does and compares what the driver gets. Needs no window, but
// the layer and the probe below it, see docs/DEVELOPMENT.md. Each case runs in a process of its own, the config is only loaded once.

#include "latency_checks.hpp"

#include <vulkan/vulkan.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

using Info = VkSamplerCreateInfo;
static std::string config_file;
static int failures = 0;

// A texture sampler of a game that uses DLSS
static Info texture()
{
    Info info { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    info.minFilter = info.magFilter = VK_FILTER_LINEAR;
    info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    info.mipLodBias = -1.0f;
    info.maxLod = VK_LOD_CLAMP_NONE;
    info.maxAnisotropy = 1.0f;
    return info;
}
static Info changed(const std::function<void(Info&)>& change)
{
    Info info = texture();
    change(info);
    return info;
}
static Info anisotropic(float level) { return changed([&](Info& i) { i.anisotropyEnable = VK_TRUE, i.maxAnisotropy = level; }); }

static bool same(const Info& a, const Info& b)
{
    return a.minFilter == b.minFilter && a.magFilter == b.magFilter && a.mipmapMode == b.mipmapMode &&
           std::abs(a.mipLodBias - b.mipLodBias) < 1e-4f && a.anisotropyEnable == b.anisotropyEnable &&
           (!a.anisotropyEnable || a.maxAnisotropy == b.maxAnisotropy) && a.compareEnable == b.compareEnable &&
           a.minLod == b.minLod && a.maxLod == b.maxLod && a.flags == b.flags;
}
static void print(const char* what, const Info& i)
{
    std::printf("     %s: filters %d %d %d, bias %.3f, anisotropy %u %.0f\n", what, i.minFilter, i.magFilter, i.mipmapMode, i.mipLodBias,
                i.anisotropyEnable, i.maxAnisotropy);
}

static VkDevice create_device()
{
    VkApplicationInfo app { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo instance_info { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    instance_info.pApplicationInfo = &app;
    VkInstance instance;
    if (vkCreateInstance(&instance_info, nullptr, &instance) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    uint32_t count = 1;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    vkEnumeratePhysicalDevices(instance, &count, &gpu);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    // The game doesn't enable samplerAnisotropy, so the layer has to
    VkPhysicalDeviceVulkan12Features v12 { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    v12.samplerFilterMinmax = VK_TRUE;
    VkPhysicalDeviceVulkan11Features v11 { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &v12 };
    v11.samplerYcbcrConversion = VK_TRUE;
    VkDeviceCreateInfo info { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &v11 };
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    VkDevice device = VK_NULL_HANDLE;
    vkCreateDevice(gpu, &info, nullptr, &device);
    return device;
}

struct Sampler
{
    Info game, driver;
};
static void test(const char* name, const std::string& config, const std::function<std::vector<Sampler>(VkDevice)>& samplers)
{
    std::fflush(stdout);
    const auto child = fork();
    if (child == 0)
    {
        std::ofstream(config_file) << config;
        setenv("NATIVESCALER_CONFIG", config_file.c_str(), 1);
        const VkDevice device = create_device();
        const auto* probe = checks::probe();
        bool ok = device && probe;
        if (!ok)
            std::printf("     no device, or the probe layer isn't loaded\n");
        for (const auto& [game, driver] : ok ? samplers(device) : std::vector<Sampler> {})
        {
            VkSampler sampler = VK_NULL_HANDLE;
            const Info before = game;
            const bool created = vkCreateSampler(device, &game, nullptr, &sampler) == VK_SUCCESS;
            if (!created || !same(probe->sampler, driver) || !same(before, game))
            {
                print("game", game), print("driver got", probe->sampler), print("expected", driver);
                ok = false;
            }
            vkDestroySampler(device, sampler, nullptr);
        }
        std::fflush(stdout);
        _exit(!ok);
    }
    int status = 1;
    waitpid(child, &status, 0);
    std::printf("%s %s\n", status == 0 ? "ok  " : "FAIL", name);
    failures += status != 0;
}
static void test(const char* name, const std::string& config, const std::vector<Sampler>& samplers)
{
    test(name, config, [&](VkDevice) { return samplers; });
}

int main()
{
    char name[] = "/tmp/testsamplers-XXXXXX";
    const int file = mkstemp(name);
    if (file < 0)
        return 2;
    close(file);
    config_file = name;

    const auto bias = [](float value) { return changed([=](Info& i) { i.mipLodBias = value; }); };
    const Info none = bias(0.0f), positive = bias(1.0f);
    const Info one_level = changed([](Info& i) { i.maxLod = 0.0f; });

    test("nothing is set", "", { { texture(), texture() }, { none, none }, { anisotropic(4), anisotropic(4) } });

    test("the bias is added", "[Mipmap]\nMipmapBiasOverride=-0.5\n",
         { { texture(), bias(-1.5f) }, { none, none }, { positive, positive }, { one_level, one_level } });
    test("fixed", "[Mipmap]\nMipmapBiasOverride=-0.5\nMipmapBiasFixedOverride=true\n", { { texture(), bias(-0.5f) }, { none, none } });
    test("scaled", "[Mipmap]\nMipmapBiasOverride=1.5\nMipmapBiasScaleOverride=true\n", { { texture(), bias(-1.5f) } });
    test("for all", "[Mipmap]\nMipmapBiasOverride=-0.5\nMipmapBiasOverrideAll=true\n",
         { { none, bias(-0.5f) }, { positive, bias(0.5f) }, { one_level, changed([](Info& i) { i.maxLod = 0.0f, i.mipLodBias = -1.5f; }) } });
    test("within the driver's limit", "[Mipmap]\nMipmapBiasOverride=-15\n", [](VkDevice) {
        const auto low = changed([](Info& i) { i.mipLodBias = -10.0f; });
        // No GPU has less than 2, those here have 16
        return std::vector<Sampler> { { low, changed([](Info& i) { i.mipLodBias = -16.0f; }) } };
    });

    const std::string af = "[Anisotropy]\nAnisotropyOverride=16\n";
    const Info nearest_mip = changed([](Info& i) { i.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST; });
    const Info nearest = changed([](Info& i) { i.minFilter = i.magFilter = VK_FILTER_NEAREST; });
    const Info mixed = changed([](Info& i) { i.magFilter = VK_FILTER_NEAREST; });
    const Info compare = changed([](Info& i) { i.compareEnable = VK_TRUE; });
    const Info compare16 = changed([](Info& i) { i.compareEnable = i.anisotropyEnable = VK_TRUE, i.maxAnisotropy = 16; });
    test("anisotropy", af,
         { { texture(), anisotropic(16) }, { anisotropic(4), anisotropic(16) }, { mixed, anisotropic(16) },
           { nearest, nearest }, { nearest_mip, nearest_mip }, { compare, compare16 } });
    test("less of it", "[Anisotropy]\nAnisotropyOverride=2\n", { { anisotropic(16), anisotropic(2) } });
    test("point filters too", af + "SkipPointFilter=false\n", { { nearest, anisotropic(16) }, { nearest_mip, anisotropic(16) } });
    test("not for comparisons", af + "ModifyComparison=false\n", { { compare, compare }, { texture(), anisotropic(16) } });

    const auto reduction = [](bool upgraded) {
        return [upgraded](VkDevice) {
            static VkSamplerReductionModeCreateInfo minimum { VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO, nullptr,
                                                              VK_SAMPLER_REDUCTION_MODE_MIN };
            auto game = texture(), driver = upgraded ? anisotropic(16) : texture();
            game.pNext = &minimum;
            return std::vector<Sampler> { { game, driver } };
        };
    };
    test("min and max", af, reduction(true));
    test("not for min and max", af + "ModifyMinMax=false\n", reduction(false));

    // Invalid with anisotropic filtering, the validation layer would say so
    test("never without normalized coordinates", af + "SkipPointFilter=false\n[Mipmap]\nMipmapBiasOverride=-1\nMipmapBiasOverrideAll=true\n", [](VkDevice) {
        const auto info = changed([](Info& i) {
            i.unnormalizedCoordinates = VK_TRUE;
            i.minFilter = i.magFilter = VK_FILTER_NEAREST;
            i.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            i.addressModeU = i.addressModeV = i.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            i.maxLod = i.mipLodBias = 0.0f;
        });
        return std::vector<Sampler> { { info, info } };
    });
    test("nor for video", af + "SkipPointFilter=false\n", [](VkDevice device) {
        VkSamplerYcbcrConversionCreateInfo info { VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_CREATE_INFO };
        info.format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
        info.ycbcrModel = VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_709;
        static VkSamplerYcbcrConversionInfo conversion { VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO };
        vkCreateSamplerYcbcrConversion(device, &info, nullptr, &conversion.conversion);
        auto video = changed([](Info& i) {
            i.minFilter = i.magFilter = VK_FILTER_NEAREST;
            i.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
            i.addressModeU = i.addressModeV = i.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        });
        video.pNext = &conversion;
        return std::vector<Sampler> { { video, video } };
    });
    // Nothing is emulated then, so the device stays as the game wants it
    test("nor without the feature", af + "[Upscalers]\nVulkanUpscaler=dlss\n", { { texture(), texture() } });

    unlink(name);
    std::printf("%d failed\n", failures);
    return failures != 0;
}
