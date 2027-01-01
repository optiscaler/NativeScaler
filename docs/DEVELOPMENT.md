# Working on NativeScaler

Where things are, and how to test them without a game. How the layer gets into a game, and what went wrong on the way, is in
[INJECTING.md](INJECTING.md). Read that before changing `src/layer`, `src/hooks`, `src/inputs` or the menu's input.

NativeScaler follows OptiScaler: menu, settings, defaults and hotkeys are meant to be the same, so look at how OptiScaler does something
before changing what the user sees. Changes to `third_party` are marked in the files and listed in the README next to them.

## Source map

Includes have the path from `src`.

**`src/core`**: what everything uses: settings, log, plugins

| File | Role |
|------|------|
| `plugins.cpp` | OptiScaler's plugin API: loading, menu tabs, settings |
| `config.cpp` | settings, ini loading and saving |
| `config_overlay.cpp` | settings codes of the FPS overlay, exchangeable with OptiScaler |
| `log.cpp` | the log file |

**`src/layer`**: the Vulkan layer: entry points, the game's device and swapchain

| File | Role |
|------|------|
| `layer.cpp` | Vulkan layer entry points, instance/device tracking, swapchain and present hooks |
| `present_mode.cpp` | present mode override |
| `frame_limit.cpp` | FPS limit after the present |
| `sampler_overrides.cpp` | mipmap bias and anisotropic filtering of the game's samplers, from OptiScaler |
| `spoofing.cpp` | shows the game an NVIDIA GPU and its extensions, from OptiScaler |
| `device_features.cpp` | adds what the upscalers need to the game's `vkCreateDevice` |
| `vulkan_requirements.cpp` | reads the text an upscaler lists its Vulkan features in, `vulkan_requirements.ini` |
| `vulkan_features.inc` | all Vulkan device features by name, written by `generate_vulkan_features.py` |

**`src/hooks`**: redirecting functions in the game's modules

| File | Role |
|------|------|
| `dl_hooks.cpp` | puts NativeScaler in place of libraries a program opens or imports |
| `got_hook.cpp` | redirects imported functions of loaded modules through their relocation slots |

**`src/inputs`**: where the game's frames come from: DLSS and the FidelityFX API

| File | Role |
|------|------|
| `ngx.cpp` | plays NVIDIA's NGX for the game: parameters, features, the hooked entry points |
| `ffx_input.cpp` | answers the FidelityFX API for programs that use it |
| `ffx_hooks.cpp` | brings their calls there: `dlopen`, `dlsym` and imported `ffx*` functions |

**`src/upscalers`**: what runs in their place, and the shaders after it

| File | Role |
|------|------|
| `upscaler.cpp` | runs the FFX provider: contexts, dispatch, GPU time, settings from the menu |
| `post_process.cpp` | output scaling, sharpening and magnifier shaders between the upscaler and the game's output, from OptiScaler |
| `gpu_time.cpp` | GPU time of a pass, from OptiScaler |
| `ffx_provider.cpp` | loads the providers' `.so` files and lists their upscalers, custom ones included |
| `built_in_fsr.cpp`, `built_in_fsr_upscalers.cpp` | connect FSR 3.1 and 2 of `third_party/fidelityfx-fsr3` to the layer |

**`src/menu`**: menu, overlays and how they are drawn

| File | Role |
|------|------|
| `overlay.cpp` | draws ImGui onto the swapchain image inside `vkQueuePresentKHR` |
| `menu.cpp` | the menu: window, tabs, boxes and splash, from OptiScaler |
| `menu_post.cpp` | the sharpness, output scaling, shader times and magnifier boxes |
| `menu_latency.cpp` | the framerate and V-Sync boxes |
| `menu_textures.cpp` | the mipmap bias and anisotropic filtering boxes |
| `menu_blur.cpp` | blurs the presented image for the menu's background, from OptiScaler |
| `menu_theme.cpp` | dark, light and modern theme, fonts, scale, from OptiScaler |
| `menu_widgets.cpp` | cards, status dots, graphs, from OptiScaler |
| `fps_overlay.cpp` | FPS overlay and its settings in the menu, from OptiScaler |
| `notifications.cpp` | OptiScaler's toasts, can be raised from any thread |

