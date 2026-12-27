#pragma once

// Taken from OptiScaler (menu/menu_common), names kept so code can move between the projects.

#include <filesystem>
#include <string>

struct ImGuiIO;
struct ImFont;
struct ImFontConfig;

namespace ns::theme
{
extern float fontSize; // of the menu at scale 1, FontSize in the config

// Between creating and destroying the ImGui context
void Init();
void Shutdown();

// Before ImGui::NewFrame, with io.DisplaySize set. Applies what was changed in the menu since the last frame
void Update(const ImGuiIO& io);
// The style is rebuilt before the next frame
void Changed();

bool IsModern(); // the theme in use, follows the config between frames
bool UsesHQFont();
float Scale();
float MenuFontSize(float scale); // in pixels
ImFont* AddMenuFont(const ImFontConfig* fontConfig); // another copy, between frames. Null with UseHQFont off
// A font by the name of its file, or by a path. Of a Windows path only the name is used. Empty when there is no such file
std::filesystem::path FontPath(const std::string& name);
} // namespace ns::theme
