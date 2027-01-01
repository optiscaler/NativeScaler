# Injecting into native Linux games

What was learned getting a menu with working input into Baldur's Gate 3 (native build, December 2026), for anyone doing the
same in another game or project. Everything here was seen working unless it is marked
**(untested)**. The code it refers to is in `src/`, and small enough to copy.

## Short version

1. Get in as a **Vulkan implicit layer**, enabled by an environment variable. No `LD_PRELOAD`, no files in the game folder.
2. Draw inside `vkQueuePresentKHR`, on the image that is about to be presented.
3. Hook everything that isn't Vulkan by **patching the relocation slots (GOT) of the module that imports it**, from
   inside the layer. No code patching, no trampolines.
4. Test with a small fake game first, then in the game's Steam runtime, then in the game.

## Look at the game first

Five minutes with `readelf` decide which hooks are possible:

```sh
readelf -dW game | grep -E 'NEEDED|RUNPATH|FLAGS|BIND_NOW'     # what it links, and whether it is bound at start
readelf --dyn-syms -W game | grep UND | grep -E 'SDL_|dlopen|dlsym|NGX|ffx'   # what it imports, so what can be hooked
readelf -lW game | grep RELRO; readelf -SW game | grep got     # is .got.plt inside RELRO?
strings -n 6 game | grep -iE 'libvulkan|VK_KHR_.*surface|libnvidia-ngx|fsr|dlss'
grep -oE '/[^ ]+\.so[^ ]*' /proc/PID/maps | sort -u            # what is really loaded, once it runs
```

An imported function (`UND`) can be hooked with a slot. A statically linked one can't: that needs pattern scanning and
code patching. The import list also shows what *not* to bother with: BG3 imports no `SDL_GetKeyboardState`,
`SDL_GetMouseState` or relative mouse functions, so five SDL hooks were enough.

## The Vulkan layer

- Manifest in `~/.local/share/vulkan/implicit_layer.d` with an absolute `library_path`, `enable_environment` and
  `disable_environment` (required for implicit layers). `enable_environment` compares the value: `NATIVESCALER=1`
  loads it, `NATIVESCALER=0` doesn't.
- Games that `dlopen` libvulkan themselves (BG3) get the layer all the same, the loader does the work.
- Export only `vkNegotiateLoaderLayerInterfaceVersion`. Use a version script, hidden visibility, `-Bsymbolic` and
  `-static-libstdc++ -static-libgcc`, so nothing clashes with the game's libraries.
- **Link with `-Wl,-z,nodelete`.** The loader dlcloses layers together with the last instance, and engines like to create
  and destroy a probe instance. Any slot patched by then would point into unmapped memory.
- `vkGetDeviceProcAddr` has to return null when the next layer does. Otherwise functions of extensions the game never
  enabled seem to exist.
- Command buffers the layer allocates itself bypass the loader's trampoline: call `pfnSetDeviceLoaderData`
  (`VK_LOADER_DATA_CALLBACK` in the `VkDeviceCreateInfo` chain) on each one. That includes the ones a library allocates
  for you, such as ImGui's backend.
- Queues share the device's dispatch key (the first pointer in the handle), so `vkQueuePresentKHR` finds its device.

## Drawing at present

- Add `COLOR_ATTACHMENT` to `imageUsage` in `vkCreateSwapchainKHR`. Every surface has to support it, games don't always
  ask for it.
- Images arrive in `PRESENT_SRC_KHR`: use a render pass with `LOAD` and `PRESENT_SRC_KHR` as both initial and final layout.
  A classic render pass needs no extension or feature from the game's device.
- Wait on the game's present semaphores in your submit, signal your own, present with yours. Keep one semaphore **per
  swapchain image**, not per frame: it is only free again once that image was reacquired. Fences and command buffers
  go per frame.
- Don't destroy semaphores with the swapchain, a present may still wait on them. We keep them until the device goes.
- **Never call `vkDeviceWaitIdle`.** It needs all queues of the device externally synchronized, and the game's other
  threads are submitting. In present only the presenting queue is yours: use your fences or `vkQueueWaitIdle` on it.
  ImGui's backend calls it, so its function loader gets a replacement (`overlay.cpp`).
- ImGui works in sRGB-encoded values. `_SRGB`, HDR10 and scRGB swapchains need another fragment shader
  (`src/menu/ui.frag`; sRGB tested, HDR **untested**).
