// The frame generation's pacer with made up games, without a GPU: testpacer, 0 when all are right

#include "framegen/pacer.hpp"

#include <cmath>
#include <cstdio>
#include <functional>
#include <random>
#include <vector>

static int failures = 0;

struct Result
{
    double uneven = 0; // ms, average difference between two shown frames from the usual one
    double late = 0;   // ms, from when a game frame is ready until its first frame is shown, on average
    double fps = 0;    // of the game
};

// A game that takes frame_ms(i) for a frame. With ahead it can't start one before the last frame but that many was shown, the swapchain
// lets it get 2 ahead (kMaxQueued). Only what comes after the first skip frames is looked at
static Result run(uint32_t count, int frames, int skip, size_t ahead, const std::function<double(int)>& frame_ms)
{
    ns::framegen::Pacer pacer;
    std::vector<double> shown;
    std::vector<double> ends; // when the last present of each game frame is shown
    double now = 1000, last_shown = 0, late = 0;
    double first = 0;
    for (int i = 0; i < frames; i++)
    {
        now = (ahead && ends.size() >= ahead ? std::max(now, ends[ends.size() - ahead]) : now) + frame_ms(i);
        pacer.begin_frame(uint64_t(now * 1e6), count);
        for (uint32_t k = 0; k < count; k++)
        {
            last_shown = std::max(double(pacer.target(k)) / 1e6, last_shown);
            if (i >= skip)
                shown.push_back(last_shown);
        }
        ends.push_back(last_shown);
        if (i == skip)
            first = now;
        if (i >= skip)
            late += double(pacer.target(0)) / 1e6 - now;
    }
    Result r;
    const double average = (shown.back() - shown.front()) / double(shown.size() - 1);
    for (size_t i = 1; i < shown.size(); i++)
        r.uneven += std::abs(shown[i] - shown[i - 1] - average) / double(shown.size() - 1);
    r.late = late / (frames - skip);
    r.fps = (frames - skip - 1) * 1000.0 / (now - first);
    return r;
}

static void expect(const char* name, const Result& r, double uneven, double late, double fps)
{
    const bool ok = r.uneven <= uneven && r.late <= late && r.fps >= fps;
    std::printf("%s %-46s uneven %.3f ms (%.2f), %.2f ms late (%.1f), %.1f fps (%.0f)\n", ok ? "ok  " : "FAIL", name, r.uneven, uneven, r.late, late,
                r.fps, fps);
    failures += !ok;
}

int main()
{
    std::mt19937 random(1);
    std::uniform_real_distribution<double> jitter(-1.5, 1.5);
    const auto steady = [](int) { return 20.0; };
    const auto shaky = [&](int) { return 20.0 + jitter(random); };
    const auto hitches = [&](int i) { return i % 50 == 0 ? 120.0 : 20.0 + jitter(random) / 3; };
    for (const uint32_t count : { 2u, 4u, 6u })
    {
        char name[64];
        const auto called = [&](const char* what) { return std::snprintf(name, sizeof(name), "%uX, %s", count, what), name; };
        expect(called("steady"), run(count, 400, 60, 0, steady), 0.01, 1.0, 49.9);
        expect(called("frame times off by 1.5 ms"), run(count, 2000, 100, 0, shaky), 0.6, 4.5, 49.5);
        // Holding frames back must not slow the game down, also not after a hitch, when it has to wait for us
        expect(called("steady, the game may be 2 ahead"), run(count, 400, 60, 2, steady), 0.01, 1.0, 49.9);
        expect(called("hitches, the game may be 2 ahead"), run(count, 2000, 100, 2, hitches), 3.0, 6.0, 41.0);
        // 45 is what these hitches leave
        expect(called("a hitch every second"), run(count, 2000, 100, 0, hitches), 3.0, 6.0, 41.0);
        // From slow to fast, and the rate is taken up again
        expect(called("from 20 to 60 fps"), run(count, 400, 120, 0, [](int i) { return i < 100 ? 50.0 : 1000.0 / 60; }), 0.05, 1.5, 59.0);
    }
    return failures ? 1 : 0;
}
