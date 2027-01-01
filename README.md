# NativeScaler

[OptiScaler](https://github.com/optiscaler/OptiScaler) for native Linux games. It is a Vulkan layer that runs inside the game, replaces
its DLSS with FSR 4, FSR 3.1 or another upscaler, can generate frames, and has OptiScaler's menu. No files of the game are changed.

- **Upscalers:** FSR 3.1.6 and FSR 2.3.4 are built in. FSR 4 comes from [fsr4-vk](https://github.com/Astyyyyy/fsr4-vk), and other libraries with
  the FidelityFX API can be added.
- **Frame generation:** in games that have none. 2X with FSR 3.1, which is built in, and up to 6X with other libraries that have the API of DLSS Frame
  Generation.
- **Inputs:** DLSS, also in games that only offer it on NVIDIA GPUs, and programs that use the FidelityFX API on Vulkan.
- **From OptiScaler:** sharpening, output scaling, upscale ratios, FPS overlay and limit, present mode, mipmap bias, anisotropic filtering, GPU
  spoofing, themes and plugins.

**This is experimental.** It works in Baldur's Gate 3 (native version) and BeamNG.drive on an AMD GPU with Mesa. Programs with the
FidelityFX API were only tested with a demo; other games, NVIDIA GPUs and HDR are untested. Don't use it in games with anti-cheat.

For Windows games with Proton, use OptiScaler itself.

## Build and install

There are no binaries yet, a library built on a new system doesn't load on older ones. Close games that use NativeScaler before you update it.

### Arch Linux

```sh
git clone https://github.com/optiscaler/NativeScaler.git
cd NativeScaler/packaging/arch
makepkg -si
```

This installs the package `nativescaler-git` for all users. Run `makepkg -si` again to update, `sudo pacman -R nativescaler-git` removes it.

### Other distributions

1. Install what the build needs:

   **Debian 13, Ubuntu 24.04 or newer, and distributions based on them**

   ```sh
   sudo apt install git cmake ninja-build g++ glslc libfreetype-dev libsdl2-dev
   ```

   **Fedora**

   ```sh
   sudo dnf install git cmake ninja-build gcc-c++ libstdc++-static glslc freetype-devel vulkan-headers SDL2-devel
   ```

   **openSUSE Tumbleweed**

   ```sh
   sudo zypper install git cmake ninja gcc-c++ shaderc freetype2-devel vulkan-headers SDL2-devel
   ```

2. Build and install it for your user:

   ```sh
   git clone https://github.com/optiscaler/NativeScaler.git
   cd NativeScaler
   cmake -S . -B build -G Ninja -DNATIVESCALER_TESTS=OFF
   cmake --build build
   cmake --install build
   ```

The files are in `~/.local/lib/nativescaler` and `~/.local/share/vulkan/implicit_layer.d`. To uninstall, delete the first folder and
`VkLayer_NATIVESCALER.json` in the second. Don't combine this with the Arch package.

When the distribution's Vulkan headers are too old, as in Debian and Ubuntu, CMake downloads newer ones from Khronos into the build folder.

### FSR 4

Build [fsr4-vk](https://github.com/Astyyyyy/fsr4-vk) and put its `amd_fidelityfx_upscaler_vk.so` into `~/.local/lib/nativescaler`, create the folder if there is
none. Without it, or on a GPU that can't run it, FSR 3.1 is used.

### Frame generation

**New and hardly tested in games**, FSR 3.1's hasn't been tried in one yet. It doesn't matter which upscaler you use. What generates the frames:

- **FSR FG:** FSR 3.1's, built in. 2X only, runs on every GPU the FSR 3.1 upscaler runs on, and takes over when another one is missing or fails. About 1 ms at 2560x1440 on
  an RX 9070 XT.
- [Another library](#plugins-and-other-upscalers), up to 6X.

1. In **Frame Gen**, set **FG Input** to OptiFG (Upscaler) and **FG Output** to Flip Meter. Save the settings and restart the game.
   What generates the frames is selected under **FG Nvngx Replacement**, also while the game runs.
2. Pick 2X, or up to 6X when the library can, under **Flip Meter Settings**. The status shows when it is on. **End** turns it on and off.

Use it with VRR and in fullscreen, and keep the output a bit below the display's refresh rate with **Latency > FPS Limit**. The limit counts generated
frames too: 120 with 2X is 60 from the game.
NativeScaler shows each frame at its time in one of two ways, the menu says which one is used:

- **Held by the compositor:** with `VK_EXT_present_timing`, on Wayland with a recent Mesa and compositor.
- **Held by NativeScaler:** everywhere else, as on X11 and Xwayland, and when more frames are generated than the display can show. Turn V-Sync off in
  the game for this.

With V-Sync on, the game slows down when the output reaches the refresh rate: at 144 Hz and 3X it gets 48 FPS at most. The menu says so.

Parts of the HUD can flicker or smear, only the finished image is known.

For even frames the display needs VRR. Some compositors only turn it on for games: Hyprland with `vrr = 3` needs a window rule with `content = "game"`, which
native games usually don't set themselves. **Uneven by** several milliseconds in the menu is a sign that VRR is off.

## Use

1. Set the game's launch options in Steam to `NATIVESCALER=1 %command%`. Games without it aren't affected.
2. Select **DLSS** in the game's graphics settings.
3. Press **Insert** for the menu.

If the game doesn't offer DLSS on your GPU, turn on both options in **Compatibility > Spoofing**, save and restart the game. With an NVIDIA GPU
the game's DLSS stays unless `VulkanUpscaler=ffx` is set.

| Key | |
|---|---|
| Insert | menu |
| End | frame generation on and off |
| Page Up | FPS overlay |
| Page Down | next type of the FPS overlay |

While the menu is open, the game gets no keyboard, mouse or gamepad input.

### Menu

- **Upscaling:** the upscaler, sharpening, upscale ratios and output scaling. The entry marked FFX is `amd_fidelityfx_upscaler_vk.so`, and **FFX
  Upscaler** picks one of those it has. FSR 4 is greyed out when it can't be used, its tooltip says why. When an upscaler fails, FSR 2.3.4 takes over. New ratios apply when the game's upscaler preset is changed.
- **Frame Gen:** see [Frame generation](#frame-generation).
- **Textures:** mipmap bias and anisotropic filtering, for samplers the game creates after the change. Some games need a restart.
- **Latency:** FPS limit and present mode.
- **Compatibility:** init flags, spoofing and which inputs are used.
- **Menu:** theme, scale, keys and the FPS overlay.

### Settings

**Save Settings** writes `NativeScaler.ini` next to the game's executable, or `~/.config/nativescaler/<executable>.ini` when that folder is read-only.
`NATIVESCALER_CONFIG=/path/file.ini` picks another one. It has the sections, keys and values of `OptiScaler.ini`, so a renamed copy of
one works. `auto` means the default.

### Plugins and other upscalers

| | Next to the game's executable | For all games |
|---|---|---|
| OptiScaler plugins, built for Linux | `OptiScaler/plugins` | `~/.local/lib/nativescaler/plugins` |
| Upscalers with the FidelityFX API | `OptiScaler/custom/<name>/ffx_vk` | `~/.local/lib/nativescaler/custom/<name>/ffx_vk` |
| Frame generation with DLSSG's API, built for Linux | `OptiScaler/custom/<name>/dlssg` | `~/.local/lib/nativescaler/custom/<name>/dlssg` |

Upscalers and frame generation can list the Vulkan features they need in a file. See [plugin_sdk](plugin_sdk/README.md) for that and for writing plugins, and
[plugin_sdk/DLSSG.md](plugin_sdk/DLSSG.md) for writing something that generates frames. NVIDIA's own `libnvidia-ngx-dlssg.so` has not been tried on an NVIDIA GPU.

### Problems

Turn on **Status > Logging > To File**, or set `LogToFile=true` in `[Log]`. The log is `~/.local/state/nativescaler/<executable>.log`, please add it to
a bug report together with your GPU, driver and distribution.

## Known limits

- Input works in games that use SDL2 or SDL3 as a shared library, or have it built in and export its symbols (BeamNG.drive). A built-in SDL
  without them (Unity), GLFW, X11 or Wayland directly aren't supported, the menu can't be opened there. When a game keeps SDL's functions on the heap, the menu works, but keyboard, mouse and
  gamepad state the game asks for isn't blocked.
- Games that looked NGX's functions up before they created their Vulkan instance and keep them on the heap aren't covered.
- Offsets into the input images (`DLSS.Input.*.Subrect.Base`) aren't supported, the log says when a game uses them.
  Baldur's Gate 3 may with split screen.
- The FidelityFX API is only taken over from a shared `amd_fidelityfx_*_vk.so`. Function pointers that a program looked up before
  it created its Vulkan instance and keeps on the heap aren't found.
- With FSR 4 an output size that isn't divisible by 8 is made a few pixels larger and scaled back. Not with display resolution
  motion vectors, the image is off by a pixel or two then.
- No ray reconstruction.
- Frame generation has no low latency mode yet, and doesn't take over frame generation a game already has. It is off in games that use all queues of
  the GPU, or extensions that need the driver's own swapchain; the menu says so.
- HDR output has shaders but has not been tested.

## Development

[docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) has the source map and the tests, [docs/INJECTING.md](docs/INJECTING.md) explains how the layer gets into
native games.

## License

GPL-3.0, see [LICENSE](LICENSE). Menu, shaders and much else come from OptiScaler (GPL-3.0). NativeScaler isn't made or endorsed by AMD, NVIDIA or
the OptiScaler project.

| | License |
|---|---|
| `plugin_sdk`, except the sample | MIT |
| `src/layer/vulkan_features.inc`, from Khronos' `vk.xml` | MIT |
| `third_party/fidelityfx-api`, `third_party/fidelityfx-fsr3`: AMD FidelityFX SDK | MIT |
| `third_party/imgui`: Dear ImGui, ImGuiNotify | MIT |
| `third_party/imgui/imgui_modern_font.h`: from Wine | LGPL-2.1 or later |
| `third_party/hack`: Hack font | MIT and Bitstream Vera |
| `third_party/optiscaler_shaders` | GPL-3.0, with parts under others, see its [LICENSES.md](third_party/optiscaler_shaders/LICENSES.md) |
