#pragma once

#include "framegen/generator.hpp"

namespace ns::framegen
{
// A library with the API of NVIDIA's libnvidia-ngx-dlssg.so, called without NVIDIA's driver. As OptiScaler's custom FG Nvngx Replacements. What
// they get, and when, is described for their authors in plugin_sdk/DLSSG.md
GeneratorEntry dlssg_entry(const std::string& name); // of custom_providers.hpp
void shutdown_dlssg(const DeviceData& device); // it is about to be destroyed, and there are no generators anymore
} // namespace ns::framegen
