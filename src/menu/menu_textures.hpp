#pragma once

// The boxes of the menu's Textures tab, from OptiScaler (menu/menu_common.cpp).

#include "upscalers/upscaler.hpp"

#include <imgui.h>

namespace ns::menu
{
// Both boxes, ScopedCard::Shows selects one. The upscaler is only for the calculator
void RenderApiAndTextureSettings(bool upscalerActive);

// A window of its own that the first box opens, after the menu's
void RenderMipmapBiasWindow(const upscaler::Status& currentFeature, bool upscalerActive, ImGuiWindowFlags flags);
void CloseMipmapBiasWindow(); // the menu was closed
} // namespace ns::menu
