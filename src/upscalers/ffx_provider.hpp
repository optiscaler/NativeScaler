#pragma once

// FidelityFX API providers: amd_fidelityfx_upscaler_vk.so (fsr4-vk), FSR 3.1 and 2 which are built into the layer, and custom ones.

#include "upscalers/ffx_provider_api.hpp"

#include <vulkan/vulkan.h>

#include <string>
#include <vector>

namespace ns
{
struct DeviceData;
struct FeatureUser;
}

namespace ns::ffx
{
struct Version
{
    uint64_t id;
    std::string name;
    int major = 0, minor = 0, patch = 0; // from the name, for the menu
};

struct Provider
{
    PfnFfxCreateContext CreateContext = nullptr;
    PfnFfxDestroyContext DestroyContext = nullptr;
    PfnFfxConfigure Configure = nullptr; // optional
    PfnFfxQuery Query = nullptr;
    PfnFfxDispatch Dispatch = nullptr;

    std::string path;
    std::string custom;            // the name of a custom one, empty for ours
    bool backend_v2 = false;       // which FfxCreateBackendVkDesc it is asked with first
    std::vector<Version> versions; // as reported
};

const Provider* fsr4_provider(); // the library, loaded on the first call. Null when there is none or it can't be used
std::string fsr4_problem(const DeviceData& device); // why library_upscalers() is empty and what to do about it, for the menu
const Provider* built_in_provider();
const Provider* provider(); // the library, or ours without it

struct Upscaler
{
    const Provider* provider;
    const Version* version;
};
// What the device can run: of the library, which UpscalerIndex counts in, and of ours
const std::vector<Upscaler>& library_upscalers(const DeviceData& device);
const std::vector<Upscaler>& built_in_upscalers(const DeviceData& device);
const Upscaler* find(const std::vector<Upscaler>& upscalers, int major); // null when there is none

// CUSTOM -----------------------------
// As in OptiScaler: a library in custom/<name>/ffx_vk of one of the opti_folders(), or functions a plugin registered.
// Names ignore the case, and a plugin's goes before a folder's.
struct Custom
{
    Provider provider;
    std::vector<Upscaler> upscalers; // empty when it can't be used
    std::string error;               // why not
};
std::vector<std::string> custom_names();
const Custom* custom(const std::string& name); // loads it on the first call, null when there is none with that name
bool register_custom(const std::string& name, void* (*get_proc)(void* user_data, const char* export_name), void* user_data);
// What the ones with a vulkan_requirements.ini next to the library need from the device. Never loads them: some hook system
// functions, and don't clean up when they are unloaded
std::vector<FeatureUser> custom_requirements();
bool custom_without_requirements(); // whether there are others, which get what fsr4-vk needs
bool is_custom_library(const char* path); // or another library in such a folder

bool available(const DeviceData& device); // whether there is anything the device can run

const char* result_name(ffxReturnCode_t result);
uint32_t surface_format(VkFormat format); // FfxApiSurfaceFormat, 0 when there is no match
} // namespace ns::ffx