**`src/menu/input`**: keyboard, mouse and gamepads for the menu

| File | Role |
|------|------|
| `keys.cpp` | Windows key codes, as the ini has them, from and to SDL's |
| `sdl_input.cpp` | SDL input: feeds the menu, blocks the game, finds the library |
| `sdl2_hooks.cpp`, `sdl3_hooks.cpp` | the calls into SDL2 and SDL3 |
| `sdl3_types.hpp` | the part of SDL3's ABI they need |
| `input.cpp` | event queue from the game's event thread to the presenting thread |

**`tests`**

| File | Role |
|------|------|
| `testapp.cpp` | scriptable stand-in for a game |
| `sdl_layer.hpp`, `sdl3_abi.cpp` | SDL2 or SDL3 for the test application, and a check of `sdl3_types.hpp` against the real headers |
| `config_test.cpp` | loading and saving of the ini, without a GPU |
| `spoofing.cpp` | prints what a program sees of its GPU, and creates a device as a game with DLSS does |
| `ngx_stub.cpp`, `fake_ngx_core.cpp`, `ngx_checks.cpp` | imitations of NVIDIA's static SDK and of the driver's library, and checks of NGX |
| `latency.cpp`, `probe_layer.cpp` | games without a window for the frame limit and present mode, and a layer that sees what the driver gets |
| `samplers.cpp` | creates samplers and compares what the driver gets with the overrides |
| `custom_requirements.cpp` | creates devices with custom upscalers that have a `vulkan_requirements.ini`, and compares what the driver gets |
| `requirements_test.cpp` | reading that file, and the table of Vulkan features, without a GPU |
| `dlss_scene.cpp`, `fake_ngx.cpp` | its DLSS integration, and an NGX library that always refuses |
| `ffx_consumer.cpp`, `fake_ffx.cpp`, `ffx_module.cpp` | a program with the FidelityFX API, a library of its own that always refuses, and a module that is loaded late |

## Testing without a game

The tests are built by default and also need SDL2 and the Vulkan loader. There is no single command that runs all of them.

```sh
NATIVESCALER=1 VK_ADD_IMPLICIT_LAYER_PATH=$PWD/build/layer VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
    build/testapp_lazy --size=1300x1000 key:Insert wait:5 shot:menu.ppm expect:keys=2,buttons=0,motion=0,text=0 \
    click:400,400 key:A expect:keys=0,buttons=0,motion=0,text=0
```

The first two events are Insert itself, pressed and released: shortcuts act on release, and the game gets them too while the
menu is closed.

With DLSS: `--dlss` renders a known scene below the output size and measures the upscaled image against the exact one.
`NATIVESCALER_CONFIG` can point to a config with `FfxVkSRPath` when the provider isn't next to the build or in `~/.local/lib/nativescaler` (section `[Libraries]`),
and `LogToFile=true` in `[Log]` to get a log: it says whether FSR 4 or 3.1 was used.

```sh
    build/testapp_lazy --dlss --size=1920x1080 wait:40 quality:3 scene:3,1.5 wait:30 quality:2 dlss:0 wait:30 quality:2
```

The validation layer complains about the cooperative matrices in fsr4-vk's shaders, nothing else may show up. With FSR 3.1
(`VulkanUpscaler=fsr31` in `[Upscalers]`, or the option `--no-fsr4`) nothing at all may.

Options for what games do differently: `--flags=N`, `--stencil`, `--mask=V`, `--sharpness=V`, `--max-render=F` (dynamic resolution), see `tests/testapp.cpp`. To switch
between FSR 4, 3.1 and 2 while it runs, with `NATIVESCALER_RELOAD=1` and `NATIVESCALER_CONFIG`:

```sh
    build/testapp_lazy --dlss --size=1280x960 wait:40 quality:2 set:Upscalers.VulkanUpscaler=fsr31 wait:40 quality:2 \
        set:Upscalers.VulkanUpscaler=fsr22 wait:40 quality:2
```

`testapp_static_*` have NGX linked statically, as most games do; with
`-DNATIVESCALER_NGX_SDK=/path/libnvsdk_ngx.a` there are also `testapp_sdk_*` with NVIDIA's own (not to be distributed):

