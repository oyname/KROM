#pragma once

#include "addons/editor/EditorLocalization.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cfloat>
#include <cstring>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <utility>

namespace ImGui {
// Editor opt-in in the vendored imgui_widgets.cpp: alignment of drag values,
// 0 = left, 0.5 = centre (ImGui default). Returns the previous value.
float SetKromValueTextAlign(float x);
}

namespace engine::renderer::addons::editor::value_ui {
struct Payload
{
    std::string type;
    std::vector<unsigned char> bytes;
    std::string text;
    int coordinateSpace = 0;
};
inline Payload& Clipboard() { static Payload value; return value; }
struct Scope;
inline Scope*& ActiveScope() { static Scope* scope = nullptr; return scope; }
struct Scope
{
    Scope* previous;
    std::function<void()> before, after;
    bool pasted = false;
    Scope(std::function<void()> begin, std::function<void()> end)
        : previous(ActiveScope()), before(std::move(begin)), after(std::move(end)) { ActiveScope() = this; }
    ~Scope() { ActiveScope() = previous; if (pasted && after) after(); }
    void Notify() { if (!pasted) { if (before) before(); pasted = true; } }
    Scope(const Scope&) = delete;
};
inline void NotifyPaste() { if (ActiveScope()) ActiveScope()->Notify(); }
inline void Copy(const std::string& type, const void* data, size_t size, int space = 0)
{
    auto& clip = Clipboard(); clip.type = type; clip.text.clear(); clip.coordinateSpace = space;
    const auto* bytes = static_cast<const unsigned char*>(data); clip.bytes.assign(bytes, bytes + size);
}
inline bool Compatible(const std::string& type, size_t size)
{ return Clipboard().type == type && Clipboard().bytes.size() == size; }
inline bool Paste(const std::string& type, void* data, size_t size, bool notify = true)
{
    if (!Compatible(type, size)) return false;
    if (std::memcmp(data, Clipboard().bytes.data(), size) == 0) return false;
    if (notify) NotifyPaste();
    std::memcpy(data, Clipboard().bytes.data(), size); return true;
}
inline void CopyText(const std::string& type, const std::string& value)
{ Clipboard() = Payload{type, {}, value, 0}; }
inline bool PasteText(const std::string& type, std::string& value, bool notify = true)
{
    if (Clipboard().type != type || value == Clipboard().text) return false;
    if (notify) NotifyPaste(); value = Clipboard().text; return true;
}
struct LabelRect { ImGuiWindow* window = nullptr; int frame = -1; ImRect rect; };
inline LabelRect& LastLabel() { static LabelRect label; return label; }
inline void RememberLabel() { LastLabel() = {ImGui::GetCurrentWindow(), ImGui::GetFrameCount(), GImGui->LastItemData.Rect}; }
inline void ForgetLabel() { LastLabel().frame = -1; }
inline void TextUnformatted(const char* text, const char* end = nullptr)
{ ImGui::TextUnformatted(text, end); RememberLabel(); }
inline void Text(const char* fmt, ...)
{ va_list args; va_start(args, fmt); ImGui::TextV(fmt, args); va_end(args); RememberLabel(); }
inline void TextDisabled(const char* fmt, ...)
{ va_list args; va_start(args, fmt); ImGui::TextDisabledV(fmt, args); va_end(args); RememberLabel(); }

// Preserve the original widget item for drag/drop, tooltips and edit-commit code.
inline bool Menu(const char* label, const std::function<void()>& copy,
                 bool compatible, const std::function<bool()>& paste, bool allowPaste = true)
{
    auto& g = *GImGui;
    const ImGuiLastItemData item = g.LastItemData;
    bool labelHovered = false;
    const auto& extra = LastLabel();
    if (label[0] == '#' && extra.frame == g.FrameCount && extra.window == g.CurrentWindow &&
        std::abs(extra.rect.Max.y - item.Rect.Min.y) < ImGui::GetFrameHeightWithSpacing() * 2.f)
        labelHovered = ImGui::IsMouseHoveringRect(extra.rect.Min, extra.rect.Max);
    const bool disabled = (item.ItemFlags & ImGuiItemFlags_Disabled) != 0;
    ImGui::PushID(label);
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
        ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup) &&
        (labelHovered || ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup |
             ImGuiHoveredFlags_AllowWhenOverlappedByItem | ImGuiHoveredFlags_AllowWhenDisabled)))
        ImGui::OpenPopup("##value_clipboard");
    bool changed = false;
    if (ImGui::BeginPopup("##value_clipboard"))
    {
        if (ImGui::MenuItem(TranslateLabel("clipboard.copy", "Wert kopieren").c_str())) copy();
        if (ImGui::MenuItem(TranslateLabel("clipboard.paste", "Wert einfuegen").c_str(), nullptr, false, compatible && allowPaste && !disabled)) changed = paste();
        if (!compatible && !Clipboard().type.empty()) ImGui::TextDisabled(Translate("clipboard.type_mismatch"));
        ImGui::EndPopup();
    }
    ImGui::PopID();
    g.LastItemData = item;
    if (changed)
    {
        g.LastItemData.StatusFlags |= ImGuiItemStatusFlags_Edited | ImGuiItemStatusFlags_HasDeactivated | ImGuiItemStatusFlags_Deactivated;
        g.DeactivatedItemData.HasBeenEditedBefore = true;
    }
    return changed;
}

