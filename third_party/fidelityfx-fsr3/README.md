# FSR 3.1 and FSR 2 from AMD's FSR SDK

Versions 3.1.6 and 2.3.4 of the upscaler, from
[FidelityFX SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) v2.4.0 (2026-10-28, commit 7539ae8),
`Kits/FidelityFX`: the upscalers, the Vulkan backend and the part of the FidelityFX API it needs, in the SDK's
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

## Changes to FSR 2

What was changed in FSR 3.1's files for the same reasons, and:

- `ffx_fsr2.cpp`: `ffxFsr2ContextGenerateReactiveMask` never scheduled its pass, the call was commented out. SDK 1.1.4 has it.
- `ffx_provider_fsr2.cpp`: checks the sizes before anything is allocated, frees everything when a step fails, and returns the
  API's error codes.
- `ffx_fsr2_debug_blit.hlsl` isn't here, nothing uses it.
- FSR 2 ignores `upscaleSize` and always fills the size the context was created with.

## Changes to the Vulkan backend

- The descriptor pool was made for 24 million descriptors, which RADV allocates. It fits the pipelines now.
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

`generate_shaders.py` compiles the HLSL to the headers in `upscalers/fsr3/internal/shaders/spirv`. They are in the
repository, 3.3 MB for FSR 3.1 and 3.2 MB for FSR 2, so that a normal build needs no dxc. Run it after changing a shader.
They were made with dxc 1.10.2611 from [Microsoft's releases](https://github.com/microsoft/DirectXShaderCompiler/releases); the same version gives the same files.

The options are those of SDK 1.1.4's build files, except:

- Every storage image but the output has its format (`FFX_IMAGE_FORMAT` in `ffx_fsr3upscaler_callbacks_hlsl.h` and
  `ffx_fsr2_callbacks_hlsl.h`), so the device doesn't need `shaderStorageImageReadWithoutFormat`. dxc would guess from the HLSL type, which is wrong.
- `FFX_SPD_NO_WAVE_OPERATIONS`: dxc makes quad operations in compute shaders depend on `computeDerivativeGroupLinear`.
- No wave64 variants. AMD's Vulkan backend never picks them.
- No 16 bit variants of three FSR 2 passes that came out the same as without, see `ffx_fsr2_shaderblobs.cpp`.

They need Vulkan 1.1, `shaderStorageImageExtendedFormats` and `shaderStorageImageWriteWithoutFormat`; the 16 bit ones
`shaderFloat16` and `shaderInt16`.

## Updating

Copy the same files from the new SDK, look at its diff to 2.4.0 for new resources (their formats are in
`ffx_fsr3upscaler.cpp` and `ffx_fsr2.cpp`), apply the marked changes, run the generator, and test with `testapp --dlss`.
