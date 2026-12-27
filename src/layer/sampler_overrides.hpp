#pragma once

#include "layer/vk_dispatch.hpp"

// The mipmap bias and anisotropic filtering overrides of OptiScaler's Sampler_Overrides.h, which only has them for D3D. A sampler
// can't be changed anymore, so a new setting is for the ones the game creates from then on.
namespace ns::sampler_overrides
{
void apply_config(); // after the settings may have changed

void apply(const DeviceData& device, VkSamplerCreateInfo& info); // of the game's, on any thread

bool has_anisotropy(const VkDeviceCreateInfo& info); // whether the device is created with samplerAnisotropy

// For the menu: lowest and highest bias of the samplers the override is for, as they were created
struct MipBias
{
    float lowest = 100.0f, highest = -100.0f; // so far there was none
};
MipBias last_mip_bias();
void reset_last_mip_bias();
} // namespace ns::sampler_overrides