template<typename T>
inline bool ScalarMenu(const char* label, T* data, const char* type, T min = T{}, T max = T{})
{
    return Menu(label, [=] { Copy(type, data, sizeof(T)); }, Compatible(type, sizeof(T)), [=] {
        T value = *data;
        if (!Paste(type, &value, sizeof(T), false)) return false;
        if (min < max) value = std::clamp(value, min, max);
        if (value == *data) return false;
        NotifyPaste(); *data = value; return true;
    });
}
inline bool FloatsMenu(const char* label, float* data, int count, const char* type, float min = 0, float max = 0)
{
    bool valid = Compatible(type, sizeof(float) * count);
    if (valid) for (int i = 0; i < count; ++i) { float v; std::memcpy(&v, Clipboard().bytes.data() + i*sizeof(float), sizeof(float)); valid &= std::isfinite(v); }
    return Menu(label, [=] { Copy(type, data, sizeof(float)*count); }, valid, [=] {
        std::array<float,4> values{}; std::copy_n(data, count, values.data());
        if (!Paste(type, values.data(), sizeof(float)*count, false)) return false;
        if (min < max) for (int i=0;i<count;++i) values[i] = std::clamp(values[i],min,max);
        if (std::equal(values.begin(), values.begin()+count, data)) return false;
        NotifyPaste(); std::copy_n(values.data(), count, data); return true;
    });
}
inline bool StringMenu(const char* label, std::string& value, const char* type = "string", bool allow = true)
{ return Menu(label, [&] { CopyText(type, value); }, Clipboard().type == type, [&] { return PasteText(type,value); }, allow); }
// Label-left grid. While a scope is alive, the wrappers below draw their label
// in a shared left column of the scope's window and the widget in the column to
// its right. Other windows (popups, child windows) keep the default ImGui layout,
// and so does a widget placed behind SameLine().
// rowLines: a faint line above every row, from rowLeft to the window's right edge,
// except for a row directly below noLineUntilY (a section header).
struct RowLayout { ImGuiWindow* window = nullptr; float columnX = 0.f; bool rowLines = false; float rowLeft = 0.f;
                   float noLineUntilY = -FLT_MAX; };
