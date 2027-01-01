// Checks for the Latency tab's settings, shared by testapp.cpp and latency.cpp. samplers.cpp and custom_requirements.cpp use the probe as well.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <dlfcn.h>
#include <string>
#include <vector>
#include <vulkan/vulkan.h>

namespace checks
{
// What reached the driver, from probe_layer.cpp. Needs that layer below NativeScaler:
// VK_ADD_LAYER_PATH=build/test_layers VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation:VK_LAYER_NATIVESCALER_probe
struct Presented
{
    unsigned width = 0, height = 0;
    VkFormat format = VK_FORMAT_UNDEFINED;
    std::vector<unsigned char> pixels; // as they are in the image
    unsigned long long target = 0;     // the time it is for, with VK_EXT_present_timing
};
struct Probe
{
    int mode = -1;             // of the swapchain created last
    unsigned min_images = 0;   // that it was created with
    unsigned listed = 0;       // modes it can switch between, 0 without a list
    int picked = -1;           // mode the last present chose from the list
    unsigned created = 0;      // number of swapchains
    VkSamplerCreateInfo sampler {}; // created last, without its pNext
    std::vector<std::string> instance, device; // extensions, and features as Struct::member, of the last attempt
    int devices = 0;                           // attempts
    mutable int capture = 0;                       // presents whose images are still to be saved, which takes long for each
    mutable std::vector<Presented> captured;
};
inline const Probe* probe()
{
    static const auto get = [] {
        void* layer = dlopen("libns_probe_layer.so", RTLD_NOW | RTLD_NOLOAD);
        return layer ? reinterpret_cast<const Probe* (*)()>(dlsym(layer, "ns_probe_state")) : nullptr;
    }();
    return get ? get() : nullptr;
}

inline bool check_mode(int expected)
{
    const auto* p = probe();
    const bool ok = p && p->mode == expected && (p->listed == 0 || (p->listed == 1 && p->picked == expected) || p->listed > 1);
    if (!p)
        std::printf("FAIL the probe layer isn't loaded\n");
    else
        std::printf("%s the driver has present mode %d, %u images at least, %u swapchains so far%s\n", ok ? "ok  " : "FAIL", p->mode,
                    p->min_images, p->created, p->listed ? (p->listed > 1 ? ", with the game's list" : ", with a list of one") : "");
    return ok;
}

inline double seconds(clockid_t clock)
{
    timespec ts {};
    clock_gettime(clock, &ts);
    return double(ts.tv_sec) + double(ts.tv_nsec) * 1e-9;
}

// The rate of frame() over some seconds has to be within 1% of the expected one, 0 only prints it
template <typename Frame> bool check_fps(double expected, Frame&& frame, const char* name = "")
{
    for (int i = 0; i < 3; i++)
        frame();
    const int count = expected > 0 ? std::clamp(int(expected * 3), 12, 900) : 300;
    std::vector<double> times;
    double last = seconds(CLOCK_MONOTONIC);
    const double start = last, cpu = seconds(CLOCK_THREAD_CPUTIME_ID);
    for (int i = 0; i < count; i++)
    {
        frame();
        const double now = seconds(CLOCK_MONOTONIC);
        times.push_back(now - last);
        last = now;
    }
    if (std::getenv("NS_FRAME_TIMES")) // the last ones, as the game sees them
    {
        std::printf("frame times:");
        for (size_t i = times.size() - std::min<size_t>(times.size(), 24); i < times.size(); i++)
            std::printf(" %.1f", times[i] * 1e3);
        std::printf("\n");
    }
    const double used = (seconds(CLOCK_THREAD_CPUTIME_ID) - cpu) / (last - start);
    const double mean = (last - start) / count;
    double variance = 0, worst = 0;
    for (const double t : times)
    {
        variance += (t - mean) * (t - mean) / count;
        worst = std::max(worst, std::abs(t - mean));
    }
    const bool ok = expected <= 0 || std::abs(1 / mean - expected) < expected * 0.01;
    std::printf("%s %s%.3f fps (%.3f ms, jitter %.3f ms, at most %.3f ms), %.1f%% of a core\n", ok ? "ok  " : "FAIL", name, 1 / mean,
                mean * 1e3, std::sqrt(variance) * 1e3, worst * 1e3, used * 100);
    return ok;
}
} // namespace checks
