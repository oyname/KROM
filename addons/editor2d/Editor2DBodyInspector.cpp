// =============================================================================
// KROM Engine - addons/editor2d/Editor2DBodyInspector.cpp
// Inspector section "Rigidbody 2D" (doc/EDITOR_UI_RULES.md): status, body type,
// mass and material, then the advanced settings folded away. Simulated by the
// game's physics (Jolt) during Play; the body stays in the sprite plane.
// =============================================================================
#include "addons/editor2d/Editor2DInternal.hpp"

#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/editor/EditorComponentClipboard.hpp"
#include "addons/editor/EditorUIInternal.hpp"
#include "addons/editor/EditorValueClipboard.hpp"
#include "addons/editor2d/Editor2DUndo.hpp"

#include <algorithm>

namespace engine::renderer::addons::editor::editor2d {

using namespace detail;

namespace {

constexpr ImU32 kBodyColor = IM_COL32(230, 160, 70, 255);

std::string Label(const char* key, const char* id) { return TranslateLabel(key, id); }

void Tip(const char* key)
{
    if (ImGui::IsItemHovered())
        value_ui::HintTooltip(Translate(key));
}

} // namespace

void DrawRigidbody2DSection(EditorFrameContext& ctx, EntityID entity)
{
    if (!std::as_const(ctx.world).Get<sprite2d::Rigidbody2DComponent>(entity))
        return;
    const bool open = EditorComponentHeader(Label("component.rigidbody_2d", "rigidbody2d_hdr").c_str(), ICON_LC_WEIGHT,
                                            kBodyColor);
    if (BeginEditorComponentMenu("##rigidbody2d_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<sprite2d::Rigidbody2DComponent>(ctx, entity, "component.rigidbody_2d");
        ImGui::Separator();
        if (ImGui::MenuItem(Label("rigidbody2d.remove", "rigidbody2d_remove").c_str()))
        {
            EditComponents<sprite2d::Rigidbody2DComponent>(ctx, "history.remove_component", entity, [&] {
                ctx.world.Remove<sprite2d::Rigidbody2DComponent>(entity);
            });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;

    UndoScope<sprite2d::Rigidbody2DComponent> undo(ctx, entity, "rigidbody_2d", "history.edit_rigidbody_2d");
    auto* body = ctx.world.Get<sprite2d::Rigidbody2DComponent>(entity);
    const auto* collider = std::as_const(ctx.world).Get<sprite2d::Collider2DComponent>(entity);

    // 1. What is going on.
#ifndef KROM_EDITOR2D_HAS_PHYSICS
    ImGui::TextColored(theme::kWarning, "%s", Translate("rigidbody2d.status_no_physics"));
#endif
    if (!collider)
        ImGui::TextColored(theme::kWarning, "%s", Translate("rigidbody2d.status_no_collider"));
    else if (collider->trigger)
        ImGui::TextColored(theme::kWarning, "%s", Translate("rigidbody2d.status_trigger"));

    bool commit = false;
    {
        value_ui::GridScope grid;
        const char* types[] = {Translate("rigidbody2d.static"), Translate("rigidbody2d.dynamic"),
                               Translate("rigidbody2d.kinematic")};
        const char* tips[] = {Translate("rigidbody2d.static_tip"), Translate("rigidbody2d.dynamic_tip"),
                              Translate("rigidbody2d.kinematic_tip")};
        int type = static_cast<int>(body->type);
        if (value_ui::Segmented(Label("rigidbody2d.type", "rigidbody2d_type").c_str(), &type, types, 3, tips))
        {
            body->type = static_cast<sprite2d::Body2DType>(std::clamp(type, 0, 2));
            commit = true;
        }
        const bool dynamic = body->type == sprite2d::Body2DType::Dynamic;
        ImGui::BeginDisabled(!dynamic);
        value_ui::DragFloat(Label("rigidbody2d.mass", "rigidbody2d_mass").c_str(), &body->mass, 0.05f, 0.001f, 100000.f, "%.2f kg");
        Tip("rigidbody2d.mass_tip");
        value_ui::DragFloat(Label("rigidbody2d.gravity", "rigidbody2d_gravity").c_str(), &body->gravityScale, 0.05f, -100.f, 100.f, "%.2f");
        Tip("rigidbody2d.gravity_tip");
        if (value_ui::Checkbox(Label("rigidbody2d.fixed_rotation", "rigidbody2d_fixed").c_str(), &body->fixedRotation))
            commit = true;
        Tip("rigidbody2d.fixed_rotation_tip");
        ImGui::EndDisabled();
        value_ui::SliderFloat(Label("rigidbody2d.friction", "rigidbody2d_friction").c_str(), &body->friction, 0.f, 2.f, "%.2f");
        Tip("rigidbody2d.friction_tip");
        value_ui::SliderFloat(Label("rigidbody2d.bounce", "rigidbody2d_bounce").c_str(), &body->restitution, 0.f, 1.f, "%.2f");
        Tip("rigidbody2d.bounce_tip");
    }
    body->mass = std::max(body->mass, 0.001f);
    body->friction = std::max(body->friction, 0.f);
    body->restitution = std::clamp(body->restitution, 0.f, 1.f);

    ImGui::Spacing();
    if (ImGui::TreeNodeEx(Label("collider2d.advanced", "rigidbody2d_advanced").c_str(), ImGuiTreeNodeFlags_SpanAvailWidth))
    {
        {
            value_ui::GridScope grid;
            if (value_ui::Checkbox(Label("rigidbody2d.enabled", "rigidbody2d_enabled").c_str(), &body->enabled))
                commit = true;
            Tip("rigidbody2d.enabled_tip");
            value_ui::DragFloat(Label("rigidbody2d.linear_damping", "rigidbody2d_lin").c_str(), &body->linearDamping, 0.01f, 0.f, 100.f, "%.2f");
            Tip("rigidbody2d.damping_tip");
            value_ui::DragFloat(Label("rigidbody2d.angular_damping", "rigidbody2d_ang").c_str(), &body->angularDamping, 0.01f, 0.f, 100.f, "%.2f");
            Tip("rigidbody2d.damping_tip");
        }
        body->linearDamping = std::max(body->linearDamping, 0.f);
        body->angularDamping = std::max(body->angularDamping, 0.f);
        ImGui::TreePop();
    }
    if (commit)
        undo.CommitOnExit();
}

} // namespace engine::renderer::addons::editor::editor2d

#else

namespace engine::renderer::addons::editor::editor2d {
void DrawRigidbody2DSection(EditorFrameContext&, EntityID) {}
} // namespace engine::renderer::addons::editor::editor2d

#endif // KROM_EDITOR_HAS_IMGUI