- **The presenting queue may not be able to draw.** BeamNG.drive presents from a compute queue, on a thread of its own. Draw on the game's
  graphics queue then: the presenting queue gives the image away (a queue family ownership transfer, unless the swapchain is shared), the
  graphics queue draws, and the presenting queue takes it back, with a semaphore between each. The game doesn't know about this
  use of its queue, so `vkQueueSubmit` and everything else that needs the queue for itself is hooked and takes a lock. Wait for that lock
  only for a short time and skip the frame otherwise: the game may hold it in `vkQueueWaitIdle`, waiting for the thread that presents.
  Works in BeamNG.drive, and with `testapp --present-compute`.
- When there is nothing to draw, pass the present through untouched.
- Reading the image needs `TRANSFER_SRC`: add it only when the surface's `supportedUsageFlags` have it, and wait for the game's semaphores at
  the transfer stage too.
- Copy an `_SRGB` image into a `_UNORM` one, the bits stay the same. In HDR the copy is already encoded and must skip the conversion in
  `ui.frag`. Tested with an SDR swapchain treated as HDR, a real HDR surface is **(untested)**.
- ImGui belongs to the presenting thread. Whatever other threads want to show goes through a queue with a lock, and its time starts when
  it is first drawn: problems found at `vkCreateInstance` are long over before the first present.

## Present mode and frame limit

`src/layer/present_mode.cpp`, `src/layer/frame_limit.cpp`.

- A present mode can only change with a new swapchain. Return `SUBOPTIMAL` from the present, now and then `OUT_OF_DATE`, and never touch
  acquire. Set `pResults` as well.
- With `VkSwapchainPresentModesCreateInfoKHR` the list and the mode of every present have to be rewritten too. Copy the chain up to that
  struct, the game's may be in read-only memory.
- Sleep after the driver's present, to an absolute time, without a lock. 0.2 ms of spinning was enough.
- `VK_EXT_headless_surface` tests presenting without a window or a compositor's limit. Mesa's only has FIFO and Mailbox.

## Hooking imports through the GOT

`src/hooks/got_hook.cpp`, about 150 lines, x86_64 and aarch64 (aarch64 **untested**). `dl_iterate_phdr` over the loaded modules,
walk `DT_JMPREL` and `DT_RELA`, and overwrite the slots whose symbol name matches.

- **Get the original with `dlsym(RTLD_DEFAULT, name)`, not from the slot.** With lazy binding the slot still points to a
  PLT stub until the first call. The global scope also keeps preloaded interposers in the chain. It doesn't find
  symbols of a library the game opened with `RTLD_LOCAL`.
- Handle `JUMP_SLOT`, `GLOB_DAT` and absolute 64-bit relocations (function pointers in tables).
- RELRO: slots inside `PT_GNU_RELRO` need `mprotect` to writable and back. With partial RELRO `.got.plt` is writable
  as it is (BG3). Both are tested, `testapp_lazy` and `testapp_now`.
- glibc relocates the pointers in the dynamic section in place, but not for the vDSO: add the base when the value is
  below it.
- Skip your own module, or your calls to the original come back to you.
- Write slots atomically, other threads are calling through them.
- Only modules loaded so far are patched. We patch at `vkCreateSwapchainKHR`, when the window library is certainly there,
  and again at every swapchain. For modules loaded later see "Following dlopen".
- Anything the game calls *before* it creates its Vulkan instance is out of a layer's reach.

## Following dlopen

`src/hooks/dl_hooks.cpp`, with the libraries' descriptions in `ffx_hooks.cpp` and `ngx.cpp`. A program that opens `amd_fidelityfx_upscaler_vk.so` gets the handle of our library instead, and its `dlsym` then
finds our exports. Tested with the fake game only, lazily and fully bound, also with Steam's `gameoverlayrenderer.so` preloaded
(outside of Steam).

- Hook `dlopen` **and** `dlsym` in every module that imports them, not only in the game: SDL and engines call them for it.
- **Jump to the original, don't call it.** `dlopen` and `dlsym` look at their return address: it decides whose RUNPATH and `$ORIGIN`
  are used and what `RTLD_NEXT` means. With a plain call that is our library. Tried it: a module no longer found
  the library in its own RUNPATH, and `RTLD_NEXT` no longer gave the next one. `[[gnu::musttail]]` (GCC 15, Clang) makes it a jump. Steam's
  overlay does the same in its wrappers.
- After a jump nothing of ours runs, so what `dlopen` has just loaded can't be patched right away. The next `dlsym` does it, which
  is what a program calls to do anything with a new module. We also look at every present and in the hooked Vulkan
  calls. A `dlopen` from a constructor of the new module is missed **(untested)**.
