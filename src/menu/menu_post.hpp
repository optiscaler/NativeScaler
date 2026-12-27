#pragma once

// The menu's boxes for sharpening, output scaling and the magnifier, from OptiScaler (menu/menu_common.cpp).

#include "upscalers/upscaler.hpp"

namespace ns::menu
{
void RenderActiveImageSettings(const upscaler::Status& currentFeature);
void RenderOutputScalingSettings(const upscaler::Status& currentFeature);
void RenderShaderTimes(const upscaler::Status& currentFeature);
void RenderMagnifierSettings(const upscaler::Status& currentFeature);
void DisableOutputScaling(); // it doesn't work with display resolution motion vectors
} // namespace ns::menu
