// =============================================================================
// KROM Engine - addons/editor2d/Editor2DColliderInspector.cpp
// Inspector section "Collider 2D" (doc/EDITOR_UI_RULES.md): status, trigger,
// layer and mask, then the shapes; fitting to the sprite and hull from alpha.
// =============================================================================
#include "addons/editor2d/Editor2DInternal.hpp"

#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/editor/EditorComponentClipboard.hpp"
#include "addons/editor/EditorUIInternal.hpp"
#include "addons/editor/EditorValueClipboard.hpp"
#include "addons/editor2d/Editor2DUndo.hpp"
#include "addons/sprite2d/Collision2D.hpp"

#include <algorithm>
#include <bit>
#include <cstdio>

namespace engine::renderer::addons::editor::editor2d {

using namespace detail;

namespace {

constexpr ImU32 kColliderColor = IM_COL32(110, 220, 120, 255);

std::string Label(const char* key, const char* id) { return TranslateLabel(key, id); }

// The name of a collision layer, or "Layer n" when it has none.
std::string LayerName(uint32_t layer)
{
    const auto& names = Get().layers.collisionNames;
    if (layer < names.size() && !names[layer].empty())
        return names[layer];
    char text[32];
    std::snprintf(text, sizeof(text), "%s %u", Translate("collider2d.layer_n"), layer);
    return text;
}

// A full-width button of a card row; "on" draws it highlighted (a toggle).
bool RowButton(const std::string& label, bool on = false)
{
    if (on)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, theme::kSelected);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::kMenuOpen);
    }
    const bool clicked = EditorSectionButton(label.c_str(), -1.f);
    if (on)
        ImGui::PopStyleColor(2);
    return clicked;
}

// The layer of the collider: a list of the named layers (the settings window names them).
bool DrawLayerField(uint32_t& layer)
{
    bool changed = false;
    value_ui::RowLabel(Translate("collider2d.layer"));
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##collider2d_layer", LayerName(layer).c_str()))
    {
        const auto& names = Get().layers.collisionNames;
        for (uint32_t i = 0; i < names.size(); ++i)
        {
            if (names[i].empty() && i != layer)
                continue;
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable(LayerName(i).c_str(), i == layer))
            {
                layer = i;
                changed = true;
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered())
        value_ui::HintTooltip(Translate("collider2d.layer_tip"));
    return changed;
}

// Layers it collides with: a button with the summary, a popup with the named layers.
bool DrawMaskField(uint32_t& mask)
{
    bool changed = false;
    std::string summary;
    if (mask == 0xFFFFFFFFu)
        summary = Translate("collider2d.mask_all");
    else if (mask == 0u)
        summary = Translate("collider2d.mask_none");
    else
        for (uint32_t i = 0; i < sprite2d::kCollider2DLayerCount; ++i)
            if ((mask >> i) & 1u)
                summary += (summary.empty() ? "" : ", ") + LayerName(i);
    value_ui::RowLabel(Translate("collider2d.mask"));
    if (ImGui::Button((summary + "###collider2d_mask").c_str(), ImVec2(-FLT_MIN, 0.f)))
        ImGui::OpenPopup("##collider2d_mask_popup");
    if (ImGui::IsItemHovered())
        value_ui::HintTooltip(Translate("collider2d.mask_tip"));
    if (ImGui::BeginPopup("##collider2d_mask_popup"))
    {
        if (ImGui::MenuItem(Translate("collider2d.mask_all"), nullptr, mask == 0xFFFFFFFFu))
        {
            mask = 0xFFFFFFFFu;
            changed = true;
        }
        if (ImGui::MenuItem(Translate("collider2d.mask_none"), nullptr, mask == 0u))
        {
            mask = 0u;
            changed = true;
        }
        ImGui::Separator();
        const auto& names = Get().layers.collisionNames;
        for (uint32_t i = 0; i < sprite2d::kCollider2DLayerCount; ++i)
        {
            const bool on = (mask >> i) & 1u;
            // Unnamed layers only while they are set (and the mask is not "all").
            if (names[i].empty() && (!on || mask == 0xFFFFFFFFu))
                continue;
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::MenuItem(LayerName(i).c_str(), nullptr, on))
            {
                mask = on ? (mask & ~(1u << i)) : (mask | (1u << i));
                changed = true;
            }
            ImGui::PopID();
        }
        ImGui::EndPopup();
    }
    return changed;
}

