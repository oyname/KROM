#pragma once
// Shared look of the inspector: sections drawn as cards with a header (fold
// triangle, coloured icon, title), and the save button with its disk icon.
// Editors outside the inspector use these so all windows follow one design.

#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/editor/EditorIcons.hpp"
#include "addons/editor/EditorTheme.hpp"
#include "addons/editor/EditorValueClipboard.hpp"
#include "imgui.h"

#include <algorithm>
#include <string>

namespace engine::renderer::addons::editor::card {

inline constexpr float kInset = 6.f;

struct Card
{
    ImDrawListSplitter splitter;
    ImDrawList* drawList = nullptr;
    ImVec2 min{};
    float right = 0.f;
    float headerBottom = 0.f;
    bool open = false;
    bool skipped = false;              // hidden by the settings search; End() does nothing
    ImVec2 headerMin{}, headerMax{};
    float titleRight = 0.f;
    std::string* previousRecorder = nullptr;
    bool disabledBody = false;         // switched-off section shown by the search
};

// Draws the page title once, before the first section of a page that the
// settings search shows.
inline void DrawPendingSearchTitle()
{
    value_ui::SettingsSearch& search = value_ui::Search();
    if (!search.pendingTitle) return;
    if (search.matched) ImGui::Dummy(ImVec2(0.f, 6.f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextUnformatted(search.pendingTitle);
    ImGui::PopStyleColor();
    search.pendingTitle = nullptr;
}

// Starts a section: a header bar across the full width (fold triangle,
// optional on/off checkbox, coloured icon, title), like a component header in
// the inspector, and its rows below. No box around it (doc/EDITOR_UI_RULES.md).
// With `enabled` the section is a feature that can be switched off: its rows
// show only while it is on (Unity's post-processing overrides).
// Returns whether the rows are drawn; End() must be called either way.
inline bool BeginSection(Card& card, const char* id, const char* title, const char* glyph, ImU32 iconColor,
                         float width, bool defaultOpen, bool* enabled, bool canToggle)
{
    card.open = false;
    card.skipped = false;
    card.drawList = nullptr;
    card.previousRecorder = nullptr;
    card.disabledBody = false;
    value_ui::SettingsSearch& search = value_ui::Search();
    std::string* labels = nullptr;
    bool forceOpen = false;
    if (search.indexing || !search.filter.empty())
    {
        labels = &value_ui::SearchIndex()[ImHashStr(id)];
        forceOpen = search.indexAll;
        if (!search.filter.empty() && !search.indexAll)
        {
            const bool match = search.showAll || value_ui::MatchesSearch(title) ||
                               labels->find(search.filter) != std::string::npos;
            if (!match)
            {
                card.skipped = true;
                return false;
            }
            DrawPendingSearchTitle();
            search.matched = true;
            forceOpen = true;
        }
    }

    ImGui::Dummy(ImVec2(0.f, 3.f));
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const float contentWidth = width > 0.f ? width : ImGui::GetContentRegionAvail().x;
    card.drawList = ImGui::GetWindowDrawList();
    card.min = start;
    card.right = start.x + contentWidth;

    ImGui::PushID(id);
    bool& open = *ImGui::GetStateStorage()->GetBoolRef(ImGui::GetID("##card_open"), defaultOpen);
    const float headerHeight = ImGui::GetFontSize() + 12.f;
    if (enabled)
        ImGui::SetNextItemAllowOverlap();
    if (ImGui::InvisibleButton("##card_header", ImVec2(std::max(1.f, contentWidth), headerHeight)))
        open = !open;
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    const float mid = (min.y + max.y) * 0.5f;
    ImDrawList* dl = card.drawList;
    dl->AddRectFilled(min, max, ImGui::GetColorU32(hovered ? theme::kMenuHover : theme::kPanel), 0.f);

    float x = min.x + 26.f;
    if (enabled)
    {
        const ImVec2 after = ImGui::GetCursorScreenPos();
        const float box = ImGui::GetFrameHeight();
        ImGui::SetCursorScreenPos(ImVec2(x - 2.f, mid - box * 0.5f));
        ImGui::BeginDisabled(!canToggle);
        const bool wasOn = *enabled;
        ImGui::Checkbox("##section_enabled", enabled);
        if (*enabled && !wasOn)
            open = true;
        ImGui::EndDisabled();
        ImGui::SetCursorScreenPos(after);
        x += std::round(ImGui::GetFontSize() + 8.f);
    }
    ImGui::PopID();

    const bool on = !enabled || *enabled;
    // The search and its index pass also show switched-off sections, greyed out.
    const bool shown = forceOpen || (on && open);
    const ImU32 textColor = ImGui::GetColorU32(on ? ImGuiCol_Text : ImGuiCol_TextDisabled);
    if (shown)
        dl->AddTriangleFilled(ImVec2(min.x + 10, mid - 3), ImVec2(min.x + 18, mid - 3), ImVec2(min.x + 14, mid + 3), textColor);
    else
        dl->AddTriangleFilled(ImVec2(min.x + 11, mid - 4), ImVec2(min.x + 11, mid + 4), ImVec2(min.x + 17, mid), textColor);
    if (glyph)
    {
        DrawIcon(dl, glyph, ImVec2(x + 7.f, mid), 17.f, on ? iconColor : ImGui::GetColorU32(ImGuiCol_TextDisabled));
        x += 23.f;
    }
    const bool found = value_ui::MatchesSearch(title);
    dl->PushClipRect(min, max, true);
    dl->AddText(ImVec2(x, mid - ImGui::GetFontSize() * 0.5f),
                found ? ImGui::GetColorU32(ImGuiCol_TextLink) : textColor, title);
    dl->PopClipRect();

    card.headerMin = min;
    card.headerMax = max;
    card.titleRight = x + ImGui::CalcTextSize(title).x;
    card.headerBottom = max.y;
    card.open = shown;
    // The first row under the header gets no row line.
    if (value_ui::RowScopeActive())
        value_ui::ActiveRowLayout().noLineUntilY = max.y;
    if (shown)
    {
        ImGui::Indent(kInset);
        card.disabledBody = !on;
        if (card.disabledBody)
            ImGui::BeginDisabled();
        // Hints of the rows above this section do not belong to it.
        value_ui::LastRow().frame = -1;
        if (labels)
        {
            labels->clear();
            card.previousRecorder = search.recorder;
            search.recorder = labels;
        }
    }
    return shown;
}

inline bool Begin(Card& card, const char* id, const char* title, const char* glyph, ImU32 iconColor,
                  float width = 0.f, bool defaultOpen = true)
{
    return BeginSection(card, id, title, glyph, iconColor, width, defaultOpen, nullptr, true);
}

// A section with an on/off checkbox in its header. `canToggle` false greys the
// checkbox out (feature not available in this host).
inline bool BeginToggle(Card& card, const char* id, const char* title, const char* glyph, ImU32 iconColor,
                        bool* enabled, bool canToggle = true)
{
    return BeginSection(card, id, title, glyph, iconColor, 0.f, true, enabled, canToggle);
}

// Explanation of a whole section: info glyph after the title, text as tooltip.
inline void HeaderHint(const Card& card, const char* text)
{
    if (card.skipped || !card.drawList) return;
    const float size = std::round(ImGui::GetFontSize() * 0.85f);
    const float mid = (card.headerMin.y + card.headerMax.y) * 0.5f;
    card.drawList->AddText(nullptr, size, ImVec2(card.titleRight + 6.f, mid - size * 0.5f),
                           ImGui::GetColorU32(ImGuiCol_TextDisabled), ICON_LC_INFO);
    if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(card.headerMin, card.headerMax))
        value_ui::HintTooltip(text);
}

inline void End(Card& card)
{
    if (card.skipped)
        return;
    if (card.open)
    {
        if (card.disabledBody)
            ImGui::EndDisabled();
        value_ui::Search().recorder = card.previousRecorder;
        ImGui::Unindent(kInset);
        ImGui::Dummy(ImVec2(0.f, 2.f));
    }
}

// The one save button of all editors: disk icon and label.
inline bool SaveButton(const std::string& label)
{
    return ImGui::Button((std::string(ICON_LC_SAVE "  ") + label).c_str());
}

} // namespace engine::renderer::addons::editor::card

#endif // KROM_EDITOR_HAS_IMGUI