- `dl_iterate_phdr` reports counters of loads and unloads. Comparing them costs about 20 ns, so it can be done at every `dlsym`.
  Forgetting everything at an unload was too slow (0.8 ms for a `dlopen` and `dlclose` pair, now 0.08, without us 0.05): remember
  the modules, and check one patched slot in case the same module was loaded again at the same address.
- **Don't wait for a lock in these hooks**, a constructor may call them with the dynamic linker's lock held. Skip the search.
- Don't patch the module the original is in (an interposer's call would come back), nor your own provider, which has the
  very name you redirect. Your own `dlopen` calls are safe because your own module is never patched.
- **Another thread may be in `dlopen` while you patch.** `dl_iterate_phdr` shows a module before it is relocated. With lazy binding the dynamic linker
  then adds the module's base to what is in each slot, your address included, and the next call through it crashes. Until then the slots have small
  addresses from when it was linked (0 without a PLT): leave such a module for the next search. It crashed in one of four starts with a library
  that loads on a thread of its own.
- Return `dlopen(own path, RTLD_NOLOAD)`: a reference of its own, so the program's `dlclose` is harmless.
- Match your own library by its bare name only. The Vulkan loader opens the layer by its path again for every instance,
  which first looked like a program asking for us.
- **Library loaded before the layer:** look before you load your own provider, the names are the same. A handle from then is
  caught in `dlsym`. For functions already looked up, the writable data of all modules is searched for their addresses,
  which finds pointers in static storage. Pointers on the heap aren't found, the program then goes on without us.
- **Linked library:** patch the imports like NGX's. `dlsym(RTLD_DEFAULT)` doesn't have the original when the importing module was
  opened with `RTLD_LOCAL`, so don't make the patch depend on it.
- A program that knows us can call `dlopen("libnativescaler.so", RTLD_NOLOAD)`. It finds the layer by its `DT_SONAME`, although the
  loader opened it by path and with `RTLD_LOCAL`.
- An unknown context must never be handed to a library, it would crash. Keep track of who created which.

## Taking over DLSS (NGX)

`src/inputs/ngx.cpp`. Works in BG3, and in the fake game, which makes the same calls.

- Hook the `NVSDK_NGX_VULKAN_*` imports. The `NVSDK_NGX_Parameter_*` ones can stay: they only call through the vtable of
  the object they get, which is ours.
- The parameter object is ABI. Games call its vtable directly, so the functions have to be in the order of NVIDIA's header
  (Set: ull, float, double, uint, int, D3D11, D3D12, void*; Get: the same; Reset), without a virtual destructor.
  `static_assert` can't check it, the fake game does by calling slots 11 and 12.
- Numbers are converted between types: set as float, read as int.
- `vkCreateInstance` is early enough for hooking. `RequiredExtensions` may be called before it and then gets the real
  answer, which does no harm.
- NGX and fsr4-vk agree on image layouts: inputs in SHADER_READ_ONLY_OPTIMAL, output in GENERAL. No barriers needed.
- **A layer gets another `VkPhysicalDevice` than the game.** The loader unwraps it on the way down. Libraries that link
  libvulkan themselves (fsr4-vk) need the game's handle, or the loader aborts with "Invalid physicalDevice". NGX's
  `Init` receives it. `VkDevice` and `VkCommandBuffer` are the same on both sides.
- A layer that needs the application's handle can ask libvulkan's own `vkEnumeratePhysicalDevices` with the instance, which is the
  same on both sides, and compare the `deviceUUID`. Not from inside `vkCreateInstance` or `vkCreateDevice`.
- Calls of such a library go through the whole layer chain, ours included. That is used to skip `vkDeviceWaitIdle` when it
  destroys a context, see "never call" above: contexts are kept until the GPU is through with them instead.
- Don't count presents for that. A VR game may never present, and its mirror window may present faster than the headset's
  frames. Each dispatch ends with `vkCmdSetEvent`, and the host asks for the event. A timestamp query would do as well,
  but reading one whose reset hasn't run yet gives an old or undefined value. Free from every call that comes by.
- fsr4-vk's library has the soname `amd_fidelityfx_upscaler_vk.so`: once it is loaded, a game that opens that name without a path
  gets it, whatever path it was loaded from **(untested)**.
- With several providers, keep the one a context came from next to it. Contexts wait for their release while another provider
  already runs, and a context given to the wrong `ffxDestroyContext` crashes.