inline RowLayout& ActiveRowLayout() { static RowLayout layout; return layout; }
// Label column width for a row area of the given width.
inline float LabelColumnFor(float width) { return std::clamp(width * 0.36f, 92.f, 150.f); }
struct InlineLabelScope
{
    RowLayout previous;
    InlineLabelScope() : InlineLabelScope(LabelColumnFor(ImGui::GetContentRegionAvail().x)) {}
    // Fixed label column, so separate areas of one window share the same grid.
    // A nested scope in the same window keeps the row lines of the outer one.
    explicit InlineLabelScope(float column) : previous(ActiveRowLayout())
    {
        ImGuiWindow* window = ImGui::GetCurrentWindow();
        const bool sameWindow = previous.window == window;
        ActiveRowLayout() = {window, ImGui::GetCursorScreenPos().x + column,
                             sameWindow && previous.rowLines, previous.rowLeft, previous.noLineUntilY};
    }
    ~InlineLabelScope() { ActiveRowLayout() = previous; }
    InlineLabelScope(const InlineLabelScope&) = delete;
    InlineLabelScope& operator=(const InlineLabelScope&) = delete;
};
inline bool RowScopeActive() { return ActiveRowLayout().window == GImGui->CurrentWindow && GImGui->CurrentWindow != nullptr; }

// The editor's property grid (doc/EDITOR_UI_RULES.md), used by the inspector,
// the Scene panel and the settings windows: label-left rows on one column,
// faint lines between rows, compact rows, left-aligned drag values.
// Create it after Begin() of the window (or tab) that holds the rows.
struct GridScope
{
    float previousAlign = 0.5f;
    InlineLabelScope rows;   // after the style push (member order), so it sees the compact metrics
    GridScope() : previousAlign(PushStyle()), rows()
    {
        ActiveRowLayout().rowLines = true;
        ActiveRowLayout().rowLeft = ImGui::GetCursorScreenPos().x;
    }
    ~GridScope()
    {
        ImGui::SetKromValueTextAlign(previousAlign);
        ImGui::PopStyleVar(2);
    }
    GridScope(const GridScope&) = delete;
    GridScope& operator=(const GridScope&) = delete;

private:
    static float PushStyle()
    {
        const ImGuiStyle& style = ImGui::GetStyle();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                            ImVec2(style.FramePadding.x, std::max(2.f, std::round(style.FramePadding.y * 0.6f))));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                            ImVec2(style.ItemSpacing.x, std::max(3.f, std::round(style.ItemSpacing.y * 0.7f))));
        return ImGui::SetKromValueTextAlign(0.f);
    }
};

// Search of the settings windows. While `filter` is set, card::Begin hides
// sections whose title, page or row labels do not contain it, and RowLabel
// highlights matching labels. While `recorder` is set, RowLabel appends its
// labels to it (the search index of the section being drawn).
struct SettingsSearch
{
    std::string filter;                  // lower case; empty = no search
    std::string* recorder = nullptr;
    bool indexing = false;               // record the labels of drawn sections
    bool indexAll = false;               // index pass: draw every section open
    bool showAll = false;                // the page name matched: every section of it
    const char* pendingTitle = nullptr;  // page title, drawn before its first match
    bool matched = false;                // a section of the current page matched
};
inline SettingsSearch& Search() { static SettingsSearch search; return search; }
inline std::unordered_map<ImGuiID, std::string>& SearchIndex()
{
    static std::unordered_map<ImGuiID, std::string> index;
    return index;
}
inline std::string LowerAscii(std::string_view text)
{
    std::string lower(text);
    for (char& c : lower)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return lower;
}
inline bool MatchesSearch(std::string_view text)
{
    const std::string& filter = Search().filter;
    return !filter.empty() && LowerAscii(text).find(filter) != std::string::npos;
}

// The label cell of the last grid row, for RowHint.
struct LastRowInfo
{
    ImGuiWindow* window = nullptr;
    int frame = -1;
    ImVec2 min{}, max{};
    float textRight = 0.f;
};
inline LastRowInfo& LastRow() { static LastRowInfo row; return row; }

