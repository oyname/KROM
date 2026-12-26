// =============================================================================
// KROM Engine - addons/editor2d/Editor2DLightInspector.cpp
// Inspector section "Light 2D" (doc/EDITOR_UI_RULES.md) and the light gizmos of
// the scene view. A global light is the ambient of all lit sprites; point
// lights add around them. Radius and height in virtual pixels of the main 2D
// camera, so they match the sprites.
// =============================================================================
#include "addons/editor2d/Editor2DInternal.hpp"

#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/debug_draw/DebugDraw.hpp"
#include "addons/editor/EditorComponentClipboard.hpp"
#include "addons/editor/EditorUIInternal.hpp"
#include "addons/editor/EditorValueClipboard.hpp"
#include "addons/editor2d/Editor2DUndo.hpp"
#include "addons/sprite2d/Shadow2D.hpp"
#include "ecs/HierarchyState.hpp"
#include "ecs/World.hpp"

#include <algorithm>
#include <cmath>

namespace engine::renderer::addons::editor::editor2d {

using namespace detail;

namespace {

constexpr ImU32 kLightColor = IM_COL32(250, 210, 90, 255);

std::string Label(const char* key, const char* id) { return TranslateLabel(key, id); }

void Tip(const char* key)
{
    if (ImGui::IsItemHovered())
        value_ui::HintTooltip(Translate(key));
}

float PixelsPerUnit(const ecs::World& world)
{
    const auto* camera = sprite2d::FindMainCamera2D(world);
    return camera && camera->pixelsPerUnit > 0.f ? camera->pixelsPerUnit : 100.f;
}

void Circle(engine::addons::debug_draw::DebugDrawRenderer& dd, const math::Vec2& c, float r, const math::Vec4& color,
            int segments = 48)
{
    for (int i = 0; i < segments; ++i)
    {
        const float a0 = 6.2831853f * static_cast<float>(i) / static_cast<float>(segments);
        const float a1 = 6.2831853f * static_cast<float>(i + 1) / static_cast<float>(segments);
        dd.Line({c.x + std::cos(a0) * r, c.y + std::sin(a0) * r, 0.f}, {c.x + std::cos(a1) * r, c.y + std::sin(a1) * r, 0.f},
                color);
    }
}

} // namespace

void DrawLight2DSection(EditorFrameContext& ctx, EntityID entity)
{
    if (!std::as_const(ctx.world).Get<sprite2d::Light2DComponent>(entity))
        return;
    const bool open = EditorComponentHeader(Label("component.light_2d", "light2d_hdr").c_str(), ICON_LC_LIGHTBULB, kLightColor);
    if (BeginEditorComponentMenu("##light2d_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<sprite2d::Light2DComponent>(ctx, entity, "component.light_2d");
        ImGui::Separator();
        if (ImGui::MenuItem(Label("light2d.remove", "light2d_remove").c_str()))
        {
            EditComponents<sprite2d::Light2DComponent>(ctx, "history.remove_component", entity, [&] {
                ctx.world.Remove<sprite2d::Light2DComponent>(entity);
            });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;

    UndoScope<sprite2d::Light2DComponent> undo(ctx, entity, "light_2d", "history.edit_light_2d");
    auto* light = ctx.world.Get<sprite2d::Light2DComponent>(entity);
    const float ppu = PixelsPerUnit(ctx.world);

    // 1. What is going on: point lights alone leave the rest dark.
    bool anyGlobal = false;
    std::as_const(ctx.world).View<sprite2d::Light2DComponent>([&](EntityID id, const sprite2d::Light2DComponent& l) {
        anyGlobal = anyGlobal || (l.enabled && l.type == sprite2d::Light2DType::Global && IsEntityActiveInHierarchy(ctx.world, id));
    });
    if (!light->enabled)
        ImGui::TextColored(theme::kWarning, "%s", Translate("light2d.status_disabled"));
    else if (!anyGlobal)
        ImGui::TextColored(theme::kWarning, "%s", Translate("light2d.status_no_global"));

    bool commit = false;
    {
        value_ui::GridScope grid;
        const char* types[] = {Translate("light2d.point"), Translate("light2d.global")};
        const char* tips[] = {Translate("light2d.point_tip"), Translate("light2d.global_tip")};
        int type = static_cast<int>(light->type);
        if (value_ui::Segmented(Label("light2d.type", "light2d_type").c_str(), &type, types, 2, tips))
        {
            light->type = static_cast<sprite2d::Light2DType>(std::clamp(type, 0, 1));
            commit = true;
        }
        value_ui::ColorEdit3(Label("light2d.color", "light2d_color").c_str(), &light->color.x);
        value_ui::DragFloat(Label("light2d.intensity", "light2d_intensity").c_str(), &light->intensity, 0.01f, 0.f, 100.f, "%.2f");
        Tip("light2d.intensity_tip");
        if (light->type == sprite2d::Light2DType::Point)
        {
            float radius = light->radius * ppu;
            if (value_ui::DragFloat(Label("light2d.radius", "light2d_radius").c_str(), &radius, 1.f, 0.f, 100000.f, "%.0f px"))
                light->radius = std::max(radius, 0.f) / ppu;
            Tip("light2d.radius_tip");
            value_ui::SliderFloat(Label("light2d.falloff", "light2d_falloff").c_str(), &light->falloff, 0.25f, 8.f, "%.2f");
            Tip("light2d.falloff_tip");
            if (value_ui::Checkbox(Label("light2d.shadows", "light2d_shadows").c_str(), &light->shadows))
                commit = true;
            Tip("light2d.shadows_tip");
            if (light->shadows)
            {
                value_ui::SliderFloat(Label("light2d.shadow_strength", "light2d_shadow_strength").c_str(),
                                      &light->shadowStrength, 0.f, 1.f, "%.2f");
                Tip("light2d.shadow_strength_tip");
                light->shadowStrength = std::clamp(light->shadowStrength, 0.f, 1.f);
            }
        }
    }
    // Shadows without anything that casts them: say what is missing.
    if (light->type == sprite2d::Light2DType::Point && light->shadows && light->enabled &&
        IsEntityActiveInHierarchy(ctx.world, entity) && !sprite2d::HasShadowCaster2D(ctx.world, PictureOf))
    {
        ImGui::PushTextWrapPos(0.f);
        ImGui::TextColored(theme::kWarning, "%s", Translate("light2d.status_no_caster"));
        ImGui::PopTextWrapPos();
    }
    light->intensity = std::max(light->intensity, 0.f);
    light->falloff = std::max(light->falloff, 0.01f);

    ImGui::Spacing();
    if (ImGui::TreeNodeEx(Label("collider2d.advanced", "light2d_advanced").c_str(), ImGuiTreeNodeFlags_SpanAvailWidth))
    {
        {
            value_ui::GridScope grid;
            if (value_ui::Checkbox(Label("light2d.enabled", "light2d_enabled").c_str(), &light->enabled))
                commit = true;
            ImGui::BeginDisabled(light->type != sprite2d::Light2DType::Point);
            float height = light->height * ppu;
            if (value_ui::DragFloat(Label("light2d.height", "light2d_height").c_str(), &height, 1.f, 0.f, 100000.f, "%.0f px"))
                light->height = std::max(height, 0.f) / ppu;
            Tip("light2d.height_tip");
            ImGui::EndDisabled();
        }
        ImGui::TextDisabled("%s", Translate("light2d.layers_hint"));
        ImGui::TreePop();
    }
    if (commit)
        undo.CommitOnExit();
}

void DrawShadowCaster2DSection(EditorFrameContext& ctx, EntityID entity)
{
    if (!std::as_const(ctx.world).Get<sprite2d::ShadowCaster2DComponent>(entity))
        return;
    const bool open = EditorComponentHeader(Label("component.shadow_caster_2d", "shadow2d_hdr").c_str(), ICON_LC_CONTRAST,
                                            kLightColor);
    if (BeginEditorComponentMenu("##shadow2d_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<sprite2d::ShadowCaster2DComponent>(ctx, entity, "component.shadow_caster_2d");
        ImGui::Separator();
        if (ImGui::MenuItem(Label("shadow2d.remove", "shadow2d_remove").c_str()))
        {
            EditComponents<sprite2d::ShadowCaster2DComponent>(ctx, "history.remove_component", entity, [&] {
                ctx.world.Remove<sprite2d::ShadowCaster2DComponent>(entity);
            });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;
    UndoScope<sprite2d::ShadowCaster2DComponent> undo(ctx, entity, "shadow_caster_2d", "history.edit_shadow_caster_2d");
    auto* caster = ctx.world.Get<sprite2d::ShadowCaster2DComponent>(entity);

    // What is going on: the form it uses, and whether any light casts shadows.
    const bool hasCollider = std::as_const(ctx.world).Get<sprite2d::Collider2DComponent>(entity) != nullptr;
    bool anyShadowLight = false;
    std::as_const(ctx.world).View<sprite2d::Light2DComponent>([&](EntityID id, const sprite2d::Light2DComponent& l) {
        anyShadowLight = anyShadowLight || (l.enabled && l.shadows && l.type == sprite2d::Light2DType::Point &&
            l.intensity > 0.f && l.radius > 0.f && l.shadowStrength > 0.f && IsEntityActiveInHierarchy(ctx.world, id));
    });
    ImGui::PushTextWrapPos(0.f);
    if (!anyShadowLight)
        ImGui::TextColored(theme::kWarning, "%s", Translate("shadow2d.status_no_light"));
    else
        ImGui::TextDisabled("%s", Translate(hasCollider ? "shadow2d.form_collider" : "shadow2d.form_default"));
    ImGui::PopTextWrapPos();
    bool commit = false;
    {
        value_ui::GridScope grid;
        if (value_ui::Checkbox(Label("light2d.enabled", "shadow2d_enabled").c_str(), &caster->enabled))
            commit = true;
        if (value_ui::Checkbox(Label("shadow2d.self", "shadow2d_self").c_str(), &caster->selfShadow))
            commit = true;
        Tip("shadow2d.self_tip");
    }
    if (commit)
        undo.CommitOnExit();
}

void DrawLight2DGizmos(EditorFrameContext& ctx)
{
    // The symbol comes from AppendViewportIcons; here only the reach of the
    // selected point light.
    if (!ctx.debugDraw)
        return;
    auto& dd = *ctx.debugDraw;
    std::as_const(ctx.world).View<sprite2d::Light2DComponent, WorldTransformComponent>(
        [&](EntityID id, const sprite2d::Light2DComponent& light, const WorldTransformComponent& transform) {
            if (light.type != sprite2d::Light2DType::Point || !IsSelected2D(ctx, id) || !IsEntityActiveInHierarchy(ctx.world, id))
                return;
            const sprite2d::SpritePlacement2D placement = sprite2d::SpritePlacement(transform.matrix);
            const float scale = std::max(std::abs(placement.scaleX), std::abs(placement.scaleY));
            const math::Vec4 color = light.enabled ? math::Vec4{1.f, 0.85f, 0.2f, 0.7f} : math::Vec4{0.5f, 0.5f, 0.5f, 0.6f};
            Circle(dd, {placement.x, placement.y}, light.radius * (scale > 0.f ? scale : 1.f), color, 64);
        });
    // Selected shadow casters: the form that blocks light.
    const sprite2d::SpritePictureLookup lookup = [](const std::string& path) { return PictureOf(path); };
    std::as_const(ctx.world).View<sprite2d::ShadowCaster2DComponent>(
        [&](EntityID id, const sprite2d::ShadowCaster2DComponent& caster) {
            if (!IsSelected2D(ctx, id))
                return;
            std::vector<sprite2d::WorldShape2D> shapes;
            if (!sprite2d::BuildWorldShapes2D(ctx.world, id, lookup, shapes))
                return;
            const math::Vec4 color = caster.enabled ? math::Vec4{0.75f, 0.35f, 1.f, 1.f} : math::Vec4{0.5f, 0.5f, 0.5f, 0.7f};
            for (const sprite2d::WorldShape2D& shape : shapes)
            {
                if (shape.kind == sprite2d::WorldShape2D::Kind::Circle)
                {
                    Circle(dd, shape.center, shape.radius, color, 32);
                    continue;
                }
                for (size_t i = 0; i < shape.points.size(); ++i)
                {
                    const math::Vec2 a = shape.points[i], b = shape.points[(i + 1) % shape.points.size()];
                    dd.Line({a.x, a.y, 0.f}, {b.x, b.y, 0.f}, color);
                }
            }
        });
}

} // namespace engine::renderer::addons::editor::editor2d

#else

namespace engine::renderer::addons::editor::editor2d {
void DrawLight2DSection(EditorFrameContext&, EntityID) {}
void DrawLight2DGizmos(EditorFrameContext&) {}
void DrawShadowCaster2DSection(EditorFrameContext&, EntityID) {}
} // namespace engine::renderer::addons::editor::editor2d

#endif