- Exceptions from another library: a layer with a static libgcc aborts in `_Unwind_SetGR` when it catches one that was thrown with the
  shared libgcc, until it has thrown and caught one itself. See `Call` in `plugins.cpp`.
- Never let a size through unchecked: RADV creates images above `maxImageDimension2D` and fills VRAM, then RAM, until the PC
  dies. Don't test such failures with real allocations.
- Never create or destroy a context while presenting waits for the same lock. Creating one takes 70 to 130 ms.

Games that link NGX statically:

- The static SDK opens `libnvidia-ngx.so.1` and keeps the handle and functions for good. Export the driver library's functions, their
  parameters differ from the SDK's.
- `Shutdown1` has a second parameter, the number of devices left. Without writing it the SDK's state is wrong.
- A driver library that was opened before us may be older than the SDK: answer for functions it lacks too, and clear `dlerror`.
- Never answer `RTLD_DEFAULT` for these names, a global one is the SDK's with other parameters.

## Shaders between the upscaler and the game

`src/upscalers/post_process.cpp`.

- Don't keep image views of the game's images: it may destroy one, and a new image can get the same handle.
- Know what a provider really writes. fsr4-vk treats every output it doesn't know as RGBA16F, and an RGBA8 image then hangs the
  GPU. The validation layer sees it (`VUID-VkImageViewCreateInfo-image-12397`), so test a new format with it and look before
  the next run.
- Timestamps: until the GPU gets to the reset, a reused query still returns its previous result. Compare the start with the previous one, and
  don't read the last two frames, they may not be submitted yet.
- There is no way to ask an image for its usage flags. The passes need only what the upscaler needs too: storage for the output,
  sampled for motion and depth. Anything else goes through images of our own.

## Adding device features

`src/layer/device_features.cpp`. FSR 4 needs descriptor buffers, synchronization2, buffer addresses and more. What we need ourselves is there as
text, in the format custom upscalers have in `vulkan_requirements.ini` (`plugin_sdk/README.md`).

- Raise `apiVersion` to 1.3 in `vkCreateInstance` instead of adding a dozen promoted extensions.
- A feature must be in one struct only: if the game passes `VkPhysicalDeviceVulkan12Features`, the separate structs of 1.2
  aren't allowed next to it. Edit the struct the game has, add ours otherwise.
- The game's structs may be in read-only memory. `spoofing.cpp` copies the chain first, up to the first struct of a size it doesn't know.
  Behind that one they are edited in place and put back after the call, which would still crash with read-only ones **(not seen)**.
- If creation fails, try again with the game's own info, and reset `pLayerInfo` first: the layers below advanced it.
- `VK_EXT_buffer_device_address` and `VK_AMD_shader_fragment_mask` exclude what we need. FSR 4 is off then. The first is in NGX's fixed list of
  required extensions, so games enable it without a use for it: it is dropped when its feature isn't enabled.
- FSR 3.1 only adds `shaderStorageImageExtendedFormats`, `shaderStorageImageWriteWithoutFormat` and, on Vulkan 1.2, 16 bit types.
- When the creation fails, it is tried without the custom upscalers that aren't selected, without the selected one, without FSR 4, and with
  the game's own info at last. `build/testcustom` goes through these.
- Never load an upscaler to ask what it needs: some hook system functions and leave the hooks behind when they are unloaded.
- Extensions like `VK_KHR_draw_indirect_count` have no feature struct, but `VkPhysicalDeviceVulkan12Features` has a member for them. When the
  game passes that struct, the member must be on if the extension is.
- The layers below can't be asked for instance extensions in `vkCreateInstance`. The loader can: its `vkEnumerateInstanceExtensionProperties`
  works from inside, tried with loader 1.4 only.
- Nobody can ask Vulkan what a device was created with, only what the GPU supports. A library that uses optional features has to
  be told: AMD's backend took 16 bit types for enabled because the GPU has them.

## A swapchain of our own

Frame generation, `src/framegen/swapchain.cpp`. Works in BeamNG.drive, and in the fake game, on RADV and Hyprland.

- The game gets a made up handle and images of ours, and the driver's swapchain belongs to a thread of ours. So it can be created again at any time, with
  another present mode or more images, without the game.
- Every function that takes a swapchain has to be hooked then. Leave the game its own swapchain when it enables an extension with more of them.
- Presenting needs a queue the game doesn't use: raise the count in `vkCreateDevice`, at best of a family without graphics. What is on the game's queue
  waits for its next frame. Queues you get yourself need `pfnSetDeviceLoaderData`, and `vkDeviceWaitIdle` needs a lock for them.
