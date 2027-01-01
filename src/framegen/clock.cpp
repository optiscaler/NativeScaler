#include "framegen/clock.hpp"

#include <cerrno>
#include <ctime>

namespace ns::framegen
{
namespace
{
// Threads wake up 0.05 to 0.15 ms late, that much is waited for actively
constexpr uint64_t kSpin = 200'000;

void relax()
{
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    asm volatile("yield");
#endif
}
} // namespace

uint64_t now_ns()
{
    timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * kSecond + uint64_t(ts.tv_nsec);
}

void wait_until(uint64_t due_ns)
{
    if (due_ns > now_ns() + kSpin)
    {
        const uint64_t wake = due_ns - kSpin;
        const timespec ts { .tv_sec = time_t(wake / kSecond), .tv_nsec = long(wake % kSecond) };
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) // games use signals
            ;
    }
    while (now_ns() < due_ns)
        relax();
}
} // namespace ns::framegen
