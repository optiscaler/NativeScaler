# Frame generation with DLSSG's API

A library that generates frames for NativeScaler exports the same functions as NVIDIA's `libnvidia-ngx-dlssg.so` for Linux. OptiScaler uses the same
API on Windows for replacements of `nvngx_dlssg.dll`, so a mod can keep most of its Vulkan code.

Put the library into `OptiScaler/custom/<name>/dlssg/` next to the game's executable, or `~/.local/lib/nativescaler/custom/<name>/dlssg/` for all games.
It then is in the menu as **FG Nvngx Replacement**. NativeScaler opens it directly, NVIDIA's driver and its signature check aren't involved.

Checked with `libnvidia-ngx-dlssg.so.310.9.16`: its code, and calls with an imitated NVIDIA driver. Nobody has looked at its images on an NVIDIA GPU for
this. What is marked **(NativeScaler)** is a choice made here, NVIDIA's library doesn't say.

`tests/fake_dlssg.cpp` is a small library that does all of this. It is GPL-3.0 like NativeScaler.

## The library

- The file is `libnvidia-ngx-dlssg.so`, also with a version behind it. With another name it has to end in `.so`, and the first one that has the functions below is taken.
- Link it with `-Wl,-Bsymbolic` and hide everything else (`-fvisibility=hidden`). Games with DLSS can export functions with the same names, and your
  own calls would go there.