- Copy the game's image on the queue it presents from and give it back when that is done. Queue family ownership is then no problem, our own images
  are shared.
- Depth and motion vectors are overwritten by the next frame, copy them at the upscaler's call. With a shader: nobody knows whether the game's images can be
  copied, but they can be sampled.
- The game may have submitted the next frame before it presents this one, BeamNG.drive does now and then. Remember which batch of `vkQueueSubmit` a command buffer
  is in and which one signals each semaphore: what belongs to a present was submitted before the semaphores it waits for. For games that record in
  secondary command buffers it is a guess **(untested)**.
- **The game may never destroy its swapchain.** BeamNG.drive closes its window and then destroys the device. Don't destroy the driver's swapchain for it
  then: the connection to the compositor is gone, and Mesa crashes.
- **The loader holds its lock during `vkDestroyDevice`**, and `vkGetInstanceProcAddr` needs it. Waiting there for a thread that is starting a generator is
  a deadlock. Wait when the last swapchain goes.
- **Draw the menu after the generation**, once and then on all frames. ImGui's backend needs as many vertex buffers as there are drawings.
- Count a frame from when the GPU is done with it, not from the present call: with a busy GPU that is 20 to 30 ms later.
- Let the game get two frames ahead. When it waits for the last one to be shown, the frame time grows by the time we hold it back, and that grows with
  the frame time.
- Note the time the GPU is done on a thread that does nothing else. The one that presents may be waiting for an image of the driver, and uneven times
  planned from that made it wait again: the game got three frames at once and then none for 50 ms.
- Two images more than are needed: a compositor that draws returns them only when its own work is through, which waits behind the game's.
- FIFO slows the game down when there are more frames than the display shows. They are then shown later and later after their target, which tells it
  without a refresh rate (compositors may report 0). Without V-Sync we hold the frames ourselves then.
- An FPS limit for what is shown: hold the game back to limit / multiplier after its present, and give every present a target at least 1 / limit after the one
  before. Targets alone (vkd3d-proton) only slow the game down once the queue of images is full, which is latency.
- `VK_EXT_present_timing`: target times only work with FIFO. X11 only has relative ones, too coarse for this. Ask for the times of past presents
  regularly, their queue is limited. The swapchain's clock was `CLOCK_MONOTONIC`, but measure the difference.
- Frames arrived 0.18 ms after their target on a virtual display with 144 Hz. VRR and a real monitor **(untested)** here, flipmeter-linux measured those.

## FSR 3.1's frame generation without its swapchain

`src/framegen/fsr_generator.cpp`, changes to AMD's source in `third_party/fidelityfx-fsr3/README.md`. Works in the fake game on RADV, a real game and other GPUs are **(untested)**,
HDR too.

- `FFX_FRAMEGENERATION_FLAG_NO_SWAPCHAIN_CONTEXT_NOTIFY` in `ffxConfigure`, then the prepare and the generate dispatch in the same command buffer. It runs on a queue without
  graphics.
- Call `ffxConfigure` for every frame, with the same `frameID` as the dispatches and one more than the last: anything else counts as a cut.
- Depth direction, the size of the motion vectors and the largest render size are fixed when the context is made, so it can only be made when there is a frame
  (`Target::inputs`).
- After a cut it writes copies of the current frame for 4 frames and doesn't say so. Showing those makes the frame times uneven, leave them out.
- It makes one frame in the middle, `numGeneratedFrames` is ignored.

## Calling a DLSSG library without NVIDIA's driver

`src/framegen/dlssg_generator.cpp`. Mods with the API of `libnvidia-ngx-dlssg.so` are opened directly. What they get is in `plugin_sdk/DLSSG.md`, this is how it was
found out: disassembly of NVIDIA's 310.9.16 and of the driver's `libnvidia-ngx.so.620.85.02`, both of which agree, and calls of the real library on a made-up NVIDIA
driver.

- The library is in NVIDIA's DLSS SDK since 310.4.0. RTX Remix only has the Windows DLL, its source is still good for how to call it.
- `Init_Ext` and `Init_Ext2` exist three times with the same names and other arguments: for games, in the driver's library, and in the feature's. NVIDIA's header has the last ones
  behind `NGX_SNIPPET_BUILD`. `Init` is a stub there that always fails.
