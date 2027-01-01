#pragma once

// The Frame Gen tab, from OptiScaler (menu/menu_common.cpp), names kept so code can move between the projects.

#include "menu/menu.hpp"

namespace ns::menu
{
void RenderFrameGenerationSelection(const FrameInfo& info);
void RenderFrameGenerationRuntimeSettings(const FrameInfo& info); // draws cards of its own
void HandleFrameGenerationShortcut(); // takes the hotkey pressed since the last present
} // namespace ns::menu
