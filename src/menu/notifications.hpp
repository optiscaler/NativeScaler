#pragma once

#include <string>

// OptiScaler's toasts at the top of the screen (ImGui::InsertNotification there, with the same types and durations).
namespace ns::notifications
{
enum class Type { Success, Warning, Error, Info };

// From any thread, also before there is anything to draw on: the time starts when it is first shown. One that is still
// waiting or shown isn't added again. The default title is the type's name.
void insert(Type type, int milliseconds, const std::string& content, const std::string& title = {});

// The rest is for the presenting thread
bool any(); // waiting or shown, costs next to nothing
void render(float display_height); // between ImGui::NewFrame and Render
} // namespace ns::notifications