- NVIDIA's library crashes in `Init_Ext2` without NVIDIA's driver, unless `Context.GPU.ArchID` is in the parameters. With it, `CreateFeature1` fails as it should, for the missing
  `VK_NVX_binary_import`.
- `MvecScale` is to pixels of the motion vectors' image, whatever the header says: the library divides by the size. Several programs had that wrong first and got
  frames without motion.
- Nothing in the API tells the layout of the input images, and NVIDIA's library doesn't care. OptiScaler's `TRANSFER_DST_OPTIMAL` comes from Streamline.
- `FrameGeneration.Available` comes from the driver, not from the library. `MultiFrameCountMax` is only right after `Init`.
- `CreateFeature1` wants a command buffer that is being recorded, so it runs in the game's present, and the rest before it on a thread.
- The import hooks for NGX leave out the libraries in `custom/*/dlssg`: one that links another with the real code would get our DLSS in its place.
- **(untested)**: NVIDIA's library on an NVIDIA GPU, mods that exist for Windows.

## Changing the game's samplers

`src/layer/sampler_overrides.cpp`, a hook of `vkCreateSampler`. Tested with `build/testsamplers` only, in a real game **(untested)**.

- A sampler can't be changed after its creation, and descriptors may keep it for as long as the game runs. New settings only reach new samplers.
- Anisotropic filtering needs the device feature `samplerAnisotropy`. It is added with those for FSR; when the game's device was created without
  it, samplers are left alone.
- It is invalid with unnormalized coordinates, cubic filters, a YCbCr conversion, and the subsampled and image processing flags.
- `mipLodBias` must stay within `maxSamplerLodBias`.
- fsr4-vk links libvulkan, so its samplers come through the hook like the game's. The same counter as for spoofing (below) keeps them out.
- Samplers written straight into a descriptor heap (`VK_EXT_descriptor_heap`) don't go through `vkCreateSampler` and aren't covered.

## Spoofing the GPU

`src/layer/spoofing.cpp`.

- Return the hooks from `vkGetInstanceProcAddr`, and only when spoofing is on.
- Libraries that link libvulkan (fsr4-vk) come through the layer like the game. A counter for the thread, raised with the lock around every
  call into them, gives them the real values.
- Take spoofed extensions out of `vkCreateDevice` together with their feature structs, or the driver refuses the device.
- Look for the loader's link structs in the copy of the chain. Behind a struct of unknown size it can only be edited in place:
  `process_vm_writev` to the own process fails on read-only memory where a normal write would crash.

## Input with SDL2 and SDL3

`src/menu/input/sdl_input.cpp` has the common part, `sdl2_hooks.cpp` and `sdl3_hooks.cpp` the calls into each version.

- **An event filter (`SDL_SetEventFilter`) is better than filtering what `SDL_PollEvent` returns.** It runs before the queue and before every event
  watch, also those from before the layer. The game's own filter is called after ours. Real SDL2 empties the queue when a filter is set
  (2.30.6), sdl2-compat and SDL3 3.4 don't: take the events out and put them back.
- With a filter nothing arrives for a game that waits. Add an event of type 0 when one was taken.
- SDL's gamepad events come from an event watch on the joystick's. A blocked joystick event also has no gamepad event.
- Axes have no release. Send 0 when the menu opens and the real value when it closes, or a stick stays held.
- `SDL_GetKeyboardState` returns a pointer games keep. Give them an array of ours, and replace the pointers already saved.
- SDL2 and SDL3 have the same function names. Check which library a name belongs to before patching an import.
- sdl2-compat (patch version 50 and up) looks SDL3's functions up with `dlsym`: never patch `libSDL2` or answer its `dlsym`.
- SDL3's main callbacks get events inside SDL, no import is called. Only the filter sees them (tested without Vulkan).
- **SDL linked statically.** BeamNG.drive has SDL 3.4.18 in its executable. All calls go through SDL's table of functions (made for replacing
  SDL with a newer library), which is in writable memory. The executable exports its symbols, and among them are both `SDL_PollEvent`, which calls
  through the table, and `SDL_PollEvent_REAL`, which is what the table has. Take the `_REAL` ones as the originals, and the search for saved
  pointers finds the table. Works in BeamNG.drive, and with the fake game and SDL 3.4.18.
- A `dlsym` hook also catches the test's "real" functions: look them up before the layer, keep them on the heap.

The hooks around the filter do what SDL only allows on the event thread, and answer for polled state:

