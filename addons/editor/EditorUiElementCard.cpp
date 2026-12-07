// =============================================================================
// KROM Engine - addons/editor/EditorUiElementCard.cpp
// Inspector card for the elements selected in the UI window: place, size, colors,
// frame and text. It shows the values of the last selected element; a change goes
// to all selected ones.
// =============================================================================
#include "addons/editor/EditorUiWindow.hpp"

#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/editor/EditorCard.hpp"
#include "addons/editor/EditorIcons.hpp"
#include "addons/editor/EditorLocalization.hpp"
#include "addons/editor/EditorTheme.hpp"
#include "addons/editor/EditorValueClipboard.hpp"
#include "imgui_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace engine::renderer::addons::editor {

using namespace engine::addons::ui;

namespace {

class ElementCard
{
public:
    ElementCard(EditorFrameContext& ctx, ui_window::Document& doc, const UiElement& element)
        : m_ctx(ctx), m_doc(doc), m_e(element) {}

    void Draw()
    {
        Name();
        Flag("ui_editor.visible", m_e.visible, [](UiElement& e, bool v) { e.visible = v; });
        Number("ui_editor.opacity", m_e.opacity, 0.005f, 0.f, 1.f, "%.2f", [](UiElement& e, float v) { e.opacity = v; });
        Section("ui_editor.section_place");
        Anchor();
        Axis(true);
        Axis(false);
        Padding();
        Section(m_e.type == UiElementType::Text ? "ui_editor.section_text_color" : "ui_editor.section_color");
        Fill();
        if (m_e.type == UiElementType::Panel)
            Panel();
        else
            Text();
    }

private:
    // --- Writing --------------------------------------------------------------
    // set(element, value) for every selected element, as part of the running edit.
    template<typename Set>
    void ForAll(Set&& set)
    {
        ui_window::BeginEdit(m_doc);
        for (const std::string& path : m_doc.selection)
            if (UiElement* element = FindUiElement(m_doc.layout, path))
                set(*element);
    }

    // The same with the place of the element; hidden ones have none and are left out.
    template<typename Set>
    void ForAllPlaced(Set&& set)
    {
        struct Placed { std::string path; UiRect rect, area; };
        std::vector<Placed> placed;
        for (const std::string& path : m_doc.selection)
            if (const int box = m_doc.Box(path); box >= 0)
                placed.push_back({path, m_doc.solved.boxes[static_cast<size_t>(box)].rect, UiParentArea(m_doc.solved, static_cast<size_t>(box))});
        ui_window::BeginEdit(m_doc);
        for (const Placed& p : placed)
            if (UiElement* element = FindUiElement(m_doc.layout, p.path))
                set(*element, p.rect, p.area);
    }

    // --- Rows -----------------------------------------------------------------
    static std::string Label(const char* key) { return std::string(Translate(key)) + "##" + key; }
    static void Tip(const char* key)
    {
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Translate(key));
    }
    static void Section(const char* key)
    {
        ImGui::Dummy(ImVec2(0.f, 3.f));
        value_ui::TextDisabled("%s", Translate(key));
    }

    template<typename Set>
    void Number(const char* key, float value, float speed, float low, float high, const char* format, Set&& set)
    {
        if (value_ui::DragFloat(Label(key).c_str(), &value, speed, low, high, format, ImGuiSliderFlags_AlwaysClamp))
            ForAll([&](UiElement& e) { set(e, value); });
    }

    template<typename Set>
    void Flag(const char* key, bool value, Set&& set)
    {
        if (value_ui::Checkbox(Label(key).c_str(), &value))
            ForAll([&](UiElement& e) { set(e, value); });
    }

    template<typename Set>
    void Choice(const char* key, int value, std::initializer_list<const char*> keys, Set&& set)
    {
        std::vector<const char*> names;
        for (const char* each : keys)
            names.push_back(Translate(each));
        if (value_ui::Combo(Label(key).c_str(), &value, names.data(), static_cast<int>(names.size())))
            ForAll([&](UiElement& e) { set(e, value); });
    }

