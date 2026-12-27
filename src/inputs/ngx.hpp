#pragma once

#include "layer/vk_dispatch.hpp"

namespace ns::ngx
{
// Decides once whether the game's DLSS is taken over: needs a loaded FFX provider, and unless the config says so, no
// NVIDIA GPU. Called for every new instance.
bool decide(const InstanceData& instance);
bool emulating();

// Redirects the NGX imports of the loaded modules, and the driver's NGX library when the SDK opens it. Only while emulating,
// the game's NGX stays untouched otherwise. dl::install() takes care of later modules.
void install_hooks();
bool seen(); // the game imports NGX or its SDK has opened the driver's library
} // namespace ns::ngx
