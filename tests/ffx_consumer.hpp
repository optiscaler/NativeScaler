#pragma once

// A program that uses the FidelityFX API on its own, as Alyxcaled does, for the scene of dlss_scene.cpp.

#include "dlss_scene.hpp"

#include <vector>

namespace consumer
{
// --ffx                 dlopen of amd_fidelityfx_upscaler_vk.so by name; =PATH opens that, =handshake asks for the loaded
//                       libnativescaler.so. testapp_linked_* have the library linked and always use that
// --ffx-load=WHEN       instance: after vkCreateInstance (default), device: after vkCreateDevice,
//                       early: library and functions before the instance, handle: only the library before it,
//                       heap: as early, with the functions in memory from malloc
// --ffx-module          through a module that is loaded at that time and calls dlopen and dlsym itself
// --ffx-version=TEXT    the first version whose name has the text, as a version override
// --ffx-states          images in other states than the usual ones
// --ffx-masks           a reactive and a transparency mask
// --ffx-generate-mask   lets the upscaler generate the reactive mask, from a black image without transparency: all of it reacts
// --ffx-no-exposure     neither the auto exposure flag nor an exposure image
// --ffx-color=NUMBER    call the color image this FfxApiSurfaceFormat, for what a provider says to one it can't read
// --ffx-layer-gpu       pass the VkPhysicalDevice that Vulkan layers get
// --fsr4-device         enable what FSR 4 needs, as a program without NativeScaler has to
bool parse(const char* argument);
bool active();
bool fsr4_device();

enum class Stage { BeforeInstance, BeforeDevice, AfterDevice };
void stage(Stage stage);
void add_device_features(std::vector<const char*>& extensions, const void*& next);

const scene::Backend* backend();
int failures(); // of the checks along the way
} // namespace consumer
