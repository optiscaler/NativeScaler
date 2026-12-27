Dear ImGui v1.93.1 (1ddd7ee13d12cf2663ca175141e38398fab39711), core files, the Vulkan backend and `misc/freetype` (used instead of stb_truetype, as in OptiScaler). `imgui_demo.cpp` is left out, nothing uses it.

Changed from upstream: `imgui.cpp` and `imgui_widgets.cpp` call into the Modern theme. Every change is marked with
`[ModernTheme]` and does nothing unless a `ModernTheme::Scope` is alive.

One more change, marked `[OptiScaler]`: in `imgui_widgets.cpp` a 1px `Separator()` takes no layout room, as in 1.92.0,
so the menu lines up with OptiScaler's.

`imgui_modern_theme.*` and `imgui_modern_font.h` come from OptiScaler, where the same changes sit on ImGui 1.92.0 WIP.
Differences to that version: the font loader uses the glyph indices of 1.93, and combo previews no longer need a flag.
`ImGuiNotify.hpp` (toasts, MIT, see `ImGuiNotify_LICENSE.txt`) is not part of ImGui. It comes from OptiScaler with its changes;
only `src/menu/notifications.cpp` includes it.

To update ImGui, three-way merge the two files with the upstream v1.93.1 ones as the base.
