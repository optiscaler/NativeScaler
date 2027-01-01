#pragma once

// Taken from OptiScaler (menu/menu_common), names kept so code can move between the projects.

#include <imgui.h>
#include <imgui_internal.h>

#include <array>
#include <cstddef>
#include <string>

namespace ns
{
class ScopedIndent
{
  public:
    explicit ScopedIndent(float indent = 16.0f) : m_indent(indent) { ImGui::Indent(m_indent); }

    ~ScopedIndent() { ImGui::Unindent(m_indent); }

  private:
    float m_indent;
};

class ScopedID
{
  public:
    explicit ScopedID(const char* id) { ImGui::PushID(id); }

    ~ScopedID() { ImGui::PopID(); }
};

// Draws a group box around everything drawn while it is alive. Nothing is drawn when it stays empty
class ScopedCard
{
  public:
    explicit ScopedCard(const char* title = nullptr);
    ~ScopedCard();

    ScopedCard(const ScopedCard&) = delete;
    ScopedCard& operator=(const ScopedCard&) = delete;

    // Turns a separator text into the title of the card when it's the first thing in it
    static bool TryTitle(const char* label);

    // With a filter set, only the box with the same id is drawn
    static bool Shows(const char* id);
    static void SetFilter(const char* id);

  private:
    void DrawTitle(const char* label);

    inline static ScopedCard* _current = nullptr;
    inline static const char* _filter = nullptr;

    ImGuiWindow* _window = nullptr;
    ImDrawListSplitter _splitter;
    ImVec2 _min {};
    ImVec2 _pad {};
    float _width = 0.0f;
    float _contentStartY = 0.0f;
    float _oldWorkRectMaxX = 0.0f;
    float _oldContentRectMaxX = 0.0f;
    bool _active = false;
    ImVec2 _titleMin {};
    ImVec2 _titleMax {};
    bool _hasTitle = false;
};

class ScopedCollapsingHeader
{
  public:
    explicit ScopedCollapsingHeader(const char* label, ImGuiTreeNodeFlags flags = 0)
    {
        ImGui::PushID(label);

        ImGui::BeginChild("##CollapsingHeaderChild", ImVec2(0, 0), ImGuiChildFlags_AutoResizeY,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

        // Default width of the items inside, as OptiScaler gets it. Newer ImGui makes it follow the width of the child
        ImGui::PushItemWidth(ImTrunc(ImGui::GetFontSize() * 16.0f));

        _headerOpen = ImGui::CollapsingHeader(label, flags);
        _active = true;
    }

    bool IsHeaderOpen() const { return _headerOpen; }

    ~ScopedCollapsingHeader()
    {
        if (_active)
        {
            ImGui::PopItemWidth();
            ImGui::EndChild();
            ImGui::PopID();
        }
    }

  private:
    bool _active = false;
    bool _headerOpen = false;
};

template <typename T, size_t N> struct RingBuffer
{
    std::array<T, N> data {};
    size_t head { 0 };
    size_t count { N };
    double sum { 0.0 };

    RingBuffer() { data.fill(static_cast<T>(0)); }

    void Push(T v)
    {
        if (count == N)
        {
            sum -= data[head];
        }
        else
        {
            ++count;
        }
        data[head] = v;
        sum += v;
        head = (head + 1) % N;
    }

    size_t Size() const { return N; }

    T At(size_t i) const
    {
        size_t start = head;
        return data[(start + i) % N];
    }

    float Average() const { return static_cast<float>(sum / static_cast<double>(N)); }
};

const int plotWidth = 360;

std::string StrFmt(const char* fmt, ...) IM_FMTARGS(1);

// Used instead of ImGui::SeparatorText. The first one in a card becomes the title of the card
void SectionTitle(const char* label);
void ShowTooltip(const char* tip);
// Filled dot for on / found, hollow dot for off / missing. Goes into the next table cell
void StatusFlag(const char* label, bool on, bool warnWhenOn = false);
void PlotLinesWithRange(const char* label, float (*values_getter)(void* data, int idx), void* data, int values_count,
                        ImVec2 graph_size);

// Status colors shared by the whole menu
ImVec4 StatusOk();
ImVec4 StatusWarn();
ImVec4 StatusError();
} // namespace ns