inline void HintTooltip(const char* text)
{
    if (!ImGui::BeginTooltip()) return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

// Explanation of the last grid row: a small info glyph after its label, the
// text as tooltip over the label (doc/EDITOR_UI_RULES.md: no hint paragraphs).
inline void RowHint(const char* text, const char* glyph)
{
    const LastRowInfo& row = LastRow();
    if (row.window != ImGui::GetCurrentWindow() || row.frame != ImGui::GetFrameCount())
    {
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) HintTooltip(text);
        return;
    }
    const float size = std::round(ImGui::GetFontSize() * 0.85f);
    const float x = std::min(row.textRight + 4.f, row.max.x - size);
    const float y = (row.min.y + row.max.y - size) * 0.5f;
    ImGui::GetWindowDrawList()->AddText(nullptr, size, ImVec2(x, y), ImGui::GetColorU32(ImGuiCol_TextDisabled), glyph);
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
        ImGui::IsMouseHoveringRect(row.min, row.max))
        HintTooltip(text);
}

// Draws a label into the left column and leaves the cursor at the value column.
// The label stays the last item, so hover/click checks and the clipboard menu
// can use it; the next widget gets the full column width unless told otherwise.
inline void RowLabel(const char* text, const char* textEnd = nullptr, bool fullWidth = true)
{
    if (!textEnd) textEnd = text + std::strlen(text);
    if (!RowScopeActive())
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(text, textEnd);
        RememberLabel();
        ImGui::SameLine();
        return;
    }
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float width = std::max(40.f, ActiveRowLayout().columnX - pos.x - spacing);
    const float height = ImGui::GetFrameHeight();
    if (ActiveRowLayout().rowLines && pos.y > ActiveRowLayout().noLineUntilY + ImGui::GetStyle().ItemSpacing.y + 1.f)
    {
        ImGuiWindow* window = GImGui->CurrentWindow;
        // A filled 1px rect stays crisp where an anti-aliased line would blur over two rows.
        const float y = std::floor(pos.y - ImGui::GetStyle().ItemSpacing.y * 0.5f);
        window->DrawList->AddRectFilled(ImVec2(std::min(ActiveRowLayout().rowLeft, pos.x), y),
                                        ImVec2(window->WorkRect.Max.x, y + 1.f),
                                        ImGui::GetColorU32(ImGuiCol_Separator));
    }
    ImGui::Dummy(ImVec2(width, height));
    const ImVec2 textSize = ImGui::CalcTextSize(text, textEnd);
    const float textY = pos.y + (height - textSize.y) * 0.5f;
    const float maxX = pos.x + width;
    SettingsSearch& search = Search();
    if (search.recorder)
        search.recorder->append(LowerAscii(std::string_view(text, static_cast<size_t>(textEnd - text)))).push_back('\n');
    const bool found = !search.filter.empty() && MatchesSearch(std::string_view(text, static_cast<size_t>(textEnd - text)));
    if (found) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextLink));
    ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), ImVec2(pos.x, textY), ImVec2(maxX, textY + textSize.y),
                              maxX, text, textEnd, &textSize);
    if (found) ImGui::PopStyleColor();
    LastRow() = {GImGui->CurrentWindow, ImGui::GetFrameCount(), pos, ImVec2(maxX, pos.y + height),
                 pos.x + std::min(textSize.x, width)};
    RememberLabel();
    if (textSize.x > width && ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", std::string(text, textEnd).c_str());
    ImGui::SameLine(0.f, spacing);
    if (fullWidth) ImGui::SetNextItemWidth(-FLT_MIN);
}

// Starts a grid row for a widget with an ImGui label. Returns the id to pass to
// the widget: the label itself when no row applies, otherwise its hidden part.
inline const char* RowId(const char* label, std::string& storage, bool fullWidth = true)
{
    ImGuiWindow* window = GImGui->CurrentWindow;
    if (!RowScopeActive() || window->DC.IsSameLine) return label;
    const char* end = ImGui::FindRenderedTextEnd(label);
    if (end == label) return label;
    const char* hidden = std::strstr(label, "##");
    storage = hidden ? std::string(hidden) : std::string("##") + label;
    RowLabel(label, end, fullWidth);
    return storage.c_str();
}

