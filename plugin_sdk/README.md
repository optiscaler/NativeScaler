# Plugin SDK

OptiScaler's plugin API for native Linux libraries. `optiscaler_plugin.h` is OptiScaler's file, unchanged (version 3): its
[README](https://github.com/optiscaler/OptiScaler/tree/master/plugin_sdk) describes tabs, widgets, settings and providers, and a plugin's
code for them builds for both. A plugin needs only these headers. Three ways to get in:

| | For | How |
|---|---|---|
| `plugins` folder | plugins of their own | Export `OptiPluginInit`, put the `.so` into `OptiScaler/plugins` next to the game's executable |
| `nativescaler_plugin.h` | libraries that are in the process already, another Vulkan layer for example | `OptiRegisterWithNativeScaler("Name", Init)` after `vkCreateInstance` |
| `custom` folder | upscalers with the FidelityFX API | Put the `.so` into `OptiScaler/custom/<name>/ffx_vk`, it can export `OptiPluginInit` too |
| | frame generation with DLSSG's API | The same with `OptiScaler/custom/<name>/dlssg`, see [DLSSG.md](DLSSG.md) |

The `OptiScaler` folder can be another one, `OptiDllPath` in `[Libraries]`. `plugins` and `custom` in
`~/.local/lib/nativescaler` are for all games; with the same name the game's own goes first.

## Registering yourself

```cpp
#include "nativescaler_plugin.h"

static bool Init(const OptiPluginApi* api, OptiPlugin* plugin) // the same function as OptiPluginInit on Windows
{
    return api->RegisterTab(plugin, "My Plugin", "Tooltip in the sidebar", DrawTab, nullptr);
}

// A Vulkan layer: after its vkCreateInstance has called down the chain
if (!OptiRegisterWithNativeScaler("MyPlugin", Init))
    ...; // NativeScaler isn't there, or Init returned false
```

`Init` runs before the call returns, once per process. The settings are in `[Plugin.MyPlugin]`.

## Different from Windows

- Plugins are `.so` files, `.asi` files are ignored. `InitializeASI` is called when it is exported, `-loadlate` works.
- They are loaded in the game's first `vkCreateInstance`. Don't create a Vulkan instance in `OptiPluginInit`, the Vulkan loader may
  hold its lock.
- An exception in a plugin disables its tab. **A crash isn't caught**, it takes the game with it.
- `RegisterProvider` only takes `OptiProvider_FfxVk` and `OptiProvider_Dlssg`, and returns false for the others. Vulkan upscalers get
  `FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK_V2` as on Windows; when they refuse it, the older type 3 is tried.
- The device has `shaderStorageImageExtendedFormats`, `shaderStorageImageWriteWithoutFormat`, `shaderInt16` and `shaderFloat16` when the
  GPU does. A custom upscaler in a folder can ask for more, see below. One that doesn't gets what fsr4-vk needs, if that is there.
- Line breaks in `SetString` become spaces.
- Build with the oldest glibc you want to support, or against the Steam Runtime.

## Vulkan features for a custom upscaler

The game creates the device long before the upscaler is loaded, so what it needs is in a file next to it,
`custom/<name>/ffx_vk/vulkan_requirements.ini`. In `dlssg` it is the same for frame generation. The library is never loaded to find out.

```ini
[Base]
ApiVersion=1.3
DeviceExtensions=VK_EXT_descriptor_buffer
Features=VkPhysicalDeviceSynchronization2Features::synchronization2
Features=VkPhysicalDeviceDescriptorBufferFeaturesEXT::descriptorBuffer

[FP8 model]
DeviceExtensions=VK_KHR_cooperative_matrix, VK_EXT_shader_float8
Features=VkPhysicalDeviceCooperativeMatrixFeaturesKHR::cooperativeMatrix, VkPhysicalDeviceShaderFloat8FeaturesEXT::shaderFloat8
```

- Each section is a set, and the device gets all of a set or nothing of it. `[Base]` is what the upscaler can't run without: when that isn't
  there, neither are the others, and FSR 2 runs instead. The names of the others are up to you.
- Keys: `ApiVersion`, `InstanceExtensions`, `DeviceExtensions` and `Features`. Lists are separated by commas, and a key can be there several
  times. Something unknown or misspelled turns its set off, the log says what it was. `build/testrequirements FILE` shows how a file is read.
- List every extension you use functions of, also those that are part of a newer Vulkan version by now, and the extensions they depend on.
- Features have the names from the Vulkan headers. Old names of a struct and `VkPhysicalDeviceVulkan12Features` and its siblings work too. A few
  features are only in those: `drawIndirectCount`, `samplerMirrorClampToEdge`, `samplerFilterMinmax`, `descriptorIndexing`, `shaderOutputLayer`,
  `shaderOutputViewportIndex` and `pushDescriptor` may be enabled as their extension instead, and `subgroupBroadcastDynamicId` only works in some games.
- Sets of the selected upscaler go before others that exclude them. If the driver refuses the device, it is created with less.
- The game's queues are all there is.

`sample/` is OptiScaler's sample plugin, for both systems. The build puts it into `build/test_plugins`.

## License

Files with an `SPDX-License-Identifier: MIT` line are under the [MIT License](LICENSE), the sample is GPL-3.0 like OptiScaler.
