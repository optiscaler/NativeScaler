#pragma once

// What games do with NGX besides upscaling, for all the ways the SDK can be linked: shared, static as tests/ngx_stub.cpp,
// and NVIDIA's own static library.

#include "dlss_scene.hpp"

#include <vector>

namespace ngx_checks
{
// --ngx-check           other features, requirements, parameters of every type, shutting down and starting again
// --ngx-dl              open the driver's library as a program without the SDK: names, flags, dlvsym, closing. The functions
//                       have to be NativeScaler's, with --ngx-dl=real those of the library
// --ngx-early           ask for an update and the instance extensions, and open the library, before there is an instance
// --ngx-module          the SDK is in a module that is only loaded after the device was created
// --ngx-extensions      enable what RequiredExtensions lists and the GPU has
// --ngx-init=RESULT     only call Init, which has to return that. In hex
bool parse(const char* argument);
void before_instance();
void add_device_extensions(VkPhysicalDevice gpu, std::vector<const char*>& extensions);
// False when there is nothing left to do for the program
bool run(const scene::Context& context);
int failures();
} // namespace ngx_checks
