# FSR 3.1 with frame generation and FSR 2 from AMD's FSR SDK

Versions 3.1.6 and 2.3.4 of the upscaler and 3.1.6 of the frame generation, from
[FidelityFX SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) v2.4.0 (2026-10-28, commit 7539ae8),
`Kits/FidelityFX`: the upscalers, optical flow and frame interpolation, the Vulkan backend and the part of the FidelityFX API it needs, in the SDK's
folders. License: MIT, see `LICENSE.md`. The root `CMakeLists.txt` links them into the layer, with the names of
`src/upscalers/built_in_fsr_names.hpp`. `src/upscalers/built_in_fsr_upscalers.cpp` lists them, `src/upscalers/built_in_fsr.cpp` has the Vulkan functions. They share the backend and need the
same from the device. A program that doesn't ask for a version gets 3.1.6.

The SDK has no build files, only sources for Windows. Line endings were converted to LF, everything else that was
changed is marked `[NativeScaler]` (also around the branches for wave64) or `FFX_IMAGE_FORMAT`:

## Changes to make it work on Linux

- `linux_compat.h`, included before every file: Microsoft's `_s` functions, `_countof`, `ui64`, `__declspec`.
- `ffx_fsr3upscaler.cpp`, `ffx_fsr2.cpp`: `lanczos2()` calls the `abs` for integers with libstdc++ (SDK issue 205, still there in 2.4.0).
- `ffx_internal_types.h`: the opaque context is too small, it holds names and `wchar_t` has 4 bytes here.
- `ffx_message.cpp`: messages were dropped everywhere but on Windows.
- `ffx_provider.h`: a stand-in for the class that loads AMD's driver provider, which isn't in the SDK.
- `ffx_fsr3_resources.h`, `ffx_fsr3upscaler.cpp`, `ffx_vk.cpp`: no includes of files that aren't used or not published.
- `ffx_vk.cpp`: names are converted without `<codecvt>`; shader blobs aren't compressed, so there is no miniz.

## Changes to the frame generation

AMD's swapchain for it isn't here: `src/framegen/fsr_generator.cpp` passes `FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY` and shows the frames with ours.

- `ffx_frameinterpolation.cpp`: the same `lanczos2()`. `ffx_provider_fsr3framegeneration.cpp`: `%ls` for wide strings.
- The flag for jittered motion vectors did nothing: the build files and the shader have other names for the option, and what the shader calls was missing.
  Without it the generated frames were up to 4 dB worse in the test.
- Motion vectors that aren't in the render size may have another size than the display, `motionVectors.description` tells it.
- `ffxDispatchDescFrameGenerationSkipFlag`, ours: the GPU writes to a buffer whether the output is only a copy. It is for 4 frames after a cut that
  the optical flow finds.
- `rw_output` has four components, Vulkan doesn't allow to write three.
- The search of the optical flow has no wave operations (`FFX_OPTICALFLOW_NO_WAVE_OPERATIONS`). AMD's only work for 32 and 64 lanes that have the threads in
  their order. It takes the same time on an RX 9070 XT.
- `ffx_spd.h`: barriers around the counter of the groups (SDK issue 216). Only in the copy for frame generation, the problem was seen on Intel GPUs.
- Errors of pipelines are returned, and everything is freed when a step of the creation fails. Sizes are checked before.
- Like AMD's DX12 version it has a point sampler where the shader says `s_LinearClamp` (SDK issue 153).

## Changes to FSR 2

What was changed in FSR 3.1's files for the same reasons, and:

- `ffx_fsr2.cpp`: `ffxFsr2ContextGenerateReactiveMask` never scheduled its pass, the call was commented out. SDK 1.1.4 has it.
- `ffx_provider_fsr2.cpp`: checks the sizes before anything is allocated, frees everything when a step fails, and returns the
  API's error codes.
- `ffx_fsr2_debug_blit.hlsl` isn't here, nothing uses it.
- FSR 2 ignores `upscaleSize` and always fills the size the context was created with.

## Changes to the Vulkan backend

- The descriptor pool was made for 24 million descriptors, which RADV allocates. It fits the pipelines now.
  It has storage buffers again for the frame interpolation.
- Views of the application's images live for 8 calls of `fpUnregisterResources`, not 4: the frame interpolation calls it twice for each frame, and the GPU
  still used them with three frames on their way.
- 16 bit shaders were used when the GPU supports them, also when the device was created without. The creator says what it
  has enabled with `ffxCreateContextDescEnabledFeaturesVK`, without it they are off.
- Memory types: all requested properties have to match, the first match wins, and types that need a feature are left
  out. GPUs that share the CPU's memory had no match at all.
- `ffxCreateContext` refuses sizes the device has no images for before it allocates anything, and frees everything when a
  later step fails. It leaked before, and went on without the lookup table when only its upload failed.
- Barriers of depth/stencil images name both aspects, views of array images one layer. The scratch memory is aligned.
- The device is kept in the context instead of a global. The older backend description (type 3) works, it has the same
  layout and is what fsr4-vk takes.

## Shaders

`generate_shaders.py` compiles the HLSL to the headers in `internal/shaders/spirv` of `upscalers/fsr3` and `framegeneration/fsr3`. They are in the
repository, 3.3 MB for FSR 3.1, 3.2 MB for FSR 2 and 0.6 MB for the frame generation, so that a normal build needs no dxc. Run it after changing a shader.
They were made with dxc 1.10.2611 from [Microsoft's releases](https://github.com/microsoft/DirectXShaderCompiler/releases); the same version gives the same files.

The options are those of SDK 1.1.4's build files, except:

- Every storage image but the output has its format (`FFX_IMAGE_FORMAT` in the `*_callbacks_hlsl.h`), so the device doesn't need `shaderStorageImageReadWithoutFormat`. dxc would guess from the HLSL type, which is wrong.
- `FFX_SPD_NO_WAVE_OPERATIONS`: dxc makes quad operations in compute shaders depend on `computeDerivativeGroupLinear`.
- No wave64 variants. AMD's Vulkan backend never picks them.
- No 16 bit variants of three FSR 2 passes that came out the same as without, see `ffx_fsr2_shaderblobs.cpp`.

They need Vulkan 1.1, `shaderStorageImageExtendedFormats` and `shaderStorageImageWriteWithoutFormat`; the 16 bit ones
`shaderFloat16` and `shaderInt16`, and the frame generation `shaderStorageImageReadWithoutFormat`. It has no 16 bit ones, AMD's code never picks them.

## Updating

Copy the same files from the new SDK, look at its diff to 2.4.0 for new resources (their formats are in
`ffx_fsr3upscaler.cpp`, `ffx_fsr2.cpp`, `ffx_frameinterpolation.cpp` and `ffx_opticalflow.cpp`), apply the marked changes, run the generator, and test with
`testapp --dlss`, also with frame generation.