const char* ShapeName(sprite2d::Collider2DShapeType type)
{
    switch (type)
    {
    case sprite2d::Collider2DShapeType::Rect: return Translate("collider2d.type_rect");
    case sprite2d::Collider2DShapeType::Circle: return Translate("collider2d.type_circle");
    case sprite2d::Collider2DShapeType::Polygon: return Translate("collider2d.type_polygon");
    case sprite2d::Collider2DShapeType::Pixel: return Translate("collider2d.type_pixel");
    }
    return "";
}

// A new shape of a kind, fitted to the sprite where it can be.
sprite2d::Collider2DShape NewShape(sprite2d::Collider2DShapeType type, const std::optional<sprite2d::SpritePicture>& picture,
                                   uint32_t frame)
{
    sprite2d::Collider2DShape shape;
    const auto rect = picture ? sprite2d::RectFromSprite2D(*picture, frame) : std::nullopt;
    if (rect)
        shape = *rect;
    shape.type = type;
    if (type == sprite2d::Collider2DShapeType::Circle)
        shape.radius = std::max(0.001f, std::min(shape.size.x, shape.size.y) * 0.5f);
    else if (type == sprite2d::Collider2DShapeType::Polygon)
    {
        if (const auto hull = picture ? sprite2d::PolygonFromAlpha2D(*picture, frame) : std::nullopt)
            shape = *hull;
        else
        {
            const math::Vec2 h{shape.size.x * 0.5f, shape.size.y * 0.5f};
            shape.points = {{-h.x, -h.y}, {h.x, -h.y}, {h.x, h.y}, {-h.x, h.y}};
        }
    }
    else if (type == sprite2d::Collider2DShapeType::Pixel)
        shape.offset = {};
    return shape;
}

