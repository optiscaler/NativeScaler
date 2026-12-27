#include "core/log.hpp"
#include "core/config.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>

namespace ns::log
{
namespace
{
constexpr int kOff = int(Level::Error) + 2; // spdlog has "critical" in between
constexpr size_t kMaxEarly = 512, kMaxQueue = 8192;

struct Line
{
    Level level;
    std::string text;
};

struct State
{
    std::mutex mutex; // for everything here
    bool prepared = false;
    std::deque<Line> early; // from before the config was read
    FILE* file = nullptr;
    std::filesystem::path path; // that was asked for, empty without a file
    bool console = false;

    bool async = false, worker = false;
    std::deque<Line> queue;
    std::condition_variable changed;
};
// Never destroyed, other threads may still log while the game exits
State& state()
{
    static auto* s = new State;
    return *s;
}
std::atomic<int> g_level { 0 };

void output(State& s, const Line& line)
{
    const auto put = [&line](FILE* to) {
        std::fwrite(line.text.data(), 1, line.text.size(), to);
        std::fflush(to);
    };
    if (s.file)
        put(s.file);
    if (s.console && line.level >= Level::Info) // as OptiScaler, whatever LogLevel says
        put(stdout);
}

void work(State& s)
{
    std::unique_lock lock(s.mutex);
    for (;;)
    {
        s.changed.wait(lock, [&s] { return !s.queue.empty(); });
        output(s, s.queue.front());
        s.queue.pop_front();
        s.changed.notify_all();
        lock.unlock(); // lets the ones that log go first
        lock.lock();
    }
}

void wait_for_queue(State& s, std::unique_lock<std::mutex>& lock, size_t length)
{
    s.changed.wait_for(lock, std::chrono::seconds(1), [&] { return s.queue.size() <= length; });
}

// The end of the log matters most
struct AtExit
{
    ~AtExit()
    {
        auto& s = state();
        std::unique_lock lock(s.mutex);
        wait_for_queue(s, lock, 0);
        s.async = false;
    }
};

std::filesystem::path default_folder() { return xdg_dir("XDG_STATE_HOME", ".local/state") / "nativescaler"; }

// As in OptiScaler's Config.cpp: always .log, a name without a path goes next to the executable
std::filesystem::path file_path(const Config& c)
{
    std::string name = c.LogFileName.value_or_default();
    std::replace(name.begin(), name.end(), '\\', '/');
    const auto file = std::filesystem::path(name).filename();

    std::filesystem::path path;
    if (file.empty())
        path = default_folder() / (executable_name() + ".log");
    else if (name[1] == ':') // on a Windows drive
        path = default_folder() / file;
    else
        path = option_path(name[0] == '/' || name[0] == '~' ? name : file.string());

    static const auto session = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    return path.replace_filename(path.stem().string() + (c.LogSingleFile.value_or_default() ? "" : "_" + session) + ".log");
}

FILE* open_log(const std::filesystem::path& path)
{
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    return std::fopen(path.c_str(), "we");
}
} // namespace

void prepare(const Config& c)
{
    const bool to_file = c.LogToFile.value_or_default(), to_console = c.LogToConsole.value_or_default();
    const auto path = to_file ? file_path(c) : std::filesystem::path();
    std::filesystem::path instead;

    auto& s = state();
    {
        std::unique_lock lock(s.mutex);
        wait_for_queue(s, lock, 0); // these are for the old file
        if (path != s.path)
        {
            if (s.file)
                std::fclose(s.file);
            s.file = nullptr;
            s.path = path;
            if (to_file && !(s.file = open_log(path)))
            {
                instead = default_folder() / path.filename();
                s.file = open_log(instead);
            }
        }
        s.console = to_console;
        s.async = c.LogAsync.value_or_default();
        if (s.async && !s.worker)
        {
            s.worker = true;
            std::thread(work, std::ref(s)).detach();
            static AtExit at_exit;
        }

        const int level = to_file || to_console ? c.LogLevel.value_or_default() : kOff;
        g_level = level;
        s.prepared = true;
        for (const auto& line : s.early)
            if (int(line.level) >= level)
                output(s, line);
        s.early.clear();
    }
    if (!instead.empty())
        LOG_WARN("log: cannot write %s, this is %s", path.c_str(), instead.c_str());
}

void write(Level level, const char* fmt, ...)
{
    if (int(level) < g_level)
        return;

    timespec ts {};
    clock_gettime(CLOCK_REALTIME, &ts);
    tm local {};
    localtime_r(&ts.tv_sec, &local);
    char time[16], start[64];
    std::strftime(time, sizeof(time), "%H:%M:%S", &local);

    static constexpr const char* names[] = { "trace", "debug", "info", "warn", "error" };
    std::snprintf(start, sizeof(start), "%s.%03ld [%d] %-5s ", time, ts.tv_nsec / 1000000, gettid(), names[int(level)]);
    Line line { level, start };

    va_list args, again;
    va_start(args, fmt);
    va_copy(again, args);
    if (const int length = std::vsnprintf(nullptr, 0, fmt, args); length > 0)
    {
        const size_t at = line.text.size();
        line.text.resize(at + size_t(length) + 1);
        std::vsnprintf(line.text.data() + at, size_t(length) + 1, fmt, again);
        line.text.pop_back();
    }
    va_end(again);
    va_end(args);
    line.text += '\n';

    auto& s = state();
    std::unique_lock lock(s.mutex);
    if (!s.prepared)
    {
        if (s.early.size() < kMaxEarly)
            s.early.push_back(std::move(line));
    }
    else if (s.async)
    {
        wait_for_queue(s, lock, kMaxQueue - 1);
        s.queue.push_back(std::move(line));
        s.changed.notify_all();
    }
    else
    {
        output(s, line);
    }
}
} // namespace ns::log