```sh
    build/testapp_static_lazy --dlss --ngx-check --ngx-dl --size=1280x720 wait:20 quality:3
```

`build/testrequirements` checks the text upscalers list their Vulkan features in, `testrequirements FILE` shows what is read from one.
`build/testconfig` checks loading and saving, `testconfig resave FILE` loads and saves a file. `build/testspoofing --device` prints what a program
sees of its GPU, compare it with `NATIVESCALER=0`; `testapp_lazy --dlss --nvidia-only` needs spoofing.

GPU times from these tests are only good for comparing upscalers in the same run: the GPU has little to do and lowers its clocks, by four times and more.
Run them with `gamemoderun` or something else that raises the clocks, and keep the GPU busy.

The same scene through the FidelityFX API, with `--ffx` in place of `--dlss`. `tests/ffx_consumer.hpp` lists the options for how and
when the library is loaded; `--eyes` upscales two images in turns (`use:1` stops using the second, `use:2` starts again), `--ffx-generate-mask` tests the generated reactive mask, `--no-present` never presents, `--present-compute` presents from a queue without graphics, `--dl-check` tests that
`dlopen` and `dlsym` still know their caller. `testapp_linked_lazy` has the library linked.

```sh
    build/testapp_lazy --ffx=$PWD/build/fake_ffx/amd_fidelityfx_upscaler_vk.so --eyes --no-present --size=1280x720 wait:20 quality:3
    NATIVESCALER=0 build/testapp_lazy --ffx=/path/to/real/amd_fidelityfx_upscaler_vk.so --fsr4-device ...  # without the layer
```

`--output=rgba8|rgba16f|b10g11r11` and `--display-mv` change the images. With `NATIVESCALER_RELOAD=1` and
`NATIVESCALER_CONFIG`, `set:SECTION.KEY=VALUE` changes settings while it runs, and `dump:FILE` writes the upscaled image:

```sh
    build/testapp_lazy --dlss --size=1280x720 wait:40 set:OutputScaling.Enabled=true set:CAS.Enabled=true \
        set:Sharpness.OverrideSharpness=true set:Sharpness.Shader=opti wait:40 quality:2 dump:a.bin
```

`--swapchain=FORMAT,COLORSPACE` picks another swapchain format, `--no-transfer-src` leaves that usage to the layer. The frame limit and the
present mode, with the same environment:

```sh
    VK_ADD_LAYER_PATH=$PWD/build/test_layers VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation:VK_LAYER_NATIVESCALER_probe \
        build/testlatency set:V-Sync.VulkanPresentMode=1 mode:1 set:Framerate.FramerateLimit=60 fps:60
```

The sampler overrides, without a window. `build/testcustom` is run the same way, for what custom upscalers need from the device:

```sh
    NATIVESCALER=1 VK_ADD_IMPLICIT_LAYER_PATH=$PWD/build/layer VK_ADD_LAYER_PATH=$PWD/build/test_layers \
        VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation:VK_LAYER_NATIVESCALER_probe build/testsamplers
```

`testapp_now` is the same with full RELRO; `--interactive` runs it as a normal window. `--events=peep|wait|block` and `--sdl-table` change how it
gets its input: `--sdl-table --events=peep` is what Half-Life: Alyx does. `testapp_sdl3_*` is the same with SDL3, `*_dl` opens the library itself, there
`--sdl-heap` hides the pointers. `--pad` adds a virtual gamepad for `button:`, `axis:` and `hat:`; `view:` and `state:` check what the game thinks is
pressed. `SDL_VIDEO_DRIVER=offscreen` (SDL3) needs no window, relative mouse mode doesn't work there.
With `-DNATIVESCALER_SDL3_STATIC=/path/libSDL3.a` there is also `testapp_sdl3_static`, which has SDL built in as BeamNG.drive does.

With plugins: copy `build/test_plugins/*.so` into a `plugins` folder, `OptiDllPath` in the config can point to it. `--register-plugin` lets
the test application register itself through `plugin_sdk/nativescaler_plugin.h`.