- **Imports aren't enough.** Source 2 opens SDL2 itself: `Plat_LoadSDL` in `libtier0.so` fills a table of 129 function pointers before
  the first `vkCreateInstance`, and nothing that handles input imports SDL. Half-Life: Alyx had 0 import slots. `replace_saved_pointers`
  in `src/hooks/got_hook.cpp` finds the addresses in the writable data of all modules, as for the FidelityFX API. In Alyx it replaced 9
  pointers, in about 4 ms with the import search. Pointers on the heap aren't found.
- **`SDL_PollEvent` isn't the only way to get events.** Source 2 calls `SDL_PumpEvents` and `SDL_PeepEvents` with `SDL_GETEVENT`.
  `SDL_WaitEvent` and `SDL_WaitEventTimeout` are hooked too. A game that only looks
  (`SDL_PEEKEVENT`) must not see an event that it then doesn't get. With the filter the menu's events never get into the queue.
- `SDL_PeepEvents` may be called on any thread. Only one that takes input events counts as the event thread: a worker that fetches
  the game's own events must not end up opening the menu, with SDL calls that belong to the main thread.
- **A wait has to return**, also when its event belonged to the menu: a game that waits for events and draws on the same thread
  otherwise never draws again. It then gets an empty event of type `SDL_FIRSTEVENT`. Tested with `testapp --events=block`.
- Relative mouse mode is turned off while the menu is open and set again when it closes, to what the game asked for last.
- Tested with `testapp --sdl-table --events=peep`, which does what Alyx does. In Alyx itself the pointers are replaced and the
  game runs, opening the menu there is **(untested)**.

- It runs on the game's event thread, the only one that may call most of SDL. Presenting usually happens on another
  thread, so events go through a queue with a lock, and ImGui is only touched while presenting.
- **Shortcuts act on release and are not taken from the game**, as OptiScaler does it: only events that arrive while the menu
  is open are swallowed. A key that was just captured as a new shortcut must not trigger it with its own release.
- **Releases follow their press.** A key held while the menu opens must still be released for the game, or it stays
  stuck; a key pressed in the menu must not send its release to the game after closing.
- Polled state goes around events: also hook `SDL_GetGlobalMouseState` (freeze it) and `SDL_WarpMouseInWindow` (ignore it).
- Cursor: hook `SDL_ShowCursor` and `SDL_SetCursor`, remember what the game wants while the menu is open, apply it when
  it closes. The normal system cursor then works in the menu. ImGui says which shape it wants while drawing (`GetMouseCursor`), the event thread sets it.
- The clipboard is only allowed on the event thread too. Presenting asks for it, waits at most 250 ms because the event thread may be
  waiting for the frame, and reads it directly when both are the same thread.
- When something is drawn without the menu, set ImGui's `NoMouse` and `NoKeyboard`. It still has the last mouse position from
  the menu, and would show tooltips there.
- Mouse positions are in window units, not pixels. Send them as fractions of the window size.

## Input without a shared SDL (untested, nothing of it is implemented)

