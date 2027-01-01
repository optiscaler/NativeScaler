#include "layer/frame_limit.hpp"
#include "core/config.hpp"
#include "core/log.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>
#include <utility>

namespace ns::frame_limit
{
namespace
{
constexpr int64_t kSecond = 1'000'000'000;
// Threads wake up 0.05 to 0.15 ms late, that much is waited for actively. OptiScaler needs 2 ms for it on Windows
constexpr int64_t kSpin = 200'000;

std::atomic<int64_t> g_interval { 0 }; // nanoseconds, 0 without a limit

// When the last frame of each swapchain was let go. Of its own for each, so that a game with two of them, or with a thread
// for each, has every one at the limit instead of all together
std::mutex g_mutex;
std::map<std::pair<VkDevice, VkSwapchainKHR>, int64_t> g_last;

int64_t now()
{
    timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * kSecond + ts.tv_nsec;
}

void relax()
{
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    asm volatile("yield");
#endif
}

void wait_until(int64_t due)
{
    if (const int64_t wake = due - kSpin; wake > now())
    {
        const timespec ts { .tv_sec = time_t(wake / kSecond), .tv_nsec = long(wake % kSecond) };
        int error = 0;
        do
            error = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
        while (error == EINTR); // games use signals

        static std::atomic<bool> logged { false };
        if (error != 0 && !logged.exchange(true))
            LOG_ERROR("frame limit: sleeping failed: %s", std::strerror(error));
    }
    while (now() < due)
        relax();
}
} // namespace

void apply_config()
{
    const double fps = config().FramerateLimit.value_or_default();
    g_interval = fps > 0.0 ? int64_t(std::min(double(kSecond) / fps, 100.0 * kSecond)) : 0;
}

int64_t interval() { return g_interval; }

void sleep(VkDevice device, const VkPresentInfoKHR& info, uint32_t presents)
{
    const int64_t interval = g_interval * int64_t(presents);
    if (interval <= 0)
        return;

    int64_t due = 0;
    {
        std::lock_guard lock(g_mutex);
        for (uint32_t i = 0; i < info.swapchainCount; i++)
            if (const auto it = g_last.find({ device, info.pSwapchains[i] }); it != g_last.end())
                due = std::max(due, it->second + interval);
    }

    // The next frame counts from when this one was due, so waking up late doesn't add up. After a slow frame or a pause it
    // counts from now: nothing is caught up on
    const int64_t time = now();
    if (time < due)
        wait_until(due);

    std::lock_guard lock(g_mutex);
    for (uint32_t i = 0; i < info.swapchainCount; i++)
        g_last[{ device, info.pSwapchains[i] }] = std::max(time, due);
}

void on_destroy_swapchain(VkDevice device, VkSwapchainKHR swapchain)
{
    std::lock_guard lock(g_mutex);
    g_last.erase({ device, swapchain });
}
} // namespace ns::frame_limit