// The fields of one shape; true when it is to be removed.
bool DrawShape(EditorFrameContext& ctx, EntityID entity, sprite2d::Collider2DShape& shape, size_t index,
               const std::optional<sprite2d::SpritePicture>& picture, uint32_t frame, bool& commit)
{
    ImGui::PushID(static_cast<int>(index));
    bool remove = false;
    {
        char title[64];
        std::snprintf(title, sizeof(title), "%s %zu", ShapeName(shape.type), index + 1u);
        ImGui::SeparatorText(title);
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - ImGui::GetFrameHeight()));
        if (ImGui::SmallButton(ICON_LC_X "##shape_remove"))
            remove = true;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Translate("collider2d.remove_shape"));
    }
    // Values in the grid, actions as full-width buttons below it (like "Add shape").
    switch (shape.type)
    {
    case sprite2d::Collider2DShapeType::Rect:
    {
        {
            value_ui::GridScope grid;
            value_ui::DragFloat2(Label("collider2d.offset", "shape_offset").c_str(), &shape.offset.x, 0.005f, 0.f, 0.f, "%.3f");
            value_ui::DragFloat2(Label("collider2d.size", "shape_size").c_str(), &shape.size.x, 0.005f, 0.001f, 1000.f, "%.3f");
        }
        shape.size = {std::max(shape.size.x, 0.001f), std::max(shape.size.y, 0.001f)};
        ImGui::BeginDisabled(!picture);
        if (RowButton(Label("collider2d.fit_sprite", "shape_fit")))
            if (const auto rect = picture ? sprite2d::RectFromSprite2D(*picture, frame) : std::nullopt)
            {
                shape.offset = rect->offset;
                shape.size = rect->size;
                commit = true;
            }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            value_ui::HintTooltip(Translate("collider2d.fit_sprite_tip"));
        break;
    }
    case sprite2d::Collider2DShapeType::Circle:
    {
        value_ui::GridScope grid;
        value_ui::DragFloat2(Label("collider2d.offset", "shape_offset").c_str(), &shape.offset.x, 0.005f, 0.f, 0.f, "%.3f");
        value_ui::DragFloat(Label("collider2d.radius", "shape_radius").c_str(), &shape.radius, 0.005f, 0.001f, 1000.f, "%.3f");
        shape.radius = std::max(shape.radius, 0.001f);
        break;
    }
    case sprite2d::Collider2DShapeType::Polygon:
    {
        const bool editing = IsPolygonEditing(entity, static_cast<int>(index));
        if (RowButton(std::string(ICON_LC_MOUSE_POINTER_2 "  ") + Translate(editing ? "collider2d.edit_points_done" : "collider2d.edit_points") +
                          "###edit_points",
                      editing))
        {
            if (editing)
                EndPolygonEdit(ctx);
            else
                BeginPolygonEdit(ctx, entity, static_cast<int>(index));
        }
        if (editing)
        {
                ImGui::PushTextWrapPos(0.f);
            ImGui::TextDisabled("%s", Translate("collider2d.edit_points_hint"));
            ImGui::PopTextWrapPos();
        }
        ImGui::BeginDisabled(!picture || !picture->mask);
        if (RowButton(Label("collider2d.from_alpha", "shape_alpha")))
            if (const auto hull = picture ? sprite2d::PolygonFromAlpha2D(*picture, frame) : std::nullopt)
            {
                shape.points = hull->points;
                shape.offset = {};
                commit = true;
            }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            value_ui::HintTooltip(Translate("collider2d.from_alpha_tip"));
        // Only convex polygons collide correctly: say so, the hull is what counts.
        if (shape.points.size() >= 3u && sprite2d::ConvexHull2D(shape.points).size() != shape.points.size())
        {
                ImGui::PushTextWrapPos(0.f);
            ImGui::TextColored(theme::kWarning, "%s", Translate("collider2d.not_convex"));
            ImGui::PopTextWrapPos();
        }
        // The numbers stay reachable, folded away.
        char points[64];
        std::snprintf(points, sizeof(points), "%s (%zu)###points", Translate("collider2d.points"), shape.points.size());
        if (ImGui::TreeNodeEx(points, ImGuiTreeNodeFlags_SpanAvailWidth))
        {
            value_ui::GridScope grid;
            value_ui::DragFloat2(Label("collider2d.offset", "shape_offset").c_str(), &shape.offset.x, 0.005f, 0.f, 0.f, "%.3f");
            for (size_t i = 0; i < shape.points.size(); ++i)
            {
                char label[48];
                std::snprintf(label, sizeof(label), "%s %zu###point_%zu", Translate("collider2d.point"), i + 1u, i);
                value_ui::DragFloat2(label, &shape.points[i].x, 0.005f, 0.f, 0.f, "%.3f");
            }
            ImGui::TreePop();
        }
        break;
    }
    case sprite2d::Collider2DShapeType::Pixel:
        ImGui::PushTextWrapPos(0.f);
        ImGui::TextDisabled("%s", Translate("collider2d.pixel_hint"));
        ImGui::PopTextWrapPos();
        break;
    }
    ImGui::PopID();
    return remove;
}

} // namespace

