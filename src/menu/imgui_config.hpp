#pragma once

// A failed ImGui assertion must not take the game down.
namespace ns { void imgui_assert_failed(const char* expression, const char* file, int line); }
#define IM_ASSERT(expr) ((expr) ? (void) 0 : ns::imgui_assert_failed(#expr, __FILE__, __LINE__))

// Same font rasterizer as OptiScaler, the menu font looks wrong with stb_truetype
#define IMGUI_ENABLE_FREETYPE
#define IMGUI_DISABLE_OBSOLETE_FUNCTIONS
#define IMGUI_DISABLE_DEMO_WINDOWS
#define IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS
