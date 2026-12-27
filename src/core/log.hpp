#pragma once

namespace ns
{
struct Config;
}

namespace ns::log
{
enum class Level { Trace, Debug, Info, Warn, Error }; // the numbers of LogLevel in the config

// To where [Log] in the config says, nowhere by default. Thread-safe. What comes before the config is read is kept until then.
void write(Level level, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
// PrepareLogger in OptiScaler. After reading the config and after every change of its [Log] settings
void prepare(const Config& config);
} // namespace ns::log

#define LOG_DEBUG(...) ::ns::log::write(::ns::log::Level::Debug, __VA_ARGS__)
#define LOG_INFO(...) ::ns::log::write(::ns::log::Level::Info, __VA_ARGS__)
#define LOG_WARN(...) ::ns::log::write(::ns::log::Level::Warn, __VA_ARGS__)
#define LOG_ERROR(...) ::ns::log::write(::ns::log::Level::Error, __VA_ARGS__)
