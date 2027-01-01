#include "framegen/generator.hpp"
#include "core/config.hpp"

#include <strings.h>

namespace ns::framegen
{
std::span<const GeneratorEntry> generators()
{
    return {}; // none yet
}

bool option(const GeneratorEntry& entry, const GeneratorOption& option)
{
    const auto value = ini::get(entry.name, option.key).value_or("auto");
    return strcasecmp(value.c_str(), "true") == 0 || (option.on && strcasecmp(value.c_str(), "false") != 0);
}

void set_option(const GeneratorEntry& entry, const GeneratorOption& option, bool on)
{
    ini::set(entry.name, option.key, on == option.on ? "auto" : on ? "true" : "false");
}

const GeneratorEntry* find_generator(const std::string& name)
{
    for (const auto& entry : generators())
        if (strcasecmp(entry.name, name.c_str()) == 0)
            return &entry;
    return nullptr;
}
} // namespace ns::framegen