// DragFloat3 with coloured axis badges. Grouped like ImGui::DragFloat3, so the
// item state seen by edit-commit and clipboard code stays the same. The theme is
// authored in linear space, hence the converted sRGB colours.
inline bool DragAxes3(const char* id, float* value, float speed, float min, float max, const char* format, ImGuiSliderFlags flags)
{
    static const ImVec4 kAxes[3] = {
        ImVec4(0.745f, 0.048f, 0.065f, 1.f), ImVec4(0.171f, 0.552f, 0.048f, 1.f), ImVec4(0.034f, 0.188f, 0.831f, 1.f)};
    static const ImVec4 kInk[3] = {
        ImVec4(1.f, 1.f, 1.f, 1.f), ImVec4(0.005f, 0.01f, 0.005f, 1.f), ImVec4(1.f, 1.f, 1.f, 1.f)};
    static const char* const kLetters[3] = {"X", "Y", "Z"};
    const float gap = 4.f;
    const float height = ImGui::GetFrameHeight();
    const float total = std::max(3.f * (height + 12.f), ImGui::CalcItemWidth());
    const float rounding = ImGui::GetStyle().FrameRounding;
    bool changed = false;
    ImGui::BeginGroup();
    ImGui::PushID(id);
    for (int i = 0; i < 3; ++i)
    {
        ImGui::PushID(i);
        if (i > 0) ImGui::SameLine(0.f, gap);
        const float cell = (total - 2.f * gap) / 3.f;
        const ImVec2 badge = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(height, height));
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        drawList->AddRectFilled(badge, ImVec2(badge.x + height, badge.y + height), ImGui::GetColorU32(kAxes[i]),
                                rounding, ImDrawFlags_RoundCornersLeft);
        const ImVec2 letter = ImGui::CalcTextSize(kLetters[i]);
        drawList->AddText(ImVec2(badge.x + (height - letter.x) * 0.5f, badge.y + (height - letter.y) * 0.5f),
                          ImGui::GetColorU32(kInk[i]), kLetters[i]);
        ImGui::SameLine(0.f, 0.f);
        ImGui::SetNextItemWidth(std::max(1.f, cell - height));
        changed |= ImGui::DragFloat("##axis", &value[i], speed, min, max, format, flags);
        ImGui::PopID();
    }
    ImGui::PopID();
    ImGui::EndGroup();
    return changed;
}