- **SDL linked statically without its symbols**, as in a Unity player (SteamVR's tutorial has an SDL2): nothing to hook. It does contain
  `SDL_DYNAPI_entry`, so SDL loads another library when `SDL3_DYNAMIC_API` or `SDL_DYNAMIC_API` names one. That must happen before
  its first call, so in the launch options. With a shared SDL the hooks here would work.
- **X11:** hook `XNextEvent`, `XCheck*Event`, `XPeekEvent`, `XPending`, `XEventsQueued` and `XGetEventData`. XInput2 raw motion comes as a
  `GenericEvent`. Also `XQueryPointer`, `XIQueryPointer`, `XQueryKeymap`, `XWarpPointer`, `XGrabPointer`, `XIGrabDevice`. A grab has to be released
  for the menu, and pending counts must fit what is left. Text needs XIM or xkbcommon.
- **xcb:** `xcb_poll_for_event`, `xcb_poll_for_queued_event` and `xcb_wait_for_event`. Events are malloc'ed, free those that are taken. Xlib
  uses xcb below, so only hook the outer one.
- **Wayland:** events come through listeners. Hook `wl_proxy_add_listener` (and `wl_proxy_add_dispatcher`) and wrap those of `wl_pointer`,
  `wl_keyboard`, `zwp_relative_pointer_v1` and `zwp_text_input_v3`. Listeners from before the layer need another way. Unlock
  `zwp_locked_pointer_v1` for the menu; the cursor needs `wl_pointer.set_cursor` with the serial of the last enter. Keys need xkbcommon.
- **GLFW as a shared library:** wrap the callbacks of `glfwSet*Callback`, and `glfwGetKey`, `glfwGetMouseButton`, `glfwGetCursorPos`,
  `glfwGetGamepadState`, `glfwSetInputMode`. Usually it is linked statically.
- **evdev, hidraw:** hook `open` and `read`, know the descriptors of `/dev/input/event*` and `js*`, drop events but keep `SYN_REPORT`, and
  answer `EVIOCGKEY` and `EVIOCGABS`. Never `EVIOCGRAB`, it takes the device from the desktop.

## Steam runtimes (pressure-vessel)

- User layers are imported into the container by themselves. `$HOME` and `/tmp` are the real ones, `/usr` isn't.
  A layer from the host's `/usr` is imported as well (tested with sniper and SteamLinuxRuntime_4), but only its library, not what lies next to it.
- The container used the *host's* glibc here because it was newer. That is why a layer built on the host loads at all.
  A layer built on a new system won't load on one with an older glibc, so **binaries for other people have to be built
  against an old glibc** (2.31 for sniper).
- Other libraries come from the container, so check them there: `_v2-entry-point --verb=waitforexitandrun -- ldd layer.so`.
  `libfreetype.so.6` is in both sniper and SteamLinuxRuntime_4.
- In the container the *installed* layer won over the one in `VK_ADD_IMPLICIT_LAYER_PATH` with the same name; outside it was
  the other way around. Install before testing in there, or set `VK_IMPLICIT_LAYER_PATH` to `build/layer` inside of the container (behind the `--`), and make
  sure you are looking at the new build.

## Testing

- **A fake game** (`tests/testapp.cpp`): SDL2 and Vulkan, driven by a script, pushes synthetic events, counts which ones
  still reach it, and saves the presented image. It finds nearly everything without starting a game. Run it with
  `VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation`; implicit layers sit above it, so your own calls get validated.
- Test with the game's own SDL2: symlink its `libSDL2.so` as `libSDL2-2.0.so.0` and put it on `LD_LIBRARY_PATH`.
  The system one may be `sdl2-compat`, which behaves differently (it crashes on a pushed `SDL_TEXTINPUT`, with or
  without the layer).
- Synchronization validation needs `VK_LAYER_VALIDATE_SYNC=1` and, for accesses by shaders, `syncval_full_validation` and
  `syncval_shader_accesses_heuristic` in a `vk_layer_settings.txt` (`VK_LAYER_SETTINGS_PATH`). Take a barrier out once to
  see that it complains: without them it didn't. fsr4-vk's own accesses stay invisible, it uses descriptor buffers.
- For an upscaler, compare with an exact image instead of looking at it: wrong jitter or motion signs still look plausible
  in a screenshot, but lose several dB.
- The window is on a real desktop: moving the mouse over it disturbs a script.
- Create and destroy a throwaway instance in the fake game. That is what finds the `nodelete` problem.
- **Starting the real game outside Steam**, with Steam running, without touching saves. With the real `HOME` it could
  create a fresh profile that conflicts with Steam Cloud:

  ```sh
  FAKE=$(mktemp -d); mkdir -p $FAKE/.local/share $FAKE/.config
  ln -s ~/.steam $FAKE/.steam; ln -s ~/.local/share/Steam $FAKE/.local/share/Steam
  cd ".../Baldurs Gate 3/bin"
  SteamAppId=1086940 SteamGameId=1086940 NATIVESCALER=1 \
      ~/.local/share/Steam/steamapps/common/SteamLinuxRuntime_sniper/_v2-entry-point --verb=waitforexitandrun -- \
      env HOME=$FAKE XDG_DATA_HOME=$FAKE/.local/share XDG_STATE_HOME=$FAKE/state ./bg3
  ```

  This way doesn't test Steam's launch options or its overlay.
- Never overwrite the library while a game has it loaded.

## Living inside someone else's process

- The game sets the locale. `strtof` and `printf` then use a decimal comma, and `Scale=1.5` reads as 1. Use `<charconv>` for
  files.
- A failed assertion must not end the game: `IM_ASSERT` only logs (`src/menu/imgui_config.hpp`).
- Don't write to the working directory. ImGui's ini and log files are off. Our log goes to the XDG state directory, the
  config next to the executable (found through `/proc/self/exe`), edited in place because a Windows OptiScaler may own it.
- The log is only written with `LogToFile=true`. Lines from before the config is read are kept until then, so the first hooks are in it too.
- Log the executable's name and every hook that was placed. "0 slots patched" explains a lot.
