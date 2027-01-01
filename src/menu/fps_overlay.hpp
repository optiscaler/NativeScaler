#pragma once

// The FPS overlay and its part of the menu, from OptiScaler (menu/menu_common.cpp), names kept so code can move between
// the projects.

#include "menu/menu_widgets.hpp"
#include "upscalers/upscaler.hpp"

namespace ns::fps_overlay
{
struct Context
{
    double now;                                 // milliseconds
    RingBuffer<float, plotWidth>* frameTimes;    // of every present, generated frames too, milliseconds
    RingBuffer<float, plotWidth>* gameFrameTimes; // only of the game's
    RingBuffer<float, plotWidth>* upscalerTimes; // GPU time of the same presents, 0 without an upscaler
    const upscaler::Status* feature;            // null when no upscaler is running
    float splashHeight;                         // 0 when the splash message isn't shown
};

// Takes the hotkeys pressed since the last present. Returns whether the overlay is on.
bool HandleShortcuts();

// Between frames: loads the font when its settings changed
void UpdateOverlayFont();
void Shutdown(); // the font went with the ImGui context

// " +1" for each upscaler that runs next to the shown one, empty with a single upscaler
std::string ExtraUpscalers(const std::vector<upscaler::Instance>& upscalers);

void RenderPerformanceOverlay(const Context& ctx);
void RenderFpsOverlaySettings();
} // namespace ns::fps_overlay
