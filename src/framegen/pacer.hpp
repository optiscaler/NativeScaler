#pragma once

// When to show each present of a game frame, the generated ones and the real one: spread evenly over the game's frame time. From
// flipmeter-linux, where vkd3d-proton uses it for AMD's flip metering. It knows nothing of Vulkan, tests/pacer_test.cpp feeds it
// made up times. All times are in nanoseconds.

#include <algorithm>
#include <array>
#include <cstdint>

namespace ns::framegen
{
class Pacer
{
  public:
    // A frame is ready to be shown, count presents will show it. Returns when the first one should be
    uint64_t begin_frame(uint64_t now, uint32_t count)
    {
        const uint64_t interval = now - m_arrival;
        if (!m_active || interval == 0 || interval > kMaxInterval) // a loading screen or the like, there is no cadence to go on with
        {
            reset();
            m_active = true;
            m_base = now;
        }
        else
        {
            advance(std::max(count, 1u), interval, now);
        }
        m_arrival = now;
        m_count = std::max(count, 1u);
        return m_base;
    }
    // For the presents of that frame, 0 is the first
    uint64_t target(uint32_t index) const { return m_base + index * m_frame_time / m_count; }

    void reset() { *this = {}; }
    uint64_t frame_time() const { return m_frame_time; } // 0 when it isn't known yet

  private:
    static constexpr uint64_t kMaxInterval = 250'000'000;
    static constexpr int64_t kMinLead = 500'000;

    // The average of the last four intervals without the longest and the shortest one: neither single hitches nor alternating long and
    // short ones change it
    uint64_t usual_interval() const
    {
        const auto [low, high] = std::minmax_element(m_intervals.begin(), m_intervals.end());
        uint64_t sum = 0;
        for (const auto interval : m_intervals)
            sum += interval;
        return (sum - *low - *high) / 2;
    }

    // Game frames are shown on an even timeline that follows their average rate. A frame has to be there before its slot for that, so
    // the timeline trails the arrivals by a lead which grows with their jitter.
    //
    // Frames that arrive much earlier than that must not be taken as something to smooth out. The game might only be waiting for us to
    // let go of its last frame, and then the measured frame time is the one we made up ourselves. It would be stuck at that rate, so
    // the time is given back at once.
    void advance(uint32_t count, uint64_t interval, uint64_t now)
    {
        m_intervals[m_interval_count++ % m_intervals.size()] = interval;
        if (!m_frame_time)
        {
            m_frame_time = interval;
            m_base = now;
            return;
        }

        // A hitch must not count much
        const bool hitch = interval > 2 * m_frame_time || interval < m_frame_time / 2;
        if (!hitch)
            m_frame_time += (int64_t(interval) - int64_t(m_frame_time)) / 8;
        // When the frame rate jumped, averaging takes too long to follow
        if (m_interval_count >= m_intervals.size())
            if (const uint64_t usual = usual_interval(); m_frame_time > usual + usual / 4 || usual > m_frame_time + m_frame_time / 4)
                m_frame_time = usual;

        uint64_t slot = m_base + m_frame_time;
        const int64_t early = int64_t(slot - now);
        if (early < 0 && hitch)
        {
            m_base = now;
            m_too_early = 0;
            return;
        }

        const int64_t lead = std::min(std::max(2 * m_deviation, kMinLead), int64_t(m_frame_time / count / 2));
        const int64_t slack = early - lead;
        if (slack <= lead + kMinLead)
        {
            m_too_early = 0;
        }
        else if (++m_too_early >= 2) // once can be jitter
        {
            m_frame_time = (m_frame_time + interval) / 2;
            m_base = now + uint64_t(lead);
            m_early = lead;
            m_too_early = 1;
            return;
        }

        // Only what varies counts as jitter, not a constant offset
        m_early += (early - m_early) / 8;
        const int64_t spread = early - m_early;
        m_deviation += ((spread < 0 ? -spread : spread) - m_deviation) / 16;

        slot -= uint64_t(slack / 8);
        m_base = std::max(slot, now);
    }

    bool m_active = false;
    uint64_t m_arrival = 0;    // of the last frame
    uint64_t m_base = 0;       // when its first present is meant to be shown
    uint64_t m_frame_time = 0; // 0 until there are two frames
    uint32_t m_count = 1;
    std::array<uint64_t, 4> m_intervals {};
    uint32_t m_interval_count = 0;
    int64_t m_early = 0, m_deviation = 0; // how much earlier than its slot a frame arrives on average, and how much that varies
    uint32_t m_too_early = 0;
};
} // namespace ns::framegen
