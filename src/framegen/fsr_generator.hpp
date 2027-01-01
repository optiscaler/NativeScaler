#pragma once

#include "framegen/generator.hpp"

namespace ns::framegen
{
// FSR 3.1's frame generation, which is linked into the layer: AMD's source in third_party/fidelityfx-fsr3. One frame between two of the game's.
// It needs nothing but the GPU, so it is what takes over when another one can't run
inline constexpr char kFsrName[] = "FSR FG"; // as OptiScaler's output
inline constexpr GeneratorOption fsr_options[] = { // with OptiScaler's keys
    { "DebugView", "Debug View",
      "Enable FSR3.1-FG Debug view\n\n"
      "Top left: Game Motion Vectors\n"
      "Top middle: GMV Depth\n"
      "Top right: Optical Flow MV\n"
      "Middle: Interpolated frame only\n"
      "Bottom left: Disocclusion mask\n"
      "Bottom middle: Interpolation source (w/o UI)\n"
      "Bottom right: HUDless resource",
      false, "FrameGen" },
    { "DebugResetLines", "Debug Reset Lines", "Enables drawing of Interpolation skip lines", false, "FSRFG" },
    { "DebugTearLines", "Debug Tear Lines", "Enables drawing of Tear and Interpolation skip lines", false, "FSRFG" },
};
std::string fsr_problem(const DeviceData& device);
std::unique_ptr<Generator> create_fsr_generator(std::shared_ptr<DeviceData> device, const Target& target, std::string& error);
} // namespace ns::framegen
