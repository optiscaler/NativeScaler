#include "framegen/generator.hpp"
#include "core/config.hpp"
#include "core/custom_providers.hpp"
#include "framegen/dlssg_generator.hpp"
#include "framegen/fsr_generator.hpp"

#include <algorithm>
#include <mutex>
#include <strings.h>

namespace ns::framegen
{
std::vector<const GeneratorEntry*> generators()
{
    static std::mutex mutex;
    static std::vector<std::unique_ptr<const GeneratorEntry>> entries;
    std::lock_guard lock(mutex);
    if (entries.empty())
    {
        entries.push_back(std::make_unique<GeneratorEntry>(kFsrName, "FSR3-FG, 2X only\n\nRuns on every GPU and needs no other files,\nso it takes over when another one can't run", fsr_problem,
                                                           [] { return 1u; }, fsr_options, create_fsr_generator, true));
    }
    for (const auto& name : custom_providers::names(custom_providers::Kind::Dlssg))
        if (std::ranges::none_of(entries, [&](const auto& entry) { return strcasecmp(entry->name.c_str(), name.c_str()) == 0; }))
            entries.push_back(std::make_unique<GeneratorEntry>(dlssg_entry(name)));
    std::vector<const GeneratorEntry*> list;
    for (const auto& entry : entries)
        list.push_back(entry.get());
    return list;
}

const GeneratorEntry& fallback_generator() { return *find_generator(kFsrName); }

namespace
{
std::string section(const GeneratorEntry& entry, const GeneratorOption& option) { return option.section ? option.section : entry.name; }
} // namespace

bool option(const GeneratorEntry& entry, const GeneratorOption& option)
{
    const auto value = ini::get(section(entry, option), option.key).value_or("auto");
    return strcasecmp(value.c_str(), "true") == 0 || (option.on && strcasecmp(value.c_str(), "false") != 0);
}

void set_option(const GeneratorEntry& entry, const GeneratorOption& option, bool on)
{
    ini::set(section(entry, option), option.key, on == option.on ? "auto" : on ? "true" : "false");
}

const GeneratorEntry* find_generator(const std::string& name)
{
    for (const auto* entry : generators())
        if (strcasecmp(entry->name.c_str(), name.c_str()) == 0)
            return entry;
    return nullptr;
}
} // namespace ns::framegen