void DrawCollider2DSection(EditorFrameContext& ctx, EntityID entity)
{
    if (!std::as_const(ctx.world).Get<sprite2d::Collider2DComponent>(entity))
        return;
    SyncProject(ctx);
    const bool open = EditorComponentHeader(Label("component.collider_2d", "collider2d_hdr").c_str(), ICON_LC_SQUARE_DASHED,
                                            kColliderColor);
    if (BeginEditorComponentMenu("##collider2d_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<sprite2d::Collider2DComponent>(ctx, entity, "component.collider_2d");
        ImGui::Separator();
        if (ImGui::MenuItem(Label("collider2d.remove", "collider2d_remove").c_str()))
        {
            EditComponents<sprite2d::Collider2DComponent>(ctx, "history.remove_component", entity, [&] {
                ctx.world.Remove<sprite2d::Collider2DComponent>(entity);
            });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;

    UndoScope<sprite2d::Collider2DComponent> undo(ctx, entity, "collider_2d", "history.edit_collider_2d");
    auto* collider = ctx.world.Get<sprite2d::Collider2DComponent>(entity);
    const auto* sprite = std::as_const(ctx.world).Get<sprite2d::SpriteComponent>(entity);
    const auto picture = sprite ? PictureOf(sprite->image) : std::nullopt;
    const uint32_t frame = sprite ? sprite->frame : 0u;
    const bool hasPixel = std::any_of(collider->shapes.begin(), collider->shapes.end(), [](const auto& shape) {
        return shape.type == sprite2d::Collider2DShapeType::Pixel;
    });

    // 1. What is going on.
    if (collider->shapes.empty() && !sprite)
        ImGui::TextColored(theme::kWarning, "%s", Translate("collider2d.status_no_shape"));
    else if (hasPixel && !sprite)
        ImGui::TextColored(theme::kWarning, "%s", Translate("collider2d.status_pixel_no_sprite"));
    else if (sprite && !picture)
        ImGui::TextColored(theme::kWarning, "%s", Translate("collider2d.status_no_picture"));
    else if (collider->mask == 0u)
        ImGui::TextColored(theme::kWarning, "%s", Translate("collider2d.status_mask_none"));

    bool commit = false;
    {
        value_ui::GridScope grid;
        value_ui::Checkbox(Label("collider2d.trigger", "collider2d_trigger").c_str(), &collider->trigger);
        if (ImGui::IsItemHovered())
            value_ui::HintTooltip(Translate("collider2d.trigger_tip"));
        if (collider->shapes.empty())
        {
            value_ui::RowLabel(Translate("collider2d.shapes"));
            ImGui::TextDisabled("%s", Translate("collider2d.frame_rect"));
        }
    }

    // 2. Shapes, each with its own actions.
    int removeShape = -1;
    for (size_t i = 0; i < collider->shapes.size(); ++i)
        if (DrawShape(ctx, entity, collider->shapes[i], i, picture, frame, commit))
            removeShape = static_cast<int>(i);
    if (removeShape >= 0)
    {
        if (IsPolygonEditing(entity, removeShape))
            EndPolygonEdit(ctx);
        collider->shapes.erase(collider->shapes.begin() + removeShape);
        commit = true;
    }

    ImGui::Spacing();
    ImGui::BeginDisabled(collider->shapes.size() >= 8u);
    if (RowButton(std::string(ICON_LC_PLUS "  ") + Translate("collider2d.add_shape") + "###add_shape"))
        ImGui::OpenPopup("##collider2d_add_shape");
    ImGui::EndDisabled();
    if (ImGui::BeginPopup("##collider2d_add_shape"))
    {
        using Type = sprite2d::Collider2DShapeType;
        const struct { Type type; const char* key; const char* tip; bool enabled; } kinds[] = {
            {Type::Rect, "collider2d.type_rect", "collider2d.type_rect_tip", true},
            {Type::Circle, "collider2d.type_circle", "collider2d.type_circle_tip", true},
            {Type::Polygon, "collider2d.type_polygon", "collider2d.type_polygon_tip", true},
            {Type::Pixel, "collider2d.type_pixel", "collider2d.type_pixel_tip", picture.has_value() && picture->mask != nullptr},
        };
        for (const auto& kind : kinds)
        {
            if (ImGui::MenuItem(Translate(kind.key), nullptr, false, kind.enabled))
            {
                collider->shapes.push_back(NewShape(kind.type, picture, frame));
                commit = true;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                value_ui::HintTooltip(Translate(kind.tip));
        }
        ImGui::EndPopup();
    }

    // 3. Who collides with whom: default all with all, folded away.
    ImGui::Spacing();
    if (ImGui::TreeNodeEx(Label("collider2d.advanced", "collider2d_advanced").c_str(), ImGuiTreeNodeFlags_SpanAvailWidth))
    {
        {
            value_ui::GridScope grid;
            if (DrawLayerField(collider->layer))
                commit = true;
            if (DrawMaskField(collider->mask))
                commit = true;
        }
        ImGui::PushTextWrapPos(0.f);
        ImGui::TextDisabled("%s", Translate("collider2d.layers_hint"));
        ImGui::PopTextWrapPos();
        ImGui::TreePop();
    }
    if (commit)
        undo.CommitOnExit();
}

} // namespace engine::renderer::addons::editor::editor2d

#else

namespace engine::renderer::addons::editor::editor2d {
void DrawCollider2DSection(EditorFrameContext&, EntityID) {}
} // namespace engine::renderer::addons::editor::editor2d

#endif // KROM_EDITOR_HAS_IMGUI