    // Layout colors are sRGB. The editor draws linear colors, so the swatch gets a
    // converted one; the text field shows the value of the file.
    template<typename Set>
    void Color(const char* key, const math::Vec4& color, Set&& set)
    {
        ImGui::PushID(key);
        value_ui::RowLabel(Translate(key), nullptr, false);
        float linear[4]{theme::SrgbToLinear(color.x), theme::SrgbToLinear(color.y), theme::SrgbToLinear(color.z), color.w};
        if (ImGui::ColorEdit4("##swatch", linear, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_AlphaPreviewHalf))
        {
            const auto srgb = [](float c) {
                c = std::clamp(c, 0.f, 1.f);
                return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.f / 2.4f) - 0.055f;
            };
            const math::Vec4 value{srgb(linear[0]), srgb(linear[1]), srgb(linear[2]), std::clamp(linear[3], 0.f, 1.f)};
            ForAll([&](UiElement& e) { set(e, value); });
        }
        ImGui::SameLine();
        char text[16];
        const auto byte = [](float c) { return static_cast<unsigned>(std::lround(std::clamp(c, 0.f, 1.f) * 255.f)); };
        std::snprintf(text, sizeof(text), "#%02X%02X%02X%02X", byte(color.x), byte(color.y), byte(color.z), byte(color.w));
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputText("##hex", text, sizeof(text), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll) ||
            ImGui::IsItemDeactivatedAfterEdit())
        {
            const std::string digits = text[0] == '#' ? text + 1 : text;
            if ((digits.size() == 6u || digits.size() == 8u) && digits.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos)
            {
                unsigned long value = std::strtoul(digits.c_str(), nullptr, 16);
                if (digits.size() == 6u)
                    value = (value << 8u) | 0xFFul;
                const auto channel = [&](unsigned shift) { return static_cast<float>((value >> shift) & 0xFFul) / 255.f; };
                const math::Vec4 parsed{channel(24u), channel(16u), channel(8u), channel(0u)};
                ForAll([&](UiElement& e) { set(e, parsed); });
            }
        }
        Tip("ui_editor.hex_tip");
        ImGui::PopID();
    }

    // --- Parts ----------------------------------------------------------------
    void Name()
    {
        if (m_doc.selection.size() > 1u)
        {
            value_ui::TextDisabled("%s", TranslateWithValue("ui_editor.several", std::to_string(m_doc.selection.size())).c_str());
            return;
        }
        char buffer[256];
        std::snprintf(buffer, sizeof(buffer), "%s", m_e.name.c_str());
        value_ui::RowLabel(Translate("ui_editor.name"));
        (void)ImGui::InputText("##ui_name", buffer, sizeof(buffer));
        if (ImGui::IsItemDeactivatedAfterEdit() && m_e.name != buffer)
        {
            ui_window::BeginEdit(m_doc);
            ui_window::Select(m_doc, {RenameUiElement(m_doc.layout, std::string(m_doc.selection.back()), buffer)});
        }
        Tip("ui_editor.name_tip");
    }

    // Nine points: to which corner, edge or middle of the parent the element holds.
    void Anchor()
    {
        value_ui::RowLabel(Translate("ui_editor.anchor"), nullptr, false);
        ImGui::BeginGroup();
        const float cell = std::round(ImGui::GetFrameHeight() * 0.8f);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        dl->AddRectFilled(origin, ImVec2(origin.x + cell * 3.f, origin.y + cell * 3.f), theme::U32(theme::kField), 3.f);
        dl->AddRect(origin, ImVec2(origin.x + cell * 3.f, origin.y + cell * 3.f), theme::U32(theme::kBorder), 3.f);
        for (int y = 0; y < 3; ++y)
            for (int x = 0; x < 3; ++x)
            {
                ImGui::PushID(y * 3 + x);
                const ImVec2 min(origin.x + cell * static_cast<float>(x), origin.y + cell * static_cast<float>(y));
                ImGui::SetCursorScreenPos(min);
                if (ImGui::InvisibleButton("##anchor", ImVec2(cell, cell)))
                    ForAllPlaced([&](UiElement& e, const UiRect& rect, const UiRect& area) {
                        SetUiAnchor(e.x, static_cast<UiAnchor>(x), area.x, area.width, rect.x, rect.width);
                        SetUiAnchor(e.y, static_cast<UiAnchor>(y), area.y, area.height, rect.y, rect.height);
                    });
                const bool current = static_cast<int>(m_e.x.anchor) == x && static_cast<int>(m_e.y.anchor) == y;
                const ImVec2 middle(min.x + cell * 0.5f, min.y + cell * 0.5f);
                dl->AddCircleFilled(middle, current ? 5.f : 3.f,
                                    theme::U32(current ? theme::kAccentHover : ImGui::IsItemHovered() ? theme::kText : theme::kTextDisabled));
                ImGui::PopID();
            }
        ImGui::EndGroup();
        Tip("ui_editor.anchor_tip");
    }

    void Axis(bool horizontal)
    {
        const UiAxis& axis = horizontal ? m_e.x : m_e.y;
        const auto of = [horizontal](UiElement& e) -> UiAxis& { return horizontal ? e.x : e.y; };
        ImGui::PushID(horizontal ? "x" : "y");
        if (axis.mode != UiSizeMode::Stretch)
        {
            constexpr const char* kOffsets[2][3]{{"ui_editor.from_left", "ui_editor.from_center", "ui_editor.from_right"},
                                                 {"ui_editor.from_top", "ui_editor.from_middle", "ui_editor.from_bottom"}};
            Number(kOffsets[horizontal ? 0 : 1][static_cast<int>(axis.anchor)], axis.offset, 1.f, -10000.f, 10000.f, "%.1f",
                   [&](UiElement& e, float v) { of(e).offset = v; });
        }

        int mode = static_cast<int>(axis.mode);
        const char* modes[]{Translate("ui_editor.size_fixed"), Translate("ui_editor.size_percent"),
                            Translate("ui_editor.size_stretch"), Translate("ui_editor.size_content")};
        value_ui::RowLabel(Translate(horizontal ? "ui_editor.width" : "ui_editor.height"), nullptr, false);
        const bool number = axis.mode == UiSizeMode::Fixed || axis.mode == UiSizeMode::Percent;
        const float available = ImGui::GetContentRegionAvail().x;
        ImGui::SetNextItemWidth(number ? available * 0.55f : available);
        if (ImGui::Combo("##mode", &mode, modes, 4))
            ForAllPlaced([&](UiElement& e, const UiRect& rect, const UiRect& area) {
                SetUiSizeMode(of(e), static_cast<UiSizeMode>(mode), horizontal ? area.width : area.height,
                              horizontal ? rect.width : rect.height);
            });
        Tip("ui_editor.size_tip");
        if (number)
        {
            float size = axis.size;
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::DragFloat("##size", &size, axis.mode == UiSizeMode::Percent ? 0.2f : 1.f, 0.f, 10000.f,
                                 axis.mode == UiSizeMode::Percent ? "%.1f %%" : "%.1f", ImGuiSliderFlags_AlwaysClamp))
                ForAll([&](UiElement& e) { of(e).size = size; });
        }
        if (axis.mode == UiSizeMode::Stretch)
            Pair(horizontal ? "ui_editor.margins_x" : "ui_editor.margins_y", axis.marginStart, axis.marginEnd, -10000.f,
                 [&](UiElement& e, bool second, float v) { (second ? of(e).marginEnd : of(e).marginStart) = v; });
        if (axis.mode != UiSizeMode::Fixed || axis.minSize > 0.f || axis.maxSize > 0.f)
        {
            Pair("ui_editor.limits", axis.minSize, axis.maxSize, 0.f,
                 [&](UiElement& e, bool second, float v) { (second ? of(e).maxSize : of(e).minSize) = v; });
            Tip("ui_editor.limits_tip");
        }
        ImGui::PopID();
    }

    // Only the changed one of the two values goes to the other elements.
    template<typename Set>
    void Pair(const char* key, float first, float second, float low, Set&& set)
    {
        float values[2]{first, second};
        if (!value_ui::DragFloat2(Label(key).c_str(), values, 1.f, low, 10000.f, "%.1f", ImGuiSliderFlags_AlwaysClamp))
            return;
        ForAll([&](UiElement& e) {
            if (values[0] != first) set(e, false, values[0]);
            if (values[1] != second) set(e, true, values[1]);
        });
    }

    void Padding()
    {
        const UiEdges& p = m_e.padding;
        Pair("ui_editor.padding_x", p.left, p.right, 0.f,
             [](UiElement& e, bool second, float v) { (second ? e.padding.right : e.padding.left) = v; });
        Tip("ui_editor.padding_tip");
        Pair("ui_editor.padding_y", p.top, p.bottom, 0.f,
             [](UiElement& e, bool second, float v) { (second ? e.padding.bottom : e.padding.top) = v; });
        Tip("ui_editor.padding_tip");
    }

    void Fill()
    {
        Choice("ui_editor.fill", static_cast<int>(m_e.fill.mode),
               {"ui_editor.fill_solid", "ui_editor.fill_horizontal", "ui_editor.fill_vertical", "ui_editor.fill_corners"},
               [](UiElement& e, int v) {
                   // The new corners start with the colors that were there.
                   const auto corners = e.fill.Corners();
                   e.fill.mode = static_cast<UiFillMode>(v);
                   if (e.fill.mode == UiFillMode::Vertical)
                       e.fill.colors = {corners[0], corners[2], corners[2], corners[3]};
                   else
                       e.fill.colors = corners;
               });
        const auto color = [&](const char* key, size_t index) {
            Color(key, m_e.fill.colors[index], [index](UiElement& e, const math::Vec4& v) { e.fill.colors[index] = v; });
        };
        switch (m_e.fill.mode)
        {
        case UiFillMode::Solid:
            color("ui_editor.color", 0u);
            break;
        case UiFillMode::Horizontal:
            color("ui_editor.color_left", 0u);
            color("ui_editor.color_right", 1u);
            break;
        case UiFillMode::Vertical:
            color("ui_editor.color_top", 0u);
            color("ui_editor.color_bottom", 1u);
            break;
        case UiFillMode::Corners:
            color("ui_editor.color_top_left", 0u);
            color("ui_editor.color_top_right", 1u);
            color("ui_editor.color_bottom_left", 2u);
            color("ui_editor.color_bottom_right", 3u);
            break;
        }
    }

    void Panel()
    {
        Section("ui_editor.section_frame");
        Number("ui_editor.corner_radius", m_e.cornerRadius, 0.5f, 0.f, 1000.f, "%.1f", [](UiElement& e, float v) { e.cornerRadius = v; });
        Number("ui_editor.border_width", m_e.borderWidth, 0.1f, 0.f, 200.f, "%.1f", [](UiElement& e, float v) { e.borderWidth = v; });
        if (m_e.borderWidth > 0.f)
            Color("ui_editor.border_color", m_e.borderColor, [](UiElement& e, const math::Vec4& v) { e.borderColor = v; });
    }

    static int GrowText(ImGuiInputTextCallbackData* data)
    {
        if (data->EventFlag == ImGuiInputTextFlags_CallbackResize)
        {
            auto& text = *static_cast<std::string*>(data->UserData);
            text.resize(static_cast<size_t>(data->BufTextLen));
            data->Buf = text.data();
        }
        return 0;
    }

    void Text()
    {
        Section("ui_editor.section_text");
        std::string text = m_e.text.text;
        if (ui_window::FocusTextField())
        {
            ui_window::FocusTextField() = false;
            ImGui::SetKeyboardFocusHere();
        }
        if (ImGui::InputTextMultiline("##ui_text", text.data(), text.capacity() + 1u,
                                      ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * 3.f + 10.f),
                                      ImGuiInputTextFlags_CallbackResize, GrowText, &text))
            ForAll([&](UiElement& e) { e.text.text = text; });

        Font();
        Number("ui_editor.text_size", m_e.text.size, 0.5f, 1.f, 1000.f, "%.1f", [](UiElement& e, float v) { e.text.size = v; });
        Choice("ui_editor.text_align_x", static_cast<int>(m_e.text.alignX),
               {"ui_editor.left", "ui_editor.center", "ui_editor.right"}, [](UiElement& e, int v) { e.text.alignX = static_cast<UiAnchor>(v); });
        Choice("ui_editor.text_align_y", static_cast<int>(m_e.text.alignY),
               {"ui_editor.top", "ui_editor.middle", "ui_editor.bottom"}, [](UiElement& e, int v) { e.text.alignY = static_cast<UiAnchor>(v); });
        Flag("ui_editor.wrap", m_e.text.wrap, [](UiElement& e, bool v) { e.text.wrap = v; });
        Choice("ui_editor.fit", static_cast<int>(m_e.text.fit),
               {"ui_editor.fit_overflow", "ui_editor.fit_ellipsis", "ui_editor.fit_shrink"},
               [](UiElement& e, int v) { e.text.fit = static_cast<UiTextFit>(v); });
        Tip("ui_editor.text_fit_tip");
        if (m_e.text.fit == UiTextFit::Shrink)
            Number("ui_editor.min_text_size", m_e.text.minSize, 0.5f, 1.f, 1000.f, "%.1f", [](UiElement& e, float v) { e.text.minSize = v; });
        Number("ui_editor.line_spacing", m_e.text.lineSpacing, 0.01f, 0.1f, 10.f, "%.2f", [](UiElement& e, float v) { e.text.lineSpacing = v; });
        if (m_e.fill.mode != UiFillMode::Solid)
        {
            Flag("ui_editor.fill_per_glyph", m_e.text.fillPerGlyph, [](UiElement& e, bool v) { e.text.fillPerGlyph = v; });
            Tip("ui_editor.fill_per_glyph_tip");
        }
        Section("ui_editor.section_effects");
        Number("ui_editor.outline", m_e.text.outlineWidth, 0.05f, 0.f, 32.f, "%.1f", [](UiElement& e, float v) { e.text.outlineWidth = v; });
        if (m_e.text.outlineWidth > 0.f)
            Color("ui_editor.outline_color", m_e.text.outlineColor, [](UiElement& e, const math::Vec4& v) { e.text.outlineColor = v; });
        Pair("ui_editor.shadow", m_e.text.shadowOffset.x, m_e.text.shadowOffset.y, -1000.f,
             [](UiElement& e, bool second, float v) { (second ? e.text.shadowOffset.y : e.text.shadowOffset.x) = v; });
        Tip("ui_editor.shadow_tip");
        if (m_e.text.shadowOffset.x != 0.f || m_e.text.shadowOffset.y != 0.f)
            Color("ui_editor.shadow_color", m_e.text.shadowColor, [](UiElement& e, const math::Vec4& v) { e.text.shadowColor = v; });
    }

    void Font()
    {
        value_ui::RowLabel(Translate("ui_editor.font"));
        const std::string current = m_e.text.font;
        const auto set = [&](const std::string& font) { ForAll([&](UiElement& e) { e.text.font = font; }); };
        if (ImGui::BeginCombo("##ui_font", current.empty() ? Translate("ui_editor.font_default") : current.c_str()))
        {
            static std::vector<std::string> fonts;
            if (ImGui::IsWindowAppearing())
                fonts = ui_window::ListFonts(m_ctx);
            if (ImGui::Selectable(Translate("ui_editor.font_default"), current.empty()))
                set({});
            for (const std::string& font : fonts)
                if (ImGui::Selectable(font.c_str(), font == current))
                    set(font);
            ImGui::EndCombo();
        }
        Tip("ui_editor.font_tip");
        if (ImGui::BeginDragDropTarget())
        {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("KROM_ASSET_FONT"))
                set(static_cast<const char*>(payload->Data));
            ImGui::EndDragDropTarget();
        }
    }

    EditorFrameContext& m_ctx;
    ui_window::Document& m_doc;
    const UiElement m_e;   // a copy: the rows change the layout while they are drawn
};

} // namespace

bool DrawUiElementCard(EditorFrameContext& ctx)
{
    ui_window::Document* doc = ui_window::VisibleDocument();
    if (!ctx.state.uiWindowOpen || !doc || !ctx.gameUi)
        return false;
    ui_window::Solve(ctx, *doc);
    const UiElement* element = doc->selection.empty() ? nullptr : FindUiElement(doc->layout, doc->selection.back());
    if (!element)
        return false;
    value_ui::InlineLabelScope rows;
    card::Card c;
    const bool text = element->type == UiElementType::Text;
    if (card::Begin(c, "##ui_element_card", Translate(text ? "ui_editor.text" : "ui_editor.panel"),
                    text ? ICON_LC_TYPE : ICON_LC_SQUARE, IM_COL32(110, 190, 235, 255)))
    {
        // Own ids per element: a field that is being typed in ends with the selection.
        ImGui::PushID(static_cast<int>(doc->id));
        ImGui::PushID(doc->selection.back().c_str());
        ElementCard(ctx, *doc, *element).Draw();
        ImGui::PopID();
        ImGui::PopID();
    }
    card::End(c);
    return true;
}

} // namespace engine::renderer::addons::editor

#endif