inline bool DragFloat(const char* label, float* value, float speed=1.f, float min=0.f, float max=0.f, const char* format="%.3f", ImGuiSliderFlags flags=0)
{
    std::string rowId; label = RowId(label, rowId);
    const bool changed = ImGui::DragFloat(label, value, speed, min, max, format, flags);
    return FloatsMenu(label,value,1,"float",min,max) || changed;
}
inline bool DragFloat2(const char* label, float* value, float speed=1.f, float min=0.f, float max=0.f, const char* format="%.3f", ImGuiSliderFlags flags=0)
{
    std::string rowId; label = RowId(label, rowId);
    const bool changed = ImGui::DragFloat2(label, value, speed, min, max, format, flags);
    return FloatsMenu(label,value,2,"float2",min,max) || changed;
}
inline bool DragFloat3(const char* label, float* value, float speed=1.f, float min=0.f, float max=0.f, const char* format="%.3f", ImGuiSliderFlags flags=0)
{
    std::string rowId; label = RowId(label, rowId);
    const bool changed = RowScopeActive() ? DragAxes3(label, value, speed, min, max, format, flags)
                                          : ImGui::DragFloat3(label, value, speed, min, max, format, flags);
    if (std::strcmp(label,"##pos")==0 || std::strcmp(label,"##rot")==0 || std::strcmp(label,"##scl")==0) return changed;
    return FloatsMenu(label,value,3,"float3",min,max) || changed;
}
inline bool DragFloat4(const char* label, float* value, float speed=1.f, float min=0.f, float max=0.f, const char* format="%.3f", ImGuiSliderFlags flags=0)
{
    std::string rowId; label = RowId(label, rowId);
    const bool changed = ImGui::DragFloat4(label, value, speed, min, max, format, flags);
    return FloatsMenu(label,value,4,"float4",min,max) || changed;
}
inline bool ColorEdit3(const char* label, float* value, ImGuiColorEditFlags flags=0)
{ std::string rowId; label = RowId(label, rowId); const bool changed = ImGui::ColorEdit3(label,value,flags); return FloatsMenu(label,value,3,"color3",(flags & ImGuiColorEditFlags_HDR)?0.f:0.f,(flags & ImGuiColorEditFlags_HDR)?0.f:1.f) || changed; }
inline bool ColorEdit4(const char* label, float* value, ImGuiColorEditFlags flags=0)
{ std::string rowId; label = RowId(label, rowId); const bool changed = ImGui::ColorEdit4(label,value,flags); return FloatsMenu(label,value,4,"color4",(flags & ImGuiColorEditFlags_HDR)?0.f:0.f,(flags & ImGuiColorEditFlags_HDR)?0.f:1.f) || changed; }
inline bool DragInt(const char* label, int* value, float speed=1, int min=0, int max=0, const char* format="%d", ImGuiSliderFlags flags=0)
{ std::string rowId; label = RowId(label, rowId); const bool changed = ImGui::DragInt(label,value,speed,min,max,format,flags); return ScalarMenu(label,value,"int",min,max) || changed; }
inline bool InputInt(const char* label,int* value,int step=1,int fast=100,ImGuiInputTextFlags flags=0)
{ std::string rowId; label = RowId(label, rowId); const bool changed = ImGui::InputInt(label,value,step,fast,flags); return ScalarMenu(label,value,"int") || changed; }
inline bool Checkbox(const char* label,bool* value)
{ std::string rowId; label = RowId(label, rowId, false); const bool changed = ImGui::Checkbox(label,value); return ScalarMenu(label,value,"bool") || changed; }
// Choice between a few modes (doc/EDITOR_UI_RULES.md 3): one field split into
// segments, the active one filled like a checked box (Unity, Blender, Godot).
// Returns true when the choice changed.
inline bool Segmented(const char* label, int* value, const char* const items[], int count,
                      const char* const tips[] = nullptr)
{
    std::string rowId;
    const char* id = RowId(label, rowId);
    ImGui::PushID(id);
    const ImGuiStyle& style = ImGui::GetStyle();
    const float total = std::max(1.f, ImGui::CalcItemWidth());
    const float height = ImGui::GetFrameHeight();
    const ImVec2 start = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float rounding = style.FrameRounding;
    dl->AddRectFilled(start, ImVec2(start.x + total, start.y + height), ImGui::GetColorU32(ImGuiCol_FrameBg), rounding);
    const float segment = total / static_cast<float>(std::max(1, count));
    bool changed = false;
    for (int i = 0; i < count; ++i)
    {
        ImGui::SetCursorScreenPos(ImVec2(std::round(start.x + segment * static_cast<float>(i)), start.y));
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##segment", ImVec2(std::max(1.f, std::round(segment)), height)) && *value != i)
        {
            *value = i;
            changed = true;
        }
        const bool hovered = ImGui::IsItemHovered();
        if (tips && tips[i])
            ImGui::SetItemTooltip("%s", tips[i]);
        ImGui::PopID();
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        const bool selected = *value == i;
        if (selected)
            dl->AddRectFilled(ImVec2(min.x + 1.f, min.y + 1.f), ImVec2(max.x - 1.f, max.y - 1.f),
                              ImGui::GetColorU32(ImGuiCol_CheckboxSelectedBg), std::max(0.f, rounding - 1.f));
        else if (hovered)
            dl->AddRectFilled(ImVec2(min.x + 1.f, min.y + 1.f), ImVec2(max.x - 1.f, max.y - 1.f),
                              ImGui::GetColorU32(ImGuiCol_FrameBgHovered), std::max(0.f, rounding - 1.f));
        // A thin divider between two segments that are both off.
        if (i > 0 && !selected && *value != i - 1)
            dl->AddRectFilled(ImVec2(min.x, min.y + 4.f), ImVec2(min.x + 1.f, max.y - 4.f),
                              ImGui::GetColorU32(ImGuiCol_Separator));
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(selected ? ImGuiCol_Text : ImGuiCol_TextDisabled));
        // "icon  text" items keep only the icon when the segment is too narrow.
        const char* text = items[i];
        const char* textEnd = nullptr;
        const char* gap = std::strstr(text, "  ");
        if (gap && ImGui::CalcTextSize(text).x > max.x - min.x - 2.f * style.FramePadding.x)
            textEnd = gap;
        ImGui::RenderTextClipped(min, max, text, textEnd, nullptr, ImVec2(0.5f, 0.5f));
        ImGui::PopStyleColor();
    }
    ImGui::SetCursorScreenPos(start);
    ImGui::Dummy(ImVec2(total, height));
    ImGui::PopID();
    // Same clipboard type as Combo: a mode copies between both widgets.
    std::string type = "enum:";
    for (int i = 0; i < count; ++i) { type += items[i]; type.push_back('\x1f'); }
    return ScalarMenu(id, value, type.c_str(), 0, std::max(0, count - 1)) || changed;
}