- It is opened with `RTLD_NOW | RTLD_LOCAL` and never closed.
- Needs of the Vulkan device go into `vulkan_requirements.ini` next to it, see [README.md](README.md#vulkan-features-for-a-custom-upscaler).
- It can export `OptiPluginInit` for a tab and settings. A plugin can also be the provider itself: `RegisterProvider` with `OptiProvider_Dlssg`. It can't ask for Vulkan
  features then, the device has those that fsr4-vk needs. Use the folder when you need others.

## Functions

NVIDIA's headers are in [NVIDIA/DLSS](https://github.com/NVIDIA/DLSS/tree/main/include). **Define `NGX_SNIPPET_BUILD` before `nvsdk_ngx_vk.h`**: without it the header has the
`Init` functions that games call, with other arguments under the same names.

```cpp
#define NGX_SNIPPET_BUILD
#include <vulkan/vulkan.h> // first, the next one needs it
#include <nvsdk_ngx_vk.h>
#include <nvsdk_ngx_defs_dlssg.h>
// extern "C", visibility("default")

// Required
NVSDK_NGX_Result NVSDK_NGX_VULKAN_Init_Ext2(unsigned long long appId, const wchar_t* dataPath, VkInstance, VkPhysicalDevice, VkDevice,
    PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr, NVSDK_NGX_Version, const NVSDK_NGX_Parameter* params);
NVSDK_NGX_Result NVSDK_NGX_VULKAN_CreateFeature1(VkDevice, VkCommandBuffer, NVSDK_NGX_Feature, const NVSDK_NGX_Parameter*, NVSDK_NGX_Handle**);
NVSDK_NGX_Result NVSDK_NGX_VULKAN_EvaluateFeature(VkCommandBuffer, const NVSDK_NGX_Handle*, const NVSDK_NGX_Parameter*, PFN_NVSDK_NGX_ProgressCallback);
NVSDK_NGX_Result NVSDK_NGX_VULKAN_ReleaseFeature(NVSDK_NGX_Handle*);
NVSDK_NGX_Result NVSDK_NGX_VULKAN_PopulateParameters_Impl(NVSDK_NGX_Parameter*); // not in the headers
NVSDK_NGX_Result NVSDK_NGX_VULKAN_Shutdown1(VkDevice);

// Used when the one above isn't there
NVSDK_NGX_Result NVSDK_NGX_VULKAN_Init_Ext(unsigned long long appId, const wchar_t* dataPath, VkInstance, VkPhysicalDevice, VkDevice,
    NVSDK_NGX_Version, const NVSDK_NGX_Parameter* params);
NVSDK_NGX_Result NVSDK_NGX_VULKAN_CreateFeature(VkCommandBuffer, NVSDK_NGX_Feature, const NVSDK_NGX_Parameter*, NVSDK_NGX_Handle**);
NVSDK_NGX_Result NVSDK_NGX_VULKAN_Shutdown(void);

// Not called by NativeScaler. NVIDIA's library has them, its driver needs the last four
NVSDK_NGX_Result NVSDK_NGX_VULKAN_Init(unsigned long long, const wchar_t*, VkInstance, VkPhysicalDevice, VkDevice, NVSDK_NGX_Version); // NVIDIA's always fails
NVSDK_NGX_Result NVSDK_NGX_VULKAN_GetScratchBufferSize(NVSDK_NGX_Feature, const NVSDK_NGX_Parameter*, size_t*);
NVSDK_NGX_Result NVSDK_NGX_VULKAN_GetFeatureRequirements(VkInstance, VkPhysicalDevice, const NVSDK_NGX_FeatureDiscoveryInfo*, NVSDK_NGX_FeatureRequirement*);
unsigned NVSDK_NGX_GetSnippetVersion(void); // major << 16 | minor << 8 | patch
unsigned NVSDK_NGX_GetAPIVersion(void);     // 0x13
unsigned long long NVSDK_NGX_GetApplicationId(void); // 0xE658703
unsigned NVSDK_NGX_GetGPUArchitecture(void);         // 0x190
```

- Normal C calling convention. `wchar_t` has 4 bytes, on Windows it has 2.
- `dataPath` is the folder of the library, with `/` at the end. From a plugin it is `./`. `appId` is always the same number.
- The last argument of `Init_Ext2` is a parameter object, not `NVSDK_NGX_FeatureCommonInfo`. It is only valid during the call and can have `Log.Callback` (`void*`).
- The result is `NVSDK_NGX_Result_Success` (1), or an error `0xBADxxxxx`.
- **The handle points to two `uint32_t`: an id of yours, and the feature, 11** (`NVSDK_NGX_Feature_FrameGeneration`). NVIDIA's driver reads the second one. More of your own may follow.
- `NVSDK_NGX_Parameter` is called through its vtable. GCC and Clang get the order right from the header. Vtables written by hand for Windows have another order and
  don't work.
- `Get` converts between all number types and returns an error for what isn't there, without touching the output. NVIDIA's own helpers set numbers as another type than its library reads.

## Calls

| When | Call | Thread |
|---|---|---|
| The library is opened | `OptiPluginInit` if there is one, `PopulateParameters_Impl` | one of NativeScaler's, the game goes on |
| Once for a device | `Init_Ext2`, then `PopulateParameters_Impl` again | the same |
| First frame, and after a change of size, format or HDR | `CreateFeature1` | the one that presents, **the game waits**: do slow work in `Init_Ext2` |
| Every frame of the game | `EvaluateFeature` once for each generated frame, in the same command buffer | the one that presents |
| After such a change, or when another one is selected | `ReleaseFeature`, the GPU is through with it | any |
| The device goes | `ReleaseFeature`, `Shutdown1` | the one that is in `vkDestroyDevice` |

- The `NVSDK_NGX_` functions of one library never run at the same time. A tab from `OptiPluginInit` is drawn on the thread that presents, also during any of them: use a mutex for
  what they share.
- A new swapchain with the same size, format and colour space keeps the feature.
- **Up to 3 of the game's frames can be recorded or on the GPU at once**, each with all of its evaluates. You get no fence, so keep 4 of everything you change for each frame, such as
  descriptor sets, times the generated frames.
- `Init_Ext2` can come again, for the same or another device. `Shutdown1` can come after a failed `Init_Ext2`.
- Don't look up Vulkan functions in `ReleaseFeature` and `Shutdown1`, don't create or destroy an instance there, and don't wait for a thread that does: in `vkDestroyDevice` the
  Vulkan loader holds its lock.
- Use the instance and device you get. Ask for the GPU's properties, memory and extensions in `Init_Ext2`, on its thread: on your own threads you can get the GPU
  that NativeScaler shows the game.
- The functions for instance and device are those of `libvulkan.so.1`, and the handles are valid there.
- Record into the command buffer, don't submit, end or reset it. It is from a queue with compute, usually the graphics queue. What is bound needn't be restored.

`PopulateParameters_Impl` tells what the library can do:

| Name | Type | |
|---|---|---|
| `DLSSG.MultiFrameCountMax` | unsigned | generated frames for each of the game's: 1 is 2X, 5 is 6X. 1 when it is missing, more than 5 isn't used |
| `FrameGeneration.Available` | int | 0: it can't run here. Asked before and after `Init_Ext2`. Fine when it is missing, NVIDIA's library doesn't set it |

OptiScaler only asks before `Init`, so give the right numbers there already.

## Create

| Name | Type | |
|---|---|---|
| `DLSSG.Width`, `DLSSG.Height`, and the same as `Width`, `Height` | unsigned | size of the game's image and the output |
| `DLSSG.BackbufferFormat` | unsigned | `VkFormat` of both, never an sRGB one |
| `CreationNodeMask`, `VisibilityNodeMask` | unsigned | 1 |

## Evaluate

`DLSSG.MultiFrameIndex` counts from 1 to `DLSSG.MultiFrameCount`. The frame is for the time `index / (count + 1)` between the game's last frame (0) and this one (1). All
inputs are the same for the whole set. Keep a copy of what you need of them for the next set, the images are used again.

Images are pointers to `NVSDK_NGX_Resource_VK` (`void*`), valid during the call. `Width` and `Height` in them are those of the whole image, the part in use is in
the `Subrect` parameters. All four 0 or missing means the whole image.

| Name | Layout | Usage | |
|---|---|---|---|
| `DLSSG.Backbuffer` | `SHADER_READ_ONLY_OPTIMAL` | sampled, transfer source | the game's new frame with its HUD |
| `DLSSG.Depth` | `SHADER_READ_ONLY_OPTIMAL` | sampled, storage, transfer source | `R32_SFLOAT`, raw depth |
| `DLSSG.MVecs` | `SHADER_READ_ONLY_OPTIMAL` | sampled, storage, transfer source | `R16G16_SFLOAT` |
| `DLSSG.OutputInterpolated` | `GENERAL` | storage, sampled, transfer both ways | write the generated frame here, alpha too |
| `DLSSG.HUDLess`, `UI`, `UIAlpha`, `BidirectionalDistortionField`, `OutputReal` | | | null for now. Names as `DLSSG.UI` |

**The layouts are (NativeScaler)**, they are what RTX Remix gives NVIDIA's library. OptiScaler on Windows has depth, motion vectors and HUDLess in
`TRANSFER_DST_OPTIMAL`. Both put the one in use into **`OptiScaler.DLSSG.InputLayout`** (unsigned, a `VkImageLayout`). Code for both reads that, and takes
`TRANSFER_DST_OPTIMAL` when it is missing. Leave every image in the layout it had. Everything before is finished and visible to you. What you write in one evaluate and read in a
later one needs a barrier of yours, and never start a barrier from `UNDEFINED` on an image you read.

| Name | Type | |
|---|---|---|
| `DLSSG.MultiFrameCount`, `DLSSG.MultiFrameIndex` | unsigned | see above. The user can change the count at any time, so it can differ from one set to the next, up to your maximum |
| `DLSSG.BackbufferFrameID` | unsigned long long | counts the game's frames. It can skip some, and starts again at a low number with a new swapchain, `DLSSG.Reset` is 1 then |
| `DLSSG.Reset` | unsigned | 1: nothing connects this frame to the last one. Nothing of the set is shown, but it is the start for the next one |
| `DLSSG.MvecScaleX`, `Y` | float | **vector times this is in pixels of the used part of `MVecs`**, x to the right and y down, **to where the pixel was in the last frame**. Can be negative. The comment in NVIDIA's header, "values in [-1,1]", is wrong: its library divides by the size itself |
| `DLSSG.MvecDilated` | unsigned | 1 when the motion vectors have the size of the output and depth is smaller |
| `DLSSG.MvecJittered` | unsigned | 1 when they contain the jitter |
| `DLSSG.CameraMotionIncluded` | unsigned | 1 |
| `DLSSG.DepthInverted` | unsigned | 1: near is 1 |
| `DLSSG.JitterOffsetX`, `Y` | float | in pixels of the render size, as DLSS gets it. **(NativeScaler)**, and as OptiScaler. NVIDIA's header says clip space, its library doesn't use it |
| `DLSSG.ColorBuffersHDR` | unsigned | 1: the image is HDR10 (PQ), or scRGB when the format is `R16G16B16A16_SFLOAT` |
| `DLSSG.CameraNear`, `CameraFar`, `CameraFOV` | float | near is the smaller one, FOV is vertical in radians. **0 when unknown, which is usual**: DLSS doesn't get them. Far is infinite when the game has no far plane |
| `DLSSG.CameraAspectRatio` | float | width / height |
| `DLSSG.CameraViewToClip`, `ClipToCameraView` | `void*` | `float[4][4]`, row-major for row vectors, without jitter. All 0 when unknown |
| `DLSSG.ClipToPrevClip`, `PrevClipToClip`, `ClipToLensClip` | `void*` | the same, always identity for now |
| `DLSSG.CameraPosX` ..., `CameraUpX` ..., `CameraRightX` ..., `CameraFwdX` ... | float | position 0, and fixed axes |
| `DLSSG.OutputDisableInterpolation` | `void*` | `NVSDK_NGX_Resource_VK` with `Type` 1, a buffer of 4 bytes with storage and transfer usage. It is 0. Let the GPU write 1 when it finds a cut, the whole set is then not shown |
| `DLSSG.EnableInterp`, `DLSSG.IsRecording` | unsigned | 1, for mods from Windows |
| `DLSSG.OrthoProjection`, `DLSSG.NotRenderingGameFrames` | unsigned | 0 |

Subrects are `DLSSG.DepthSubrectBaseX`, `BaseY`, `Width` and `Height`, the same with `MVecs`, `InputBackbuffer`, `OutputInterpolated` and the older `Backbuffer`. Images of depth and motion vectors
can be larger than what is used of them, so read these.

For the whole set to be shown all evaluates have to succeed. After an error the game's frame is shown alone, and the menu and log have the code. The rest of the set isn't asked
for, and the next one starts at index 1 with `DLSSG.Reset` 1. **The command buffer is submitted all the same**, also after `CreateFeature1` failed: what you have recorded has to stay
until the GPU is through with it. `CreateFeature1` isn't tried again until the size, format, HDR or selection changes.

NVIDIA's library also takes parameters that aren't here, they are in `nvsdk_ngx_defs_dlssg.h`. Use defaults for what is missing, other programs set less.

## NVIDIA's own library

It is meant to work from such a folder on a GeForce RTX 40 or newer **(untested)**, with this `vulkan_requirements.ini` next to it. Elsewhere the menu says that it can't run.

```ini
[Base]
DeviceExtensions=VK_NVX_binary_import, VK_NVX_image_view_handle, VK_KHR_push_descriptor
Features=VkPhysicalDeviceBufferDeviceAddressFeatures::bufferDeviceAddress
```
