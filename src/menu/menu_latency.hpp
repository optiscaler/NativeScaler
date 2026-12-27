#pragma once

// The boxes of the menu's Latency tab, from OptiScaler (menu/menu_common.cpp).

#include "menu/menu.hpp"

namespace ns::menu
{
void RenderFramerateSettings(const FrameInfo& info);
void RenderVsyncSettings(const FrameInfo& info);
} // namespace ns::menu
