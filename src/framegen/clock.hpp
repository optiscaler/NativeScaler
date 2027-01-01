#pragma once

#include <cstdint>

namespace ns::framegen
{
inline constexpr uint64_t kSecond = 1'000'000'000, kMillisecond = 1'000'000;
uint64_t now_ns();                // CLOCK_MONOTONIC, which compositors and Mesa use too
void wait_until(uint64_t due_ns); // to about 10 us
} // namespace ns::framegen