// Ranged values are drag fields like every other number of the grid (no slider
// bar). A full drag over ~300 px covers the range; the range stays clamped.
inline float RangeDragSpeed(double min, double max, ImGuiSliderFlags flags)
{
    return (flags & ImGuiSliderFlags_Logarithmic) ? 1.f / 300.f : static_cast<float>((max - min) / 300.0);
}
inline bool SliderFloat(const char* label,float* value,float min,float max,const char* format="%.3f",ImGuiSliderFlags flags=0)
{ std::string rowId; label = RowId(label, rowId); const bool changed = ImGui::DragFloat(label,value,RangeDragSpeed(min,max,flags),min,max,format,flags|ImGuiSliderFlags_AlwaysClamp); return FloatsMenu(label,value,1,"float",min,max) || changed; }
inline bool SliderInt(const char* label,int* value,int min,int max,const char* format="%d",ImGuiSliderFlags flags=0)
{ std::string rowId; label = RowId(label, rowId); const bool changed = ImGui::DragInt(label,value,((flags & ImGuiSliderFlags_Logarithmic) ? RangeDragSpeed(min,max,flags) : std::max(0.05f,RangeDragSpeed(min,max,flags))),min,max,format,flags|ImGuiSliderFlags_AlwaysClamp); return ScalarMenu(label,value,"int",min,max) || changed; }
inline bool InputText(const char* label,char* buffer,size_t capacity,ImGuiInputTextFlags flags=0,ImGuiInputTextCallback callback=nullptr,void* user=nullptr)
{
    std::string rowId; label = RowId(label, rowId);
    const bool changed = ImGui::InputText(label,buffer,capacity,flags,callback,user);
    const bool pasted = Menu(label,[&] { CopyText("string",buffer); },Clipboard().type=="string" && Clipboard().text.size()<capacity,[&] {
        std::string value(buffer); if (!PasteText("string",value)) return false;
        std::memcpy(buffer,value.c_str(),value.size()+1); return true;
    }, (flags & ImGuiInputTextFlags_ReadOnly)==0);
    return pasted || changed;
}
inline bool Combo(const char* label,int* value,const char* const items[],int count,int height=-1)
{
    std::string type="enum:"; for(int i=0;i<count;++i) { type += items[i]; type.push_back('\x1f'); }
    std::string rowId; label = RowId(label, rowId);
    const bool changed=ImGui::Combo(label,value,items,count,height);
    return ScalarMenu(label,value,type.c_str(),0,std::max(0,count-1)) || changed;
}
inline bool Combo(const char* label,int* value,const char* items,int height=-1)
{
    std::vector<const char*> entries;
    for(const char* p=items;*p;p+=std::strlen(p)+1) entries.push_back(p);
    return Combo(label,value,entries.data(),static_cast<int>(entries.size()),height);
}
} // namespace engine::renderer::addons::editor::value_ui
