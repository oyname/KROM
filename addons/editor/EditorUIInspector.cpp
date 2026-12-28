// =============================================================================
// KROM Engine - addons/editor/EditorUIInspector.cpp
// Inspector: Komponenten-Sektionen (Transform, Kamera, Licht, Mesh,
// Material, Script, Physik/Kollision) und Environment.
// =============================================================================
#include "EditorOverrideMarkers.hpp"
#include "addons/editor/EditorUIInternal.hpp"
#include <utility>
#include "core/PathUtf8.hpp"
#include "addons/editor/EditorValueClipboard.hpp"
#include "addons/animation/AnimationComponents.hpp"
#include "addons/mesh_renderer/MeshRendererSerialization.hpp"
#include "addons/editor/EditorModelClips.hpp"
#include "addons/editor/EditorAnimationControllers.hpp"
#include "addons/animation/AnimationSystem.hpp"
#include "addons/editor/EditorControllerGraph.hpp"
#include "addons/editor/EditorUiWindow.hpp"
#include "addons/editor/EditorParticleWindow.hpp"
#include "addons/editor/EditorParticleCurves.hpp"
#include "addons/editor/EditorAnimationWindow.hpp"
#include "addons/particles/ParticleComponents.hpp"
#include "addons/particles/ParticleRenderer.hpp"
#include "addons/probes/ProbeBake.hpp"
#include "addons/probes/ProbeBoxFit.hpp"
#include "addons/probes/ProbeComponents.hpp"
#include "addons/postprocess/PostProcessVolumeComponent.hpp"
#include "addons/ui/UiLayoutComponent.hpp"
#include <unordered_map>
#include <bit>

#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/editor/EditorComponentClipboard.hpp"
#include "addons/editor/EditorCard.hpp"
#include "addons/editor/EditorExtension.hpp"

#include <cstring>
#include <functional>
#include <array>
#include <span>
#include <limits>
#include "imgui_internal.h"
#include <sstream>

namespace engine::renderer::addons::editor {

using namespace detail;

namespace {

// Reine Editor-Anordnung, gemeinsam fuer alle Entities waehrend dieser Sitzung.
static int currentInspectorSection = -1;
static int movedInspectorSection = -1;
static int targetInspectorSection = -1;
static bool insertInspectorSectionAfter = false;

enum class ComponentIcon { Transform, Mesh, Material, Camera, Light, Physics, Collider,
                           Character, Audio, Particles, Script, Environment, Animator, UiLayout };

static ImU32 ComponentColor(ComponentIcon icon)
{
    switch (icon)
    {
    case ComponentIcon::Transform: return IM_COL32(105, 170, 245, 255);
    case ComponentIcon::Mesh: return IM_COL32(75, 205, 220, 255);
    case ComponentIcon::Material: return IM_COL32(235, 170, 85, 255);
    case ComponentIcon::Light: return IM_COL32(245, 215, 100, 255);
    case ComponentIcon::Physics: case ComponentIcon::Collider: return IM_COL32(110, 200, 145, 255);
    case ComponentIcon::Audio: return IM_COL32(185, 150, 235, 255);
    case ComponentIcon::Particles: return IM_COL32(235, 160, 105, 255);
    case ComponentIcon::Script: return IM_COL32(225, 200, 125, 255);
    case ComponentIcon::Animator: return IM_COL32(120, 215, 195, 255);
    case ComponentIcon::UiLayout: return IM_COL32(235, 135, 175, 255);
    default: return IM_COL32(125, 185, 225, 255);
    }
}

static const char* ComponentGlyph(ComponentIcon icon)
{
    const char* glyph = ICON_LC_BOX;
    switch (icon)
    {
    case ComponentIcon::Transform:   glyph = ICON_LC_MOVE_3D; break;
    case ComponentIcon::Mesh:        glyph = ICON_LC_BOX; break;
    case ComponentIcon::Material:    glyph = ICON_LC_CONTRAST; break;
    case ComponentIcon::Camera:      glyph = ICON_LC_VIDEO; break;
    case ComponentIcon::Light:       glyph = ICON_LC_LIGHTBULB; break;
    case ComponentIcon::Physics:     glyph = ICON_LC_WEIGHT; break;
    case ComponentIcon::Collider:    glyph = ICON_LC_SQUARE_DASHED; break;
    case ComponentIcon::Character:   glyph = ICON_LC_PERSON_STANDING; break;
    case ComponentIcon::Audio:       glyph = ICON_LC_VOLUME_2; break;
    case ComponentIcon::Particles:   glyph = ICON_LC_SPARKLES; break;
    case ComponentIcon::Script:      glyph = ICON_LC_FILE_CODE; break;
    case ComponentIcon::Animator:    glyph = ICON_LC_PLAY; break;
    case ComponentIcon::UiLayout:    glyph = ICON_LC_LAYOUT_TEMPLATE; break;
    case ComponentIcon::Environment: glyph = ICON_LC_GLOBE; break;
    }
    return glyph;
}

// Ein gemeinsamer Header erhaelt die bestehenden IDs und Kontextmenues.
// Die Beschriftung wird mit Platz fuer ein Icon neu gezeichnet; kein Asset-
// Laden und keine GPU-Ressourcenerzeugung innerhalb des Inspector-Passes.
// Set by ComponentHeader when the current inspector section drew its header.
static bool  sectionHeaderDrawn = false;
// Section content sits this far right of its header bar.
static constexpr float kSectionInset = 6.f;
// Set by a click on the header's "..." button, consumed by BeginComponentContextMenu.
static bool headerMenuRequested = false;

// menuButton: the "..." button for the header menu (sections that have one).
static bool ComponentHeaderBar(const char* label, const char* glyph, ImU32 iconColor, bool menuButton,
                               ImGuiTreeNodeFlags flags)
{
    headerMenuRequested = false;
    const bool inSectionLoop = currentInspectorSection >= 0;
    if (inSectionLoop)
    {
        // Inside the section loop the header is a flat bar across the full
        // width; a small gap above it separates it from the previous section.
        ImGui::Dummy(ImVec2(0, 3.f));
        ImGui::Unindent(kSectionInset);
    }
    else
    {
        ImGui::Dummy(ImVec2(0, 9.f));
        ImGui::PushStyleColor(ImGuiCol_Separator, theme::kBorder);
        ImGui::Separator();
        ImGui::PopStyleColor();
        ImGui::Dummy(ImVec2(0, 3.f));
    }
    const ImU32 textColor = ImGui::GetColorU32(ImGuiCol_Text);
    const ImVec2 basePadding = ImGui::GetStyle().FramePadding;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        inSectionLoop ? ImVec2(10.f, basePadding.y + 2.f) : ImVec2(10, 7));
    ImGui::PushStyleColor(ImGuiCol_Header, theme::kPanel);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, theme::kMenuHover);
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, theme::kSelected);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0, 0, 0, 0));
    const bool open = ImGui::CollapsingHeader(label, flags | ImGuiTreeNodeFlags_FramePadding |
        (currentInspectorSection >= 0 ? ImGuiTreeNodeFlags_AllowOverlap : 0));
    // Capture before drag/drop widgets can alter the last-item hover metadata.
    const ImGuiLastItemData headerItem = ImGui::GetCurrentContext()->LastItemData;
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar();
    if (inSectionLoop)
    {
        ImGui::Indent(kSectionInset);
        sectionHeaderDrawn = true;
        // The first row below the bar needs no line of its own.
        value_ui::ActiveRowLayout().noLineUntilY = ImGui::GetItemRectMax().y;
    }
    if (!ImGui::IsItemVisible())
        return open;
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    const float mid = (min.y + max.y) * 0.5f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(min, max, true);
    if (open)
        dl->AddTriangleFilled(ImVec2(min.x + 10, mid - 3), ImVec2(min.x + 18, mid - 3),
                              ImVec2(min.x + 14, mid + 3), textColor);
    else
        dl->AddTriangleFilled(ImVec2(min.x + 11, mid - 4), ImVec2(min.x + 11, mid + 4),
                              ImVec2(min.x + 17, mid), textColor);
    DrawIcon(dl, glyph, ImVec2(min.x + 33.f, mid), 17.f, iconColor);
    std::string title(label);
    if (const auto suffix = title.find("##"); suffix != std::string::npos) title.resize(suffix);
    dl->PushClipRect(min, ImVec2(max.x - (currentInspectorSection >= 0 ? 28.f : 0.f), max.y), true);
    dl->AddText(ImVec2(min.x + 49.f, mid - ImGui::GetFontSize() * 0.5f), textColor, title.c_str());
    dl->PopClipRect();
    dl->PopClipRect();
    if (currentInspectorSection >= 0)
    {
        // Drop auf die obere/untere Haelfte fuegt vor/nach der Sektion ein.
        if (ImGui::BeginDragDropTarget())
        {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("KROM_INSPECTOR_SECTION"))
            {
                if (payload->DataSize == sizeof(int))
                {
                    movedInspectorSection = *static_cast<const int*>(payload->Data);
                    targetInspectorSection = currentInspectorSection;
                    insertInspectorSectionAfter = ImGui::GetIO().MousePos.y >= mid;
                }
            }
            const float lineY = ImGui::GetIO().MousePos.y < mid ? min.y : max.y;
            dl->AddLine(ImVec2(min.x, lineY), ImVec2(max.x, lineY), IM_COL32(90, 175, 255, 255), 2.f);
            ImGui::EndDragDropTarget();
        }
        // The whole header is the handle for reordering.
        if (ImGui::BeginDragDropSource())
        {
            ImGui::SetDragDropPayload("KROM_INSPECTOR_SECTION", &currentInspectorSection, sizeof(int));
            ImGui::TextUnformatted(title.c_str());
            ImGui::EndDragDropSource();
        }
        if (menuButton)
        {
            const ImVec2 cursor = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos(ImVec2(max.x - 28.f, min.y));
            ImGui::PushID(label);
            if (ImGui::InvisibleButton("##header_menu", ImVec2(28.f, max.y - min.y)))
                headerMenuRequested = true;
            const ImU32 dotColor = ImGui::IsItemHovered() ? ImGui::GetColorU32(ImGuiCol_ButtonHovered) : textColor;
            for (int dot = 0; dot < 3; ++dot)
                dl->AddCircleFilled(ImVec2(max.x - 20.f + dot * 6.f, mid), 1.5f, dotColor);
            ImGui::PopID();
            ImGui::SetCursorScreenPos(cursor);
        }
        ImGui::GetCurrentContext()->LastItemData = headerItem;
    }
    ImGui::GetCurrentContext()->LastItemData = headerItem;
    return open;
}

static bool ComponentHeader(const char* label, ComponentIcon icon, ImGuiTreeNodeFlags flags = 0)
{
    // The script section has no header menu, so it gets no "..." button.
    return ComponentHeaderBar(label, ComponentGlyph(icon), ComponentColor(icon), icon != ComponentIcon::Script, flags);
}

// Reorder handles overlap the header. Explicitly allow this overlap when
// requesting its clipboard popup; keep the standard keyboard context action.
static bool BeginComponentContextMenu(const char* popupId)
{
    if (headerMenuRequested)
    {
        headerMenuRequested = false;
        ImGui::OpenPopup(popupId);
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup |
                             ImGuiHoveredFlags_AllowWhenOverlappedByItem))
        ImGui::OpenPopup(popupId);
    return ImGui::BeginPopupContextItem(popupId);
}

// Store the first value changed by a widget and commit once the gesture ends.
template<typename T, typename Equal = std::equal_to<T>>
class ComponentUndoScope
{
public:
    ComponentUndoScope(EditorFrameContext& ctx, EntityID entity, std::string_view field,
                       const char* label, Equal equal = {})
        : m_ctx(ctx), m_entity(entity), m_key(MakeEditHistoryKey(entity, field)),
          m_label(label), m_equal(equal)
    {
        // Hidden copies of editor windows (particle window) record their own undo steps.
        if (const T* component = ctx.world.Get<T>(entity); component && !ctx.world.Has<EditorRuntimeGizmoTag>(entity))
        {
            m_before = *component;
            m_valid  = true;
        }
    }

    ~ComponentUndoScope()
    {
        if (!m_valid || !m_ctx.world.IsAlive(m_entity))
            return;
        T* component = m_ctx.world.Get<T>(m_entity);
        if (!component)
            return;   // in dieser Sektion entfernt (eigener Undo-Schritt)
        if (!m_equal(*component, m_before))
            BeginPendingComponentEdit<T>(m_ctx, m_key, m_label, m_entity, &m_before);
        if (m_commitOnExit || !ImGui::IsAnyItemActive())
            CommitPendingComponentEdit(m_ctx, m_key);
    }

    // A button may disappear after a keyboard activation, keeping ActiveId alive
    // for another frame. Discrete edits still need their own undo command now.
    void CommitOnExit() noexcept { m_commitOnExit = true; }

    ComponentUndoScope(const ComponentUndoScope&)            = delete;
    ComponentUndoScope& operator=(const ComponentUndoScope&) = delete;

private:
    EditorFrameContext& m_ctx;
    EntityID            m_entity;
    std::string         m_key;
    const char*         m_label;
    Equal               m_equal;
    T                   m_before{};
    bool                m_valid = false;
    bool                m_commitOnExit = false;
};

// OBBComponent (Core) hat keinen operator== (Quat ohne Vergleich).
struct ObbEqual
{
    bool operator()(const OBBComponent& a, const OBBComponent& b) const noexcept
    {
        return a.centerOffset == b.centerOffset && a.halfExtents == b.halfExtents &&
               a.orientation.x == b.orientation.x && a.orientation.y == b.orientation.y &&
               a.orientation.z == b.orientation.z && a.orientation.w == b.orientation.w &&
               a.showInEditor == b.showInEditor && a.isTrigger == b.isTrigger;
    }
};

std::string RuntimeScriptFieldKey(const std::string& entityGuid,
                                  uint32_t scriptIndex,
                                  const std::string& fieldName)
{
    return entityGuid + "|" + std::to_string(scriptIndex) + "|" + fieldName;
}

std::string RuntimeScriptFieldValueText(const engine::script::ScriptFieldValue& value)
{
    std::ostringstream out;
    switch (value.type)
    {
    case engine::script::ScriptFieldType::Float:
        out << value.floatValue;
        break;
    case engine::script::ScriptFieldType::Int:
        out << value.intValue;
        break;
    case engine::script::ScriptFieldType::Bool:
        out << (value.boolValue ? "true" : "false");
        break;
    case engine::script::ScriptFieldType::Vec3:
        out << value.vec3Value.x << ", " << value.vec3Value.y << ", " << value.vec3Value.z;
        break;
    case engine::script::ScriptFieldType::String:
    case engine::script::ScriptFieldType::Prefab:
    case engine::script::ScriptFieldType::Entity:
        out << value.stringValue;
        break;
    }
    return out.str();
}

EntityID FindEntityByGuid(ecs::World& world, const std::string& guid)
{
    if (guid.empty())
        return NULL_ENTITY;

    EntityID result = NULL_ENTITY;
    world.ForEachAlive([&](EntityID entity)
    {
        if (result.IsValid())
            return;
        const auto* component = std::as_const(world).Get<GuidComponent>(entity);
        if (component && component->guid == guid)
            result = entity;
    });
    return result;
}

std::string EntityLabel(const ecs::World& world, EntityID entity)
{
    if (!entity.IsValid())
        return "(None)";
    std::string label;
    if (const auto* name = std::as_const(world).Get<NameComponent>(entity))
        label = name->name;
    if (label.empty())
        label = "Entity";
    return label + " #" + std::to_string(entity.value);
}

std::string EnsureEntityGuid(ecs::World& world, EntityID entity)
{
    if (!entity.IsValid() || !world.IsAlive(entity))
        return {};

    if (auto* guid = world.Get<GuidComponent>(entity))
    {
        if (!guid->guid.empty())
            return guid->guid;
    }

    static uint32_t counter = 1u;
    std::string value;
    do
    {
        value = "entity-" + std::to_string(entity.value) + "-" + std::to_string(counter++);
    } while (FindEntityByGuid(world, value).IsValid());

    if (auto* guid = world.Get<GuidComponent>(entity))
        guid->guid = value;
    else
        world.Add<GuidComponent>(entity, GuidComponent{value});
    return value;
}

// One object reference, the same everywhere (doc/EDITOR_UI_RULES.md 3, as the
// asset fields): the field shows the object (greyed when none), a click shows
// it in the hierarchy, an object dragged from the hierarchy replaces it. The
// icon on the right opens the list of objects to pick from; "remove" and "show
// in hierarchy" are in the right-click menu. True when the reference changed;
// `picked` is the new object (NULL_ENTITY: removed). `exclude`: the owner.
static bool DrawEntityField(EditorFrameContext& ctx, const char* id, EntityID current, EntityID exclude,
                            const char* tooltip, bool readOnly, EntityID& picked)
{
    bool changed = false;
    const auto assign = [&](EntityID object) {
        if (object == current)
            return;
        picked = object;
        changed = true;
    };
    ImGui::PushID(id);
    const ImGuiStyle& style = ImGui::GetStyle();
    const bool alive = current.IsValid() && ctx.world.IsAlive(current);
    const float iconWidth = ImGui::GetFrameHeight();
    const float fieldWidth = std::max(1.f, ImGui::GetContentRegionAvail().x - iconWidth - style.ItemSpacing.x);
    const auto reveal = [&] {
        ctx.state.hierarchyRevealEntity = current;
        ctx.state.hierarchyRevealFocus = true;
        ctx.hierarchyPanelVisible = true;
    };

    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.f, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGui::GetStyleColorVec4(ImGuiCol_FrameBgHovered));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImGui::GetStyleColorVec4(ImGuiCol_FrameBgActive));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(alive ? ImGuiCol_Text : ImGuiCol_TextDisabled));
    const std::string shown = alive ? EntityLabel(ctx.world, current) : std::string(Translate("common.none"));
    if (ImGui::Button((shown + "###entity_field").c_str(), ImVec2(fieldWidth, 0.f)) && alive)
        reveal();
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar();
    if (ImGui::BeginItemTooltip())
    {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.f);
        if (tooltip && tooltip[0] != '\0')
            ImGui::TextUnformatted(tooltip);
        ImGui::TextDisabled("%s", Translate(readOnly ? "entity_field.tip_live" : "entity_field.tip"));
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
    if (ImGui::BeginPopupContextItem("##entity_field_ctx"))
    {
        if (ImGui::MenuItem(TranslateLabel("inspector.reveal_entity", "Reveal Entity in Hierarchy").c_str(), nullptr, false, alive))
            reveal();
        ImGui::Separator();
        if (ImGui::MenuItem(TranslateLabel("common.remove", "Remove").c_str(), nullptr, false, !readOnly && current.IsValid()))
            assign(NULL_ENTITY);
        ImGui::EndPopup();
    }
    if (!readOnly && ImGui::BeginDragDropTarget())
    {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("KROM_EDITOR_ENTITY");
            payload && payload->DataSize == sizeof(EntityID))
        {
            const EntityID dropped = *static_cast<const EntityID*>(payload->Data);
            if (dropped != exclude && IsScenePickEntity(ctx.world, dropped))
                assign(dropped);
        }
        ImGui::EndDragDropTarget();
    }

    // The one icon: pick from the objects of the scene, with a filter.
    ImGui::SameLine();
    ImGui::BeginDisabled(readOnly);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.f, 0.f, 0.f, 0.f));
    if (ImGui::Button(ICON_LC_LIST_TREE "###entity_pick", ImVec2(iconWidth, 0.f)))
    {
        ImGui::OpenPopup("##entity_pick_list");
        ImGui::GetStateStorage()->SetInt(ImGui::GetID("##entity_pick_focus"), 1);
    }
    ImGui::PopStyleColor();
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", Translate("entity_field.pick_tip"));
    static std::array<char, 64> filter{};
    ImGui::SetNextWindowSizeConstraints(ImVec2(220.f, 0.f), ImVec2(FLT_MAX, 360.f));
    if (ImGui::BeginPopup("##entity_pick_list"))
    {
        ImGuiStorage* storage = ImGui::GetStateStorage();
        const ImGuiID focusId = ImGui::GetID("##entity_pick_focus");
        if (storage->GetInt(focusId, 0) != 0)
        {
            filter.fill('\0');
            ImGui::SetKeyboardFocusHere();
            storage->SetInt(focusId, 0);
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##filter", Translate("settings.search"), filter.data(), filter.size());
        std::string needle(filter.data());
        std::transform(needle.begin(), needle.end(), needle.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (ImGui::Selectable(Translate("common.none"), !current.IsValid()))
        {
            assign(NULL_ENTITY);
            ImGui::CloseCurrentPopup();
        }
        ImGui::Separator();
        ctx.world.ForEachAlive([&](EntityID candidate) {
            if (candidate == exclude || !IsScenePickEntity(ctx.world, candidate))
                return;
            const std::string label = EntityLabel(ctx.world, candidate);
            if (!needle.empty())
            {
                std::string lower = label;
                std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (lower.find(needle) == std::string::npos)
                    return;
            }
            if (ImGui::Selectable(label.c_str(), candidate == current))
            {
                assign(candidate);
                ImGui::CloseCurrentPopup();
            }
        });
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return changed;
}

bool DrawScriptFieldEditor(const char* fieldName,
                           EditorFrameContext& ctx,
                           engine::script::ScriptFieldType fieldType,
                           engine::script::ScriptFieldValue& value,
                           bool hasLiveValue)
{
    using engine::script::ScriptFieldType;

    bool changed = false;
    ImGui::PushID(fieldName);
    value_ui::RowLabel(fieldName);
    const char* clipboardType = "string";
    void* clipboardData = nullptr;
    size_t clipboardSize = 0;
    switch (fieldType)
    {
    case ScriptFieldType::Float: clipboardType = "float"; clipboardData = &value.floatValue; clipboardSize = sizeof(float); break;
    case ScriptFieldType::Int: clipboardType = "int"; clipboardData = &value.intValue; clipboardSize = sizeof(int32_t); break;
    case ScriptFieldType::Bool: clipboardType = "bool"; clipboardData = &value.boolValue; clipboardSize = sizeof(bool); break;
    case ScriptFieldType::Vec3: clipboardType = "float3"; clipboardData = &value.vec3Value; clipboardSize = sizeof(math::Vec3); break;
    case ScriptFieldType::Prefab: clipboardType = "asset-prefab"; break;
    case ScriptFieldType::Entity: clipboardType = "entity-guid"; break;
    default: break;
    }
    const bool compatible = clipboardData ? value_ui::Compatible(clipboardType, clipboardSize)
                                         : value_ui::Clipboard().type == clipboardType;
    changed |= value_ui::Menu("##script_field_value", [&] {
        if (clipboardData) value_ui::Copy(clipboardType, clipboardData, clipboardSize);
        else
        {
            std::string text = value.stringValue;
            if (fieldType == ScriptFieldType::Entity && text.empty() && value.entityValue.IsValid())
                if (const auto* guid = std::as_const(ctx.world).Get<GuidComponent>(value.entityValue)) text = guid->guid;
            value_ui::CopyText(clipboardType, text);
        }
    }, compatible, [&] {
        if (clipboardData) return value_ui::Paste(clipboardType, clipboardData, clipboardSize);
        const bool pasted = value_ui::PasteText(clipboardType, value.stringValue);
        if (pasted && fieldType == ScriptFieldType::Entity) value.entityValue = NULL_ENTITY;
        return pasted;
    }, !hasLiveValue);
    value_ui::ForgetLabel();
    if (hasLiveValue && ImGui::IsItemHovered())
        ImGui::SetTooltip(Translate("script.live_value"));
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (hasLiveValue && fieldType != ScriptFieldType::Entity)
        ImGui::BeginDisabled();
    switch (fieldType)
    {
    case ScriptFieldType::Float:
        changed |= value_ui::DragFloat("##value", &value.floatValue, 0.1f);
        break;
    case ScriptFieldType::Int:
        changed |= value_ui::DragInt("##value", &value.intValue, 1.0f);
        break;
    case ScriptFieldType::Bool:
        changed |= value_ui::Checkbox("##value", &value.boolValue);
        break;
    case ScriptFieldType::Vec3:
        changed |= value_ui::DragFloat3("##value", &value.vec3Value.x, 0.1f);
        break;
    case ScriptFieldType::String:
    case ScriptFieldType::Prefab:
    {
        std::array<char, 512> text{};
        std::snprintf(text.data(), text.size(), "%s", value.stringValue.c_str());
        changed |= value_ui::InputText("##value", text.data(), text.size());
        if (changed)
            value.stringValue = text.data();
        // Dateien aus dem Asset-Browser hineinziehen (Pfad relativ zum Asset-Root).
        if (ImGui::BeginDragDropTarget())
        {
            static constexpr const char* kStringPayloads[] = {
                "KROM_ASSET_PREFAB", "KROM_ASSET_AUDIO", "KROM_ASSET_TEXTURE", "KROM_ASSET_MATERIAL",
            };
            for (const char* payloadType : kStringPayloads)
            {
                if (fieldType == ScriptFieldType::Prefab && std::strcmp(payloadType, "KROM_ASSET_PREFAB") != 0)
                    continue;
                if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(payloadType))
                {
                    if (const char* path = static_cast<const char*>(p->Data); path && path[0] != '\0')
                    {
                        value.stringValue = path;
                        changed = true;
                    }
                }
            }
            // Scenes come as files; LoadScene expects the scene name.
            if (fieldType == ScriptFieldType::String)
            {
                if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("KROM_MOVE_FILE"))
                {
                    const char* file = static_cast<const char*>(p->Data);
                    const std::filesystem::path path = file ? PathFromUtf8(file) : std::filesystem::path{};
                    if (path.extension() == ".json" && !path.stem().empty())
                    {
                        value.stringValue = PathToUtf8(path.stem());
                        changed = true;
                    }
                }
            }
            ImGui::EndDragDropTarget();
        }
        if (fieldType == ScriptFieldType::Prefab && ImGui::IsItemHovered())
            ImGui::SetTooltip(Translate("script.relative_asset"));
        else if (ImGui::IsItemHovered() && !ImGui::IsItemActive())
            ImGui::SetTooltip(Translate("script.drop_asset"));
        break;
    }
    case ScriptFieldType::Entity:
    {
        if (!ctx.world.IsAlive(value.entityValue))
            value.entityValue = FindEntityByGuid(ctx.world, value.stringValue);

        EntityID picked = NULL_ENTITY;
        if (DrawEntityField(ctx, "##entity_value", value.entityValue, NULL_ENTITY, nullptr, hasLiveValue, picked))
        {
            value.entityValue = picked;
            value.stringValue = picked.IsValid() ? EnsureEntityGuid(ctx.world, picked) : std::string{};
            changed = true;
        }
        break;
    }
    }
    if (hasLiveValue)
    {
        if (fieldType != ScriptFieldType::Entity)
            ImGui::EndDisabled();
        ImGui::SameLine();
        value_ui::TextDisabled("Live");
    }
    ImGui::PopID();
    return changed && !hasLiveValue;
}

// Liefert den MaterialHandle der Entity: erst MaterialComponent, dann MeshAsset-Fallback.
static MaterialHandle GetEntityMaterial(EditorFrameContext& ctx, EntityID entity)
{
    if (auto* mc = ctx.world.Get<MaterialComponent>(entity))
        if (mc->material.IsValid())
            return mc->material;

    if (auto* meshComp = ctx.world.Get<MeshComponent>(entity))
        if (auto* mesh = ctx.registry.meshes.Get(meshComp->mesh))
            if (!mesh->materialHandles.empty())
                return mesh->materialHandles[0];

    return MaterialHandle::Invalid();
}

static const assets::MaterialAsset* GetMaterialAsset(EditorFrameContext& ctx, MaterialHandle handle)
{
    return handle.IsValid() ? ctx.registry.materials.Get(handle) : nullptr;
}

static std::string MaterialDisplayName(const assets::MaterialAsset* material,
                                       MaterialHandle materialHandle)
{
    if (material)
    {
        if (!material->debugName.empty())
            return material->debugName;
        if (!material->path.empty())
            return PathToUtf8(PathFromUtf8(material->path).filename());
    }
    return materialHandle.IsValid() ? "Runtime Material" : "None";
}

static bool CanOpenMaterialAssetPath(const std::string& path)
{
    return !path.empty() && PathFromUtf8(path).extension() == ".mat";
}

static void RemoveEntityMaterial(EditorFrameContext& ctx, EntityID entity)
{
    // Without a material the renderer skips the mesh; fall back to the default.
    EditComponents<MaterialComponent>(ctx, "history.remove_material", entity, [&] {
        if (ctx.world.Has<MeshComponent>(entity))
            ResetEntityMaterialToDefault(ctx, entity);
        else if (ctx.world.Has<MaterialComponent>(entity))
            ctx.world.Remove<MaterialComponent>(entity);
    });
}

// Removing the mesh takes the material with it: without geometry it has nothing to colour.
static void RemoveEntityMesh(EditorFrameContext& ctx, EntityID entity)
{
    EditComponents<MaterialComponent, MeshComponent>(ctx, "history.remove_component", entity, [&] {
        // World::Remove asserts on a missing component.
        if (ctx.world.Has<MeshComponent>(entity))
            ctx.world.Remove<MeshComponent>(entity);
        if (ctx.world.Has<MaterialComponent>(entity))
            ctx.world.Remove<MaterialComponent>(entity);
    });
}

// Shows an asset file in the asset browser. "Models/x.glb#mesh/0": the file is the part before '#'.
static bool RevealAssetInBrowser(EditorFrameContext& ctx, std::string file)
{
    if (file.empty() || !ctx.state.assetBrowser || !ctx.assetPipeline)
        return false;
    if (const size_t hash = file.find('#'); hash != std::string::npos)
        file.resize(hash);
    std::filesystem::path path = PathFromUtf8(file);
    if (path.is_relative())
        path = ctx.assetPipeline->GetAssetRoot() / path;
    std::error_code ec;
    path = std::filesystem::absolute(path, ec);
    if (ec || !std::filesystem::is_regular_file(path, ec))
        return false;
    ctx.state.assetBrowser->highlightPath = path.lexically_normal();
    ctx.assetsPanelVisible = true;
    ctx.state.consoleFocusRequest = false;
    return true;
}

// One asset reference, the same everywhere (doc/EDITOR_UI_RULES.md 3, Unity's
// object field): the field shows the asset (greyed when none), a click shows it
// in the asset browser, an asset of the right type dropped on it replaces it.
// At most one icon on the right for the main action (open in its editor, or
// create one when none is set); everything else is in the right-click menu.
struct AssetFieldOptions
{
    const char* payload = nullptr;       // drag & drop type accepted by the field
    const char* hint = nullptr;          // second tooltip line; default: click / drop
    const char* actionIcon = nullptr;    // the one icon on the right
    const char* actionTip = nullptr;
    bool actionEnabled = true;
    std::function<void()> menu;          // further right-click items (remove, copy, ...)
    std::function<void()> afterField;    // runs with the field as last item (custom drops)
    float rightWidth = 0.f;              // room for `right`, values between the field and the icon
    std::function<void()> right;
};

struct AssetFieldResult
{
    bool clicked = false;
    bool action = false;
    std::string dropped;
};

static AssetFieldResult DrawAssetField(EditorFrameContext& ctx, const char* label, const std::string& shown,
                                       const std::string& path, const AssetFieldOptions& options = {})
{
    AssetFieldResult result;
    std::string rowId;
    const char* id = value_ui::RowId(label, rowId);
    ImGui::PushID(id);
    const ImGuiStyle& style = ImGui::GetStyle();
    const float iconWidth = options.actionIcon ? ImGui::GetFrameHeight() : 0.f;
    const float fieldWidth = std::max(1.f, ImGui::GetContentRegionAvail().x -
                                               (options.actionIcon ? iconWidth + style.ItemSpacing.x : 0.f) -
                                               (options.right ? options.rightWidth + style.ItemSpacing.x : 0.f));
    const bool empty = path.empty();
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.f, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGui::GetStyleColorVec4(ImGuiCol_FrameBgHovered));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImGui::GetStyleColorVec4(ImGuiCol_FrameBgActive));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(empty ? ImGuiCol_TextDisabled : ImGuiCol_Text));
    result.clicked = ImGui::Button((shown + "###asset_field").c_str(), ImVec2(fieldWidth, 0.f));
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar();
    if (ImGui::BeginItemTooltip())
    {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.f);
        if (!empty)
            ImGui::TextUnformatted(path.c_str());
        ImGui::TextDisabled("%s", options.hint ? options.hint : Translate(empty ? "asset.field_drop_tip" : "asset.field_tip"));
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
    if ((!empty || options.menu) && ImGui::BeginPopupContextItem("##asset_field_ctx"))
    {
        if (!empty && ImGui::MenuItem(TranslateLabel("asset.show_in_browser", "Show in Asset Browser").c_str()))
            (void)RevealAssetInBrowser(ctx, path);
        if (options.menu)
        {
            if (!empty)
                ImGui::Separator();
            options.menu();
        }
        ImGui::EndPopup();
    }
    if (options.payload && ImGui::BeginDragDropTarget())
    {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(options.payload))
            if (const char* dropped = static_cast<const char*>(payload->Data); dropped && dropped[0] != '\0')
                result.dropped = dropped;
        ImGui::EndDragDropTarget();
    }
    if (options.afterField)
        options.afterField();
    if (result.clicked)
        (void)RevealAssetInBrowser(ctx, path);

    if (options.right)
    {
        ImGui::SameLine();
        options.right();
    }
    if (options.actionIcon)
    {
        ImGui::SameLine();
        ImGui::BeginDisabled(!options.actionEnabled);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.f, 0.f, 0.f, 0.f));
        result.action = ImGui::Button((std::string(options.actionIcon) + "###asset_action").c_str(), ImVec2(iconWidth, 0.f));
        ImGui::PopStyleColor();
        ImGui::EndDisabled();
        if (options.actionTip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", options.actionTip);
    }
    ImGui::PopID();
    return result;
}

struct MaterialRowResult
{
    std::string droppedPath;
    bool open = false;
    bool makeCopy = false;
};

// One grid row for an assigned material: an asset field (drop target), the
// icon opens the material editor, "own copy" in the right-click menu. The
// inspector never edits material values itself.
static MaterialRowResult DrawMaterialRow(EditorFrameContext& ctx, const char* label, const std::string& name,
                                         const std::string& path, const std::function<void()>& contextMenu = {})
{
    MaterialRowResult result;
    const bool canOpen = CanOpenMaterialAssetPath(path);
    AssetFieldOptions options;
    options.payload = "KROM_ASSET_MATERIAL";
    options.actionIcon = ICON_LC_EXTERNAL_LINK;
    options.actionTip = Translate("material.open_tip");
    options.actionEnabled = canOpen;
    options.menu = [&] {
        if (ImGui::MenuItem(TranslateLabel("material.make_copy", "Make own copy").c_str(), nullptr, false, canOpen))
            result.makeCopy = true;
        ImGui::SetItemTooltip("%s", Translate("material.make_copy_tip"));
        if (contextMenu)
        {
            ImGui::Separator();
            contextMenu();
        }
    };
    const AssetFieldResult field = DrawAssetField(ctx, label, name, canOpen ? path : std::string{}, options);
    result.droppedPath = field.dropped;
    result.open = field.action && canOpen;
    return result;
}

static const char* PrimaryEntityType(EditorFrameContext& ctx, EntityID entity)
{
    if (ctx.world.Get<CameraComponent>(entity))
        return Translate("component.camera");
    if (ctx.world.Get<LightComponent>(entity))
        return Translate("component.light");
    if (ctx.world.Get<MeshComponent>(entity))
        return "Mesh";
    return Translate("component.entity");
}

static std::string ComponentSummary(EditorFrameContext& ctx, EntityID entity)
{
    std::string summary;
    auto append = [&](const char* name) {
        if (!summary.empty())
            summary += ", ";
        summary += name;
    };

    if (ctx.world.Get<TransformComponent>(entity))
        append(Translate("component.transform"));
    if (ctx.world.Get<CameraComponent>(entity))
        append(Translate("component.camera"));
    if (ctx.world.Get<LightComponent>(entity))
        append(Translate("component.light"));
    if (ctx.world.Get<MeshComponent>(entity))
        append("Mesh");
    if (ctx.world.Get<MaterialComponent>(entity))
        append("Material");
    if (ctx.world.Get<ParentComponent>(entity))
        append(Translate("component.parent"));
    if (ctx.world.Get<ChildrenComponent>(entity))
        append(Translate("component.children"));

    return summary.empty() ? Translate("common.none") : summary;
}

// ─── Script-Section ──────────────────────────────────────────────────────────

static void RevealScriptAsset(EditorFrameContext& ctx, const std::string& className)
{
    if (!ctx.state.assetBrowser)
        return;
    const auto path = FindCppScriptAssetPath(ctx, className);
    if (path.empty())
    {
        ctx.lastFileMessage = Translate("script.asset_missing") + className;
        return;
    }
    ctx.state.assetBrowser->highlightPath = path;
    ctx.assetsPanelVisible = true;
    ctx.state.consoleFocusRequest = false;
}

static void DrawScriptSection(EditorFrameContext& ctx, EntityID entity)
{
    using namespace engine::script;

    auto* sl = ctx.world.Get<ScriptList>(entity);
    std::vector<std::string> scriptClassNames;
    if (ctx.scriptRegistry)
        scriptClassNames = ctx.scriptRegistry->GetClassNames();
    for (const std::string& markerClassName : FindCppScriptClassNames(ctx))
    {
        if (std::find(scriptClassNames.begin(), scriptClassNames.end(), markerClassName) ==
            scriptClassNames.end())
        {
            scriptClassNames.push_back(markerClassName);
        }
    }
    std::sort(scriptClassNames.begin(), scriptClassNames.end());

    if (!sl && scriptClassNames.empty())
        return;  // kein Script-System aktiv
    const auto* runtimeGuid = std::as_const(ctx.world).Get<GuidComponent>(entity);
    const std::string runtimeEntityGuid = runtimeGuid ? runtimeGuid->guid : std::string{};

    const bool open = ComponentHeader(TranslateLabel("component.scripts", "Scripts##scripts_hdr").c_str(), ComponentIcon::Script,
                                              ImGuiTreeNodeFlags_DefaultOpen);
    if (!open) return;

    ImGui::PushID("ScriptSection");

    if (sl)
    {
        auto& instances = sl->Instances_Mutable();
        int toRemove = -1;

        for (int i = 0; i < (int)instances.size(); ++i)
        {
            ScriptInstance& inst = instances[i];
            ImGui::PushID(i);

            // Script row: a framed bar like a collider shape, so scripts are
            // clearly apart; the remove icon at its right end (EDITOR_UI_RULES 4B).
            if (i > 0)
                ImGui::Dummy(ImVec2(0.f, 2.f));
            if (!inst.enabled)
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            // ID "<name>##si<i>" as before (tests and saved open state rely on it).
            char headerBuf[256];
            std::snprintf(headerBuf, sizeof(headerBuf), "%s##si%d", inst.instanceName.c_str(), i);
            const bool instOpen = ImGui::TreeNodeEx(headerBuf, ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth |
                                                    ImGuiTreeNodeFlags_AllowOverlap | ImGuiTreeNodeFlags_FramePadding |
                                                    ImGuiTreeNodeFlags_OpenOnArrow);
            if (!inst.enabled)
                ImGui::PopStyleColor();
            // Arrow folds; a click on the name shows the script file.
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
                RevealScriptAsset(ctx, inst.className);
            ImGui::SetItemTooltip("%s", Translate("script.reveal_toggle"));
            if (ImGui::BeginPopupContextItem("##script_ctx"))
            {
                DrawScriptClipboardMenuItems(ctx, entity, static_cast<size_t>(i));
                ImGui::EndPopup();
            }
            {
                const float iconSize = ImGui::GetFrameHeight();
                ImGui::SameLine(ImGui::GetContentRegionMax().x - iconSize);
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.f, 0.f, 0.f, 0.f));
                if (ImGui::Button(ICON_LC_TRASH_2 "##remove_script", ImVec2(iconSize, 0.f)))
                    toRemove = i;
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", Translate("script.remove"));
            }

            if (instOpen)
            {
                // On/off without removing it: the script keeps its values.
                bool enabled = inst.enabled;
                if (value_ui::Checkbox(TranslateLabel("field.active", "Active##script_enabled").c_str(), &enabled))
                    EditComponents<ScriptList>(ctx, "history.edit_script", entity, [&] { inst.enabled = enabled; });
                ImGui::SetItemTooltip("%s", Translate("script.enabled_tip"));

                // The class: looks like a field (it is a reference), click shows the file.
                value_ui::RowLabel(Translate("script.class_row"));
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGui::GetStyleColorVec4(ImGuiCol_FrameBgHovered));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImGui::GetStyleColorVec4(ImGuiCol_FrameBgActive));
                ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.f, 0.5f));
                if (ImGui::Button(inst.className.c_str(), ImVec2(-FLT_MIN, 0.f)))
                    RevealScriptAsset(ctx, inst.className);
                ImGui::PopStyleVar();
                ImGui::PopStyleColor(3);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", Translate("script.reveal"));
                // Platzhalter: Klasse weder registriert noch in den Projektquellen.
                // Eintrag und gespeicherte Werte bleiben beim Speichern erhalten.
                if (!inst.script &&
                    !std::binary_search(scriptClassNames.begin(), scriptClassNames.end(), inst.className))
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, theme::kWarning);
                    ImGui::TextWrapped(Translate("script.class_missing"),
                                       inst.fieldValues.size());
                    ImGui::PopStyleColor();
                }

                // Display name (defaults to the class name).
                char buf[128];
                std::snprintf(buf, sizeof(buf), "%s", inst.instanceName.c_str());
                const auto scriptNameKey = MakeEditHistoryKey(entity, "script.name." + std::to_string(i));
                if (value_ui::InputText(TranslateLabel("field.name", "Name##instname").c_str(), buf, sizeof(buf)))
                {
                    BeginPendingComponentEdit<ScriptList>(ctx, scriptNameKey, "history.edit_script", entity);
                    inst.instanceName = buf;
                }
                if (ImGui::IsItemDeactivatedAfterEdit())
                    CommitPendingComponentEdit(ctx, scriptNameKey);
                const auto scriptFieldKey = [&](const std::string& name) {
                    return MakeEditHistoryKey(entity, "script.field." + std::to_string(i) + "." + name);
                };

                if (ctx.scriptRegistry)
                {
                    std::unordered_set<std::string> displayedFields;
                    const std::vector<EditorScriptFieldMarker> markerFields =
                        FindCppScriptFields(ctx, inst.className);
                    std::unordered_set<std::string> markerFieldNames;
                    for (const EditorScriptFieldMarker& markerField : markerFields)
                        markerFieldNames.insert(markerField.name);
                    const bool markersAreAuthoritative = !markerFieldNames.empty();

                    if (const auto* fields = ctx.scriptRegistry->GetFields(inst.className))
                    {
                        for (const ScriptFieldMeta& field : *fields)
                        {
                            if (markersAreAuthoritative &&
                                markerFieldNames.count(field.name) == 0u)
                            {
                                inst.fieldValues.erase(field.name);
                                continue;
                            }
                            displayedFields.insert(field.name);
                            ScriptFieldValue value{};
                            const auto storedIt = inst.fieldValues.find(field.name);
                            if (storedIt != inst.fieldValues.end())
                            {
                                // Gespeicherter Typ kann abgeleitet sein (Platzhalter: Int statt Float).
                                value = ConvertScriptFieldValue(storedIt->second, field.type);
                            }
                            else if (inst.script)
                            {
                                value.type = field.type;
                                (void)ctx.scriptRegistry->ReadField(*inst.script, inst.className, field.name, value);
                            }
                            else
                            {
                                value.type = field.type;
                            }

                            const bool editorLiveValue = ReadLiveEditorScriptField(ctx, inst, field, value);
                            bool hasLiveValue = editorLiveValue;
                            if (!hasLiveValue && !runtimeEntityGuid.empty())
                            {
                                const std::string liveKey = RuntimeScriptFieldKey(
                                    runtimeEntityGuid,
                                    static_cast<uint32_t>(i),
                                    field.name);
                                const auto liveIt = ctx.state.runtimeScriptFieldValues.find(liveKey);
                                if (liveIt != ctx.state.runtimeScriptFieldValues.end())
                                {
                                    value = ConvertScriptFieldValue(liveIt->second, field.type);
                                    hasLiveValue = true;
                                }
                            }

                            if (DrawScriptFieldEditor(field.name.c_str(), ctx, field.type, value, hasLiveValue && !editorLiveValue))
                            {
                                BeginPendingComponentEdit<ScriptList>(ctx, scriptFieldKey(field.name), "history.edit_script", entity);
                                value.type = field.type;
                                inst.fieldValues[field.name] = value;
                                if (inst.script)
                                    (void)ctx.scriptRegistry->WriteField(*inst.script, inst.className, field.name, value);
                            }
                            if (ImGui::IsItemDeactivatedAfterEdit())
                                CommitPendingComponentEdit(ctx, scriptFieldKey(field.name));
                        }
                    }
                    for (const EditorScriptFieldMarker& markerField : markerFields)
                    {
                        if (displayedFields.count(markerField.name) > 0u)
                            continue;
                        displayedFields.insert(markerField.name);

                        ScriptFieldValue value{};
                        const auto storedIt = inst.fieldValues.find(markerField.name);
                        if (storedIt != inst.fieldValues.end())
                            value = ConvertScriptFieldValue(storedIt->second, markerField.type);
                        else if (markerField.hasDefaultValue)
                            value = markerField.defaultValue;
                        else
                            value.type = markerField.type;

                        bool hasLiveValue = false;
                        if (!runtimeEntityGuid.empty())
                        {
                            const std::string liveKey = RuntimeScriptFieldKey(
                                runtimeEntityGuid,
                                static_cast<uint32_t>(i),
                                markerField.name);
                            const auto liveIt = ctx.state.runtimeScriptFieldValues.find(liveKey);
                            if (liveIt != ctx.state.runtimeScriptFieldValues.end())
                            {
                                value = ConvertScriptFieldValue(liveIt->second, markerField.type);
                                hasLiveValue = true;
                            }
                        }

                        if (DrawScriptFieldEditor(markerField.name.c_str(), ctx, markerField.type, value, hasLiveValue))
                        {
                            BeginPendingComponentEdit<ScriptList>(ctx, scriptFieldKey(markerField.name), "history.edit_script", entity);
                            value.type = markerField.type;
                            inst.fieldValues[markerField.name] = value;
                        }
                        if (ImGui::IsItemDeactivatedAfterEdit())
                            CommitPendingComponentEdit(ctx, scriptFieldKey(markerField.name));
                    }
                    if (!runtimeEntityGuid.empty())
                    {
                        const std::string livePrefix =
                            runtimeEntityGuid + "|" + std::to_string(static_cast<uint32_t>(i)) + "|";
                        for (const auto& [key, liveValue] : ctx.state.runtimeScriptFieldValues)
                        {
                            if (key.rfind(livePrefix, 0u) != 0u)
                                continue;
                            const std::string fieldName = key.substr(livePrefix.size());
                            if (displayedFields.count(fieldName) > 0u)
                                continue;
                            const std::string liveText =
                                "Live: " + fieldName + " = " + RuntimeScriptFieldValueText(liveValue);
                            value_ui::TextDisabled("%s", liveText.c_str());
                        }
                    }
                }

                ImGui::TreePop();
            }

            ImGui::PopID();
        }

        if (toRemove >= 0)
        {
            EditComponents<ScriptList>(ctx, "history.remove_script", entity,
                [&] { sl->RemoveAt(static_cast<size_t>(toRemove), entity); });
        }
    }

    // "Script hinzufügen" Button
    if (!scriptClassNames.empty())
    {
        ImGui::Spacing();
        if (EditorSectionButton(TranslateLabel("script.add", "+ Script hinzufuegen").c_str(), -1.f))
            ImGui::OpenPopup("AddScriptPopup");

        if (ImGui::BeginPopup("AddScriptPopup"))
        {
            // Search box on top, the matching classes in a scrolling list below, so
            // the popup stays the same size however many scripts the project has.
            static char filter[64] = {};
            constexpr float kListWidth = 280.f;
            constexpr int kVisibleRows = 12;

            if (ImGui::IsWindowAppearing())
            {
                filter[0] = '\0';
                ImGui::SetKeyboardFocusHere();
            }
            const std::string hint = std::string(ICON_LC_SEARCH "  ") + Translate("script.search_hint");
            ImGui::SetNextItemWidth(kListWidth);
            const bool enterPressed = ImGui::InputTextWithHint(
                "##script_search", hint.c_str(), filter, sizeof(filter), ImGuiInputTextFlags_EnterReturnsTrue);

            auto lower = [](std::string text) {
                std::transform(text.begin(), text.end(), text.begin(),
                    [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                return text;
            };
            const std::string needle = lower(filter);
            std::vector<const std::string*> matches;
            for (const std::string& name : scriptClassNames)
            {
                if (needle.empty() || lower(name).find(needle) != std::string::npos)
                    matches.push_back(&name);
            }

            const std::string* chosen = nullptr;
            if (matches.empty())
            {
                value_ui::TextDisabled(Translate("script.search_none"));
            }
            else
            {
                const int rows = std::min(static_cast<int>(matches.size()), kVisibleRows);
                const float listHeight = rows * ImGui::GetTextLineHeightWithSpacing() +
                                         ImGui::GetStyle().WindowPadding.y;
                if (ImGui::BeginChild("##script_list", ImVec2(kListWidth, listHeight)))
                {
                    for (size_t i = 0; i < matches.size(); ++i)
                    {
                        // While searching, the first match is the one Enter picks.
                        const bool enterTarget = i == 0u && !needle.empty();
                        if (ImGui::Selectable(matches[i]->c_str(), enterTarget))
                            chosen = matches[i];
                    }
                }
                ImGui::EndChild();
                if (enterPressed)
                    chosen = matches.front();
            }

            if (chosen)
            {
                AddScriptClassToEntity(ctx, entity, *chosen);
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    }

    ImGui::PopID();
}

// ─────────────────────────────────────────────────────────────────────────────

static void DrawTransformSection(EditorFrameContext& ctx, EntityID entity)
{
    auto* t = ctx.world.Get<TransformComponent>(entity);
    if (!t)
        return;

    const bool transformOpen = ComponentHeader(TranslateLabel("component.transform", "Transform").c_str(), ComponentIcon::Transform, ImGuiTreeNodeFlags_DefaultOpen);
    if (BeginComponentContextMenu("##transform_hdr_ctx"))
    {
        DrawTransformClipboardMenuItems(ctx, entity);
        ImGui::EndPopup();
    }
    if (!transformOpen)
        return;
    // Sprites and 2D cameras: rotation only around z, scale only in x and y.
    const bool planar = IsPlanar2DEntity(ctx, entity);

    // Coordinate space of the rows below and of the gizmo: one segmented switch.
    int space = ctx.state.transformSpace == EditorTransformSpace::World ? 1 : 0;
    const std::string localLabel = ICON_LC_LOCATE_FIXED "  " + std::string(Translate("transform.local"));
    const std::string worldLabel = ICON_LC_EARTH "  " + std::string(Translate("transform.world"));
    const char* spaces[] = { localLabel.c_str(), worldLabel.c_str() };
    const char* spaceTips[] = { Translate("transform.local_tip"), Translate("transform.world_tip") };
    if (value_ui::Segmented(TranslateLabel("transform.space", "Space##transform_space").c_str(), &space, spaces, 2, spaceTips))
        ctx.state.transformSpace = space == 1 ? EditorTransformSpace::World : EditorTransformSpace::Local;

    // Hilfsfunktion: Label links (klickbar für Gizmo-Modus), DragFloat3 rechts
    // Gibt {valueChanged, labelClicked} zurück.
    // labelColor: wenn gesetzt, wird das Label in dieser Farbe gezeichnet (Modus-Anzeige).
    struct DragResult { bool changed; bool labelClicked; };
    auto LabeledDragFloat3 = [&](const char* label, const char* id,
                                 float* v, float speed,
                                 const ImVec4* labelColor = nullptr,
                                 float vmin = 0.f, float vmax = 0.f) -> DragResult
    {
        engine::addons::editor::MarkOverride(entity, std::strcmp(id, "##pos") == 0 ? "/localPosition" :
            std::strcmp(id, "##rot") == 0 ? "/localRotation" : "/localScale");
        if (labelColor) ImGui::PushStyleColor(ImGuiCol_Text, *labelColor);
        value_ui::RowLabel(label);
        if (labelColor) ImGui::PopStyleColor();
        const auto clipboardPart = std::strcmp(id, "##pos") == 0 ? TransformClipboardPart::Position
            : (std::strcmp(id, "##rot") == 0 ? TransformClipboardPart::Rotation : TransformClipboardPart::Scale);
        DrawTransformValueClipboardMenu(ctx, entity, clipboardPart);
        const bool labelClicked = ImGui::IsItemClicked();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(Translate("transform.change_tool"));
        ImGui::SetNextItemWidth(-FLT_MIN);
        const ImGuiSliderFlags clampFlag = (vmin < vmax) ? ImGuiSliderFlags_AlwaysClamp : ImGuiSliderFlags_None;
        // 2D objects lie on z = 0 (the 2D camera keeps its distance by itself): x and y only.
        if (planar && clipboardPart == TransformClipboardPart::Position)
            return { value_ui::DragFloat2(id, v, speed, vmin, vmax, "%.3f", clampFlag), labelClicked };
        if (planar && clipboardPart == TransformClipboardPart::Rotation)
            return { value_ui::DragFloat(id, &v[2], speed, vmin, vmax, "%.3f", clampFlag), labelClicked };
        if (planar && clipboardPart == TransformClipboardPart::Scale)
            return { value_ui::DragFloat2(id, v, speed, vmin, vmax, "%.3f", clampFlag), labelClicked };
        return { value_ui::DragFloat3(id, v, speed, vmin, vmax, "%.3f", clampFlag), labelClicked };
    };

    if (ctx.state.transformSpace == EditorTransformSpace::Local)
    {
        // sodass Ziehen an Z die Entity tatsächlich in ihrer lokalen Z-Richtung bewegt.
        const ImVec4 kPosActive{0.4f, 1.0f, 0.4f, 1.f};
        const ImVec4 kRotActive{0.4f, 0.6f, 1.0f, 1.f};
        const ImVec4 kSclActive{1.0f, 0.8f, 0.2f, 1.f};
        const bool posMode = ctx.state.gizmoMode == GizmoMode::Position;
        const bool rotMode = ctx.state.gizmoMode == GizmoMode::Rotation;
        const bool sclMode = ctx.state.gizmoMode == GizmoMode::Scale;

        math::Vec3 position = t->localPosition;
        const std::string localPositionKey = MakeEditHistoryKey(entity, "transform.local.position");
        auto posResult = LabeledDragFloat3("Position", "##pos", &position.x, 0.1f,
                                           posMode ? &kPosActive : nullptr);
        if (posResult.labelClicked) ctx.state.gizmoMode = GizmoMode::Position;
        if (posResult.changed)
        {
            BeginPendingComponentEdit<TransformComponent>(ctx, localPositionKey, "history.position", entity);
            t->localPosition = position;
            t->dirty = true;
        }
        if (ImGui::IsItemDeactivatedAfterEdit())
            CommitPendingComponentEdit(ctx, localPositionKey);

        math::Quat localRotation = t->localRotation;
        math::Vec3 euler = PrepareRotationEditEuler(
            ctx, entity, EditorTransformSpace::Local, localRotation);
        const std::string localRotationKey = MakeEditHistoryKey(entity, "transform.local.rotation");
        auto rotResult = LabeledDragFloat3(Translate("transform.rotation"), "##rot", &euler.x, 1.0f,
                                           rotMode ? &kRotActive : nullptr, 0.f, 360.f);
        if (rotResult.labelClicked) ctx.state.gizmoMode = GizmoMode::Rotation;
        if (rotResult.changed)
        {
            BeginPendingComponentEdit<TransformComponent>(ctx, localRotationKey, "history.rotation", entity);
            if (planar)
                euler.x = euler.y = 0.f;   // a turned 2D object lies flat again
            localRotation = math::Quat::FromEulerDeg(euler.x, euler.y, euler.z);
            t->localRotation = localRotation;
            t->dirty = true;
        }
        if (ImGui::IsItemDeactivatedAfterEdit())
            CommitPendingComponentEdit(ctx, localRotationKey);
        CommitRotationEditState(ctx, entity, EditorTransformSpace::Local, euler, localRotation);

        math::Vec3 scale = t->localScale;
        const std::string localScaleKey = MakeEditHistoryKey(entity, "transform.local.scale");
        auto sclResult = LabeledDragFloat3(Translate("transform.scale"), "##scl", &scale.x, 0.01f,
                                           sclMode ? &kSclActive : nullptr, 0.0001f, 1000.f);
        if (sclResult.labelClicked) ctx.state.gizmoMode = GizmoMode::Scale;
        if (sclResult.changed)
        {
            BeginPendingComponentEdit<TransformComponent>(ctx, localScaleKey, "history.scale", entity);
            t->localScale = scale;
            t->dirty = true;
        }
        if (ImGui::IsItemDeactivatedAfterEdit())
            CommitPendingComponentEdit(ctx, localScaleKey);

        // Checkbox "Inherit Parent Scale" — nur sichtbar wenn Entity einen Parent hat
        if (ctx.world.Has<ParentComponent>(entity))
        {
            bool inherit = t->inheritParentScale;
            if (value_ui::Checkbox(TranslateLabel("transform.inherit_scale", "Scale erben").c_str(), &inherit))
            {
                const std::string key = MakeEditHistoryKey(entity, "transform.inheritParentScale");
                BeginPendingComponentEdit<TransformComponent>(ctx, key, "history.scale_inheritance", entity);
                t->inheritParentScale = inherit;
                t->dirty = true;
                CommitPendingComponentEdit(ctx, key);
            }
            if (ImGui::IsItemHovered())
                ImGui::SetItemTooltip("%s", Translate("transform.inherit_scale_tip"));
        }
    }
    else
    {
        const ImVec4 kPosActive{0.4f, 1.0f, 0.4f, 1.f};
        const ImVec4 kRotActive{0.4f, 0.6f, 1.0f, 1.f};
        const ImVec4 kSclActive{1.0f, 0.8f, 0.2f, 1.f};
        const bool posMode = ctx.state.gizmoMode == GizmoMode::Position;
        const bool rotMode = ctx.state.gizmoMode == GizmoMode::Rotation;
        const bool sclMode = ctx.state.gizmoMode == GizmoMode::Scale;

        math::Vec3 position = WorldPosition(ctx, entity);
        const std::string worldPositionKey = MakeEditHistoryKey(entity, "transform.world.position");
        auto posResult = LabeledDragFloat3("Position", "##pos", &position.x, 0.1f,
                                           posMode ? &kPosActive : nullptr);
        if (posResult.labelClicked) ctx.state.gizmoMode = GizmoMode::Position;
        if (posResult.changed)
        {
            BeginPendingComponentEdit<TransformComponent>(ctx, worldPositionKey, "history.position", entity);
            SetWorldPosition(ctx, entity, *t, position);
        }
        if (ImGui::IsItemDeactivatedAfterEdit())
            CommitPendingComponentEdit(ctx, worldPositionKey);

        const bool worldRotationBlocked = HasNonUniformScaledParent(ctx, entity);
        math::Quat worldRotation = WorldRotation(ctx, entity);
        math::Vec3 euler = PrepareRotationEditEuler(
            ctx, entity, EditorTransformSpace::World, worldRotation);
        const std::string worldRotationKey = MakeEditHistoryKey(entity, "transform.world.rotation");
        if (worldRotationBlocked)
            ImGui::BeginDisabled();
        auto rotResult = LabeledDragFloat3(Translate("transform.rotation"), "##rot", &euler.x, 1.0f,
                                           rotMode ? &kRotActive : nullptr, 0.f, 360.f);
        if (rotResult.labelClicked) ctx.state.gizmoMode = GizmoMode::Rotation;
        if (rotResult.changed && !worldRotationBlocked)
        {
            BeginPendingComponentEdit<TransformComponent>(ctx, worldRotationKey, "history.rotation", entity);
            if (planar)
                euler.x = euler.y = 0.f;
            worldRotation = math::Quat::FromEulerDeg(euler.x, euler.y, euler.z);
            SetWorldRotation(ctx, entity, *t, worldRotation);
        }
        if (ImGui::IsItemDeactivatedAfterEdit())
            CommitPendingComponentEdit(ctx, worldRotationKey);
        CommitRotationEditState(ctx, entity, EditorTransformSpace::World, euler, worldRotation);
        if (worldRotationBlocked)
        {
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered())
                ImGui::SetItemTooltip(Translate("transform.world_rotation_disabled"));
        }

        // World-scale edits must be converted to local scale, including roots
        // without meshes whose transform controls an entire prefab hierarchy.
        math::Vec3 scale = WorldScale(ctx, entity);
        {
            const std::string worldScaleKey = MakeEditHistoryKey(entity, "transform.world.scale");
            auto sclResult = LabeledDragFloat3(Translate("transform.scale"), "##scl", &scale.x, 0.01f,
                                               sclMode ? &kSclActive : nullptr, 0.0001f, 1000.f);
            if (sclResult.labelClicked) ctx.state.gizmoMode = GizmoMode::Scale;
            if (sclResult.changed)
            {
                BeginPendingComponentEdit<TransformComponent>(ctx, worldScaleKey, "history.scale", entity);
                SetWorldScale(ctx, entity, *t, scale);
            }
            if (ImGui::IsItemDeactivatedAfterEdit())
                CommitPendingComponentEdit(ctx, worldScaleKey);
        }
    }
}

static uint32_t VisibleUserLayerMask(const EditorFrameContext& ctx)
{
    uint32_t mask = 0u;
    for (int b = 0; b < 32; ++b)
    {
        if (b == 1)
            continue;
        const std::string& name = ctx.state.layerNames[b];
        if (name.empty() && b >= 8)
            continue;
        mask |= (1u << b);
    }
    return mask;
}

static uint32_t NormalizeSingleUserLayerMask(const EditorFrameContext& ctx, uint32_t mask)
{
    const uint32_t selected = mask & VisibleUserLayerMask(ctx);
    for (int b = 0; b < 32; ++b)
    {
        if ((selected & (1u << b)) != 0u)
            return (1u << b);
    }
    return renderer::LAYER_DEFAULT;
}

static int LayerIndexFromSingleMask(uint32_t mask)
{
    for (int b = 0; b < 32; ++b)
        if ((mask & (1u << b)) != 0u)
            return b;
    return 0;
}

static std::string BuildLayerMaskPreview(const EditorFrameContext& ctx, uint32_t mask)
{
    const uint32_t visibleMask = VisibleUserLayerMask(ctx);
    const uint32_t selected = mask & visibleMask;
    if (selected == 0u)
        return "Nothing";
    if ((selected & visibleMask) == visibleMask)
        return "Everything";

    std::string preview;
    int listed = 0;
    int total = 0;
    for (int b = 0; b < 32; ++b)
    {
        if ((selected & (1u << b)) == 0u)
            continue;
        if (b == 1)
            continue;
        const std::string& name = ctx.state.layerNames[b];
        if (name.empty() && b >= 8)
            continue;

        ++total;
        if (listed >= 3)
            continue;
        if (!preview.empty())
            preview += ", ";
        preview += name.empty() ? ("Layer " + std::to_string(b)) : name;
        ++listed;
    }

    if (total > 3)
        return std::to_string(total) + " Layers";
    return preview;
}

static bool DrawLayerMaskCombo(EditorFrameContext& ctx,
                               const char* label,
                               const char* id,
                               uint32_t& mask)
{
    const uint32_t visibleMask = VisibleUserLayerMask(ctx);
    uint32_t nextMask = mask & ~renderer::LAYER_EDITOR_GIZMO;
    bool changed = false;

    const std::string preview = BuildLayerMaskPreview(ctx, nextMask);
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
    std::string rowId;
    if (ImGui::BeginCombo(value_ui::RowId(label, rowId), preview.c_str()))
    {
        if (ImGui::Selectable(TranslateLabel("layer.everything", std::string("Everything##") + id).c_str(),
                              (nextMask & visibleMask) == visibleMask))
        {
            nextMask = visibleMask;
            changed = true;
        }
        if (ImGui::Selectable(TranslateLabel("layer.nothing", std::string("Nothing##") + id).c_str(),
                              (nextMask & visibleMask) == 0u))
        {
            nextMask = renderer::LAYER_NONE;
            changed = true;
        }

        ImGui::Separator();
        for (int b = 0; b < 32; ++b)
        {
            if (b == 1)
                continue;
            const std::string& name = ctx.state.layerNames[b];
            if (name.empty() && b >= 8)
                continue;

            bool checked = (nextMask & (1u << b)) != 0u;
            const std::string itemLabel =
                (name.empty() ? ("Layer " + std::to_string(b)) : name) +
                "##" + id + std::to_string(b);
            if (value_ui::Checkbox(itemLabel.c_str(), &checked))
            {
                if (checked)
                    nextMask |= (1u << b);
                else
                    nextMask &= ~(1u << b);
                changed = true;
            }
        }
        ImGui::EndCombo();
    }

    nextMask &= ~renderer::LAYER_EDITOR_GIZMO;
    if (changed && nextMask != mask)
        mask = nextMask;
    return changed;
}

// Gives the entity the editor camera's world position and orientation.
// Cameras, directional and spot lights all look along local -Z, matching the
// editor camera's Euler convention (pitch, yaw, no roll).
static void DrawAlignToEditorViewButton(EditorFrameContext& ctx, EntityID entity,
                                        const char* idSuffix, const char* tooltipKey)
{
    const std::string label = std::string(ICON_LC_SCAN_EYE "  ")
        + Translate("camera.align_to_view") + idSuffix;
    if (EditorSectionButton(label.c_str(), -1.f))
    {
        EditorActions(ctx).AlignToView(entity);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate(tooltipKey));
}

static void DrawCameraSection(EditorFrameContext& ctx, EntityID entity)
{
    auto* camera = ctx.world.Get<CameraComponent>(entity);
    if (!camera)
        return;
    // A Camera 2D shows the camera fields that matter for it in its own section.
    for (const auto& extension : EditorExtensions())
        if (extension->HidesCameraSection(ctx, entity))
            return;

    const bool camOpen = ComponentHeader(TranslateLabel("component.camera", "Camera").c_str(), ComponentIcon::Camera, ImGuiTreeNodeFlags_DefaultOpen);
    if (BeginComponentContextMenu("##cam_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<CameraComponent>(ctx, entity, "component.camera");
        ImGui::Separator();
        if (ImGui::MenuItem(TranslateLabel("component.remove_camera", "Camera entfernen").c_str()))
        {
            EditComponents<CameraComponent>(ctx, "history.remove_component", entity, [&] { ctx.world.Remove<CameraComponent>(entity); });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!camOpen)
        return;

    DrawAlignToEditorViewButton(ctx, entity, "##cam_align_view", "camera.align_to_view_tip");

    if (!ctx.state.viewport2D && !ctx.state.viewportOrthographic && camera->projection == ProjectionType::Perspective &&
        EditorSectionButton(Translate("cam.look"), -1.f)) EditorActions(ctx).LookThrough(entity);

    int projection = camera->projection == ProjectionType::Orthographic ? 1 : 0;
    const std::string projectionKey = MakeEditHistoryKey(entity, "camera.projection");
    const char* projectionNames[] = { Translate("camera.perspective"), Translate("camera.orthographic") };
    if (value_ui::Segmented(TranslateLabel("camera.projection", "Projection").c_str(), &projection, projectionNames, IM_ARRAYSIZE(projectionNames)))
    {
        BeginPendingComponentEdit<CameraComponent>(ctx, projectionKey, "history.camera_projection", entity);
        camera->projection = projection == 1 ? ProjectionType::Orthographic : ProjectionType::Perspective;
        CommitPendingComponentEdit(ctx, projectionKey);
    }

    engine::addons::editor::MarkOverride(entity, "/camera/fovYDeg");
    const CameraComponent beforePrimaryValue = *camera;
    const std::string primaryValueKey = camera->projection == ProjectionType::Perspective
        ? MakeEditHistoryKey(entity, "camera.fov")
        : MakeEditHistoryKey(entity, "camera.orthoSize");
    if (camera->projection == ProjectionType::Perspective)
    {
        if (value_ui::DragFloat("FOV", &camera->fovYDeg, 0.25f, 1.f, 179.f))
            BeginPendingComponentEdit<CameraComponent>(ctx, primaryValueKey, "history.camera_fov", entity, &beforePrimaryValue);
        if (ImGui::IsItemDeactivatedAfterEdit())
            CommitPendingComponentEdit(ctx, primaryValueKey);
    }
    else
    {
        if (value_ui::DragFloat(TranslateLabel("camera.ortho_size", "Ortho Size").c_str(), &camera->orthoSize, 0.05f, 0.01f, 10000.f))
            BeginPendingComponentEdit<CameraComponent>(ctx, primaryValueKey, "history.camera_ortho_size", entity, &beforePrimaryValue);
        if (ImGui::IsItemDeactivatedAfterEdit())
            CommitPendingComponentEdit(ctx, primaryValueKey);
    }

    engine::addons::editor::MarkOverride(entity, "/camera/nearPlane");
    const CameraComponent beforeNear = *camera;
    const std::string nearKey = MakeEditHistoryKey(entity, "camera.near");
    if (value_ui::DragFloat(TranslateLabel("camera.near", "Near").c_str(), &camera->nearPlane, 0.01f, 0.001f, camera->farPlane - 0.001f))
        BeginPendingComponentEdit<CameraComponent>(ctx, nearKey, "history.camera_near", entity, &beforeNear);
    if (ImGui::IsItemDeactivatedAfterEdit())
        CommitPendingComponentEdit(ctx, nearKey);

    engine::addons::editor::MarkOverride(entity, "/camera/farPlane");
    const CameraComponent beforeFar = *camera;
    const std::string farKey = MakeEditHistoryKey(entity, "camera.far");
    if (value_ui::DragFloat(TranslateLabel("camera.far", "Far").c_str(), &camera->farPlane, 1.0f, camera->nearPlane + 0.001f, 100000.f))
        BeginPendingComponentEdit<CameraComponent>(ctx, farKey, "history.camera_far", entity, &beforeFar);
    if (ImGui::IsItemDeactivatedAfterEdit())
        CommitPendingComponentEdit(ctx, farKey);


    bool activeCamera = camera->isMainCamera;
    if (value_ui::Checkbox(TranslateLabel("camera.active", "Active Camera").c_str(), &activeCamera))
    {
        EditorActions(ctx).MainCamera(entity, activeCamera);
    }

    {
        uint32_t cm = camera->cullingMask;
        const std::string cmKey = MakeEditHistoryKey(entity, "camera.cullingMask");
        if (DrawLayerMaskCombo(ctx, TranslateLabel("camera.culling_mask", "Culling Mask").c_str(), "cameraCulling", cm))
        {
            BeginPendingComponentEdit<CameraComponent>(ctx, cmKey, "history.culling_mask", entity);
            camera->cullingMask = cm;
            CommitPendingComponentEdit(ctx, cmKey);
        }
    }

    ImGui::Separator();
    value_ui::RowLabel(Translate("settings.background"));

    {
        int bgMode = static_cast<int>(camera->backgroundMode);
        const std::string bgModeKey = MakeEditHistoryKey(entity, "camera.backgroundMode");
        const char* backgroundModes[] = { Translate("camera.solid"), "Skybox" };
        if (value_ui::Segmented("##bgMode", &bgMode, backgroundModes, IM_ARRAYSIZE(backgroundModes)))
        {
            BeginPendingComponentEdit<CameraComponent>(ctx, bgModeKey, "history.background_mode", entity);
            camera->backgroundMode = static_cast<BackgroundMode>(bgMode);
            CommitPendingComponentEdit(ctx, bgModeKey);
        }
    }

    if (camera->backgroundMode == BackgroundMode::ClearColor)
    {
        const CameraComponent beforeColor = *camera;
        const std::string colorKey = MakeEditHistoryKey(entity, "camera.clearColor");
        if (value_ui::ColorEdit4(TranslateLabel("field.color", "Farbe##bgColor").c_str(), camera->clearColor.data()))
            BeginPendingComponentEdit<CameraComponent>(ctx, colorKey, "history.background_color", entity, &beforeColor);
        if (ImGui::IsItemDeactivatedAfterEdit())
            CommitPendingComponentEdit(ctx, colorKey);
    }

}

static void DrawReflectionProbeSection(EditorFrameContext& ctx, EntityID entity)
{
    auto* probe = ctx.world.Get<ReflectionProbeComponent>(entity);
    if (!probe)
        return;

    const bool open = ComponentHeader(TranslateLabel("component.reflection_probe", "Reflection Probe").c_str(),
                                      ComponentIcon::Environment, ImGuiTreeNodeFlags_DefaultOpen);
    if (BeginComponentContextMenu("##probe_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<ReflectionProbeComponent>(ctx, entity, "component.reflection_probe");
        ImGui::Separator();
        // The baked file lives in Assets/Baked; this shows it in the asset browser.
        if (ImGui::MenuItem(TranslateLabel("probe.show_file", "Show baked file").c_str(), nullptr, false,
                            !probe->bakedDataPath.empty() && ctx.state.assetBrowser && ctx.assetPipeline))
        {
            std::error_code ec;
            const auto path = std::filesystem::absolute(
                ctx.assetPipeline->GetAssetRoot() / PathFromUtf8(probe->bakedDataPath), ec);
            if (!ec && std::filesystem::is_regular_file(path, ec))
            {
                ctx.state.assetBrowser->highlightPath = path.lexically_normal();
                ctx.assetsPanelVisible = true;
                ctx.state.consoleFocusRequest = false;
            }
            else
            {
                ctx.lastFileMessage = Translate("probe.file_missing") + probe->bakedDataPath;
            }
        }
        if (ImGui::MenuItem(TranslateLabel("probe.remove", "Reflection Probe entfernen").c_str()))
        {
            EditComponents<ReflectionProbeComponent>(ctx, "history.remove_component", entity, [&] { ctx.world.Remove<ReflectionProbeComponent>(entity); });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;

    // Layout per doc/EDITOR_UI_RULES.md: status and the action it asks for,
    // then the box, then the settings; rarely used fields under "Advanced".
    const bool canBakeHere = ctx.bakeReflectionProbe && ctx.reflectionProbeDataPath;
    const int status = std::clamp(ctx.reflectionProbeStatus ? ctx.reflectionProbeStatus(entity) : 0, 0, 3);
    {
        const char* stateKeys[] = { "probe.state_not_baked", "probe.state_baked", "probe.state_outdated", "probe.state_baking" };
        const ImVec4 stateColors[] = { theme::kWarning, theme::kSuccess, theme::kWarning, theme::kAccent };
        // Plain text, so Translate (TranslateLabel adds an ImGui "###id" suffix for widgets).
        value_ui::RowLabel(Translate("probe.status"), nullptr, false);

        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text, stateColors[status]);
        ImGui::TextUnformatted(Translate(stateKeys[status]));
        ImGui::PopStyleColor();
        if (ImGui::BeginItemTooltip())
        {
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.f);
            static constexpr const char* kStatusTips[] = { "probe.status_not_baked", "probe.status_baked",
                                                           "probe.status_outdated", "probe.status_baking" };
            ImGui::TextUnformatted(Translate(kStatusTips[status]));
            if (!probe->bakedDataPath.empty())
                ImGui::TextDisabled("%s%s", Translate("probe.file_name"), probe->bakedDataPath.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }

        // The lock belongs to the action it blocks: right above it.
        bool bakeLocked = probe->bakeLocked;
        if (value_ui::Checkbox(TranslateLabel("probe.lock_bake", "Lock baking").c_str(), &bakeLocked))
            EditComponents<ReflectionProbeComponent>(ctx, "history.probe_bake_lock", entity, [&] { probe->bakeLocked = bakeLocked; });
        ImGui::SetItemTooltip("%s", Translate("probe.lock_bake_tip"));

        // The action the status asks for: full width under it (rule 4A).
        const std::string bakeLabel = TranslateLabel(status == 1 ? "probe.bake_again" : "probe.bake_now",
                                                     status == 1 ? "Bake again" : "Bake probe");
        const bool canBake = canBakeHere && !probe->bakeLocked && status != 3;
        ImGui::BeginDisabled(!canBake);
        if (EditorSectionButton(bakeLabel.c_str(), -1.f))
        {
            EditComponents<ReflectionProbeComponent>(ctx, "history.probe_bake", entity, [&] {
                if (probe->probeId == 0u)
                    probe->probeId = engine::addons::probes::GenerateProbeId();
                probe->bakedDataPath = ctx.reflectionProbeDataPath(probe->probeId);
            });
            ctx.bakeReflectionProbe(entity);
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", Translate(probe->bakeLocked ? "probe.bake_locked_hint" : "probe.bake_tip"));
    }

    const std::string extentsKey = MakeEditHistoryKey(entity, "probe.extents");
    float size[3] = { probe->extents.x * 2.f, probe->extents.y * 2.f, probe->extents.z * 2.f };
    if (value_ui::DragFloat3(TranslateLabel("probe.size", "Size").c_str(), size, 0.05f, 0.1f, 1000.f))
    {
        BeginPendingComponentEdit<ReflectionProbeComponent>(ctx, extentsKey, "history.probe_size", entity);
        probe->extents = { std::max(size[0], 0.1f) * 0.5f, std::max(size[1], 0.1f) * 0.5f,
                           std::max(size[2], 0.1f) * 0.5f };
    }
    if (ImGui::IsItemDeactivatedAfterEdit())
        CommitPendingComponentEdit(ctx, extentsKey);

    const std::string offsetKey = MakeEditHistoryKey(entity, "probe.box_offset");
    float offset[3] = { probe->boxOffset.x, probe->boxOffset.y, probe->boxOffset.z };
    if (value_ui::DragFloat3(TranslateLabel("probe.box_offset", "Box Offset").c_str(), offset, 0.05f))
    {
        BeginPendingComponentEdit<ReflectionProbeComponent>(ctx, offsetKey, "history.probe_box_offset", entity);
        probe->boxOffset = { offset[0], offset[1], offset[2] };
    }
    if (ImGui::IsItemDeactivatedAfterEdit())
        CommitPendingComponentEdit(ctx, offsetKey);

    bool sizeLocked = probe->autoSizeLocked;
    if (value_ui::Checkbox(TranslateLabel("probe.lock_size", "Lock box size").c_str(), &sizeLocked))
        EditComponents<ReflectionProbeComponent>(ctx, "history.probe_fit_box_lock", entity, [&] { probe->autoSizeLocked = sizeLocked; });
    ImGui::SetItemTooltip("%s", Translate("probe.lock_size_tip"));

    // The box action belongs to the box: full width below its fields.
    ImGui::BeginDisabled(probe->autoSizeLocked);
    if (EditorSectionButton(TranslateLabel("probe.fit_box_action", "Fit box to scene").c_str(), -1.f))
    {
        if (const auto fit = engine::addons::probes::FitProbeBox(ctx.world, ctx.registry, entity))
            EditComponents<ReflectionProbeComponent>(ctx, "history.probe_fit_box", entity, [&] {
                probe->extents = fit->extents;
                probe->boxOffset = fit->boxOffset;
            });
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", Translate(probe->autoSizeLocked ? "probe.fit_box_locked_hint" : "probe.fit_box_tip"));

    const ReflectionProbeComponent beforeIntensity = *probe;
    const std::string intensityKey = MakeEditHistoryKey(entity, "probe.intensity");
    if (value_ui::DragFloat(TranslateLabel("field.intensity", "Intensity").c_str(), &probe->intensity, 0.01f, 0.f, 16.f))
        BeginPendingComponentEdit<ReflectionProbeComponent>(ctx, intensityKey, "history.probe_intensity", entity, &beforeIntensity);
    if (ImGui::IsItemDeactivatedAfterEdit())
        CommitPendingComponentEdit(ctx, intensityKey);

    const ReflectionProbeComponent beforeBlend = *probe;
    const std::string blendKey = MakeEditHistoryKey(entity, "probe.blend");
    if (value_ui::DragFloat(TranslateLabel("probe.blend_distance", "Blend distance").c_str(), &probe->blendDistance,
                            0.01f, 0.f, 100.f, "%.2f m"))
        BeginPendingComponentEdit<ReflectionProbeComponent>(ctx, blendKey, "history.probe_blend", entity, &beforeBlend);
    if (ImGui::IsItemDeactivatedAfterEdit())
        CommitPendingComponentEdit(ctx, blendKey);
    ImGui::SetItemTooltip("%s", Translate("probe.blend_distance_tip"));

    int priority = probe->priority;
    const std::string priorityKey = MakeEditHistoryKey(entity, "probe.priority");
    const ReflectionProbeComponent beforePriority = *probe;
    if (value_ui::DragInt(TranslateLabel("probe.priority", "Priority").c_str(), &priority, 0.1f, -1000, 1000))
    {
        BeginPendingComponentEdit<ReflectionProbeComponent>(ctx, priorityKey, "history.probe_priority", entity, &beforePriority);
        probe->priority = priority;
    }
    if (ImGui::IsItemDeactivatedAfterEdit())
        CommitPendingComponentEdit(ctx, priorityKey);
    ImGui::SetItemTooltip("%s", Translate("probe.priority_tip"));

    bool boxProjection = probe->boxProjection;
    if (value_ui::Checkbox(TranslateLabel("probe.box_projection", "Box projection").c_str(), &boxProjection))
        EditComponents<ReflectionProbeComponent>(ctx, "history.probe_box_projection", entity, [&] { probe->boxProjection = boxProjection; });
    ImGui::SetItemTooltip("%s", Translate("probe.box_projection_tip"));

    int resolution = probe->resolution <= 64u ? 0 : (probe->resolution <= 128u ? 1 : 2);
    const char* resolutions[] = { "64", "128", "256" };
    if (value_ui::Segmented(TranslateLabel("probe.resolution", "Resolution").c_str(), &resolution, resolutions, 3))
    {
        const uint32_t value = resolution == 0 ? 64u : (resolution == 1 ? 128u : 256u);
        EditComponents<ReflectionProbeComponent>(ctx, "history.probe_resolution", entity, [&] { probe->resolution = value; });
    }

    if (ImGui::TreeNodeEx(TranslateLabel("probe.advanced", "Advanced##probe_advanced").c_str(), ImGuiTreeNodeFlags_SpanAvailWidth))
    {
        // The box by its two corners: the same box as Size and Box Offset above.
        const auto drawSides = [&](const char* key, const char* label, float side) {
            constexpr std::array axes = { &math::Vec3::x, &math::Vec3::y, &math::Vec3::z };
            const math::Vec3 bounds = probe->boxOffset + probe->extents * side;
            float position[3] = { bounds.x, bounds.y, bounds.z };
            const std::string editKey = MakeEditHistoryKey(entity, key);
            // Dragging, typing and pasting all use the same history entry.
            const bool changed = value_ui::DragFloat3(TranslateLabel(key, label).c_str(), position, 0.05f);
            if (changed)
            {
                BeginPendingComponentEdit<ReflectionProbeComponent>(ctx, editKey, "history.probe_box_side", entity);
                for (int i = 0; i < 3; ++i)
                {
                    const auto axis = axes[i];
                    if (position[i] == bounds.*axis || !std::isfinite(position[i]))
                        continue;

                    // Derive the new center from the opposite face so it stays fixed.
                    const float fixed = probe->boxOffset.*axis - side * (probe->extents.*axis);
                    const float halfSize = std::max(side * (position[i] - fixed) * 0.5f, 0.05f);
                    probe->extents.*axis = halfSize;
                    probe->boxOffset.*axis = fixed + side * halfSize;
                }
            }
            if (ImGui::IsItemDeactivatedAfterEdit() || (changed && !ImGui::IsItemActive()))
                CommitPendingComponentEdit(ctx, editKey);
            ImGui::SetItemTooltip("%s", Translate("probe.box_sides_tip"));
        };
        drawSides("probe.box_min", "Lower Bounds", -1.f);
        drawSides("probe.box_max", "Upper Bounds", 1.f);
        ImGui::TreePop();
    }
}

// Post-process volume: head (global, weight, priority), box like the reflection
// probe, then one row per overridable value with its override tick. Unticked
// rows are greyed out and do not act. Values blend over the scene cards
// "Exposure"/"Color grading" and the project settings (PostProcessBlend.hpp).
static void DrawPostProcessVolumeSection(EditorFrameContext& ctx, EntityID entity)
{
    auto* volume = ctx.world.Get<PostProcessVolumeComponent>(entity);
    if (!volume)
        return;
    using namespace renderer::addons::forward;
    using O = PostProcessOverride;

    const bool open = ComponentHeader(TranslateLabel("component.post_process", "Post Process").c_str(),
                                      ComponentIcon::Environment, ImGuiTreeNodeFlags_DefaultOpen);
    if (BeginComponentContextMenu("##ppv_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<PostProcessVolumeComponent>(ctx, entity, "component.post_process");
        ImGui::Separator();
        if (ImGui::MenuItem(TranslateLabel("ppv.remove", "Remove Post Process").c_str()))
        {
            EditComponents<PostProcessVolumeComponent>(ctx, "history.remove_component", entity,
                [&] { ctx.world.Remove<PostProcessVolumeComponent>(entity); });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;

    // Continuous edits (drag, slider, colour): one undo step per drag.
    const auto edit = [&](const char* id, const auto& widget) {
        const PostProcessVolumeComponent before = *volume;
        const std::string key = MakeEditHistoryKey(entity, id);
        if (widget())
            BeginPendingComponentEdit<PostProcessVolumeComponent>(ctx, key, "history.ppv_edit", entity, &before);
        if (ImGui::IsItemDeactivatedAfterEdit())
            CommitPendingComponentEdit(ctx, key);
    };

    // ── Head ──
    bool global = volume->global;
    if (value_ui::Checkbox(TranslateLabel("ppv.global", "Global").c_str(), &global))
        EditComponents<PostProcessVolumeComponent>(ctx, "history.ppv_global", entity, [&] { volume->global = global; });
    ImGui::SetItemTooltip("%s", Translate("ppv.global_tip"));

    value_ui::RowLabel(Translate("ppv.weight"));
    edit("ppv.weight", [&] {
        return value_ui::SliderFloat("##ppvWeight", &volume->weight, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    });
    ImGui::SetItemTooltip("%s", Translate("ppv.weight_tip"));

    int priority = volume->priority;
    if (value_ui::InputInt(TranslateLabel("ppv.priority", "Priority").c_str(), &priority))
        EditComponents<PostProcessVolumeComponent>(ctx, "history.ppv_priority", entity, [&] { volume->priority = priority; });
    ImGui::SetItemTooltip("%s", Translate("ppv.priority_tip"));

    // ── Box (like the reflection probe) ──
    ImGui::BeginDisabled(volume->global);
    float size[3] = { volume->extents.x * 2.f, volume->extents.y * 2.f, volume->extents.z * 2.f };
    edit("ppv.extents", [&] {
        if (!value_ui::DragFloat3(TranslateLabel("probe.size", "Size").c_str(), size, 0.05f, 0.1f, 1000.f))
            return false;
        volume->extents = { std::max(size[0], 0.1f) * 0.5f, std::max(size[1], 0.1f) * 0.5f,
                            std::max(size[2], 0.1f) * 0.5f };
        return true;
    });
    float offset[3] = { volume->boxOffset.x, volume->boxOffset.y, volume->boxOffset.z };
    edit("ppv.box_offset", [&] {
        if (!value_ui::DragFloat3(TranslateLabel("probe.box_offset", "Box Offset").c_str(), offset, 0.05f))
            return false;
        volume->boxOffset = { offset[0], offset[1], offset[2] };
        return true;
    });
    value_ui::RowLabel(Translate("ppv.blend_distance"));
    edit("ppv.blend", [&] {
        return value_ui::DragFloat("##ppvBlend", &volume->blendDistance, 0.01f, 0.f, 100.f, "%.2f m",
                                   ImGuiSliderFlags_AlwaysClamp);
    });
    ImGui::SetItemTooltip("%s", Translate(volume->global ? "ppv.box_global_tip" : "ppv.blend_distance_tip"));
    ImGui::EndDisabled();

    // One row: override tick, label, value (greyed out while unticked).
    const auto row = [&](O flag, const char* labelKey, const char* tipKey, const auto& widget) {
        ImGui::PushID(static_cast<int>(PostProcessOverrideBit(flag)));
        bool on = volume->Overrides(flag);
        if (ImGui::Checkbox("##override", &on))
            EditComponents<PostProcessVolumeComponent>(ctx, "history.ppv_override", entity,
                [&] { volume->SetOverride(flag, on); });
        ImGui::SetItemTooltip("%s", Translate("ppv.override_tip"));
        ImGui::SameLine();
        ImGui::BeginDisabled(!on);
        value_ui::RowLabel(Translate(labelKey));
        widget();
        if (tipKey)
            ImGui::SetItemTooltip("%s", Translate(tipKey));
        ImGui::EndDisabled();
        ImGui::PopID();
    };
    const auto slider = [&](const char* id, float* value, float min, float max, const char* format) {
        edit(id, [&] { return value_ui::SliderFloat("##value", value, min, max, format, ImGuiSliderFlags_AlwaysClamp); });
    };
    const auto color = [&](const char* id, std::array<float, 3>& value) {
        edit(id, [&] {
            return value_ui::ColorEdit3("##value", value.data(), ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel);
        });
    };
    const auto ev = [&](const char* id, float& value, float& minOther, float& maxOther, int keepOrder) {
        edit(id, [&] {
            if (!value_ui::DragFloat("##value", &value, 0.05f, kMinExposureEv, kMaxExposureEv, "%+.2f EV",
                                     ImGuiSliderFlags_AlwaysClamp))
                return false;
            if (keepOrder < 0) maxOther = std::max(maxOther, value);   // value is the minimum
            if (keepOrder > 0) minOther = std::min(minOther, value);   // value is the maximum
            return true;
        });
    };

    // ── Exposure ──
    ImGui::SeparatorText(Translate("tonemap.title"));
    const bool automatic = ctx.state.tonemap.exposureMode == ExposureMode::Auto;
    row(O::ExposureEv, automatic ? "exposure.correction" : "tonemap.exposure", "ppv.exposure_tip", [&] {
        ev("ppv.exposure", volume->exposureEv, volume->exposureEv, volume->exposureEv, 0);
    });
    row(O::AutoExposureMinEv, "exposure.min_ev", "ppv.auto_limits_tip", [&] {
        ev("ppv.ae_min", volume->autoExposureMinEv, volume->autoExposureMinEv, volume->autoExposureMaxEv, -1);
    });
    row(O::AutoExposureMaxEv, "exposure.max_ev", "ppv.auto_limits_tip", [&] {
        ev("ppv.ae_max", volume->autoExposureMaxEv, volume->autoExposureMinEv, volume->autoExposureMaxEv, 1);
    });

    // ── Colour grading ──
    ImGui::SeparatorText(Translate("grading.title"));
    ColorGradingSettings& g = volume->grading;
    const bool agx = ctx.state.tonemap.op == TonemapOperator::AgX;
    row(O::GradingLook, "grading.look", agx ? "ppv.look_tip" : "grading.look_needs_agx", [&] {
        const char* lookNames[kAgxLookCount] = {
            Translate("grading.look_none"), Translate("grading.look_punchy"), Translate("grading.look_golden"),
            Translate("grading.look_high_contrast"), Translate("grading.look_low_contrast") };
        int look = static_cast<int>(g.look);
        if (value_ui::Combo("##value", &look, lookNames, static_cast<int>(kAgxLookCount)))
            EditComponents<PostProcessVolumeComponent>(ctx, "history.ppv_edit", entity,
                [&] { g.look = static_cast<AgxLook>(look); });
    });
    row(O::GradingTemperature, "grading.temperature", "grading.temperature_tip",
        [&] { slider("ppv.temperature", &g.temperature, -100.f, 100.f, "%.0f"); });
    row(O::GradingTint, "grading.tint", "grading.tint_tip",
        [&] { slider("ppv.tint", &g.tint, -100.f, 100.f, "%.0f"); });
    row(O::GradingColorFilter, "grading.color_filter", "grading.color_filter_tip",
        [&] { color("ppv.filter", g.colorFilter); });
    row(O::GradingHueShift, "grading.hue_shift", "grading.hue_shift_tip",
        [&] { slider("ppv.hue", &g.hueShift, -180.f, 180.f, "%.0f"); });
    row(O::GradingContrast, "grading.contrast", "grading.contrast_tip",
        [&] { slider("ppv.contrast", &g.contrast, 0.f, 2.f, "%.2f"); });
    row(O::GradingSaturation, "grading.saturation", "grading.saturation_tip",
        [&] { slider("ppv.saturation", &g.saturation, 0.f, 2.f, "%.2f"); });
    const auto wheel = [&](O flag, const char* labelKey, const char* tipKey, const char* id, ColorGradingWheel& w) {
        row(flag, labelKey, nullptr, [&] {
            color(id, w.color);
            ImGui::SetItemTooltip("%s", Translate(tipKey));
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-1.f);
            const std::string valueId = std::string(id) + ".value";
            edit(valueId.c_str(), [&] {
                return ImGui::SliderFloat("##wheelValue", &w.value, -1.f, 1.f, "%+.2f", ImGuiSliderFlags_AlwaysClamp);
            });
            ImGui::SetItemTooltip("%s", Translate(tipKey));
        });
    };
    wheel(O::GradingLift, "grading.lift", "grading.lift_tip", "ppv.lift", g.lift);
    wheel(O::GradingGamma, "grading.gamma", "grading.gamma_tip", "ppv.gamma", g.gamma);
    wheel(O::GradingGain, "grading.gain", "grading.gain_tip", "ppv.gain", g.gain);

    // ── Effects (on/off stays in the project settings) ──
    ImGui::SeparatorText(Translate("ppv.effects"));
    row(O::BloomIntensity, "ppv.bloom_intensity", "ppv.bloom_intensity_tip",
        [&] { slider("ppv.bloom", &volume->bloomIntensity, 0.f, 1.f, "%.2f"); });
    row(O::BloomThreshold, "ppv.bloom_threshold", "ppv.bloom_threshold_tip",
        [&] { slider("ppv.bloom_threshold", &volume->bloomThreshold, 0.f, 8.f, "%.2f"); });
    row(O::GtaoIntensity, "ppv.gtao_intensity", "ppv.gtao_intensity_tip",
        [&] { slider("ppv.gtao", &volume->gtaoIntensity, 0.f, 2.f, "%.2f"); });
    row(O::SsrIntensity, "ppv.ssr_intensity", "ppv.ssr_intensity_tip",
        [&] { slider("ppv.ssr", &volume->ssrIntensity, 0.f, 1.f, "%.2f"); });
    row(O::ContactShadowIntensity, "ppv.contact_shadow_intensity", "ppv.contact_shadow_intensity_tip",
        [&] { slider("ppv.contact", &volume->contactShadowIntensity, 0.f, 1.f, "%.2f"); });
}

static void DrawLightSection(EditorFrameContext& ctx, EntityID entity)
{
    auto* light = ctx.world.Get<LightComponent>(entity);
    if (!light)
        return;

    const bool lightOpen = ComponentHeader(TranslateLabel("component.light", "Light").c_str(), ComponentIcon::Light, ImGuiTreeNodeFlags_DefaultOpen);
    if (BeginComponentContextMenu("##light_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<LightComponent>(ctx, entity, "component.light");
        ImGui::Separator();
        if (ImGui::MenuItem(TranslateLabel("component.remove_light", "Light entfernen").c_str()))
        {
            EditComponents<LightComponent>(ctx, "history.remove_component", entity, [&] { ctx.world.Remove<LightComponent>(entity); });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!lightOpen)
        return;

    // The light type is a mode: segmented switch (doc/EDITOR_UI_RULES.md 3).
    int type = static_cast<int>(light->type);
    const std::string directionalLabel = ICON_LC_SUN "  " + std::string(Translate("light.directional"));
    const std::string pointLabel = ICON_LC_LIGHTBULB "  " + std::string(Translate("light.point"));
    const std::string spotLabel = ICON_LC_FLASHLIGHT "  Spot";
    const std::string areaLabel = ICON_LC_SQUARE "  " + std::string(Translate("light.area"));
    const char* lightTypes[] = { directionalLabel.c_str(), pointLabel.c_str(), spotLabel.c_str(), areaLabel.c_str() };
    const char* lightTypeTips[] = { Translate("light.directional"), Translate("light.point"), "Spot", Translate("light.area") };
    if (value_ui::Segmented(TranslateLabel("field.type", "Type").c_str(), &type, lightTypes, 4, lightTypeTips))
    {
        EditComponents<LightComponent>(ctx, "history.light_type", entity, [&] {
            const LightType previousType = light->type;
            light->type = static_cast<LightType>(std::clamp(type, 0, 3));
            if (light->type != previousType)
            {
                if (light->type == LightType::Directional)
                {
                    light->range = 100.f;
                    light->castShadows = true;
                    light->shadowSettings.enabled = true;
                    light->shadowSettings.resolution = 2048u;
                    light->shadowSettings.maxDistance = 100.f;
                }
                else if (light->type == LightType::Area)
                {
                    if (previousType == LightType::Directional)
                        light->range = 12.f;
                    light->castShadows = light->shadowSettings.enabled = true;
                    light->shadowSettings.method = ShadowMethod::Ray;
                    light->shadowSettings.maxDistance = light->range;
                }
                else if (light->type == LightType::Spot)
                {
                    light->range = 12.f;
                    light->spotInnerDeg = 18.f;
                    light->spotOuterDeg = 35.f;
                    light->castShadows = true;
                    light->shadowSettings.enabled = true;
                    light->shadowSettings.resolution = 1024u;
                    light->shadowSettings.maxDistance = light->range;
                }
                else
                {
                    light->range = 12.f;
                    light->castShadows = true;
                    light->shadowSettings.enabled = true;
                    light->shadowSettings.resolution = 1024u;
                    light->shadowSettings.maxDistance = light->range;
                }
            }
        });
    }
    // Aim the light like the editor camera: an action for the whole light, full width.
    if (light->type != LightType::Point)
        DrawAlignToEditorViewButton(ctx, entity, "##light_align_view", "light.align_to_view_tip");

    const LightComponent beforeColor = *light;
    const std::string colorKey = MakeEditHistoryKey(entity, "light.color");
    if (value_ui::ColorEdit3(TranslateLabel("field.color", "Color").c_str(), &light->color.x))
        BeginPendingComponentEdit<LightComponent>(ctx, colorKey, "history.light_color", entity, &beforeColor);
    if (ImGui::IsItemDeactivatedAfterEdit())
        CommitPendingComponentEdit(ctx, colorKey);

    engine::addons::editor::MarkOverride(entity, "/light/intensity");
    const LightComponent beforeIntensity = *light;
    const std::string intensityKey = MakeEditHistoryKey(entity, "light.intensity");
    if (value_ui::DragFloat(TranslateLabel("field.intensity", "Intensity").c_str(), &light->intensity, 0.05f, 0.f, 100000.f))
        BeginPendingComponentEdit<LightComponent>(ctx, intensityKey, "history.light_intensity", entity, &beforeIntensity);
    if (ImGui::IsItemDeactivatedAfterEdit())
        CommitPendingComponentEdit(ctx, intensityKey);

    if (light->type != LightType::Directional)
    {
        const float oldRange = light->range;
        engine::addons::editor::MarkOverride(entity, "/light/range");
        const LightComponent beforeRange = *light;
        const std::string rangeKey = MakeEditHistoryKey(entity, "light.range");
        if (value_ui::DragFloat(TranslateLabel("light.range", "Range").c_str(), &light->range, 0.1f, 0.01f, 100000.f))
        {
            const bool shadowDistanceFollowedRange =
                std::fabs(light->shadowSettings.maxDistance - oldRange) <= 0.01f ||
                std::fabs(light->shadowSettings.maxDistance - 100.f) <= 0.01f;
            if (shadowDistanceFollowedRange)
                light->shadowSettings.maxDistance = light->range;
            BeginPendingComponentEdit<LightComponent>(ctx, rangeKey, "history.light_range", entity, &beforeRange);
        }
        if (ImGui::IsItemDeactivatedAfterEdit())
            CommitPendingComponentEdit(ctx, rangeKey);
    }

    if (light->type == LightType::Spot)
    {
        const LightComponent beforeInner = *light;
        const std::string innerKey = MakeEditHistoryKey(entity, "light.innerAngle");
        if (value_ui::DragFloat(TranslateLabel("light.inner_angle", "Inner Angle").c_str(), &light->spotInnerDeg, 0.25f, 0.f, 179.f))
            BeginPendingComponentEdit<LightComponent>(ctx, innerKey, "history.inner_angle", entity, &beforeInner);
        if (ImGui::IsItemDeactivatedAfterEdit())
            CommitPendingComponentEdit(ctx, innerKey);

        const LightComponent beforeOuter = *light;
        const std::string outerKey = MakeEditHistoryKey(entity, "light.outerAngle");
        if (value_ui::DragFloat(TranslateLabel("light.outer_angle", "Outer Angle").c_str(), &light->spotOuterDeg, 0.25f, light->spotInnerDeg, 179.f))
            BeginPendingComponentEdit<LightComponent>(ctx, outerKey, "history.outer_angle", entity, &beforeOuter);
        if (ImGui::IsItemDeactivatedAfterEdit())
            CommitPendingComponentEdit(ctx, outerKey);
    }

    if (light->type == LightType::Area)
    {
        const auto dimension = [&](const char* label, float& value) {
            const LightComponent before = *light;
            const std::string key = MakeEditHistoryKey(entity, label);
            if (value_ui::DragFloat(Translate(label), &value, 0.01f, 0.01f, 100000.f))
                BeginPendingComponentEdit<LightComponent>(ctx, key, "history.light_area", entity, &before);
            if (ImGui::IsItemDeactivatedAfterEdit())
                CommitPendingComponentEdit(ctx, key);
        };
        dimension("light.area_width", light->areaWidth);
        value_ui::RowHint(Translate("light.area_tip"), ICON_LC_INFO);
        dimension("light.area_height", light->areaHeight);
        const char* shapes[] = { Translate("light.area_free"), Translate("light.area_rect"), Translate("light.area_doors") };
        int shape = static_cast<int>(light->areaBeam);
        if (value_ui::Segmented(Translate("light.area_beam"), &shape, shapes, 3))
            EditComponents<LightComponent>(ctx, "history.light_area", entity, [&] { light->areaBeam = static_cast<AreaBeam>(shape); });
        value_ui::RowHint(Translate("light.area_beam_tip"), ICON_LC_INFO);
        if (light->areaBeam == AreaBeam::Doors)
        {
            const auto door = [&](const char* label, float& value, float maximum, const char* format) {
                const LightComponent before = *light;
                const auto key = MakeEditHistoryKey(entity, label);
                if (value_ui::SliderFloat(Translate(label), &value, 0.f, maximum, format))
                    BeginPendingComponentEdit<LightComponent>(ctx, key, "history.light_area", entity, &before);
                if (ImGui::IsItemDeactivatedAfterEdit())
                    CommitPendingComponentEdit(ctx, key);
            };
            door("light.door_angle", light->doorAngleDeg, 88.f, "%.1f°");
            value_ui::RowHint(Translate("light.door_tip"), ICON_LC_INFO);
            door("light.door_length", light->doorLength, 16.f, "%.3f m");
        }
        if (light->areaBeam == AreaBeam::Rectangle)
        {
            const LightComponent before = *light;
            const auto key = MakeEditHistoryKey(entity, "light.area_feather");
            if (value_ui::SliderFloat(Translate("light.area_feather"), &light->areaFeather, 0.f, 1.f, "%.2f"))
                BeginPendingComponentEdit<LightComponent>(ctx, key, "history.light_area", entity, &before);
            if (ImGui::IsItemDeactivatedAfterEdit())
                CommitPendingComponentEdit(ctx, key);
        }
    }

    bool shadows = light->castShadows || light->shadowSettings.enabled;
    const std::string castShadowsKey = MakeEditHistoryKey(entity, "light.castShadows");
    if (value_ui::Checkbox(TranslateLabel("light.cast_shadows", "Cast Shadows").c_str(), &shadows))
    {
        BeginPendingComponentEdit<LightComponent>(ctx, castShadowsKey, "history.shadow_option", entity);
        light->castShadows = shadows;
        light->shadowSettings.enabled = shadows;
        if (shadows && light->type != LightType::Directional)
        {
            const float range = std::max(light->range, 0.1f);
            if (light->shadowSettings.maxDistance <= 0.1f)
                light->shadowSettings.maxDistance = range;
        }
    }
    if (ImGui::IsItemDeactivatedAfterEdit())
        CommitPendingComponentEdit(ctx, castShadowsKey);

    if (shadows)
    {
        {
            const LightComponent beforeContact = *light;
            const std::string contactKey = MakeEditHistoryKey(entity, "light.contactShadows");
            if (value_ui::Checkbox(TranslateLabel("light.contact_shadows", "Contact Shadows").c_str(),
                                   &light->shadowSettings.contactShadows))
                BeginPendingComponentEdit<LightComponent>(ctx, contactKey, "history.contact_shadows", entity, &beforeContact);
            if (ImGui::IsItemDeactivatedAfterEdit())
                CommitPendingComponentEdit(ctx, contactKey);
            ImGui::SetItemTooltip("%s", Translate("light.contact_shadows_tip"));
            if (light->type != LightType::Directional && light->shadowSettings.contactShadows)
            {
                const char* priorities[] = { Translate("light.contact_auto"), Translate("light.contact_low"),
                                             Translate("light.contact_medium"), Translate("light.contact_high") };
                int priority = light->shadowSettings.contactPriority;
                if (value_ui::Segmented(TranslateLabel("light.contact_priority", "Contact priority").c_str(),
                                        &priority, priorities, IM_ARRAYSIZE(priorities)))
                {
                    const auto key = MakeEditHistoryKey(entity, "light.contactPriority");
                    BeginPendingComponentEdit<LightComponent>(ctx, key, "history.contact_shadows", entity);
                    light->shadowSettings.contactPriority = static_cast<uint8_t>(priority);
                    CommitPendingComponentEdit(ctx, key);
                }
            }
        }

        const LightComponent beforeStrength = *light;
        const std::string strengthKey = MakeEditHistoryKey(entity, "light.shadowStrength");
        if (value_ui::DragFloat(TranslateLabel("light.shadow_strength", "Shadow Strength").c_str(), &light->shadowSettings.strength, 0.01f, 0.f, 1.f))
            BeginPendingComponentEdit<LightComponent>(ctx, strengthKey, "history.shadow_strength", entity, &beforeStrength);
        if (ImGui::IsItemDeactivatedAfterEdit())
            CommitPendingComponentEdit(ctx, strengthKey);

        const LightComponent beforeDistance = *light;
        const std::string distanceKey = MakeEditHistoryKey(entity, "light.shadowDistance");
        if (value_ui::DragFloat(TranslateLabel("light.shadow_distance", "Shadow Distanz").c_str(), &light->shadowSettings.maxDistance, 0.5f, 1.f, 10000.f, "%.1f"))
            BeginPendingComponentEdit<LightComponent>(ctx, distanceKey, "history.shadow_distance", entity, &beforeDistance);
        if (ImGui::IsItemDeactivatedAfterEdit())
            CommitPendingComponentEdit(ctx, distanceKey);
        if (ImGui::IsItemHovered())
        {
            if (light->type == LightType::Directional)
            {
                ImGui::SetItemTooltip("%s", Translate("light.shadow_distance_sun_tip"));
            }
            else
            {
                ImGui::SetItemTooltip("%s", Translate("light.shadow_distance_local_tip"));
            }
        }

        if (light->type == LightType::Directional)
        {
            int cascades = static_cast<int>(std::max<uint32_t>(1u, light->shadowSettings.cascadeCount));
            const std::string cascadeKey = MakeEditHistoryKey(entity, "light.cascadeCount");
            if (value_ui::SliderInt(TranslateLabel("light.cascades", "Cascades").c_str(), &cascades, 1, 4))
            {
                BeginPendingComponentEdit<LightComponent>(ctx, cascadeKey, "history.cascade_count", entity);
                light->shadowSettings.cascadeCount = static_cast<uint32_t>(std::clamp(cascades, 1, 4));
            }
            if (ImGui::IsItemDeactivatedAfterEdit())
                CommitPendingComponentEdit(ctx, cascadeKey);
            if (ImGui::IsItemHovered())
                ImGui::SetItemTooltip("%s", Translate("light.cascades_tip"));

            if (light->shadowSettings.cascadeCount > 1u)
            {
                const LightComponent beforeLambda = *light;
                const std::string lambdaKey = MakeEditHistoryKey(entity, "light.cascadeLambda");
                if (value_ui::SliderFloat(TranslateLabel("light.cascade_split", "Cascade-Verteilung").c_str(), &light->shadowSettings.cascadeLambda, 0.f, 1.f, "%.2f"))
                    BeginPendingComponentEdit<LightComponent>(ctx, lambdaKey, "history.cascade_split", entity, &beforeLambda);
                if (ImGui::IsItemDeactivatedAfterEdit())
                    CommitPendingComponentEdit(ctx, lambdaKey);
                if (ImGui::IsItemHovered())
                    ImGui::SetItemTooltip("%s", Translate("light.cascade_split_tip"));
            }
        }

        if (light->type != LightType::Directional)
        {
            const char* methods[] = { Translate("light.shadow_method_map"), Translate("light.shadow_method_ray") };
            int method = static_cast<int>(std::min<uint8_t>(static_cast<uint8_t>(light->shadowSettings.method), kShadowMethodMax));
            const LightComponent beforeMethod = *light;
            if (value_ui::Segmented(TranslateLabel("light.shadow_method", "Method").c_str(), &method, methods,
                                    IM_ARRAYSIZE(methods)))
            {
                light->shadowSettings.method = static_cast<ShadowMethod>(std::clamp(method, 0, static_cast<int>(kShadowMethodMax)));
                const std::string methodKey = MakeEditHistoryKey(entity, "light.shadowMethod");
                BeginPendingComponentEdit<LightComponent>(ctx, methodKey, "history.shadow_method", entity, &beforeMethod);
                CommitPendingComponentEdit(ctx, methodKey);
            }
            ImGui::SetItemTooltip("%s", Translate("light.shadow_method_tip"));
            if (light->type == LightType::Area && light->shadowSettings.method == ShadowMethod::Ray)
            {
                const LightComponent beforeScale = *light;
                const auto scaleKey = MakeEditHistoryKey(entity, "light.areaShadowScale");
                if (value_ui::SliderFloat(Translate("light.area_shadow_scale"), &light->areaShadowScale, 0.f, 1.f, "%.2f"))
                    BeginPendingComponentEdit<LightComponent>(ctx, scaleKey, "history.area_shadow_scale", entity, &beforeScale);
                if (ImGui::IsItemDeactivatedAfterEdit())
                    CommitPendingComponentEdit(ctx, scaleKey);
                ImGui::SetItemTooltip("%s", Translate("light.area_shadow_scale_tip"));
            }
        }

        // Rarely needed: defaults work for most scenes (as in Unreal, where bias
        // sits under the advanced light settings). Resolution and filter are
        // global quality settings (project settings, quality level).
        if (ImGui::TreeNodeEx(TranslateLabel("light.shadow_advanced", "Advanced").c_str(),
                              ImGuiTreeNodeFlags_SpanAvailWidth))
        {
            const float minShadowBias = light->type == LightType::Directional ? 0.0005f : 0.0001f;

            const LightComponent beforeBias = *light;
            const std::string biasKey = MakeEditHistoryKey(entity, "light.shadowBias");
            if (value_ui::DragFloat(TranslateLabel("light.shadow_bias", "Shadow Bias").c_str(), &light->shadowSettings.bias, 0.0001f, minShadowBias, 1.f, "%.5f"))
            {
                light->shadowSettings.bias = std::max(light->shadowSettings.bias, minShadowBias);
                BeginPendingComponentEdit<LightComponent>(ctx, biasKey, "history.shadow_bias", entity, &beforeBias);
            }
            if (ImGui::IsItemDeactivatedAfterEdit())
                CommitPendingComponentEdit(ctx, biasKey);
            ImGui::SetItemTooltip("%s", Translate("light.shadow_bias_tip"));

            const LightComponent beforeNormalBias = *light;
            const std::string normalBiasKey = MakeEditHistoryKey(entity, "light.normalBias");
            if (value_ui::DragFloat(TranslateLabel("light.normal_bias", "Normal Bias").c_str(), &light->shadowSettings.normalBias,
                                    0.01f, kShadowNormalBiasMin, kShadowNormalBiasMax, "%.2f texel"))
            {
                light->shadowSettings.normalBias = std::clamp(light->shadowSettings.normalBias,
                                                              kShadowNormalBiasMin, kShadowNormalBiasMax);
                BeginPendingComponentEdit<LightComponent>(ctx, normalBiasKey, "history.normal_bias", entity, &beforeNormalBias);
            }
            if (ImGui::IsItemDeactivatedAfterEdit())
                CommitPendingComponentEdit(ctx, normalBiasKey);
            ImGui::SetItemTooltip("%s", Translate("light.normal_bias_tip"));

            // PCSS softens by it, ray-traced shadows aim their rays at it.
            const bool raySoft = light->type != LightType::Directional &&
                                 light->shadowSettings.method == ShadowMethod::Ray;
            if (light->type != LightType::Area && (raySoft || ctx.projectSettings.rendering.shadowFilter == static_cast<uint8_t>(ShadowFilter::PCSS)))
            {
                const LightComponent beforeLightSize = *light;
                const std::string lightSizeKey = MakeEditHistoryKey(entity, "light.shadowLightSize");
                if (value_ui::DragFloat(TranslateLabel("light.shadow_light_size", "Light Size").c_str(),
                                        &light->shadowSettings.lightSize, 0.005f,
                                        kShadowLightSizeMin, kShadowLightSizeMax, "%.3f"))
                {
                    light->shadowSettings.lightSize = std::clamp(light->shadowSettings.lightSize,
                                                                 kShadowLightSizeMin, kShadowLightSizeMax);
                    BeginPendingComponentEdit<LightComponent>(ctx, lightSizeKey, "history.shadow_light_size", entity, &beforeLightSize);
                }
                if (ImGui::IsItemDeactivatedAfterEdit())
                    CommitPendingComponentEdit(ctx, lightSizeKey);
                ImGui::SetItemTooltip("%s", Translate("light.shadow_light_size_tip"));
            }
            ImGui::TreePop();
        }
    }
}

static void DrawMeshSection(EditorFrameContext& ctx, EntityID entity)
{
    auto* meshComp = ctx.world.Get<MeshComponent>(entity);
    if (!meshComp)
        return;

    const bool meshOpen = ComponentHeader("Mesh", ComponentIcon::Mesh, ImGuiTreeNodeFlags_DefaultOpen);
    if (BeginComponentContextMenu("##mesh_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<MeshComponent>(ctx, entity, "Mesh");
        ImGui::Separator();
        const bool canRemove = !ctx.state.prefabModeReadOnly;
        if (!canRemove) ImGui::BeginDisabled();
        if (ImGui::MenuItem(TranslateLabel("component.remove_mesh", "Remove Mesh").c_str()))
            RemoveEntityMesh(ctx, entity);
        if (!canRemove) ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", Translate("mesh.remove_tip"));
        ImGui::EndPopup();
        // The section is gone with the component.
        if (!ctx.world.Has<MeshComponent>(entity))
            return;
    }
    if (!meshOpen)
        return;

    const auto* mesh = ctx.registry.meshes.Get(meshComp->mesh);
    const bool canAssign = ctx.assetPipeline && !ctx.state.prefabModeReadOnly;

    // Status row only when something is wrong: the path is set but not bound.
    bool retry = false;
    if (!mesh && !meshComp->meshAssetPath.empty())
    {
        value_ui::RowLabel(Translate("mesh.status"), nullptr, false);
        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text, theme::kWarning);
        ImGui::TextUnformatted(Translate("mesh.state_unbound"));
        ImGui::PopStyleColor();
        ImGui::SetItemTooltip("%s", Translate("mesh.unbound"));
        if (ctx.syncSceneState)
        {
            const std::string rebind = TranslateLabel("mesh.rebind", "Rebind##mesh");
            retry = EditorSectionButton(rebind.c_str(), -1.f);
        }
    }

    // The mesh as an asset field: a model dropped on it replaces it.
    {
        const std::string shown = mesh ? mesh->debugName
            : (!meshComp->meshAssetPath.empty() ? PathToUtf8(PathFromUtf8(meshComp->meshAssetPath).filename())
                                                : std::string(Translate("mesh.none")));
        AssetFieldOptions options;
        if (canAssign)
            options.afterField = [&] {
                if (const auto path = AcceptModelAssetDrop(ctx); !path.empty())
                {
                    const bool assigned = AssignModelMesh(ctx, entity, path);
                    ctx.lastFileMessage = TranslateWithValue(assigned ? "mesh.assigned" : "mesh.assign_failed",
                                                            PathToUtf8(path.filename()));
                }
            };
        options.hint = canAssign ? Translate("mesh.drop_model") : nullptr;
        (void)DrawAssetField(ctx, "Mesh##mesh_field", shown, meshComp->meshAssetPath, options);
    }

    if (mesh)
    {
        value_ui::RowLabel(Translate("mesh.submeshes_row"));
        ImGui::AlignTextToFramePadding();
        ImGui::Text("%u", static_cast<uint32_t>(mesh->submeshes.size()));
    }

    if (retry)
        ctx.syncSceneState();
}
static void DrawMaterialSlotsSection(EditorFrameContext& ctx, EntityID entity)
{
    auto* meshComp = ctx.world.Get<MeshComponent>(entity);
    if (!meshComp)
    {
        EntityID meshChild = NULL_ENTITY;
        ctx.world.ForEachAlive([&](EntityID id)
        {
            if (meshChild.IsValid() || !std::as_const(ctx.world).Get<MeshComponent>(id))
                return;

            EntityID cur = id;
            while (cur.IsValid())
            {
                if (cur == entity)
                {
                    meshChild = id;
                    return;
                }
                const auto* parent = std::as_const(ctx.world).Get<ParentComponent>(cur);
                cur = parent ? parent->parent : NULL_ENTITY;
            }
        });

        if (!meshChild.IsValid())
            return;

        entity = meshChild;
        meshComp = ctx.world.Get<MeshComponent>(entity);
        if (!meshComp)
            return;
    }

    assets::MeshAsset* mesh = ctx.registry.meshes.Get(meshComp->mesh);
    if (!mesh)
        return;

    const bool materialsOpen = ComponentHeader(TranslateLabel("component.materials", "Materials").c_str(), ComponentIcon::Material, ImGuiTreeNodeFlags_DefaultOpen);
    if (BeginComponentContextMenu("##materials_hdr_ctx"))
    {
        if (ctx.world.Has<MaterialComponent>(entity))
            DrawComponentClipboardMenuItems<MaterialComponent>(ctx, entity, "component.materials");
        else if (ClipboardHolds<MaterialComponent>())
            DrawPasteComponentAsNewItem(ctx, entity);
        else
            value_ui::TextDisabled(Translate("material.no_overrides"));
        if (ctx.world.Has<MaterialComponent>(entity))
        {
            ImGui::Separator();
            if (ImGui::MenuItem(TranslateLabel("component.remove_material", "Material entfernen").c_str()))
                RemoveEntityMaterial(ctx, entity);
        }
        ImGui::EndPopup();
    }
    if (!materialsOpen)
        return;

    const MaterialComponent* overrideMaterial = std::as_const(ctx.world).Get<MaterialComponent>(entity);
    const bool hasEntityOverride = overrideMaterial &&
        (overrideMaterial->material.IsValid() ||
         !overrideMaterial->materialAssetPath.empty() ||
         !overrideMaterial->baseColorTexturePath.empty());

    const uint32_t submeshCount = static_cast<uint32_t>(mesh->submeshes.size());
    if (submeshCount == 0u)
    {
        value_ui::TextDisabled(Translate("material.no_slots"));
        return;
    }

    // Materials are edited in the material editor only; this list just assigns them.
    // Actions run after the loop because they can reallocate the slot overrides.
    std::function<void()> deferredAction;
    const auto queueAssign = [&](int scope, const std::string& path) {
        deferredAction = [&ctx, entity, scope, path] {
            EditorActions(ctx).Material({&entity, 1}, PathFromUtf8(path),
                scope >= 0 ? std::optional<uint32_t>(scope) : std::nullopt);
        };
    };
    const auto queueCopy = [&](int scope, const std::string& path) {
        deferredAction = [&ctx, entity, scope, path] { CreateEntityMaterialCopy(ctx, entity, scope, PathFromUtf8(path)); };
    };

    if (submeshCount > 1u)
    {
        const std::string entityPath = overrideMaterial ? overrideMaterial->materialAssetPath : std::string{};
        const std::string entityName = entityPath.empty()
            ? std::string(Translate("material.drop")) : PathToUtf8(PathFromUtf8(entityPath).filename());
        const MaterialRowResult row = DrawMaterialRow(ctx, Translate("material.all_slots"), entityName, entityPath);
        if (!row.droppedPath.empty()) queueAssign(-1, row.droppedPath);
        if (row.open) OpenMaterialAsset(ctx, PathFromUtf8(entityPath));
        if (row.makeCopy) queueCopy(-1, entityPath);
    }

    for (uint32_t si = 0u; si < submeshCount; ++si)
    {
        const uint32_t materialIndex = mesh->submeshes[si].materialIndex;
        MaterialHandle slotHandle = MaterialHandle::Invalid();
        if (materialIndex < mesh->materialHandles.size())
            slotHandle = mesh->materialHandles[materialIndex];

        const MaterialComponent::SlotOverride* slotOverride =
            overrideMaterial ? overrideMaterial->FindSlotOverride(si) : nullptr;
        const bool hasSlotOverride = slotOverride &&
            (slotOverride->material.IsValid() || !slotOverride->materialAssetPath.empty());

        const MaterialHandle visibleHandle = hasSlotOverride
            ? slotOverride->material
            : (hasEntityOverride ? overrideMaterial->material : slotHandle);
        const assets::MaterialAsset* visibleMaterial = GetMaterialAsset(ctx, visibleHandle);
        std::string visibleName = MaterialDisplayName(visibleMaterial, visibleHandle);
        std::string visiblePath = (visibleMaterial && !visibleMaterial->path.empty())
            ? visibleMaterial->path
            : std::string{};

        if (hasSlotOverride && !slotOverride->materialAssetPath.empty())
        {
            visiblePath = slotOverride->materialAssetPath;
            visibleName = PathToUtf8(PathFromUtf8(visiblePath).filename());
        }
        else if (hasEntityOverride && !overrideMaterial->materialAssetPath.empty())
        {
            visiblePath = overrideMaterial->materialAssetPath;
            visibleName = PathToUtf8(PathFromUtf8(visiblePath).filename());
        }
        else if (hasEntityOverride && !overrideMaterial->baseColorTexturePath.empty())
        {
            visiblePath = overrideMaterial->baseColorTexturePath;
            visibleName = PathToUtf8(PathFromUtf8(visiblePath).filename());
        }
        if (!hasSlotOverride && !hasEntityOverride && materialIndex >= mesh->materialHandles.size())
            visibleName = Translate("asset.missing");

        // Local values from older scenes: still rendered, but no longer editable here.
        const bool slotLocal = hasSlotOverride && !slotOverride->materialOverrideSource.empty();
        const bool entityLocal = !hasSlotOverride && hasEntityOverride && !overrideMaterial->materialOverrideSource.empty();
        const int scope = entityLocal ? -1 : static_cast<int>(si);

        ImGui::PushID(static_cast<int>(si));
        const std::string rowLabel = "Element " + std::to_string(si);
        const MaterialRowResult row = DrawMaterialRow(ctx, rowLabel.c_str(), visibleName, visiblePath, [&] {
            if (ImGui::MenuItem(TranslateLabel("clipboard.copy", "Wert kopieren").c_str())) value_ui::CopyText("asset-material", visiblePath);
            const bool canPasteMaterial = value_ui::Clipboard().type == "asset-material" &&
                CanOpenMaterialAssetPath(value_ui::Clipboard().text);
            if (ImGui::MenuItem(TranslateLabel("clipboard.paste", "Wert einfuegen").c_str(), nullptr, false, canPasteMaterial))
                queueAssign(static_cast<int>(si), value_ui::Clipboard().text);
            if (hasSlotOverride)
            {
                ImGui::Separator();
                if (ImGui::MenuItem(TranslateLabel("material.remove_override", "Remove Slot Override").c_str()))
                    deferredAction = [&ctx, entity, si] {
                        EditComponents<MaterialComponent>(ctx, "history.remove_material_slot", entity, [&] {
                            if (MaterialComponent* material = ctx.world.Get<MaterialComponent>(entity))
                                material->slotOverrides.erase(
                                    std::remove_if(material->slotOverrides.begin(), material->slotOverrides.end(),
                                                   [&](const MaterialComponent::SlotOverride& slot) { return slot.submeshIndex == si; }),
                                    material->slotOverrides.end());
                        });
                    };
            }
        });
        if (!row.droppedPath.empty()) queueAssign(static_cast<int>(si), row.droppedPath);
        if (row.open) OpenMaterialAsset(ctx, PathFromUtf8(visiblePath));
        if (row.makeCopy) queueCopy(scope, visiblePath);

        if (slotLocal || entityLocal)
        {
            value_ui::RowLabel(Translate("material.local_values"));
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", Translate("material.local_values_tip"));
            const float width = std::max(1.f, (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f);
            if (ImGui::Button(TranslateLabel("material.reset_local", "Reset").c_str(), ImVec2(width, 0.f)))
                deferredAction = [&ctx, entity, scope, visiblePath] { ResetEntityMaterialOverride(ctx, entity, scope, PathFromUtf8(visiblePath)); };
            ImGui::SameLine();
            if (ImGui::Button(TranslateLabel("material.save_local_copy", "Save as Copy").c_str(), ImVec2(width, 0.f)))
                queueCopy(scope, visiblePath);
        }
        ImGui::PopID();
    }

    if (deferredAction)
        deferredAction();
}

struct AnimatorEqual
{
    bool operator()(const AnimationPlayerComponent& a, const AnimationPlayerComponent& b) const noexcept
    {
        return a.speed == b.speed && a.playing == b.playing && a.looping == b.looping && a.clipAssetPath == b.clipAssetPath &&
               a.controllerAssetPath == b.controllerAssetPath && a.applyRootMotion == b.applyRootMotion &&
               a.retargetMap == b.retargetMap;
    }
};

// Controller of the animator: a *.animctrl dropped from the asset browser. With a
// controller the start clip is ignored; states and parameters are listed read-only
// (the graph editor comes later), problems are shown in place.
static void DrawAnimatorControllerRows(EditorFrameContext& ctx, AnimationPlayerComponent& player)
{
    const bool hasController = !player.controllerAssetPath.empty();
    const std::string label = hasController ? PathToUtf8(PathFromUtf8(player.controllerAssetPath).stem())
                                            : std::string(Translate("animation.no_controller"));
    bool clear = false;
    AssetFieldOptions options;
    options.payload = "KROM_ASSET_ANIMCTRL";
    options.hint = hasController ? nullptr : Translate("animation.controller_drop_hint");
    if (hasController)
    {
        options.actionIcon = ICON_LC_EXTERNAL_LINK;
        options.actionTip = Translate("animation.controller_open_tip");
        options.menu = [&] { clear = ImGui::MenuItem(TranslateLabel("common.remove", "Remove").c_str()); };
    }
    const AssetFieldResult field = DrawAssetField(ctx, (std::string(Translate("animation.controller")) + "##animator_controller").c_str(),
                                                  label, player.controllerAssetPath, options);
    if (!field.dropped.empty())
    {
        player.controllerAssetPath = field.dropped;
        player.controllerState.Reset();
        return;
    }
    if (clear)
    {
        player.controllerAssetPath.clear();
        player.controllerState.Reset();
        return;
    }
    if (field.action)
        OpenControllerGraph(ctx, player.controllerAssetPath);
    if (!hasController)
        return;

    const auto& controller = GetEditorAnimationController(ctx, player.controllerAssetPath);
    if (!controller.fileFound)
    {
        ImGui::TextColored(theme::kDanger, "%s", Translate("animation.controller_missing"));
        return;
    }
    if (!controller.error.empty())
    {
        ImGui::TextColored(theme::kDanger, "%s %s", Translate("animation.controller_invalid"), controller.error.c_str());
        return;
    }
    for (const std::string& problem : controller.compiled.problems)
        ImGui::TextColored(theme::kWarning, "%s", problem.c_str());

    namespace anim = ::engine::addons::animation;
    if (ImGui::TreeNode(TranslateLabel("animation.states", "States##animator_states").c_str()))
    {
        const auto& c = controller.compiled;
        for (size_t i = 0; i < c.states.size(); ++i)
        {
            const auto& state = c.states[i];
            const bool blendSpace = anim::IsBlendSpaceKind(state.kind);
            const bool hasClip = blendSpace ? state.sampleCount > 0u : !state.clipAssetPath.empty();
            std::string clipLabel = blendSpace ? std::string(Translate(state.kind == anim::AnimationStateKind::BlendSpace2D ? "controller.blend_space_2d" : "controller.blend_space")) + " (" +
                                                     std::to_string(state.sampleCount) + ")"
                                  : hasClip ? state.clipAssetPath : Translate("controller.no_clip");
            if (hasClip && !blendSpace)
                if (std::string name = ModelClipDisplayName(ctx.assetPipeline->GetAssetRoot(), state.clipAssetPath); !name.empty())
                    clipLabel = std::move(name);
            const ImVec4 color = hasClip && !state.clipFound ? theme::kDanger : ImGui::GetStyleColorVec4(ImGuiCol_Text);
            ImGui::TextColored(color, "%s%s  %s", static_cast<int32_t>(i) == c.entry ? "> " : "  ",
                               state.name.c_str(), clipLabel.c_str());
        }
        if (c.states.empty())
            value_ui::TextDisabled("%s", Translate("animation.no_states"));
        ImGui::TreePop();
    }
    if (ImGui::TreeNode(TranslateLabel("animation.parameters", "Parameters##animator_params").c_str()))
    {
        static const char* const kTypes[] = {"Float", "Int", "Bool", "Trigger"};
        for (const auto& parameter : controller.asset.parameters)
            ImGui::Text("%s  (%s)", parameter.name.c_str(), kTypes[static_cast<int>(parameter.type)]);
        if (controller.asset.parameters.empty())
            value_ui::TextDisabled("%s", Translate("animation.no_parameters"));
        ImGui::TreePop();
    }
}

// Retargeting of the animator: a *.retarget map dropped from the asset browser (or
// made with "New") lets the figure play clips made for another skeleton. The map
// is edited right here; every change is written to the file, and figures that
// use it (the animation window's preview included) convert their clips again.
static void DrawAnimatorRetargetRows(EditorFrameContext& ctx, EntityID entity, AnimationPlayerComponent& player)
{
    namespace anim = ::engine::addons::animation;
    const bool hasMap = !player.retargetMap.empty();
    const std::string label = hasMap ? PathToUtf8(PathFromUtf8(player.retargetMap).stem()) : std::string(Translate("retarget.no_map"));
    bool clear = false;
    AssetFieldOptions options;
    options.payload = "KROM_ASSET_RETARGET";
    options.hint = hasMap ? nullptr : Translate("retarget.map_drop_hint");
    if (hasMap)
        options.menu = [&] { clear = ImGui::MenuItem(TranslateLabel("common.remove", "Remove").c_str()); };
    else
    {
        // No map yet: the icon makes one (edited right here below).
        options.actionIcon = ICON_LC_PLUS;
        options.actionTip = Translate("retarget.new_tip");
        options.actionEnabled = ctx.assetPipeline != nullptr;
    }
    const AssetFieldResult field = DrawAssetField(ctx, (std::string(Translate("retarget.map")) + "##animator_retarget").c_str(),
                                                  label, player.retargetMap, options);
    if (!field.dropped.empty())
    {
        player.retargetMap = field.dropped;
        return;
    }
    if (clear)
    {
        player.retargetMap.clear();
        return;
    }
    if (field.action && ctx.assetPipeline)
    {
        // Next to the controller, named after the object.
        std::filesystem::path directory = ctx.assetPipeline->GetAssetRoot() / "Animations";
        if (player.HasController())
            directory = (ctx.assetPipeline->GetAssetRoot() / PathFromUtf8(player.controllerAssetPath)).parent_path();
        const auto* name = std::as_const(ctx.world).Get<NameComponent>(entity);
        player.retargetMap = CreateRetargetMapAsset(ctx, directory, name ? name->name : std::string{});
        return;
    }
    if (!hasMap)
        return;

    const EditorRetargetMap& loaded = GetEditorRetargetMap(ctx, player.retargetMap);
    if (!loaded.fileFound)
    {
        ImGui::TextColored(theme::kDanger, "%s", Translate("retarget.map_missing"));
        return;
    }
    if (!loaded.error.empty())
    {
        ImGui::TextColored(theme::kDanger, "%s %s", Translate("retarget.map_invalid"), loaded.error.c_str());
        return;
    }
    if (!ImGui::TreeNodeEx(TranslateLabel("retarget.section", "Retargeting##animator_retargeting").c_str(),
                           ImGuiTreeNodeFlags_DefaultOpen))
        return;

    anim::RetargetMapAsset map = loaded.asset;
    const assets::SkeletonAsset* target = anim::FindAnimatorSkeleton(ctx.world, ctx.registry, entity);
    const assets::SkeletonAsset* source = EditorRetargetSourceSkeleton(ctx, map);

    // Source model: the model the clips were made for, dropped from the asset browser.
    value_ui::RowLabel(Translate("retarget.source_model"));
    const std::string sourceLabel = map.source.empty() ? std::string(Translate("retarget.no_source"))
                                                       : PathToUtf8(PathFromUtf8(map.source).filename());
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.f, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
    ImGui::Button((sourceLabel + "###retarget_source").c_str(), ImVec2(std::max(1.f, ImGui::GetContentRegionAvail().x), 0.f));
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", map.source.empty() ? Translate("retarget.source_drop_hint") : map.source.c_str());
    if (ImGui::BeginDragDropTarget())
    {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("KROM_MOVE_FILE"))
            if (const char* dropped = static_cast<const char*>(payload->Data);
                dropped && dropped[0] != '\0' && animation::IsModelFilePath(dropped) && ctx.assetPipeline)
                map.source = ctx.assetPipeline->ToAssetRelative(PathFromUtf8(dropped));
        ImGui::EndDragDropTarget();
    }

    if (!target)
        ImGui::TextColored(theme::kWarning, "%s", Translate("retarget.no_skeleton"));
    else
    {
        const bool canAutoMap = source != nullptr;
        if (!canAutoMap) ImGui::BeginDisabled();
        if (ImGui::Button(TranslateLabel("retarget.auto_map", "Auto Map###retarget_auto_map").c_str()))
            anim::AutoMapRetargetBones(*source, *target, map);
        if (!canAutoMap) ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", Translate("retarget.auto_map_tip"));
        size_t paired = 0;
        for (const assets::Bone& bone : target->bones)
            paired += map.SourceOf(bone.name).empty() ? 0u : 1u;
        ImGui::SameLine();
        value_ui::TextDisabled("%zu / %zu %s", paired, target->bones.size(), Translate("retarget.bones_paired"));

        // Hips: the bone whose movement is scaled to the figure's proportions.
        const std::string none = TranslateLabel("aim.no_parameter", "(none)");
        std::string rowId;
        if (ImGui::BeginCombo(value_ui::RowId(TranslateLabel("retarget.hips", "Hips##retarget_hips").c_str(), rowId),
                              map.hips.empty() ? none.c_str() : map.hips.c_str()))
        {
            if (ImGui::Selectable(none.c_str(), map.hips.empty()))
                map.hips.clear();
            for (const assets::Bone& bone : target->bones)
                if (!map.SourceOf(bone.name).empty() && ImGui::Selectable(bone.name.c_str(), bone.name == map.hips))
                    map.hips = bone.name;
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Translate("retarget.hips_tip"));

        for (const std::string& problem : anim::RetargetMapProblems(map, source, *target))
            ImGui::TextColored(theme::kWarning, "%s", problem.c_str());

        // Every bone of the figure and the source bone it follows.
        if (ImGui::TreeNode(TranslateLabel("retarget.bones", "Bones##retarget_bones").c_str()))
        {
            for (size_t b = 0; b < target->bones.size(); ++b)
            {
                const std::string& boneName = target->bones[b].name;
                if (boneName.empty())
                    continue;
                ImGui::PushID(static_cast<int>(b));
                const std::string current = map.SourceOf(boneName);
                value_ui::RowLabel(boneName.c_str());
                ImGui::SetNextItemWidth(std::max(1.f, ImGui::GetContentRegionAvail().x));
                if (ImGui::BeginCombo("##retarget_pair", current.empty() ? none.c_str() : current.c_str()))
                {
                    if (ImGui::Selectable(none.c_str(), current.empty()))
                        map.SetPair(boneName, {});
                    if (source)
                        for (const assets::Bone& sourceBone : source->bones)
                            if (!sourceBone.name.empty() && ImGui::Selectable(sourceBone.name.c_str(), sourceBone.name == current))
                                map.SetPair(boneName, sourceBone.name);
                    ImGui::EndCombo();
                }
                ImGui::PopID();
            }
            ImGui::TreePop();
        }
    }
    ImGui::TreePop();

    if (!(map == loaded.asset))
        (void)SaveEditorRetargetMap(ctx, player.retargetMap, map);
}

// The animator only names the clip and how it plays; keys are edited in the animation editor.
static void DrawAnimatorSection(EditorFrameContext& ctx, EntityID entity)
{
    auto* player = ctx.world.Get<AnimationPlayerComponent>(entity);
    if (!player)
        return;
    const bool open = ComponentHeader(TranslateLabel("component.animator", "Animator##animator_hdr").c_str(),
                                      ComponentIcon::Animator, ImGuiTreeNodeFlags_DefaultOpen);
    if (BeginComponentContextMenu("##animator_hdr_ctx"))
    {
        if (ImGui::MenuItem(TranslateLabel("component.remove_animator", "Remove Animator").c_str()))
            EditComponents<AnimationPlayerComponent>(ctx, "history.remove_component", entity, [&] { ctx.world.Remove<AnimationPlayerComponent>(entity); });
        ImGui::EndPopup();
    }
    if (!open || !ctx.world.Has<AnimationPlayerComponent>(entity))
        return;

    const size_t clipHash = player->clipAssetPath.rfind('#');
    const std::string animationFile = player->clipAssetPath.substr(0, clipHash);
    // Clips of a model file (Blender actions) are chosen here and set up in the animation window.
    const bool isModel = animation::IsModelFilePath(animationFile) && ctx.assetPipeline;
    const ModelClipList* modelClips = isModel ? &GetModelClips(ctx.assetPipeline->GetAssetRoot(), animationFile) : nullptr;
    const bool editable = AnimationFileExists(ctx, animationFile) || (modelClips && !modelClips->settings.clips.empty());
    const bool fileMissing = !editable && PathFromUtf8(animationFile).extension() == ".anim";
    const std::string animationName = player->clipAssetPath.empty()
        ? std::string(Translate("animation.no_animation"))
        : PathToUtf8(PathFromUtf8(animationFile).stem()) + (fileMissing ? std::string("  ") + Translate("animation.file_missing") : std::string{});
    // The icon opens the animation window: the file when there is one, a new animation otherwise.
    AssetFieldOptions options;
    options.payload = "KROM_ASSET_ANIMATION";
    options.actionIcon = editable ? ICON_LC_EXTERNAL_LINK : ICON_LC_PLUS;
    options.actionTip = Translate(editable ? "animation.open_tip" : "animation.new_tip");
    const AssetFieldResult field = DrawAssetField(ctx, (std::string(Translate("animation.animation")) + "##animator_clip").c_str(),
                                                  animationName, player->clipAssetPath, options);
    const std::string droppedAnimation = field.dropped;
    if (field.action)
    {
        // Records its own undo step and may change the component, so it runs outside the scope below.
        OpenAnimationEditor(ctx, entity);
        return;
    }

    ComponentUndoScope<AnimationPlayerComponent, AnimatorEqual> undo(ctx, entity, "animator", "history.edit_animator");

    const auto assignClip = [&](const std::string& assetPath) {
        if (ctx.assetPipeline && !ctx.registry.FindAnimationByPath(assetPath).IsValid())
            (void)engine::addons::mesh_renderer::ImportModelAnimationAssets(*ctx.assetPipeline, ctx.registry, assetPath);
        player->clipAssetPath = assetPath;
        player->SetClip(ctx.registry.FindAnimationByPath(assetPath));
    };
    // A model clip brings its loop setting along.
    const auto assignModelClip = [&](const std::string& model, const animation::ModelClipEntry& entry) {
        (void)PersistModelClips(ctx.assetPipeline->GetAssetRoot(), model);
        RefreshModelClipAssets(*ctx.assetPipeline, ctx.registry, model,
                               GetModelClips(ctx.assetPipeline->GetAssetRoot(), model).settings);
        assignClip(animation::ModelClipAssetPath(model, entry.id));
        player->looping = entry.looping;
    };
    std::string droppedModel, droppedClipId;
    if (!droppedAnimation.empty() && ctx.assetPipeline &&
        animation::SplitModelClipAssetPath(droppedAnimation, droppedModel, droppedClipId))
    {
        if (const auto* entry = GetModelClips(ctx.assetPipeline->GetAssetRoot(), droppedModel).settings.Find(droppedClipId))
            assignModelClip(droppedModel, *entry);
    }
    else if (modelClips && !modelClips->settings.clips.empty())
    {
        const std::string current = ModelClipDisplayName(ctx.assetPipeline->GetAssetRoot(), player->clipAssetPath);
        std::string clipRowId;
        if (ImGui::BeginCombo(value_ui::RowId(TranslateLabel("animation.start_clip", "Start Clip##animator_start").c_str(), clipRowId),
                              current.c_str()))
        {
            for (const animation::ModelClipEntry& entry : modelClips->settings.clips)
            {
                ImGui::PushID(entry.id.c_str());
                const bool missing = !modelClips->SourceExists(entry.source);
                if (missing)
                    ImGui::PushStyleColor(ImGuiCol_Text, theme::kDanger);
                const std::string path = animation::ModelClipAssetPath(animationFile, entry.id);
                if (ImGui::Selectable(entry.name.c_str(), path == player->clipAssetPath) && !missing)
                {
                    const animation::ModelClipEntry chosen = entry; // the list may be rebuilt
                    assignModelClip(animationFile, chosen);
                }
                if (missing)
                    ImGui::PopStyleColor();
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    }
    else if (!droppedAnimation.empty())
    {
        const auto names = AnimationClipNames(ctx, droppedAnimation);
        if (!names.empty())
            assignClip(droppedAnimation + "#" + names.front());
    }
    else if (editable)
    {
        const auto names = AnimationClipNames(ctx, animationFile);
        const std::string current = clipHash != std::string::npos ? player->clipAssetPath.substr(clipHash + 1u)
                                                                  : (names.empty() ? std::string{} : names.front());
        std::string clipRowId;
        if (ImGui::BeginCombo(value_ui::RowId(TranslateLabel("animation.start_clip", "Start Clip##animator_start").c_str(), clipRowId),
                              current.c_str()))
        {
            for (const std::string& name : names)
                if (ImGui::Selectable(name.c_str(), name == current))
                    assignClip(animationFile + "#" + name);
            ImGui::EndCombo();
        }
    }

    DrawAnimatorControllerRows(ctx, *player);
    DrawAnimatorRetargetRows(ctx, entity, *player);

    value_ui::DragFloat(TranslateLabel("animation.speed", "Speed##animator_speed").c_str(), &player->speed, 0.01f, -10.f, 10.f, "%.2f");
    value_ui::Checkbox(TranslateLabel("animation.loop", "Loop##animator_loop").c_str(), &player->looping);
    value_ui::Checkbox(TranslateLabel("animation.play_on_start", "Play on Start##animator_play").c_str(), &player->playing);
    value_ui::Checkbox(TranslateLabel("animation.apply_root_motion", "Apply Root Motion##animator_root_motion").c_str(),
                       &player->applyRootMotion);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("animation.apply_root_motion_hint"));

    // Problems are shown, not skipped: a clip that is gone or does not fit the skeleton.
    if (!player->clipAssetPath.empty())
    {
        const assets::AnimationClip* clip = ctx.registry.animations.Get(player->clip);
        if (!clip)
            clip = ctx.registry.animations.Get(ctx.registry.FindAnimationByPath(player->clipAssetPath));
        if (!clip)
        {
            ImGui::TextColored(theme::kDanger, "%s", Translate("animation.clip_missing"));
        }
        else if (const auto* skin = player->retargetMap.empty() ? std::as_const(ctx.world).Get<SkinComponent>(entity) : nullptr)
        {
            // (With a retarget map a clip for another skeleton is what is wanted.)
            if (const auto* skeleton = ctx.registry.skeletons.Get(skin->skeleton))
                if (const std::string bone = animation::FindSkeletonMismatch(*clip, *skeleton); !bone.empty())
                {
                    ImGui::TextColored(theme::kWarning, "%s %s", Translate("animation.clip_skeleton_mismatch"), bone.c_str());
                }
        }
    }
}

static void DrawMaterialSection(EditorFrameContext& ctx, EntityID entity)
{
    const auto* meshComponent = std::as_const(ctx.world).Get<MeshComponent>(entity);
    const bool hasMesh = meshComponent != nullptr;
    // A mesh with slots is fully covered by the slot list above.
    if (const assets::MeshAsset* meshAsset = meshComponent ? ctx.registry.meshes.Get(meshComponent->mesh) : nullptr;
        meshAsset && !meshAsset->submeshes.empty())
        return;

    MaterialComponent* materialComp = ctx.world.Get<MaterialComponent>(entity);
    const MaterialHandle matHandle = GetEntityMaterial(ctx, entity);
    // Fuer Entities OHNE Mesh den Material-Bereich nur anzeigen wenn ein Material
    // zugewiesen ist. Fuer Mesh-Entities immer anzeigen (Drag-Drop-Ziel muss sichtbar
    // bleiben, auch nachdem das Material entfernt wurde).
    if (!hasMesh && !matHandle.IsValid() &&
        (!materialComp || materialComp->materialAssetPath.empty()))
        return;

    const bool matOpen = ComponentHeader("Material", ComponentIcon::Material, ImGuiTreeNodeFlags_DefaultOpen);
    if (BeginComponentContextMenu("##mat_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<MaterialComponent>(ctx, entity, "Material");
        ImGui::Separator();
        if (materialComp && !materialComp->materialAssetPath.empty())
        {
            if (ImGui::MenuItem(TranslateLabel("material.open_window", "In eigenem Fenster oeffnen").c_str()))
                OpenMaterialAsset(ctx, PathFromUtf8(materialComp->materialAssetPath));
            ImGui::Separator();
        }
        if (materialComp && ImGui::MenuItem(TranslateLabel("component.remove_material", "Material entfernen").c_str()))
            RemoveEntityMaterial(ctx, entity);
        ImGui::EndPopup();
        materialComp = ctx.world.Get<MaterialComponent>(entity); // removal may have dropped it
    }
    if (!matOpen)
        return;

    const std::string assignedPath = materialComp ? materialComp->materialAssetPath : std::string{};
    const std::string assignedName = assignedPath.empty()
        ? std::string(Translate("material.drop")) : PathToUtf8(PathFromUtf8(assignedPath).filename());
    const MaterialRowResult row = DrawMaterialRow(ctx, "Material", assignedName, assignedPath);
    if (row.open)
        OpenMaterialAsset(ctx, PathFromUtf8(assignedPath));
    if (row.makeCopy)
    {
        CreateEntityMaterialCopy(ctx, entity, -1, PathFromUtf8(assignedPath));
    }
    else if (!row.droppedPath.empty())
    {
        EditorActions(ctx).Material({&entity, 1}, PathFromUtf8(row.droppedPath));
    }
}

static bool HasPhysicsCollider(const ecs::World& world, EntityID entity)
{
    const auto* obb = std::as_const(world).Get<OBBComponent>(entity);
    const auto* collider = std::as_const(world).Get<ColliderComponent>(entity);
    return (obb && !obb->isTrigger) || (collider && !collider->shapes.empty());
}

// Kollisionsformen direkt an der Entity (ColliderComponent + solide OBB).
static uint32_t OwnColliderShapeCount(const ecs::World& world, EntityID entity)
{
    uint32_t count = 0u;
    if (const auto* obb = std::as_const(world).Get<OBBComponent>(entity); obb && !obb->isTrigger)
        ++count;
    if (const auto* collider = std::as_const(world).Get<ColliderComponent>(entity))
        count += static_cast<uint32_t>(collider->shapes.size());
    return count;
}

static void CountChildColliders(const ecs::World& world, EntityID entity, uint32_t& count, uint32_t depth = 0u)
{
    const auto* children = std::as_const(world).Get<ChildrenComponent>(entity);
    if (!children || depth > 1024u)
        return;
    for (const EntityID child : children->children)
    {
        if (!world.IsAlive(child))
            continue;
        count += OwnColliderShapeCount(world, child);
        CountChildColliders(world, child, count, depth + 1u);
    }
}

static void DrawRigidBodySection(EditorFrameContext& ctx, EntityID entity)
{
    // Hinzufügen läuft über "+ Komponente" → "Rigidbody".
    auto* rb = ctx.world.Get<RigidBodyComponent>(entity);
    if (!rb)
        return;

    const bool open = ComponentHeader(TranslateLabel("component.rigidbody", "Rigidbody##rb_hdr").c_str(), ComponentIcon::Physics);
    if (BeginComponentContextMenu("##rb_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<RigidBodyComponent>(ctx, entity, "component.rigidbody");
        ImGui::Separator();
        if (ImGui::MenuItem(TranslateLabel("component.remove_rigidbody", "Rigidbody entfernen").c_str()))
        {
            EditComponents<RigidBodyComponent>(ctx, "history.remove_component", entity, [&] { ctx.world.Remove<RigidBodyComponent>(entity); });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;
    ComponentUndoScope<RigidBodyComponent> undo(ctx, entity, "rigidbody", "history.edit_rigidbody");

    value_ui::Checkbox(TranslateLabel("field.enabled", "Aktiv##rb_enabled").c_str(), &rb->enabled);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(Translate("physics.enabled_tip"));

    const char* typeNames[] = { Translate("physics.static"), Translate("physics.dynamic"), Translate("physics.kinematic") };
    int type = static_cast<int>(rb->type);
    if (value_ui::Segmented(TranslateLabel("field.type", "Typ##rb_type").c_str(), &type, typeNames, IM_ARRAYSIZE(typeNames)))
        rb->type = static_cast<RigidBodyType>(type);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(Translate("physics.type_tip"));

    // Kollisionen dieses Koerpers (eigene + Kinder) und Hinweise.
    uint32_t childColliders = 0u;
    CountChildColliders(ctx.world, entity, childColliders);
    const uint32_t ownShapes = OwnColliderShapeCount(ctx.world, entity);
    const uint32_t total = childColliders + ownShapes;
    value_ui::TextDisabled(Translate("physics.collider_counts"), total, ownShapes, childColliders);
    const ImVec4 warnColor(1.f, 0.7f, 0.2f, 1.f);
    if (total == 0u)
        ImGui::TextColored(warnColor, Translate("physics.no_collider"));
    if (const auto* obb = std::as_const(ctx.world).Get<OBBComponent>(entity); obb && obb->isTrigger)
        ImGui::TextColored(warnColor, Translate("physics.trigger_not_simulated"));
    const EntityID ancestor = FindRigidBodyAncestor(ctx.world, entity);
    if (ancestor.IsValid())
    {
        ImGui::TextColored(warnColor, Translate("physics.ancestor_rigidbody"), EntityLabel(ctx.world, ancestor).c_str());
    }
    else if (ctx.world.Has<ParentComponent>(entity) && rb->type == RigidBodyType::Dynamic)
    {
        value_ui::TextDisabled(Translate("physics.parent_position"));
    }
    ImGui::Separator();

    value_ui::DragFloat(TranslateLabel("physics.friction", "Reibung##rb_friction").c_str(), &rb->friction, 0.01f, 0.f, 10.f, "%.2f");
    value_ui::SliderFloat(TranslateLabel("physics.restitution", "Elastizitaet##rb_restitution").c_str(), &rb->restitution, 0.f, 1.f, "%.2f");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(Translate("physics.restitution_tip"));

    if (rb->type != RigidBodyType::Dynamic)
        return;

    value_ui::DragFloat(TranslateLabel("physics.mass", "Masse (kg)##rb_mass").c_str(), &rb->mass, 0.05f, 0.001f, 100000.f, "%.3f");
    rb->mass = std::max(rb->mass, 0.001f);
    value_ui::DragFloat(TranslateLabel("physics.gravity_scale", "Schwerkraft-Faktor##rb_gravity").c_str(), &rb->gravityScale, 0.01f, -10.f, 10.f, "%.2f");
    value_ui::DragFloat(TranslateLabel("physics.linear_damping", "Daempfung linear##rb_lin").c_str(), &rb->linearDamping, 0.01f, 0.f, 10.f, "%.2f");
    value_ui::DragFloat(TranslateLabel("physics.angular_damping", "Daempfung Drehung##rb_ang").c_str(), &rb->angularDamping, 0.01f, 0.f, 10.f, "%.2f");
    value_ui::RowLabel(Translate("physics.lock_rotation"));
    value_ui::Checkbox("X##rb_lockx", &rb->lockRotationX); ImGui::SameLine();
    value_ui::Checkbox("Y##rb_locky", &rb->lockRotationY); ImGui::SameLine();
    value_ui::Checkbox("Z##rb_lockz", &rb->lockRotationZ);
}

// Physik-Zuordnung eines Colliders (siehe DrawRigidBodySection).
static void DrawColliderOwnerInfo(EditorFrameContext& ctx, EntityID entity, const char* idSuffix)
{
    const EntityID owner = FindRigidBodyAncestor(ctx.world, entity);
    if (owner.IsValid())
    {
        value_ui::TextDisabled(Translate("physics.rigidbody_owner"), EntityLabel(ctx.world, owner).c_str());
        const std::string label = TranslateLabel("physics.jump_to_owner", std::string("Zum Rigidbody springen##goto_rb_") + idSuffix);
        if (ImGui::SmallButton(label.c_str()))
            ctx.state.selectedEntity = owner;
    }
    else if (!ctx.world.Has<RigidBodyComponent>(entity))
    {
        value_ui::TextDisabled(Translate("physics.static_obstacle"));
    }
}

// Neue Form, an die Mesh-Bounds angepasst (ohne Bounds: Standardgroesse).
static ColliderShape MakeFittedColliderShape(ColliderShapeType type, const BoundsComponent* bounds)
{
    ColliderShape shape{};
    shape.type = type;
    if (!bounds)
        return shape;
    const math::Vec3 e = bounds->extentsLocal;
    shape.centerOffset = bounds->centerLocal;
    shape.halfExtents  = { std::max(0.001f, e.x), std::max(0.001f, e.y), std::max(0.001f, e.z) };
    if (type == ColliderShapeType::Sphere)
    {
        shape.radius = std::max(0.001f, std::max({ e.x, e.y, e.z }));
    }
    else if (type == ColliderShapeType::Capsule)
    {
        shape.axis   = ColliderAxis::Y;
        shape.radius = std::max(0.001f, std::max(e.x, e.z));
        shape.height = std::max(shape.radius * 2.f, e.y * 2.f);
    }
    return shape;
}

// Typwechsel: Lage bleibt, Groesse wird sinngemaess uebernommen.
static void ConvertColliderShape(ColliderShape& shape, ColliderShapeType type)
{
    if (shape.type == type)
        return;
    math::Vec3 half = shape.halfExtents;
    if (shape.type == ColliderShapeType::Sphere)
    {
        half = { shape.radius, shape.radius, shape.radius };
    }
    else if (shape.type == ColliderShapeType::Capsule)
    {
        half = { shape.radius, shape.radius, shape.radius };
        (&half.x)[static_cast<int>(shape.axis)] = std::max(shape.radius, shape.height * 0.5f);
    }
    shape.type = type;
    shape.halfExtents = half;
    if (type == ColliderShapeType::Sphere)
    {
        shape.radius = std::max({ half.x, half.y, half.z });
    }
    else if (type == ColliderShapeType::Capsule)
    {
        shape.axis   = ColliderAxis::Y;
        shape.radius = std::max(half.x, half.z);
        shape.height = std::max(shape.radius * 2.f, half.y * 2.f);
    }
}

static const char* ColliderShapeLabel(ColliderShapeType type)
{
    switch (type)
    {
        case ColliderShapeType::Sphere:  return Translate("collider.shape_sphere");
        case ColliderShapeType::Capsule: return Translate("collider.shape_capsule");
        default:                         return Translate("collider.shape_box");
    }
}

// Menueeintraege Box / Kugel / Kapsel; true + Typ, wenn einer gewaehlt wurde.
static bool ColliderShapeTypeMenuItems(ColliderShapeType& outType)
{
    bool chosen = false;
    for (const ColliderShapeType type : { ColliderShapeType::Box, ColliderShapeType::Sphere, ColliderShapeType::Capsule })
    {
        if (ImGui::MenuItem(ColliderShapeLabel(type)))
        {
            outType = type;
            chosen = true;
        }
    }
    return chosen;
}

// Fuegt eine passende Form hinzu (legt die Komponente bei Bedarf an) und
// klappt sie im Inspector auf. Ein Undo-Schritt.
static void AddColliderShape(EditorFrameContext& ctx, EntityID entity, ColliderShapeType type)
{
    const ColliderShape shape = MakeFittedColliderShape(type, ctx.world.Get<BoundsComponent>(entity));
    int newIndex = 0;
    EditComponents<ColliderComponent>(ctx, "history.add_collider_shape", entity, [&] {
        if (auto* collider = ctx.world.Get<ColliderComponent>(entity))
        {
            collider->shapes.push_back(shape);
            newIndex = static_cast<int>(collider->shapes.size()) - 1;
        }
        else
        {
            ColliderComponent fresh;
            fresh.shapes.push_back(shape);
            ctx.world.Add<ColliderComponent>(entity, std::move(fresh));
        }
    });
    ctx.state.colliderEditShape = newIndex;
}

// Quaternion nach Euler-Winkeln (Grad), passend zu Quat::FromEulerDeg.
static math::Vec3 ColliderQuatToEulerDeg(const math::Quat& q) noexcept
{
    const float sinPitch = 2.f * (q.w * q.x - q.y * q.z);
    const float pitch = std::asin(std::clamp(sinPitch, -1.f, 1.f));
    float yaw = 0.f, roll = 0.f;
    if (std::abs(sinPitch) < 0.9999f)
    {
        yaw  = std::atan2(2.f * (q.x * q.z + q.w * q.y), 1.f - 2.f * (q.x * q.x + q.y * q.y));
        roll = std::atan2(2.f * (q.x * q.y + q.w * q.z), 1.f - 2.f * (q.x * q.x + q.z * q.z));
    }
    else
    {
        yaw = std::atan2(-2.f * (q.x * q.z - q.w * q.y), 1.f - 2.f * (q.y * q.y + q.z * q.z));
    }
    return { pitch * math::RAD_TO_DEG, yaw * math::RAD_TO_DEG, roll * math::RAD_TO_DEG };
}

// Fits a shape to the mesh bounds; keeps its type (and a capsule's axis choice).
static void FitColliderShapeToMesh(ColliderShape& shape, const BoundsComponent& bounds)
{
    const ColliderShape fitted = MakeFittedColliderShape(shape.type, &bounds);
    shape.centerOffset = fitted.centerOffset;
    shape.halfExtents  = fitted.halfExtents;
    shape.radius       = fitted.radius;
    shape.height       = fitted.height;
    shape.orientation  = math::Quat::Identity();
    if (shape.type == ColliderShapeType::Capsule)
        shape.axis = fitted.axis;
}

static void DrawColliderShapeFields(EditorFrameContext& ctx, EntityID entity, ColliderShape& shape,
                                    int index, bool& discreteEdit)
{
    const std::string id = "##collider_" + std::to_string(index);

    int type = static_cast<int>(shape.type);
    const char* typeNames[] = { ColliderShapeLabel(ColliderShapeType::Box),
                                ColliderShapeLabel(ColliderShapeType::Sphere),
                                ColliderShapeLabel(ColliderShapeType::Capsule) };
    if (value_ui::Segmented((TranslateLabel("collider.shape", "Form") + id + "_type").c_str(), &type,
                        typeNames, IM_ARRAYSIZE(typeNames)))
    {
        ConvertColliderShape(shape, static_cast<ColliderShapeType>(type));
        discreteEdit = true;
    }

    switch (shape.type)
    {
        case ColliderShapeType::Box:
        {
            // Vollgroesse anzeigen, intern als halfExtents speichern
            math::Vec3 size = shape.halfExtents * 2.f;
            value_ui::RowLabel(Translate("physics.box_size"));
            if (value_ui::DragFloat3((id + "_size").c_str(), &size.x, 0.01f, 0.001f, 10000.f, "%.3f"))
            {
                shape.halfExtents.x = std::max(0.001f, size.x * 0.5f);
                shape.halfExtents.y = std::max(0.001f, size.y * 0.5f);
                shape.halfExtents.z = std::max(0.001f, size.z * 0.5f);
            }
            math::Vec3 euler = ColliderQuatToEulerDeg(shape.orientation);
            value_ui::RowLabel(Translate("collider.rotation"));
            if (value_ui::DragFloat3((id + "_rot").c_str(), &euler.x, 0.5f, -360.f, 360.f, "%.1f"))
                shape.orientation = math::Quat::FromEulerDeg(euler.x, euler.y, euler.z).Normalized();
            break;
        }
        case ColliderShapeType::Sphere:
            value_ui::DragFloat((TranslateLabel("field.radius", "Radius") + id + "_radius").c_str(),
                                &shape.radius, 0.01f, 0.001f, 10000.f, "%.3f");
            shape.radius = std::max(shape.radius, 0.001f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(Translate("physics.sphere_scale_tip"));
            break;
        case ColliderShapeType::Capsule:
        {
            static const char* kAxisNames[] = { "X", "Y", "Z" };
            int axis = static_cast<int>(shape.axis);
            if (value_ui::Segmented((TranslateLabel("physics.axis", "Achse") + id + "_axis").c_str(), &axis,
                                kAxisNames, IM_ARRAYSIZE(kAxisNames)))
            {
                shape.axis = static_cast<ColliderAxis>(axis);
                discreteEdit = true;
            }
            value_ui::DragFloat((TranslateLabel("field.radius", "Radius") + id + "_radius").c_str(),
                                &shape.radius, 0.01f, 0.001f, 10000.f, "%.3f");
            shape.radius = std::max(shape.radius, 0.001f);
            value_ui::DragFloat((TranslateLabel("field.height", "Hoehe") + id + "_height").c_str(),
                                &shape.height, 0.01f, 0.002f, 10000.f, "%.3f");
            shape.height = std::max(shape.height, 0.002f);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(Translate("physics.capsule_height_tip"));
            break;
        }
    }

    value_ui::RowLabel(Translate("physics.center_offset"));
    value_ui::DragFloat3((id + "_center").c_str(), &shape.centerOffset.x, 0.01f, -10000.f, 10000.f, "%.3f");

}

static void DrawColliderSection(EditorFrameContext& ctx, EntityID entity)
{
    auto* collider = ctx.world.Get<ColliderComponent>(entity);
    if (!collider)
        return;

    const bool open = ComponentHeader(TranslateLabel("component.collider", "Collider##collider_hdr").c_str(), ComponentIcon::Collider);
    if (BeginComponentContextMenu("##collider_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<ColliderComponent>(ctx, entity, "component.collider");
        ImGui::Separator();
        if (ImGui::MenuItem(TranslateLabel("collider.remove", "Collider entfernen").c_str()))
        {
            EditComponents<ColliderComponent>(ctx, "history.remove_component", entity, [&] { ctx.world.Remove<ColliderComponent>(entity); });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;

    ComponentUndoScope<ColliderComponent> undo(ctx, entity, "collider", "history.edit_collider");
    bool discreteEdit = false;

    // Status row (doc/EDITOR_UI_RULES.md): what this collider is, and the action it offers.
    {
        const EntityID owner = FindRigidBodyAncestor(ctx.world, entity);
        const bool partOfOther = owner.IsValid() && owner != entity;
        value_ui::RowLabel(Translate("collider.status"), nullptr, false);
        ImGui::AlignTextToFramePadding();
        std::string text;
        const char* tip = nullptr;
        if (collider->shapes.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, theme::kWarning);
            text = Translate("collider.state_no_shape");
            tip = Translate("collider.no_shapes");
        }
        else
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_Text));
            if (partOfOther)
            {
                text = std::string(Translate("collider.state_part_of")) + EntityLabel(ctx.world, owner);
                tip = Translate("collider.part_of_tip");
            }
            else if (owner.IsValid() || ctx.world.Has<RigidBodyComponent>(entity))
            {
                text = Translate("collider.state_body");
                tip = Translate("collider.body_tip");
            }
            else
            {
                text = Translate("collider.state_static");
                tip = Translate("physics.static_obstacle");
            }
        }
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopStyleColor();
        if (tip)
            ImGui::SetItemTooltip("%s", tip);
        if (partOfOther)
        {
            const std::string jump = TranslateLabel("collider.jump_action", "Go to body##collider_goto_rb");
            if (EditorSectionButton(jump.c_str(), -1.f))
                ctx.state.selectedEntity = owner;
        }
    }
    if (value_ui::Checkbox(TranslateLabel("collider.visible", "Formen anzeigen##collider_vis").c_str(), &collider->showInEditor))
        discreteEdit = true;

    int& active = ctx.state.colliderEditShape;
    int removeIndex = -1;
    for (int i = 0; i < static_cast<int>(collider->shapes.size()); ++i)
    {
        ColliderShape& shape = collider->shapes[static_cast<size_t>(i)];
        ImGui::PushID(i);
        ImGui::SetNextItemOpen(i == active, ImGuiCond_Always);
        const std::string title = std::to_string(i + 1) + ". " + ColliderShapeLabel(shape.type);
        const bool shapeOpen = ImGui::TreeNodeEx("##shape", ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_AllowOverlap |
                                                 ImGuiTreeNodeFlags_FramePadding, "%s", title.c_str());
        if (ImGui::IsItemToggledOpen())
            active = shapeOpen ? i : -1;
        if (ImGui::BeginPopupContextItem("##shape_ctx"))
        {
            if (ImGui::MenuItem(Translate("collider.remove_shape")))
                removeIndex = i;
            ImGui::EndPopup();
        }
        // Actions of this shape: frameless icons at the right end of its row.
        const float iconSize = ImGui::GetFrameHeight();
        const auto* bounds = std::as_const(ctx.world).Get<BoundsComponent>(entity);
        ImGui::SameLine(ImGui::GetContentRegionMax().x - iconSize * 2.f - ImGui::GetStyle().ItemSpacing.x);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.f, 0.f, 0.f, 0.f));
        ImGui::BeginDisabled(!bounds);
        if (ImGui::Button(ICON_LC_EXPAND "##fit_shape", ImVec2(iconSize, 0.f)) && bounds)
        {
            FitColliderShapeToMesh(shape, *bounds);
            discreteEdit = true;
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", Translate(bounds ? "collider.fit_tip" : "collider.fit_no_mesh"));
        ImGui::SameLine();
        if (ImGui::Button(ICON_LC_TRASH_2 "##remove_shape", ImVec2(iconSize, 0.f)))
            removeIndex = i;
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Translate("collider.remove_shape"));
        if (shapeOpen)
        {
            DrawColliderShapeFields(ctx, entity, shape, i, discreteEdit);
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (removeIndex >= 0)
    {
        collider->shapes.erase(collider->shapes.begin() + removeIndex);
        if (active == removeIndex)
            active = -1;
        else if (active > removeIndex)
            --active;
        discreteEdit = true;
    }

    // Add belongs to the list of shapes: full width below it, like "+ Add Script".
    if (EditorSectionButton(TranslateLabel("collider.add_shape_action", "+ Add shape##collider_add").c_str(), -1.f))
        ImGui::OpenPopup("##collider_add_popup");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("collider.add_shape_tip"));
    if (ImGui::BeginPopup("##collider_add_popup"))
    {
        ColliderShapeType type = ColliderShapeType::Box;
        if (ColliderShapeTypeMenuItems(type))
        {
            collider->shapes.push_back(MakeFittedColliderShape(type, ctx.world.Get<BoundsComponent>(entity)));
            active = static_cast<int>(collider->shapes.size()) - 1;
            discreteEdit = true;
        }
        ImGui::EndPopup();
    }

    if (discreteEdit)
        undo.CommitOnExit();
}

static void DrawCharacterControllerSection(EditorFrameContext& ctx, EntityID entity)
{
    auto* cc = ctx.world.Get<CharacterControllerComponent>(entity);
    if (!cc)
        return;

    const bool open = ComponentHeader(TranslateLabel("component.character", "Spielfigur (Character Controller)##cc_hdr").c_str(), ComponentIcon::Character);
    if (BeginComponentContextMenu("##cc_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<CharacterControllerComponent>(ctx, entity, "component.character");
        ImGui::Separator();
        if (ImGui::MenuItem(TranslateLabel("component.remove_character", "Spielfigur entfernen").c_str()))
        {
            EditComponents<CharacterControllerComponent>(ctx, "history.remove_component", entity, [&] { ctx.world.Remove<CharacterControllerComponent>(entity); });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;
    ComponentUndoScope<CharacterControllerComponent> undo(ctx, entity, "character", "history.edit_character");

    value_ui::Checkbox(TranslateLabel("field.enabled", "Aktiv##cc_enabled").c_str(), &cc->enabled);
    value_ui::Checkbox(TranslateLabel("field.visible", "Sichtbar##cc_vis").c_str(), &cc->showInEditor);
    value_ui::TextDisabled(Translate("physics.character_origin"));
    const ImVec4 warnColor(1.f, 0.7f, 0.2f, 1.f);
    if (ctx.world.Has<RigidBodyComponent>(entity))
        ImGui::TextColored(warnColor, Translate("physics.character_rigidbody"));
    ImGui::Separator();

    value_ui::DragFloat(TranslateLabel("field.radius", "Radius##cc_radius").c_str(), &cc->radius, 0.01f, 0.05f, 10.f, "%.2f");
    value_ui::DragFloat(TranslateLabel("field.height", "Hoehe##cc_height").c_str(), &cc->height, 0.01f, 0.1f, 20.f, "%.2f");
    cc->radius = std::max(cc->radius, 0.05f);
    cc->height = std::max(cc->height, cc->radius * 2.f);
    value_ui::DragFloat(TranslateLabel("physics.max_slope", "Max. Steigung (Grad)##cc_slope").c_str(), &cc->maxSlopeDeg, 0.5f, 0.f, 89.f, "%.0f");
    value_ui::DragFloat(TranslateLabel("physics.step_height", "Stufenhoehe##cc_step").c_str(), &cc->stepHeight, 0.01f, 0.f, 2.f, "%.2f");
    value_ui::DragFloat(TranslateLabel("physics.mass", "Masse (kg)##cc_mass").c_str(), &cc->mass, 0.5f, 1.f, 10000.f, "%.0f");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(Translate("physics.character_push"));
    value_ui::DragFloat(TranslateLabel("physics.gravity_scale", "Schwerkraft-Faktor##cc_gravity").c_str(), &cc->gravityScale, 0.01f, -10.f, 10.f, "%.2f");
}

// Saved fields only: runtime state (target cache, last solve) is no edit.
struct AimConstraintEqual
{
    bool operator()(const AimConstraintComponent& a, const AimConstraintComponent& b) const noexcept
    {
        return a.targetGuid == b.targetGuid && a.axis == b.axis && a.bones == b.bones && a.maxYaw == b.maxYaw &&
               a.maxPitch == b.maxPitch && a.turnSpeed == b.turnSpeed && a.weight == b.weight &&
               a.weightParameter == b.weightParameter;
    }
};

// Aim constraint: the object points one axis at a target by turning the bones above it.
static void DrawAimConstraintSection(EditorFrameContext& ctx, EntityID entity)
{
    auto* aim = ctx.world.Get<AimConstraintComponent>(entity);
    if (!aim)
        return;
    const bool open = ComponentHeader(TranslateLabel("component.aim_constraint", "Aim Constraint##aim_hdr").c_str(),
                                      ComponentIcon::Animator, ImGuiTreeNodeFlags_DefaultOpen);
    if (BeginComponentContextMenu("##aim_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<AimConstraintComponent>(ctx, entity, "component.aim_constraint");
        ImGui::Separator();
        if (ImGui::MenuItem(TranslateLabel("component.remove_aim_constraint", "Remove Aim Constraint").c_str()))
        {
            EditComponents<AimConstraintComponent>(ctx, "history.remove_component", entity,
                                                   [&] { ctx.world.Remove<AimConstraintComponent>(entity); });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;
    ComponentUndoScope<AimConstraintComponent, AimConstraintEqual> undo(ctx, entity, "aim_constraint",
                                                                         "history.edit_aim_constraint");
    namespace anim = ::engine::addons::animation;
    const ImGuiStyle& style = ImGui::GetStyle();

    // The bones this object can turn: its own and the ones above it, nearest first.
    const std::vector<std::string> chain = anim::ListAimChainBones(ctx.world, ctx.registry, entity);
    const EntityID animator = anim::FindAimAnimator(ctx.world, entity);
    if (chain.empty())
        ImGui::TextColored(theme::kWarning, "%s", Translate("aim.no_animator"));

    // Target: an object of the hierarchy, saved by its GUID like script object fields.
    {
        if (!ctx.world.IsAlive(aim->targetEntity))
            aim->targetEntity = FindEntityByGuid(ctx.world, aim->targetGuid);
        value_ui::RowLabel(Translate("aim.target"));
        EntityID picked = NULL_ENTITY;
        if (DrawEntityField(ctx, "aim_target", aim->targetEntity, entity, Translate("aim.target_tip"), false, picked))
        {
            aim->targetEntity = picked;
            aim->targetGuid = picked.IsValid() ? EnsureEntityGuid(ctx.world, picked) : std::string{};
            aim->targetRetry = 0;
            undo.CommitOnExit();
        }
    }

    // Axis of this object that points at the target.
    {
        std::string rowId;
        if (ImGui::BeginCombo(value_ui::RowId(TranslateLabel("aim.axis", "Axis##aim_axis").c_str(), rowId),
                              AimAxisName(aim->axis)))
        {
            for (int i = 0; i < 6; ++i)
            {
                const AimAxis axis = static_cast<AimAxis>(i);
                if (ImGui::Selectable(AimAxisName(axis), axis == aim->axis))
                {
                    aim->axis = axis;
                    undo.CommitOnExit();
                }
            }
            ImGui::EndCombo();
        }
    }

    // Bones: tick the ones that turn, the slider is the bone's share of the rotation.
    ImGui::SeparatorText(Translate("aim.bones"));
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("aim.bones_tip"));
    const auto findBone = [&](const std::string& name) {
        return std::find_if(aim->bones.begin(), aim->bones.end(),
                            [&](const AimConstraintComponent::Bone& bone) { return bone.name == name; });
    };
    const float sliderWidth = std::max(60.f, ImGui::GetContentRegionAvail().x * 0.35f);
    for (size_t i = 0; i < chain.size(); ++i)
    {
        const std::string& name = chain[i];
        ImGui::PushID(static_cast<int>(i));
        auto it = findBone(name);
        bool enabled = it != aim->bones.end();
        if (ImGui::Checkbox("##on", &enabled))
        {
            if (enabled)
            {
                // Keep the list in chain order (nearest first).
                auto position = aim->bones.begin();
                for (size_t before = 0; before < i; ++before)
                    if (const auto found = findBone(chain[before]); found != aim->bones.end())
                        position = std::max(position, found + 1);
                aim->bones.insert(position, AimConstraintComponent::Bone{name, 1.f});
            }
            else
                aim->bones.erase(it);
            undo.CommitOnExit();
            it = findBone(name);
        }
        ImGui::SameLine();
        float share = it != aim->bones.end() ? it->weight : 0.f;
        ImGui::BeginDisabled(it == aim->bones.end());
        ImGui::SetNextItemWidth(sliderWidth);
        if (ImGui::SliderFloat("##share", &share, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp) && it != aim->bones.end())
            it->weight = share;
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(name.c_str());
        ImGui::PopID();
    }
    // Saved bones that are not above this object (any more): shown so they can be removed.
    for (size_t i = 0; i < aim->bones.size();)
    {
        if (std::find(chain.begin(), chain.end(), aim->bones[i].name) != chain.end())
        {
            ++i;
            continue;
        }
        ImGui::PushID(static_cast<int>(1000 + i));
        const bool remove = ImGui::SmallButton("x");
        ImGui::SameLine();
        ImGui::TextColored(theme::kWarning, "%s  %s", aim->bones[i].name.c_str(), Translate("aim.bone_not_in_chain"));
        ImGui::PopID();
        if (remove)
        {
            aim->bones.erase(aim->bones.begin() + static_cast<std::ptrdiff_t>(i));
            undo.CommitOnExit();
        }
        else
            ++i;
    }
    ImGui::Separator();

    value_ui::DragFloat(TranslateLabel("aim.max_yaw", "Limit Sideways##aim_yaw").c_str(), &aim->maxYaw, 0.5f, 0.f, 180.f,
                        "%.0f", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("aim.limit_tip"));
    value_ui::DragFloat(TranslateLabel("aim.max_pitch", "Limit Up/Down##aim_pitch").c_str(), &aim->maxPitch, 0.5f, 0.f, 90.f,
                        "%.0f", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("aim.limit_tip"));
    value_ui::DragFloat(TranslateLabel("aim.turn_speed", "Turn Speed##aim_speed").c_str(), &aim->turnSpeed, 1.f, 0.f, 3600.f,
                        "%.0f", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("aim.turn_speed_tip"));
    value_ui::SliderFloat(TranslateLabel("aim.weight", "Weight##aim_weight").c_str(), &aim->weight, 0.f, 1.f, "%.2f",
                          ImGuiSliderFlags_AlwaysClamp);

    // Optional controller parameter that multiplies the weight.
    {
        const auto* player = animator.IsValid() ? std::as_const(ctx.world).Get<AnimationPlayerComponent>(animator) : nullptr;
        const auto* controller = player && player->HasController() ? &GetEditorAnimationController(ctx, player->controllerAssetPath)
                                                                   : nullptr;
        const std::string none = TranslateLabel("aim.no_parameter", "(none)");
        std::string rowId;
        if (ImGui::BeginCombo(value_ui::RowId(TranslateLabel("aim.weight_parameter", "Weight from Parameter##aim_param").c_str(), rowId),
                              aim->weightParameter.empty() ? none.c_str() : aim->weightParameter.c_str()))
        {
            if (ImGui::Selectable(none.c_str(), aim->weightParameter.empty()))
            {
                aim->weightParameter.clear();
                undo.CommitOnExit();
            }
            if (controller)
                for (const auto& parameter : controller->asset.parameters)
                    if (ImGui::Selectable(parameter.name.c_str(), parameter.name == aim->weightParameter))
                    {
                        aim->weightParameter = parameter.name;
                        undo.CommitOnExit();
                    }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Translate("aim.weight_parameter_tip"));
        if (!aim->weightParameter.empty() && controller &&
            std::none_of(controller->asset.parameters.begin(), controller->asset.parameters.end(),
                         [&](const auto& parameter) { return parameter.name == aim->weightParameter; }))
            ImGui::TextColored(theme::kWarning, "%s", Translate("aim.parameter_missing"));
    }

    // While playing: how far the axis is from the target after the limits.
    if (aim->solved)
        value_ui::TextDisabled("%s %.1f", Translate("aim.residual"), aim->residualDegrees);
}

// Saved fields only: runtime state (object caches, last solve) is no edit.
struct TwoBoneIkEqual
{
    bool operator()(const TwoBoneIkComponent& a, const TwoBoneIkComponent& b) const noexcept
    {
        return a.targetGuid == b.targetGuid && a.poleGuid == b.poleGuid && a.midBone == b.midBone &&
               a.rootBone == b.rootBone && a.matchRotation == b.matchRotation && a.weight == b.weight &&
               a.weightParameter == b.weightParameter;
    }
};

// Row with an object of the hierarchy, saved by its GUID like script object
// fields (DrawEntityField). `cache` is the resolved object; `changed` runs
// after an assignment.
template<typename Changed>
static void DrawObjectReferenceRow(EditorFrameContext& ctx, EntityID owner, const char* id, const char* label,
                                   const char* tooltip, std::string& guid, EntityID& cache, Changed&& changed)
{
    if (!ctx.world.IsAlive(cache))
        cache = FindEntityByGuid(ctx.world, guid);
    value_ui::RowLabel(label);
    EntityID picked = NULL_ENTITY;
    if (DrawEntityField(ctx, id, cache, owner, tooltip, false, picked))
    {
        cache = picked;
        guid = picked.IsValid() ? EnsureEntityGuid(ctx.world, picked) : std::string{};
        changed();
    }
}

// Two-bone IK: the object reaches a target by bending the two joints above it.
static void DrawTwoBoneIkSection(EditorFrameContext& ctx, EntityID entity)
{
    auto* ik = ctx.world.Get<TwoBoneIkComponent>(entity);
    if (!ik)
        return;
    const bool open = ComponentHeader(TranslateLabel("component.two_bone_ik", "Two-Bone IK##ik_hdr").c_str(),
                                      ComponentIcon::Animator, ImGuiTreeNodeFlags_DefaultOpen);
    if (BeginComponentContextMenu("##ik_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<TwoBoneIkComponent>(ctx, entity, "component.two_bone_ik");
        ImGui::Separator();
        if (ImGui::MenuItem(TranslateLabel("component.remove_two_bone_ik", "Remove Two-Bone IK").c_str()))
        {
            EditComponents<TwoBoneIkComponent>(ctx, "history.remove_component", entity,
                                               [&] { ctx.world.Remove<TwoBoneIkComponent>(entity); });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;
    ComponentUndoScope<TwoBoneIkComponent, TwoBoneIkEqual> undo(ctx, entity, "two_bone_ik", "history.edit_two_bone_ik");
    namespace anim = ::engine::addons::animation;

    // The object's own bone and the ones above it, nearest first.
    const std::vector<std::string> chain = anim::ListAimChainBones(ctx.world, ctx.registry, entity);
    const EntityID animator = anim::FindAimAnimator(ctx.world, entity);
    if (chain.empty())
        ImGui::TextColored(theme::kWarning, "%s", Translate("ik.no_animator"));
    else if (chain.size() < 3)
        ImGui::TextColored(theme::kWarning, "%s", Translate("ik.chain_too_short"));

    DrawObjectReferenceRow(ctx, entity, "ik_target", Translate("ik.target"), Translate("ik.target_tip"),
                           ik->targetGuid, ik->targetEntity, [&] { ik->targetRetry = 0; undo.CommitOnExit(); });
    DrawObjectReferenceRow(ctx, entity, "ik_pole", Translate("ik.pole"), Translate("ik.pole_tip"),
                           ik->poleGuid, ik->poleEntity, [&] { ik->poleRetry = 0; undo.CommitOnExit(); });

    // Chain: the two joints above the object's bone, or named ones for rigs with bones in between.
    if (chain.size() >= 3)
    {
        ImGui::SeparatorText(Translate("ik.chain"));
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Translate("ik.chain_tip"));
        const auto midIt = ik->midBone.empty() ? chain.begin() + 1 : std::find(chain.begin() + 1, chain.end(), ik->midBone);
        const auto rootIt = midIt == chain.end() ? chain.end()
                            : ik->rootBone.empty() ? midIt + 1 : std::find(midIt + 1, chain.end(), ik->rootBone);
        if (midIt != chain.end() && rootIt != chain.end())
        {
            // Bone names can be long ("mixamorig:RightForeArm"): wrap instead of cutting off.
            ImGui::PushTextWrapPos(0.f);
            value_ui::TextDisabled("%s  >  %s  >  %s", rootIt->c_str(), midIt->c_str(), chain.front().c_str());
            ImGui::PopTextWrapPos();
        }
        else
            ImGui::TextColored(theme::kWarning, "%s", Translate("ik.bone_not_in_chain"));

        const std::string automatic = TranslateLabel("ik.automatic", "(automatic)");
        // Combo over the bones from `first` up; an empty name means automatic.
        const auto jointCombo = [&](const char* label, std::string& name, std::vector<std::string>::const_iterator first) {
            std::string rowId;
            if (ImGui::BeginCombo(value_ui::RowId(label, rowId), name.empty() ? automatic.c_str() : name.c_str()))
            {
                if (ImGui::Selectable(automatic.c_str(), name.empty()))
                {
                    name.clear();
                    undo.CommitOnExit();
                }
                for (auto it = first; it < chain.end(); ++it)
                    if (ImGui::Selectable(it->c_str(), *it == name))
                    {
                        name = *it;
                        undo.CommitOnExit();
                    }
                ImGui::EndCombo();
            }
        };
        // The mid joint needs a bone left above it for the root.
        ImGui::PushID("ik_mid");
        jointCombo(TranslateLabel("ik.mid_bone", "Mid Joint##ik_mid").c_str(), ik->midBone, chain.begin() + 1);
        ImGui::PopID();
        ImGui::PushID("ik_root");
        jointCombo(TranslateLabel("ik.root_bone", "Root Joint##ik_root").c_str(), ik->rootBone,
                   midIt == chain.end() ? chain.end() : midIt + 1);
        ImGui::PopID();
        ImGui::Separator();
    }

    if (value_ui::Checkbox(TranslateLabel("ik.match_rotation", "Match Target Rotation##ik_rot").c_str(), &ik->matchRotation))
        undo.CommitOnExit();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("ik.match_rotation_tip"));
    value_ui::SliderFloat(TranslateLabel("ik.weight", "Weight##ik_weight").c_str(), &ik->weight, 0.f, 1.f, "%.2f",
                          ImGuiSliderFlags_AlwaysClamp);

    // Optional controller parameter that multiplies the weight.
    {
        const auto* player = animator.IsValid() ? std::as_const(ctx.world).Get<AnimationPlayerComponent>(animator) : nullptr;
        const auto* controller = player && player->HasController() ? &GetEditorAnimationController(ctx, player->controllerAssetPath)
                                                                   : nullptr;
        const std::string none = TranslateLabel("aim.no_parameter", "(none)");
        std::string rowId;
        if (ImGui::BeginCombo(value_ui::RowId(TranslateLabel("aim.weight_parameter", "Weight from Parameter##ik_param").c_str(), rowId),
                              ik->weightParameter.empty() ? none.c_str() : ik->weightParameter.c_str()))
        {
            if (ImGui::Selectable(none.c_str(), ik->weightParameter.empty()))
            {
                ik->weightParameter.clear();
                undo.CommitOnExit();
            }
            if (controller)
                for (const auto& parameter : controller->asset.parameters)
                    if (ImGui::Selectable(parameter.name.c_str(), parameter.name == ik->weightParameter))
                    {
                        ik->weightParameter = parameter.name;
                        undo.CommitOnExit();
                    }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Translate("aim.weight_parameter_tip"));
        if (!ik->weightParameter.empty() && controller &&
            std::none_of(controller->asset.parameters.begin(), controller->asset.parameters.end(),
                         [&](const auto& parameter) { return parameter.name == ik->weightParameter; }))
            ImGui::TextColored(theme::kWarning, "%s", Translate("aim.parameter_missing"));
    }

    // While playing: how far the object is from the target.
    if (ik->solved)
        value_ui::TextDisabled("%s %.3f", Translate("ik.distance_left"), ik->distanceLeft);
}

// Saved fields only: runtime state (smoothing, last solve) is no edit.
struct FootPlacementEqual
{
    bool operator()(const FootPlacementComponent& a, const FootPlacementComponent& b) const noexcept
    {
        if (a.feet.size() != b.feet.size())
            return false;
        for (size_t i = 0; i < a.feet.size(); ++i)
            if (a.feet[i].bone != b.feet[i].bone || a.feet[i].midBone != b.feet[i].midBone ||
                a.feet[i].rootBone != b.feet[i].rootBone)
                return false;
        return a.pelvisBone == b.pelvisBone && a.traceUp == b.traceUp && a.traceDown == b.traceDown &&
               a.maxPelvisOffset == b.maxPelvisOffset && a.maxFootTilt == b.maxFootTilt && a.footSpeed == b.footSpeed &&
               a.pelvisSpeed == b.pelvisSpeed && a.weight == b.weight && a.weightParameter == b.weightParameter;
    }
};

// Foot placement: the feet of the figure follow the ground (steps, ramps).
static void DrawFootPlacementSection(EditorFrameContext& ctx, EntityID entity)
{
    auto* placement = ctx.world.Get<FootPlacementComponent>(entity);
    if (!placement)
        return;
    const bool open = ComponentHeader(TranslateLabel("component.foot_placement", "Foot Placement##foot_hdr").c_str(),
                                      ComponentIcon::Animator, ImGuiTreeNodeFlags_DefaultOpen);
    if (BeginComponentContextMenu("##foot_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<FootPlacementComponent>(ctx, entity, "component.foot_placement");
        ImGui::Separator();
        if (ImGui::MenuItem(TranslateLabel("component.remove_foot_placement", "Remove Foot Placement").c_str()))
        {
            EditComponents<FootPlacementComponent>(ctx, "history.remove_component", entity,
                                                   [&] { ctx.world.Remove<FootPlacementComponent>(entity); });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;
    ComponentUndoScope<FootPlacementComponent, FootPlacementEqual> undo(ctx, entity, "foot_placement",
                                                                         "history.edit_foot_placement");
    namespace anim = ::engine::addons::animation;

    const EntityID animator = anim::FindAimAnimator(ctx.world, entity);
    const assets::SkeletonAsset* skeleton =
        animator.IsValid() ? anim::FindAnimatorSkeleton(ctx.world, ctx.registry, animator) : nullptr;
    if (!skeleton)
        ImGui::TextColored(theme::kWarning, "%s", Translate("foot.no_animator"));

    // Pelvis and feet by name, with the name recognition of retargeting's Auto Map.
    if (!skeleton) ImGui::BeginDisabled();
    if (ImGui::Button(TranslateLabel("foot.auto_fill", "Auto Fill###foot_auto_fill").c_str()) && skeleton)
    {
        if (anim::AutoFillFootPlacement(*skeleton, *placement))
            undo.CommitOnExit();
    }
    if (!skeleton) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", Translate("foot.auto_fill_tip"));

    const std::string none = TranslateLabel("aim.no_parameter", "(none)");
    const std::string automatic = TranslateLabel("ik.automatic", "(automatic)");
    const auto boneIndex = [&](const std::string& name) {
        if (skeleton)
            for (size_t b = 0; b < skeleton->bones.size(); ++b)
                if (skeleton->bones[b].name == name)
                    return static_cast<int32_t>(b);
        return -1;
    };
    // Combo over the skeleton's bones; `above` >= 0 lists only the bones above that
    // one. An empty name shows `emptyLabel`.
    const auto boneCombo = [&](const char* label, std::string& name, const std::string& emptyLabel, int32_t above) {
        std::string rowId;
        if (ImGui::BeginCombo(value_ui::RowId(label, rowId), name.empty() ? emptyLabel.c_str() : name.c_str()))
        {
            if (ImGui::Selectable(emptyLabel.c_str(), name.empty()))
            {
                name.clear();
                undo.CommitOnExit();
            }
            const auto item = [&](const std::string& bone) {
                if (ImGui::Selectable(bone.c_str(), bone == name))
                {
                    name = bone;
                    undo.CommitOnExit();
                }
            };
            if (skeleton && above >= 0)
            {
                int32_t b = skeleton->bones[static_cast<size_t>(above)].parentIndex;
                for (size_t guard = 0; b >= 0 && static_cast<size_t>(b) < skeleton->bones.size() && guard <= skeleton->bones.size();
                     b = skeleton->bones[static_cast<size_t>(b)].parentIndex, ++guard)
                    item(skeleton->bones[static_cast<size_t>(b)].name);
            }
            else if (skeleton)
                for (const assets::Bone& bone : skeleton->bones)
                    item(bone.name);
            ImGui::EndCombo();
        }
        if (skeleton && !name.empty() && boneIndex(name) < 0)
            ImGui::TextColored(theme::kWarning, "%s  %s", name.c_str(), Translate("foot.bone_missing"));
    };

    boneCombo(TranslateLabel("foot.pelvis", "Pelvis##foot_pelvis").c_str(), placement->pelvisBone, none, -1);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("foot.pelvis_tip"));

    ImGui::SeparatorText(Translate("foot.feet"));
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("foot.feet_tip"));
    for (size_t i = 0; i < placement->feet.size();)
    {
        FootPlacementComponent::Foot& foot = placement->feet[i];
        ImGui::PushID(static_cast<int>(i));
        boneCombo(TranslateLabel("foot.foot", "Foot##foot_bone").c_str(), foot.bone, none, -1);
        const int32_t footBone = boneIndex(foot.bone);
        int32_t midBone = -1, rootBone = -1;
        if (skeleton && footBone >= 0)
        {
            if (anim::ResolveTwoBoneIkChain(*skeleton, footBone, foot.midBone, foot.rootBone, midBone, rootBone))
            {
                ImGui::PushTextWrapPos(0.f);
                value_ui::TextDisabled("%s  >  %s  >  %s", skeleton->bones[static_cast<size_t>(rootBone)].name.c_str(),
                                       skeleton->bones[static_cast<size_t>(midBone)].name.c_str(), foot.bone.c_str());
                ImGui::PopTextWrapPos();
            }
            else
                ImGui::TextColored(theme::kWarning, "%s", Translate("ik.bone_not_in_chain"));
            ImGui::PushID("mid");
            boneCombo(TranslateLabel("ik.mid_bone", "Mid Joint##foot_mid").c_str(), foot.midBone, automatic, footBone);
            ImGui::PopID();
            ImGui::PushID("root");
            boneCombo(TranslateLabel("ik.root_bone", "Root Joint##foot_root").c_str(), foot.rootBone, automatic,
                      midBone >= 0 ? midBone : footBone);
            ImGui::PopID();
        }
        // While playing: what the ray found under this foot.
        if (foot.traced)
        {
            if (foot.hit)
                value_ui::TextDisabled("%s %+.3f", Translate("foot.ground_offset"), foot.groundOffset);
            else
                value_ui::TextDisabled("%s", Translate("foot.no_ground"));
        }
        const bool remove = ImGui::SmallButton(TranslateLabel("foot.remove_foot", "Remove Foot##foot_remove").c_str());
        ImGui::PopID();
        if (remove)
        {
            placement->feet.erase(placement->feet.begin() + static_cast<std::ptrdiff_t>(i));
            undo.CommitOnExit();
        }
        else
            ++i;
        ImGui::Separator();
    }
    if (ImGui::Button(TranslateLabel("foot.add_foot", "Add Foot###foot_add").c_str()))
    {
        placement->feet.emplace_back();
        undo.CommitOnExit();
    }

    ImGui::SeparatorText(Translate("foot.trace"));
    value_ui::DragFloat(TranslateLabel("foot.trace_up", "Ray Start Above Foot##foot_up").c_str(), &placement->traceUp, 0.01f, 0.f,
                        5.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("foot.trace_tip"));
    value_ui::DragFloat(TranslateLabel("foot.trace_down", "Reach Below Foot##foot_down").c_str(), &placement->traceDown, 0.01f,
                        0.f, 5.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("foot.trace_tip"));
    value_ui::DragFloat(TranslateLabel("foot.max_pelvis", "Max Pelvis Offset##foot_pelvis_max").c_str(),
                        &placement->maxPelvisOffset, 0.01f, 0.f, 5.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("foot.max_pelvis_tip"));
    value_ui::DragFloat(TranslateLabel("foot.max_tilt", "Max Foot Tilt##foot_tilt").c_str(), &placement->maxFootTilt, 0.5f, 0.f,
                        90.f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("foot.max_tilt_tip"));
    value_ui::DragFloat(TranslateLabel("foot.foot_speed", "Foot Speed##foot_speed").c_str(), &placement->footSpeed, 0.1f, 0.f,
                        200.f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("foot.speed_tip"));
    value_ui::DragFloat(TranslateLabel("foot.pelvis_speed", "Pelvis Speed##foot_pelvis_speed").c_str(), &placement->pelvisSpeed,
                        0.1f, 0.f, 200.f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("foot.speed_tip"));
    value_ui::SliderFloat(TranslateLabel("ik.weight", "Weight##foot_weight").c_str(), &placement->weight, 0.f, 1.f, "%.2f",
                          ImGuiSliderFlags_AlwaysClamp);

    // Optional controller parameter that multiplies the weight.
    {
        const auto* player = animator.IsValid() ? std::as_const(ctx.world).Get<AnimationPlayerComponent>(animator) : nullptr;
        const auto* controller = player && player->HasController() ? &GetEditorAnimationController(ctx, player->controllerAssetPath)
                                                                   : nullptr;
        std::string rowId;
        if (ImGui::BeginCombo(value_ui::RowId(TranslateLabel("aim.weight_parameter", "Weight from Parameter##foot_param").c_str(), rowId),
                              placement->weightParameter.empty() ? none.c_str() : placement->weightParameter.c_str()))
        {
            if (ImGui::Selectable(none.c_str(), placement->weightParameter.empty()))
            {
                placement->weightParameter.clear();
                undo.CommitOnExit();
            }
            if (controller)
                for (const auto& parameter : controller->asset.parameters)
                    if (ImGui::Selectable(parameter.name.c_str(), parameter.name == placement->weightParameter))
                    {
                        placement->weightParameter = parameter.name;
                        undo.CommitOnExit();
                    }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Translate("aim.weight_parameter_tip"));
        if (!placement->weightParameter.empty() && controller &&
            std::none_of(controller->asset.parameters.begin(), controller->asset.parameters.end(),
                         [&](const auto& parameter) { return parameter.name == placement->weightParameter; }))
            ImGui::TextColored(theme::kWarning, "%s", Translate("aim.parameter_missing"));
    }

    // While playing: how far the pelvis moved. Outside Play there is no ground to ask.
    if (placement->hasPelvisState)
        value_ui::TextDisabled("%s %+.3f", Translate("foot.pelvis_offset"), placement->pelvisOffset * placement->appliedWeight);
    else
    {
        ImGui::PushTextWrapPos(0.f);
        value_ui::TextDisabled("%s", Translate("foot.play_only"));
        ImGui::PopTextWrapPos();
    }
}

static void DrawAudioSourceSection(EditorFrameContext& ctx, EntityID entity)
{
    auto* source = ctx.world.Get<AudioSourceComponent>(entity);
    if (!source)
        return;

    const bool open = ComponentHeader(TranslateLabel("component.audio_source", "Audio-Quelle##audio_src_hdr").c_str(), ComponentIcon::Audio);
    if (BeginComponentContextMenu("##audio_src_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<AudioSourceComponent>(ctx, entity, "component.audio_source");
        ImGui::Separator();
        if (ImGui::MenuItem(TranslateLabel("component.remove_audio_source", "Audio-Quelle entfernen").c_str()))
        {
            EditComponents<AudioSourceComponent>(ctx, "history.remove_component", entity, [&] { ctx.world.Remove<AudioSourceComponent>(entity); });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;
    ComponentUndoScope<AudioSourceComponent> undo(ctx, entity, "audio_source", "history.edit_audio_source");

    // The sound file: an asset field, audio files from the asset browser are dropped on it.
    {
        bool clear = false;
        AssetFieldOptions options;
        options.payload = "KROM_ASSET_AUDIO";
        options.hint = source->clipPath.empty() ? Translate("audio.drop") : nullptr;
        if (!source->clipPath.empty())
            options.menu = [&] { clear = ImGui::MenuItem(TranslateLabel("common.remove", "Remove").c_str()); };
        const std::string shown = source->clipPath.empty() ? std::string(Translate("common.none"))
                                                           : PathToUtf8(PathFromUtf8(source->clipPath).filename());
        const AssetFieldResult field = DrawAssetField(ctx, (std::string(Translate("audio.file")) + "##audio_clip").c_str(),
                                                      shown, source->clipPath, options);
        if (!field.dropped.empty())
            source->clipPath = PathToGenericUtf8(PathFromUtf8(field.dropped).lexically_normal());
        if (clear)
            source->clipPath.clear();
    }

    value_ui::SliderFloat(TranslateLabel("audio.volume", "Lautstaerke##audio_vol").c_str(), &source->volume, 0.f, 2.f, "%.2f");
    value_ui::DragFloat(TranslateLabel("audio.pitch", "Tonhoehe##audio_pitch").c_str(), &source->pitch, 0.01f, 0.1f, 4.f, "%.2f");
    value_ui::Checkbox(TranslateLabel("audio.play_on_start", "Beim Start abspielen##audio_play").c_str(), &source->playOnStart);
    value_ui::Checkbox(TranslateLabel("field.loop", "Schleife##audio_loop").c_str(), &source->loop);
    value_ui::Checkbox(TranslateLabel("audio.spatial", "Raeumlich (3D)##audio_spatial").c_str(), &source->spatial);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(Translate("audio.spatial_tip"));
    if (source->spatial)
    {
        value_ui::DragFloat(TranslateLabel("audio.min_distance", "Min. Abstand##audio_min").c_str(), &source->minDistance, 0.1f, 0.01f, 1000.f, "%.1f");
        value_ui::DragFloat(TranslateLabel("audio.max_distance", "Max. Abstand##audio_max").c_str(), &source->maxDistance, 0.1f, 0.01f, 10000.f, "%.1f");
        source->maxDistance = std::max(source->maxDistance, source->minDistance);
    }
    value_ui::TextDisabled(Translate("audio.play_mode"));
}

static void DrawAudioListenerSection(EditorFrameContext& ctx, EntityID entity)
{
    auto* listener = ctx.world.Get<AudioListenerComponent>(entity);
    if (!listener)
        return;

    const bool open = ComponentHeader(TranslateLabel("component.audio_listener", "Audio-Listener##audio_lst_hdr").c_str(), ComponentIcon::Audio);
    if (BeginComponentContextMenu("##audio_lst_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<AudioListenerComponent>(ctx, entity, "component.audio_listener");
        ImGui::Separator();
        if (ImGui::MenuItem(TranslateLabel("component.remove_audio_listener", "Audio-Listener entfernen").c_str()))
        {
            EditComponents<AudioListenerComponent>(ctx, "history.remove_component", entity, [&] { ctx.world.Remove<AudioListenerComponent>(entity); });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;
    ComponentUndoScope<AudioListenerComponent> undo(ctx, entity, "audio_listener", "history.edit_audio_listener");
    value_ui::SliderFloat(TranslateLabel("audio.master_volume", "Gesamtlautstaerke##audio_lst_vol").c_str(), &listener->volume, 0.f, 2.f, "%.2f");
    value_ui::TextDisabled(Translate("audio.listener_help"));
}

static void DrawUiLayoutSection(EditorFrameContext& ctx, EntityID entity)
{
    auto* layout = ctx.world.Get<UiLayoutComponent>(entity);
    if (!layout)
        return;

    const bool open = ComponentHeader(TranslateLabel("component.ui_layout", "UI Layout##ui_layout_hdr").c_str(), ComponentIcon::UiLayout);
    if (BeginComponentContextMenu("##ui_layout_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<UiLayoutComponent>(ctx, entity, "component.ui_layout");
        ImGui::Separator();
        if (ImGui::MenuItem(TranslateLabel("component.remove_ui_layout", "Remove UI Layout").c_str()))
        {
            EditComponents<UiLayoutComponent>(ctx, "history.remove_component", entity, [&] { ctx.world.Remove<UiLayoutComponent>(entity); });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;
    ComponentUndoScope<UiLayoutComponent> undo(ctx, entity, "ui_layout", "history.edit_ui_layout");

    // The layout file: an asset field, the icon opens it in the UI window.
    {
        const bool hasLayout = !layout->layoutPath.empty();
        bool clear = false;
        AssetFieldOptions options;
        options.payload = "KROM_ASSET_UI";
        options.hint = hasLayout ? nullptr : Translate("ui_layout.drop");
        if (hasLayout)
        {
            options.actionIcon = ICON_LC_EXTERNAL_LINK;
            options.actionTip = Translate("ui_layout.edit_tip");
            options.menu = [&] { clear = ImGui::MenuItem(TranslateLabel("common.remove", "Remove").c_str()); };
        }
        const std::string shown = hasLayout ? PathToUtf8(PathFromUtf8(layout->layoutPath).filename())
                                            : std::string(Translate("common.none"));
        const AssetFieldResult field = DrawAssetField(ctx, (std::string(Translate("ui_layout.file")) + "##ui_layout_path").c_str(),
                                                      shown, layout->layoutPath, options);
        if (!field.dropped.empty())
            layout->layoutPath = PathToGenericUtf8(PathFromUtf8(field.dropped).lexically_normal());
        if (clear)
            layout->layoutPath.clear();
        if (field.action)
            (void)OpenUiLayout(ctx, layout->layoutPath);
    }
    value_ui::Checkbox(TranslateLabel("ui_layout.visible", "Visible##ui_layout_visible").c_str(), &layout->visible);
    value_ui::DragInt(TranslateLabel("ui_layout.order", "Order##ui_layout_order").c_str(), &layout->order, 0.1f, -1000, 1000);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("ui_layout.order_tip"));
    value_ui::Checkbox(TranslateLabel("ui_layout.menu", "Menu##ui_layout_menu").c_str(), &layout->menu);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("ui_layout.menu_tip"));
    ImGui::PushTextWrapPos(0.f);
    value_ui::TextDisabled("%s", Translate("ui_layout.help"));
    ImGui::PopTextWrapPos();
}

static ParticleFrame AtlasFrame(const ParticleEmitterComponent& emitter, uint32_t index,
                                const AssetBrowserState::TextureThumbnail& texture)
{
    if (!emitter.frames.empty()) return emitter.frames[index];
    const uint32_t columns = std::max(emitter.flipbookColumns, 1u);
    const uint32_t rows = std::max(emitter.flipbookRows, 1u);
    const uint32_t col = index % columns, row = index / columns;
    const uint32_t x = static_cast<uint32_t>(uint64_t(col) * texture.width / columns);
    const uint32_t y = static_cast<uint32_t>(uint64_t(row) * texture.height / rows);
    const uint32_t endX = static_cast<uint32_t>(uint64_t(col + 1u) * texture.width / columns);
    const uint32_t endY = static_cast<uint32_t>(uint64_t(row + 1u) * texture.height / rows);
    return {x, y, endX - x, endY - y, 0.5f, 0.5f};
}

static bool MakeExplicitAtlas(ParticleEmitterComponent& emitter, const AssetBrowserState::TextureThumbnail& texture)
{
    if (!emitter.frames.empty()) return true;
    const uint64_t count = uint64_t(std::max(emitter.flipbookColumns, 1u)) * std::max(emitter.flipbookRows, 1u);
    if (count > 4096u || emitter.flipbookColumns > texture.width || emitter.flipbookRows > texture.height)
        return false;
    std::vector<ParticleFrame> frames;
    frames.reserve(static_cast<size_t>(count));
    for (uint32_t index = 0u; index < count; ++index)
        frames.push_back(AtlasFrame(emitter, index, texture));
    emitter.frames = std::move(frames);
    return true;
}

static uint32_t ParticleAtlasFrameCount(const ParticleEmitterComponent& emitter)
{
    if (!emitter.frames.empty()) return static_cast<uint32_t>(emitter.frames.size());
    return static_cast<uint32_t>(std::min(uint64_t(std::max(emitter.flipbookColumns, 1u)) *
        std::max(emitter.flipbookRows, 1u), uint64_t(UINT32_MAX)));
}

static void DrawParticleRange(uint32_t& first, uint32_t& last, uint32_t count)
{
    // The last image of the grid is kept as "last", so it follows a changed grid.
    const int end = static_cast<int>(std::min(count, uint32_t(INT_MAX))) - 1;
    const auto shown = [&](uint32_t frame) { return frame == kLastParticleFrame ? end : static_cast<int>(std::min(frame, uint32_t(INT_MAX))); };
    int from = shown(first), to = shown(last);
    value_ui::RowLabel(Translate("particles.frame_range"), nullptr, false);
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float half = std::max(1.f, std::floor((ImGui::GetContentRegionAvail().x - spacing) * 0.5f));
    ImGui::SetNextItemWidth(half);
    if (value_ui::DragInt("##first", &from, .2f, 0, end, "%d", ImGuiSliderFlags_AlwaysClamp))
        first = static_cast<uint32_t>(std::max(from, 0));
    ImGui::SetItemTooltip("%s", Translate("particles.frame_first"));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (value_ui::DragInt("##last", &to, .2f, 0, end, "%d", ImGuiSliderFlags_AlwaysClamp))
        last = to >= end ? kLastParticleFrame : static_cast<uint32_t>(std::max(to, 0));
    ImGui::SetItemTooltip("%s", Translate("particles.frame_last"));
    if ((first >= count && first != kLastParticleFrame) || (last >= count && last != kLastParticleFrame))
    {
        ImGui::PushStyleColor(ImGuiCol_Text, theme::kWarning);
        ImGui::TextWrapped("%s", Translate("particles.frame_range_warning"));
        ImGui::PopStyleColor();
    }
}

static void DrawParticleRate(float& fps, bool& loop)
{
    value_ui::DragFloat(TranslateLabel("particles.frame_fps", "FPS##fps").c_str(), &fps,
        .1f, .01f, 10000.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    if (!std::isfinite(fps) || fps <= 0.f) fps = 12.f;
    value_ui::Checkbox(TranslateLabel("particles.frame_loop", "Loop Frames##frame_loop").c_str(), &loop);
}

static void DrawEmitterFrameAnimation(ParticleEmitterComponent& emitter)
{
    ImGui::PushID("EmitterFrameAnimation");
    const char* modes[] = {Translate("particles.animation_lifetime"), Translate("particles.animation_rate"),
        Translate("particles.animation_fixed"), Translate("particles.animation_random")};
    int mode = static_cast<int>(emitter.frameAnimation);
    if (value_ui::Combo(TranslateLabel("particles.animation_mode", "Mode##mode").c_str(), &mode, modes, IM_ARRAYSIZE(modes)))
        emitter.frameAnimation = static_cast<ParticleFrameAnimation>(mode);
    DrawParticleRange(emitter.frameFirst, emitter.frameLast, ParticleAtlasFrameCount(emitter));
    if (emitter.frameAnimation == ParticleFrameAnimation::Rate)
    {
        DrawParticleRate(emitter.frameFps, emitter.frameLoop);
        value_ui::Checkbox(TranslateLabel("particles.random_start", "Random Start##random_start").c_str(), &emitter.frameRandomStart);
    }
    // Clips of single particles can play in every mode, so the row stays.
    value_ui::Checkbox(TranslateLabel("particles.frame_blend", "Crossfade##frame_blend").c_str(), &emitter.frameBlend);
    value_ui::RowHint(Translate("particles.frame_blend_tip"), ICON_LC_INFO);
    ImGui::PopID();
}

static std::string UniqueParticleClipName(const ParticleEmitterComponent& emitter)
{
    std::string name = "Clip";
    uint32_t number = 1u;
    while (std::any_of(emitter.clips.begin(), emitter.clips.end(), [&](const ParticleClip& clip) { return clip.name == name; }))
        name = "Clip " + std::to_string(++number);
    return name;
}

static bool DrawParticleClips(ParticleEmitterComponent& emitter, uint32_t count, int& source)
{
    if (!ImGui::TreeNode(TranslateLabel("particles.clips", "Clips##pe_clips").c_str())) return false;
    bool discreteEdit = false;
    std::unordered_map<std::string, size_t> names;
    for (const auto& clip : emitter.clips) ++names[clip.name];
    int duplicate = -1, remove = -1, move = 0, moveIndex = -1;
    for (size_t i = 0; i < emitter.clips.size(); ++i)
    {
        ImGui::PushID(static_cast<int>(i));
        auto& clip = emitter.clips[i];
        const bool validName = IsParticleClipNameValid(clip.name) && names[clip.name] == 1u;
        if (!validName) ImGui::PushStyleColor(ImGuiCol_Text, theme::kDanger);
        // Actions of this clip: frameless icons at the right end of its row.
        const float iconSize = ImGui::GetFrameHeight();
        const float iconsWidth = 4.f * iconSize + 3.f * ImGui::GetStyle().ItemSpacing.x;
        ImGui::AlignTextToFramePadding();
        if (ImGui::Selectable(clip.name.empty() ? Translate("particles.unnamed_clip") : clip.name.c_str(), source == static_cast<int>(i),
                              ImGuiSelectableFlags_None, ImVec2(std::max(1.f, ImGui::GetContentRegionAvail().x - iconsWidth - ImGui::GetStyle().ItemSpacing.x), 0.f)))
            source = static_cast<int>(i);
        if (!validName) ImGui::PopStyleColor();
        const auto icon = [&](const char* label, const char* tip, bool enabled) {
            ImGui::BeginDisabled(!enabled);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.f, 0.f, 0.f, 0.f));
            const bool pressed = ImGui::Button(label, ImVec2(iconSize, 0.f));
            ImGui::PopStyleColor();
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", Translate(tip));
            return pressed;
        };
        ImGui::SameLine(ImGui::GetContentRegionMax().x - iconsWidth);
        if (icon(ICON_LC_CHEVRON_UP "##up", "particles.clip_up", i > 0u)) { moveIndex = static_cast<int>(i); move = -1; }
        ImGui::SameLine();
        if (icon(ICON_LC_CHEVRON_DOWN "##down", "particles.clip_down", i + 1u < emitter.clips.size())) { moveIndex = static_cast<int>(i); move = 1; }
        ImGui::SameLine();
        if (icon(ICON_LC_COPY "##duplicate", "particles.duplicate_clip", true)) duplicate = static_cast<int>(i);
        ImGui::SameLine();
        if (icon(ICON_LC_TRASH_2 "##delete", "particles.delete_clip", true)) remove = static_cast<int>(i);
        if (source == static_cast<int>(i))
        {
            char buffer[257];
            std::snprintf(buffer, sizeof(buffer), "%s", clip.name.c_str());
            if (value_ui::InputText(TranslateLabel("particles.clip_name", "Name##clip_name").c_str(), buffer, sizeof(buffer)))
                clip.name = buffer;
            if (!validName)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, theme::kDanger);
                ImGui::TextWrapped("%s", Translate("particles.clip_name_warning"));
                ImGui::PopStyleColor();
            }
            DrawParticleRange(clip.first, clip.last, count);
            const char* timings[] = {Translate("particles.animation_rate"), Translate("particles.animation_lifetime")};
            int timing = static_cast<int>(clip.timing);
            if (value_ui::Segmented(TranslateLabel("particles.clip_timing", "Timing##timing").c_str(), &timing, timings, IM_ARRAYSIZE(timings)))
                clip.timing = static_cast<ParticleClipTiming>(timing);
            if (clip.timing == ParticleClipTiming::Rate) DrawParticleRate(clip.fps, clip.loop);
        }
        ImGui::PopID();
    }
    if (moveIndex >= 0)
    {
        std::swap(emitter.clips[moveIndex], emitter.clips[moveIndex + move]);
        source = moveIndex + move;
        discreteEdit = true;
    }
    else if (duplicate >= 0)
    {
        ParticleClip clip = emitter.clips[duplicate];
        clip.name = UniqueParticleClipName(emitter);
        emitter.clips.push_back(std::move(clip));
        source = static_cast<int>(emitter.clips.size()) - 1;
        discreteEdit = true;
    }
    else if (remove >= 0)
    {
        emitter.clips.erase(emitter.clips.begin() + remove);
        source = -1;
        discreteEdit = true;
    }
    if (EditorSectionButton(("+ " + TranslateLabel("particles.add_clip", "+ Add Clip##add")).c_str(), -1.f))
    {
        ParticleClip clip;
        clip.name = UniqueParticleClipName(emitter);
        emitter.clips.push_back(std::move(clip));
        source = static_cast<int>(emitter.clips.size()) - 1;
        discreteEdit = true;
    }
    ImGui::TreePop();
    return discreteEdit;
}

static ParticleFrameSettings ParticlePreviewSettings(const ParticleEmitterComponent& emitter, int source)
{
    if (source < 0 || source >= static_cast<int>(emitter.clips.size())) return emitter.FrameSettings();
    const auto& clip = emitter.clips[source];
    return {clip.timing == ParticleClipTiming::Rate ? ParticleFrameAnimation::Rate : ParticleFrameAnimation::OverLifetime,
        clip.first, clip.last, clip.fps, clip.loop, false};
}

static void DrawParticleFramePreview(const ParticleEmitterComponent& emitter,
    const AssetBrowserState::TextureThumbnail& texture, int& source)
{
    using namespace engine::particles;
    auto* storage = ImGui::GetStateStorage();
    const ImGuiID stateID = ImGui::GetID("##particle_preview_state");
    ImGui::SeparatorText(Translate("particles.frame_preview"));
    const char* sourceName = source < 0 ? Translate("particles.preview_emitter") : emitter.clips[source].name.c_str();
    std::string sourceRowId;
    if (ImGui::BeginCombo(value_ui::RowId(TranslateLabel("particles.preview_source", "Source##source").c_str(), sourceRowId), sourceName))
    {
        if (ImGui::Selectable(Translate("particles.preview_emitter"), source < 0)) source = -1;
        for (size_t i = 0; i < emitter.clips.size(); ++i)
        {
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable(emitter.clips[i].name.empty() ? Translate("particles.unnamed_clip") : emitter.clips[i].name.c_str(), source == static_cast<int>(i)))
                source = static_cast<int>(i);
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    const auto settings = ParticlePreviewSettings(emitter, source);
    const uint32_t count = ParticleAtlasFrameCount(emitter);
    const auto range = ResolveParticleFrameRange(settings.first, settings.last, count);
    const double lifetime = std::isfinite(emitter.particleLifetime) && emitter.particleLifetime > 0.f ? emitter.particleLifetime : .01;
    const double fps = std::isfinite(settings.fps) && settings.fps > 0.f ? settings.fps : 12.;
    const double duration = settings.mode == ParticleFrameAnimation::Rate ? range.Count() / fps :
        settings.mode == ParticleFrameAnimation::Random ? double(range.Count()) : lifetime;
    const uint64_t savedTime = uint64_t(uint32_t(storage->GetInt(stateID, 0))) |
        (uint64_t(uint32_t(storage->GetInt(stateID + 1u, 0))) << 32u);
    double time = std::bit_cast<double>(savedTime);
    bool playing = storage->GetBool(stateID + 2u, true);
    bool manual = storage->GetBool(stateID + 3u, false);
    if (storage->GetInt(stateID + 4u, -2) != source)
    {
        time = 0.; playing = true; manual = false;
        storage->SetInt(stateID + 4u, source);
    }
    const float buttonWidth = std::max(1.f, (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f);
    if (EditorSectionButton(TranslateLabel(playing ? "particles.preview_pause" : "particles.preview_play", "Play / Pause##play_pause").c_str(), buttonWidth))
    {
        playing = !playing;
        manual = false;
    }
    ImGui::SameLine();
    if (EditorSectionButton(TranslateLabel("particles.preview_restart", "Restart##restart").c_str(), -1.f))
    {
        time = 0.; playing = true; manual = false;
    }
    if (playing)
    {
        time += std::clamp(double(ImGui::GetIO().DeltaTime), 0., .1);
        const bool loops = (settings.mode == ParticleFrameAnimation::Rate && settings.loop) || settings.mode == ParticleFrameAnimation::Random;
        if (loops) time = std::fmod(time, duration);
        else if (time >= duration) { time = duration; playing = false; }
    }
    float progress = static_cast<float>(std::clamp(time / duration, 0., 1.));
    std::string progressRowId;
    if (ImGui::SliderFloat(value_ui::RowId(TranslateLabel("particles.preview_progress", "Progress##progress").c_str(), progressRowId), &progress, 0.f, 1.f, "%.2f"))
    {
        time = progress * duration;
        playing = false;
        manual = true;
    }
    const uint64_t timeBits = std::bit_cast<uint64_t>(time);
    storage->SetInt(stateID, static_cast<int>(uint32_t(timeBits)));
    storage->SetInt(stateID + 1u, static_cast<int>(uint32_t(timeBits >> 32u)));
    storage->SetBool(stateID + 2u, playing);
    storage->SetBool(stateID + 3u, manual);
    uint32_t random = static_cast<uint32_t>(std::fmod(std::floor(time), double(UINT32_MAX) + 1.)) * 747796405u + stateID;
    random = (random ^ (random >> 16u)) * 2246822519u;
    double animationTime = time;
    if (settings.mode == ParticleFrameAnimation::Rate && settings.randomStart)
        animationTime += double(stateID) / (double(UINT32_MAX) + 1.) * duration;
    const uint32_t frameIndex = manual
        ? ResolveParticleFrame(ParticleFrameAnimation::OverLifetime, range.first, range.last, 0., false, progress, 1., count)
        : ResolveParticleFrame(settings.mode, range.first, range.last, fps, settings.loop, animationTime, lifetime, count, random);
    ImGui::Text("%s %u", Translate("particles.frame_index"), frameIndex);

    // Measure original frame bounds around the common particle pivot.
    const auto reference = AtlasFrame(emitter, 0u, texture);
    const double referenceHeight = emitter.frames.empty() ? double(texture.height) / std::max(emitter.flipbookRows, 1u) : reference.height;
    const auto sizeOf = [&](uint32_t index) {
        if (emitter.frames.empty()) return math::Vec2{float((double(texture.width) / std::max(emitter.flipbookColumns, 1u)) / referenceHeight), 1.f};
        const auto& frame = emitter.frames[index];
        return math::Vec2{float(frame.width / referenceHeight), float(frame.height / referenceHeight)};
    };
    const auto pivotOf = [&](uint32_t index) {
        if (emitter.frames.empty()) return math::Vec2{.5f, .5f};
        const auto& frame = emitter.frames[index];
        return math::Vec2{frame.pivotX, frame.pivotY};
    };
    const auto referenceSize = sizeOf(0u), referencePivot = pivotOf(0u);
    float minX = -referenceSize.x * referencePivot.x, maxX = referenceSize.x * (1.f - referencePivot.x);
    float minY = -referenceSize.y * referencePivot.y, maxY = referenceSize.y * (1.f - referencePivot.y);
    if (!emitter.frames.empty())
        for (uint32_t i = std::min(range.first, range.last);; ++i)
        {
            const auto size = sizeOf(i), pivot = pivotOf(i);
            minX = std::min(minX, -size.x * pivot.x); maxX = std::max(maxX, size.x * (1.f - pivot.x));
            minY = std::min(minY, -size.y * pivot.y); maxY = std::max(maxY, size.y * (1.f - pivot.y));
            if (i == std::max(range.first, range.last)) break;
        }
    minX = std::min(minX, 0.f); maxX = std::max(maxX, 0.f);
    minY = std::min(minY, 0.f); maxY = std::max(maxY, 0.f);
    const float side = std::clamp(ImGui::GetContentRegionAvail().x, 32.f, 128.f);
    const float scale = (side - 16.f) / std::max({maxX - minX, maxY - minY, .001f});
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(side, side));
    const ImVec2 end(origin.x + side, origin.y + side);
    const ImVec2 anchor(origin.x + (side - (maxX - minX) * scale) * .5f - minX * scale,
                        origin.y + (side - (maxY - minY) * scale) * .5f - minY * scale);
    auto* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(origin, end, true);
    ImGui::RenderColorRectWithAlphaCheckerboard(draw, origin, end, IM_COL32(30, 34, 40, 155), 8.f, ImVec2(0.f, 0.f));
    ParticleBillboard billboard;
    billboard.size = sizeOf(frameIndex);
    billboard.pivot = pivotOf(frameIndex);
    const auto frame = AtlasFrame(emitter, frameIndex, texture);
    if (emitter.frames.empty())
    {
        const float w = 1.f / std::max(emitter.flipbookColumns, 1u), h = 1.f / std::max(emitter.flipbookRows, 1u);
        const float x = (frameIndex % std::max(emitter.flipbookColumns, 1u)) * w;
        const float y = (frameIndex / std::max(emitter.flipbookColumns, 1u)) * h;
        billboard.uvRect = {x, y, x + w, y + h};
    }
    std::array<ParticleVertex, 6> vertices;
    if (BuildParticleQuad(billboard, texture.width, texture.height, {1.f, 0.f, 0.f}, {0.f, 1.f, 0.f},
        vertices, emitter.frames.empty() ? nullptr : &frame))
        draw->AddImage(reinterpret_cast<ImTextureID>(texture.imguiId),
            ImVec2(anchor.x + vertices[5].position.x * scale, anchor.y - vertices[5].position.y * scale),
            ImVec2(anchor.x + vertices[1].position.x * scale, anchor.y - vertices[1].position.y * scale),
            ImVec2(vertices[5].u, vertices[5].v), ImVec2(vertices[1].u, vertices[1].v));
    draw->AddRect(ImVec2(anchor.x - referencePivot.x * referenceSize.x * scale, anchor.y - referencePivot.y * referenceSize.y * scale),
        ImVec2(anchor.x + (1.f - referencePivot.x) * referenceSize.x * scale, anchor.y + (1.f - referencePivot.y) * referenceSize.y * scale),
        ImGui::GetColorU32(ImGuiCol_TextDisabled));
    const ImU32 accent = ImGui::GetColorU32(ImGuiCol_PlotHistogram);
    draw->AddLine(ImVec2(anchor.x - 4.f, anchor.y), ImVec2(anchor.x + 4.f, anchor.y), accent);
    draw->AddLine(ImVec2(anchor.x, anchor.y - 4.f), ImVec2(anchor.x, anchor.y + 4.f), accent);
    const float floorY = anchor.y + billboard.size.y * (1.f - billboard.pivot.y) * scale;
    draw->AddLine(ImVec2(origin.x + 4.f, floorY), ImVec2(end.x - 4.f, floorY), accent);
    draw->PopClipRect();
    ImGui::TextWrapped("%s", Translate("particles.preview_legend"));
}

// Dashed lines over the texture preview: the flipbook's cells (or the custom
// frames), each with its number, so first and last frame can be read off.
static void DrawDashedLine(ImDrawList* draw, ImVec2 a, ImVec2 b)
{
    const float length = std::hypot(b.x - a.x, b.y - a.y);
    if (length <= 0.f)
        return;
    const ImVec2 step((b.x - a.x) / length, (b.y - a.y) / length);
    constexpr float kDash = 4.f, kGap = 3.f;
    for (float d = 0.f; d < length; d += kDash + kGap)
    {
        const float e = std::min(d + kDash, length);
        const ImVec2 p(a.x + step.x * d, a.y + step.y * d), q(a.x + step.x * e, a.y + step.y * e);
        draw->AddLine(ImVec2(p.x + 1.f, p.y + 1.f), ImVec2(q.x + 1.f, q.y + 1.f), IM_COL32(0, 0, 0, 200));
        draw->AddLine(p, q, IM_COL32(255, 255, 255, 230));
    }
}

static void DrawFlipbookCells(const ParticleEmitterComponent& emitter,
    const AssetBrowserState::TextureThumbnail& texture, ImVec2 min, ImVec2 size)
{
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 max(min.x + size.x, min.y + size.y);
    const auto number = [&](uint32_t index, ImVec2 at, float cellWidth, float cellHeight) {
        if (cellWidth < 14.f || cellHeight < 12.f)
            return;
        char text[16];
        std::snprintf(text, sizeof(text), "%u", index);
        const ImVec2 textSize = ImGui::CalcTextSize(text);
        const float scale = std::min(1.f, std::min(cellWidth - 4.f, cellHeight - 2.f) / std::max(textSize.y, 1.f));
        const float fontSize = ImGui::GetFontSize() * std::max(scale, 0.6f);
        const ImVec2 pos(at.x + 3.f, at.y + 2.f);
        draw->AddText(nullptr, fontSize, ImVec2(pos.x + 1.f, pos.y + 1.f), IM_COL32(0, 0, 0, 220), text);
        draw->AddText(nullptr, fontSize, pos, IM_COL32(255, 255, 255, 240), text);
    };
    if (!emitter.frames.empty())
    {
        if (texture.width == 0u || texture.height == 0u)
            return;
        const float sx = size.x / float(texture.width), sy = size.y / float(texture.height);
        for (size_t i = 0; i < emitter.frames.size(); ++i)
        {
            const ParticleFrame& f = emitter.frames[i];
            const ImVec2 a(min.x + float(f.x) * sx, min.y + float(f.y) * sy);
            const ImVec2 b(a.x + float(f.width) * sx, a.y + float(f.height) * sy);
            DrawDashedLine(draw, a, ImVec2(b.x, a.y));
            DrawDashedLine(draw, ImVec2(b.x, a.y), b);
            DrawDashedLine(draw, b, ImVec2(a.x, b.y));
            DrawDashedLine(draw, ImVec2(a.x, b.y), a);
            number(static_cast<uint32_t>(i), a, b.x - a.x, b.y - a.y);
        }
        return;
    }
    const uint32_t columns = std::max(emitter.flipbookColumns, 1u);
    const uint32_t rows = std::max(emitter.flipbookRows, 1u);
    const float cellWidth = size.x / float(columns), cellHeight = size.y / float(rows);
    for (uint32_t c = 1u; c < columns; ++c)
        DrawDashedLine(draw, ImVec2(min.x + cellWidth * float(c), min.y), ImVec2(min.x + cellWidth * float(c), max.y));
    for (uint32_t r = 1u; r < rows; ++r)
        DrawDashedLine(draw, ImVec2(min.x, min.y + cellHeight * float(r)), ImVec2(max.x, min.y + cellHeight * float(r)));
    if (columns * rows > 1u)
        for (uint32_t r = 0u; r < rows; ++r)
            for (uint32_t c = 0u; c < columns; ++c)
                number(r * columns + c, ImVec2(min.x + cellWidth * float(c), min.y + cellHeight * float(r)), cellWidth, cellHeight);
}

static void DrawParticleFrameEditor(ParticleEmitterComponent& emitter,
    const AssetBrowserState::TextureThumbnail& texture, bool open, bool& discreteEdit)
{
    if (open) ImGui::SetNextItemOpen(true);
    if (!ImGui::TreeNode(TranslateLabel("particles.frames", "Atlas Frames##pe_frames").c_str())) return;
    const uint64_t count = emitter.frames.empty()
        ? uint64_t(std::max(emitter.flipbookColumns, 1u)) * std::max(emitter.flipbookRows, 1u) : emitter.frames.size();
    auto* storage = ImGui::GetStateStorage();
    const ImGuiID selectionID = ImGui::GetID("##frame_selection");
    int selected = std::clamp(storage->GetInt(selectionID, 0), 0,
        static_cast<int>(std::min(count - 1u, uint64_t(std::numeric_limits<int>::max()))));
    value_ui::DragInt(TranslateLabel("particles.frame_index", "Frame Index##pe_frame_index").c_str(),
        &selected, 0.2f, 0, static_cast<int>(std::min(count - 1u, uint64_t(std::numeric_limits<int>::max()))));
    storage->SetInt(selectionID, selected);
    const ImGuiID sourceID = ImGui::GetID("##preview_source");
    int source = storage->GetInt(sourceID, -1);
    discreteEdit |= DrawParticleClips(emitter, static_cast<uint32_t>(count), source);
    if (source < -1 || source >= static_cast<int>(emitter.clips.size())) source = -1;

    if (!emitter.frames.empty() && EditorSectionButton(TranslateLabel("particles.use_grid", "Use Grid##pe_grid").c_str(), -1.f))
    {
        emitter.frames.clear();
        discreteEdit = true;
        ImGui::TreePop();
        return;
    }
    if (texture.width == 0u || texture.height == 0u)
    {
        ImGui::TreePop();
        return;
    }
    const float scale = std::max(0.000001f, std::min({ImGui::GetContentRegionAvail().x / texture.width,
        256.f / texture.height, 1.f}));
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 size(texture.width * scale, texture.height * scale);
    ImGui::InvisibleButton("##atlas_canvas", size);
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    const bool clicked = ImGui::IsItemClicked();
    const auto mouse = ImGui::GetIO().MousePos;
    const ImGuiID dragID = ImGui::GetID("##atlas_drag");
    auto frame = AtlasFrame(emitter, static_cast<uint32_t>(selected), texture);
    if (clicked)
    {
        const float px = (mouse.x - origin.x) / scale, py = (mouse.y - origin.y) / scale;
        const ImVec2 corner(origin.x + float((double(frame.x) + frame.width) * scale),
                            origin.y + float((double(frame.y) + frame.height) * scale));
        const ImVec2 pivot(origin.x + float((double(frame.x) + frame.width * frame.pivotX) * scale),
                           origin.y + float((double(frame.y) + frame.height * frame.pivotY) * scale));
        int mode = 0;
        if (std::abs(mouse.x - corner.x) <= 8.f && std::abs(mouse.y - corner.y) <= 8.f) mode = 1;
        else if (std::abs(mouse.x - pivot.x) <= 8.f && std::abs(mouse.y - pivot.y) <= 8.f) mode = 2;
        else
        {
            for (uint32_t i = 0u; i < std::min(count, uint64_t(4096u)); ++i)
            {
                const auto candidate = AtlasFrame(emitter, i, texture);
                if (px >= candidate.x && py >= candidate.y && px < double(candidate.x) + candidate.width && py < double(candidate.y) + candidate.height)
                {
                    selected = static_cast<int>(i);
                    frame = candidate;
                    storage->SetInt(selectionID, selected);
                    break;
                }
            }
        }
        storage->SetInt(dragID, mode);
        storage->SetFloat(dragID + 1u, mouse.x);
        storage->SetFloat(dragID + 2u, mouse.y);
        storage->SetInt(dragID + 3u, static_cast<int>(frame.x));
        storage->SetInt(dragID + 4u, static_cast<int>(frame.y));
        storage->SetInt(dragID + 5u, static_cast<int>(frame.width));
        storage->SetInt(dragID + 6u, static_cast<int>(frame.height));
        storage->SetFloat(dragID + 7u, frame.pivotX);
        storage->SetFloat(dragID + 8u, frame.pivotY);
    }
    if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left) && MakeExplicitAtlas(emitter, texture))
    {
        const double dx = std::round((mouse.x - storage->GetFloat(dragID + 1u)) / scale);
        const double dy = std::round((mouse.y - storage->GetFloat(dragID + 2u)) / scale);
        frame = {static_cast<uint32_t>(storage->GetInt(dragID + 3u)), static_cast<uint32_t>(storage->GetInt(dragID + 4u)),
                 static_cast<uint32_t>(storage->GetInt(dragID + 5u)), static_cast<uint32_t>(storage->GetInt(dragID + 6u)),
                 storage->GetFloat(dragID + 7u), storage->GetFloat(dragID + 8u)};
        const int mode = storage->GetInt(dragID);
        const double max = std::numeric_limits<uint32_t>::max();
        if (mode == 1)
        {
            frame.width = static_cast<uint32_t>(std::clamp(double(frame.width) + dx, 1., max - frame.x));
            frame.height = static_cast<uint32_t>(std::clamp(double(frame.height) + dy, 1., max - frame.y));
        }
        else if (mode == 2)
        {
            frame.pivotX += static_cast<float>(dx / frame.width);
            frame.pivotY += static_cast<float>(dy / frame.height);
        }
        else
        {
            frame.x = static_cast<uint32_t>(std::clamp(double(frame.x) + dx, 0., max - frame.width));
            frame.y = static_cast<uint32_t>(std::clamp(double(frame.y) + dy, 0., max - frame.height));
        }
        if (frame.IsValid()) emitter.frames[selected] = frame;
    }
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 end(origin.x + size.x, origin.y + size.y);
    draw->PushClipRect(origin, end, true);
    ImGui::RenderColorRectWithAlphaCheckerboard(draw, origin, end, IM_COL32(30, 34, 40, 155), 8.f, ImVec2(0.f, 0.f));
    draw->AddImage(reinterpret_cast<ImTextureID>(texture.imguiId), origin, end);
    const auto preview = ParticlePreviewSettings(emitter, source);
    const auto outlined = engine::particles::ResolveParticleFrameRange(preview.first, preview.last, static_cast<uint32_t>(count));
    for (uint32_t i = 0u; i < std::min(count, uint64_t(4096u)); ++i)
    {
        const auto rectangle = AtlasFrame(emitter, i, texture);
        const bool inRange = i >= std::min(outlined.first, outlined.last) && i <= std::max(outlined.first, outlined.last);
        const ImU32 color = ImGui::GetColorU32(i == static_cast<uint32_t>(selected) ? ImGuiCol_PlotHistogram :
            inRange ? ImGuiCol_PlotLines : ImGuiCol_Border);
        draw->AddRect(ImVec2(origin.x + rectangle.x * scale, origin.y + rectangle.y * scale),
            ImVec2(origin.x + float((double(rectangle.x) + rectangle.width) * scale),
                   origin.y + float((double(rectangle.y) + rectangle.height) * scale)), color, 0.f, 0, i == static_cast<uint32_t>(selected) ? 2.f : 1.f);
    }
    frame = AtlasFrame(emitter, static_cast<uint32_t>(selected), texture);
    const ImVec2 corner(origin.x + float((double(frame.x) + frame.width) * scale), origin.y + float((double(frame.y) + frame.height) * scale));
    const ImVec2 pivot(origin.x + float((double(frame.x) + frame.width * frame.pivotX) * scale),
                       origin.y + float((double(frame.y) + frame.height * frame.pivotY) * scale));
    draw->AddRectFilled(ImVec2(corner.x - 5.f, corner.y - 5.f), corner, ImGui::GetColorU32(ImGuiCol_PlotHistogram));
    draw->AddCircle(pivot, 5.f, ImGui::GetColorU32(ImGuiCol_PlotHistogram), 12, 2.f);
    draw->PopClipRect();
    if (hovered) ImGui::SetTooltip(Translate("particles.frame_drag_tip"));
    ImGui::TextWrapped("%s", Translate("particles.frame_drag_tip"));
    if (count > 4096u && emitter.frames.empty())
        value_ui::TextDisabled(Translate("particles.grid_edit_limit"));
    else
    {
        uint32_t rect[] = {frame.x, frame.y, frame.width, frame.height};
        const uint32_t min = 0u, max = std::numeric_limits<uint32_t>::max();
        std::string rectRowId;
        bool changed = ImGui::DragScalarN(value_ui::RowId(TranslateLabel("particles.frame_rect", "X / Y / W / H##pe_rect").c_str(), rectRowId),
            ImGuiDataType_U32, rect, 4, 1.f, &min, &max, "%u", ImGuiSliderFlags_AlwaysClamp);
        frame.x = rect[0]; frame.y = rect[1]; frame.width = rect[2]; frame.height = rect[3];
        float pivots[] = {frame.pivotX, frame.pivotY};
        changed |= value_ui::DragFloat2(TranslateLabel("particles.frame_pivot", "Pivot X / Y##pe_pivot").c_str(), pivots, 0.01f);
        frame.pivotX = pivots[0]; frame.pivotY = pivots[1];
        if (changed && frame.IsValid() && MakeExplicitAtlas(emitter, texture))
            emitter.frames[selected] = frame;
    }
    DrawParticleFramePreview(emitter, texture, source);
    storage->SetInt(sourceID, source);
    ImGui::TreePop();
}

// The effect prefab this emitter belongs to (nearest prefab instance above it), if it is one.
static std::string ParticleEffectOf(EditorFrameContext& ctx, EntityID entity)
{
    for (EntityID id = entity; id.IsValid() && ctx.world.IsAlive(id);)
    {
        if (const auto* instance = std::as_const(ctx.world).Get<PrefabInstanceComponent>(id))
        {
            if (!ctx.assetPipeline || instance->prefabAssetPath.empty() ||
                !IsParticleEffectFile(ctx.assetPipeline->GetAssetRoot() / PathFromUtf8(instance->prefabAssetPath)))
                return {};
            return instance->prefabAssetPath;
        }
        const auto* parent = std::as_const(ctx.world).Get<ParentComponent>(id);
        id = parent ? parent->parent : NULL_ENTITY;
    }
    return {};
}

// Material of the emitter: an asset field, the icon opens or creates the file.
static bool DrawParticleMaterialRow(EditorFrameContext& ctx, ParticleEmitterComponent& emitter)
{
    bool edited = false, clear = false;
    const bool assigned = !emitter.materialPath.empty();
    AssetFieldOptions options;
    options.payload = "KROM_ASSET_MATERIAL";
    options.actionIcon = assigned ? ICON_LC_EXTERNAL_LINK : ICON_LC_PLUS;
    options.actionTip = Translate(assigned ? "material.open_tip" : "particles.material_new_tip");
    options.actionEnabled = assigned || ctx.assetPipeline != nullptr;
    if (assigned)
        options.menu = [&] { clear = ImGui::MenuItem(TranslateLabel("common.remove", "Remove").c_str()); };
    const std::string shown = assigned ? PathToUtf8(PathFromUtf8(emitter.materialPath).stem())
                                       : std::string(Translate("particles.material_none"));
    const AssetFieldResult field = DrawAssetField(ctx, (std::string(Translate("particles.material")) + "##pe_material").c_str(),
                                                  shown, emitter.materialPath, options);
    const auto assign = [&](const std::filesystem::path& path) {
        emitter.materialPath = ctx.assetPipeline ? ctx.assetPipeline->ToAssetRelative(path.lexically_normal())
                                                 : PathToGenericUtf8(path.lexically_normal());
        emitter.materialValues.clear();   // they belong to the old one
        edited = true;
    };
    if (!field.dropped.empty())
        assign(PathFromUtf8(field.dropped));
    else if (clear)
    {
        emitter.materialPath.clear();
        emitter.materialValues.clear();
        edited = true;
    }
    else if (field.action && assigned)
        OpenMaterialAsset(ctx, ctx.assetPipeline ? ctx.assetPipeline->GetAssetRoot() / PathFromUtf8(emitter.materialPath)
                                                 : PathFromUtf8(emitter.materialPath));
    else if (field.action)
    {
        std::filesystem::path created;
        if (CreateMaterialAsset(ctx, ctx.assetPipeline->GetAssetRoot() / "Materials",
                                emitter.lit ? "pbr-lit" : "unlit", &created))
            assign(created);
    }
    // Problem of the assigned file: the emitter shows its normal look meanwhile.
    if (!emitter.materialPath.empty() && ctx.particleMaterialError)
        if (const std::string problem = ctx.particleMaterialError(emitter.materialPath); !problem.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, theme::kWarning);
            ImGui::TextWrapped("%s", Translate("particles.material_error"));
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", problem.c_str());
        }
    return edited;
}

// "edgeSoftness" and "edge_softness" read "Edge Softness".
static std::string ParameterLabel(const std::string& name)
{
    std::string label;
    for (const char c : name)
    {
        const bool upper = c >= 'A' && c <= 'Z';
        if (c == '_' || c == ' ')
        {
            if (!label.empty() && label.back() != ' ')
                label.push_back(' ');
            continue;
        }
        if (upper && !label.empty() && label.back() >= 'a' && label.back() <= 'z')
            label.push_back(' ');
        label.push_back(c >= 'a' && c <= 'z' && (label.empty() || label.back() == ' ') ? static_cast<char>(c - 'a' + 'A') : c);
    }
    return label;
}

// The numbers of the material's own shader: a value here counts for this emitter
// only, the material's own value is not kept.
static void DrawParticleMaterialValues(EditorFrameContext& ctx, ParticleEmitterComponent& emitter)
{
    if (emitter.materialPath.empty() || !ctx.particleMaterialValues)
        return;
    for (const ParticleMaterialValue& own : ctx.particleMaterialValues(emitter.materialPath))
    {
        const auto set = std::find_if(emitter.materialValues.begin(), emitter.materialValues.end(),
                                      [&](const ParticleMaterialValue& value) { return value.name == own.name; });
        float value = set != emitter.materialValues.end() ? set->value : own.value;
        if (value_ui::DragFloat((ParameterLabel(own.name) + "##pe_value_" + own.name).c_str(), &value, 0.01f, 0.f, 0.f, "%.2f"))
        {
            if (set != emitter.materialValues.end())
                emitter.materialValues.erase(set);
            if (value != own.value)
                emitter.materialValues.push_back({own.name, value});
        }
        char standard[32];
        std::snprintf(standard, sizeof(standard), "%.2f", own.value);
        value_ui::RowHint(TranslateWithValue("particles.material_value_tip", standard).c_str(), ICON_LC_INFO);
    }
}

// "Stone.glb", for one part of a file "Stone.glb #3".
static std::string ParticleModelName(const std::string& path)
{
    for (const assets::BuiltinMesh shape : assets::kBuiltinMeshes)
        if (path == assets::BuiltinMeshPath(shape))
            return BuiltinMeshLabel(shape);
    const size_t hash = path.rfind('#');
    std::string name = PathToUtf8(PathFromUtf8(path.substr(0u, hash)).filename());
    if (hash != std::string::npos)
        if (const size_t slash = path.find('/', hash); slash != std::string::npos)
            name += " #" + path.substr(slash + 1u);
    return name;
}

static bool IsModelOfFile(const ParticleModel& model, const std::string& file)
{
    return model.path == file || (model.path.size() > file.size() && model.path.starts_with(file) && model.path[file.size()] == '#');
}

} // namespace

namespace detail {

void AddParticleModelFiles(ParticleEmitterComponent& emitter, const std::vector<std::string>& files)
{
    std::erase_if(emitter.models, [](const ParticleModel& model) { return model.path.empty(); });
    // A part of a file ("Stone.glb#mesh/3") counts as the file.
    std::unordered_set<std::string> known;
    for (const ParticleModel& model : emitter.models)
    {
        known.insert(model.path);
        for (size_t hash = model.path.find('#'); hash != std::string::npos; hash = model.path.find('#', hash + 1u))
            known.insert(model.path.substr(0u, hash));
    }
    for (const std::string& file : files)
        if (known.insert(file).second)
            emitter.models.push_back({file});
}

} // namespace detail

namespace {

// Popup of "+ Add model": the engine's own shapes. The project's models come by
// drag and drop from the asset browser; a list of them all would be endless in a
// large project. A click adds or removes a shape, the popup stays open.
static bool DrawParticleModelPicker(ParticleEmitterComponent& emitter, bool open, float width)
{
    if (open)
        ImGui::OpenPopup("##pe_model_picker");
    if (!ImGui::BeginPopup("##pe_model_picker"))
        return false;
    bool edited = false;
    const float listWidth = std::max(260.f, width - 2.f * ImGui::GetStyle().WindowPadding.x);
    const float rowHeight = ImGui::GetFrameHeight();
    for (const assets::BuiltinMesh shape : assets::kBuiltinMeshes)
    {
        const std::string file = assets::BuiltinMeshPath(shape);
        const auto isShape = [&](const ParticleModel& model) { return IsModelOfFile(model, file); };
        const bool used = std::any_of(emitter.models.begin(), emitter.models.end(), isShape);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        if (ImGui::Selectable(("##" + file).c_str(), used, ImGuiSelectableFlags_NoAutoClosePopups, ImVec2(listWidth, rowHeight)))
        {
            if (used)
                std::erase_if(emitter.models, isShape);
            else
                detail::AddParticleModelFiles(emitter, {file});
            edited = true;
        }
        const float textY = at.y + (rowHeight - ImGui::GetTextLineHeight()) * 0.5f;
        const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
        if (used)
            ImGui::GetWindowDrawList()->AddText(ImVec2(at.x + 4.f, textY), ink, ICON_LC_CHECK);
        ImGui::GetWindowDrawList()->AddText(ImVec2(at.x + 4.f + ImGui::GetFontSize() * 1.5f, textY), ink,
                                            ParticleModelName(file).c_str());
    }
    ImGui::EndPopup();
    return edited;
}

// Models of an emitter that shows some. One model is a plain asset field; several
// are a list with one line each: file, how often, its share, remove.
static bool DrawParticleModelRows(EditorFrameContext& ctx, ParticleEmitterComponent& emitter)
{
    if (!ctx.assetPipeline)
        return false;
    bool edited = false, removeAll = false;
    constexpr size_t kNone = std::numeric_limits<size_t>::max();
    size_t remove = kNone;
    const auto addDropped = [&] {
        std::vector<std::string> files;
        for (const auto& file : AcceptModelAssetsDrop(ctx))
        {
            // Without file access where possible: a dropped folder can hold thousands.
            const auto relative = file.lexically_relative(ctx.assetPipeline->GetAssetRoot());
            files.push_back(relative.empty() || *relative.begin() == ".." ? ctx.assetPipeline->ToAssetRelative(file)
                                                                         : PathToGenericUtf8(relative));
        }
        if (files.empty())
            return;
        detail::AddParticleModelFiles(emitter, files);
        edited = true;
    };
    const auto broken = [&](const std::string& path) {
        return !path.empty() && ctx.particleMaterialError && !ctx.particleMaterialError(path).empty();
    };
    if (emitter.models.size() <= 1u)
    {
        const bool exists = !emitter.models.empty();
        const std::string path = exists ? emitter.models.front().path : std::string{};
        AssetFieldOptions options;
        options.hint = Translate("mesh.drop_model");
        if (exists)
        {
            options.actionIcon = ICON_LC_TRASH_2;
            options.actionTip = Translate("common.remove");
        }
        options.afterField = [&] {
            if (!exists)
                addDropped();
            else if (const auto file = AcceptModelAssetDrop(ctx); !file.empty())
            {
                emitter.models.front().path = ctx.assetPipeline->ToAssetRelative(file);
                edited = true;
            }
        };
        const std::string shown = path.empty() ? std::string(Translate("particles.model_none")) : ParticleModelName(path);
        if (DrawAssetField(ctx, (std::string(Translate("particles.model")) + "##pe_model").c_str(), shown, path, options).action)
            remove = 0u;
        if (broken(path))
        {
            ImGui::PushStyleColor(ImGuiCol_Text, theme::kWarning);
            ImGui::TextWrapped("%s", Translate("particles.model_error"));
            ImGui::PopStyleColor();
        }
    }
    else
    {
        constexpr size_t kVisibleRows = 8u;
        const size_t count = emitter.models.size();
        const ImGuiStyle& style = ImGui::GetStyle();
        const float weightWidth = ImGui::GetFontSize() * 3.6f, shareWidth = ImGui::GetFontSize() * 2.8f;
        const float rightWidth = weightWidth + style.ItemSpacing.x + shareWidth;
        const float scrollbar = count > kVisibleRows ? style.ScrollbarSize : 0.f;

        // Head of the list: the number of models, and what the numbers mean.
        value_ui::RowLabel((std::string(Translate("particles.models")) + " (" + std::to_string(count) + ")").c_str());
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - scrollbar - ImGui::GetFrameHeight() -
                                                                  style.ItemSpacing.x - rightWidth));
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", Translate("particles.model_weight"));
        value_ui::RowHint(Translate("particles.model_weight_tip"), ICON_LC_INFO);

        float sum = 0.f;
        for (const ParticleModel& model : emitter.models)
            sum += model.path.empty() ? 0.f : model.weight;
        const float height = static_cast<float>(std::min(count, kVisibleRows)) * ImGui::GetFrameHeightWithSpacing();
        if (ImGui::BeginChild("##pe_models", ImVec2(0.f, height)))
        {
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(count), ImGui::GetFrameHeightWithSpacing());
            while (clipper.Step())
                for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
                {
                    ParticleModel& model = emitter.models[static_cast<size_t>(row)];
                    const std::string path = model.path;
                    const bool failed = broken(path);
                    ImGui::PushID(row);
                    AssetFieldOptions options;
                    options.hint = Translate(failed ? "particles.model_error" : "mesh.drop_model");
                    options.actionIcon = ICON_LC_TRASH_2;
                    options.actionTip = Translate("common.remove");
                    options.menu = [&] {
                        if (ImGui::MenuItem(TranslateLabel("particles.model_remove_all", "Remove all").c_str()))
                            removeAll = true;
                    };
                    options.afterField = [&] {
                        if (const auto file = AcceptModelAssetDrop(ctx); !file.empty())
                        {
                            model.path = ctx.assetPipeline->ToAssetRelative(file);
                            edited = true;
                        }
                    };
                    options.rightWidth = rightWidth;
                    options.right = [&] {
                        ImGui::SetNextItemWidth(weightWidth);
                        value_ui::DragFloat("##weight", &model.weight, 0.05f, 0.f, kMaxParticleModelWeight, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                        ImGui::SameLine();
                        const float share = sum > 0.f && !path.empty() ? 100.f * model.weight / sum : 0.f;
                        const std::string text = share > 0.f && share < 1.f ? std::string("<1 %")
                                                                             : std::to_string(static_cast<int>(share + 0.5f)) + " %";
                        const float x = ImGui::GetCursorPosX();
                        ImGui::SetCursorPosX(x + std::max(0.f, shareWidth - ImGui::CalcTextSize(text.c_str()).x));
                        ImGui::AlignTextToFramePadding();
                        ImGui::TextDisabled("%s", text.c_str());
                    };
                    const std::string name = path.empty() ? std::string(Translate("particles.model_none")) : ParticleModelName(path);
                    if (DrawAssetField(ctx, "##pe_model", failed ? std::string(ICON_LC_TRIANGLE_ALERT) + " " + name : name, path, options).action)
                        remove = static_cast<size_t>(row);
                    ImGui::PopID();
                }
        }
        ImGui::EndChild();
        addDropped();
    }
    if (removeAll)
        emitter.models.clear();
    else if (remove < emitter.models.size())
        emitter.models.erase(emitter.models.begin() + static_cast<std::ptrdiff_t>(remove));
    edited |= removeAll || remove != kNone;

    const float width = ImGui::GetContentRegionAvail().x;
    const bool open = EditorSectionButton(TranslateLabel("particles.model_add", "+ Add model##pe_model_add").c_str(), -1.f);
    ImGui::SetItemTooltip("%s", Translate("particles.model_add_tip"));
    addDropped();
    edited |= DrawParticleModelPicker(emitter, open, width);
    return edited;
}

static void DrawParticleEmitterSection(EditorFrameContext& ctx, EntityID entity, bool withHeader);
static void DrawParticleEmitterRows(EditorFrameContext& ctx, EntityID entity) { DrawParticleEmitterSection(ctx, entity, true); }

// withHeader false: the particle window's card, whose own title names the emitter.
static void DrawParticleEmitterSection(EditorFrameContext& ctx, EntityID entity, bool withHeader)
{
    auto* emitter = ctx.world.Get<ParticleEmitterComponent>(entity);
    if (!emitter)
        return;

    const bool open = !withHeader ||
        ComponentHeader(TranslateLabel("component.particles", "Partikel-Emitter##particles_hdr").c_str(), ComponentIcon::Particles);
    // The particle window's copy keeps its emitter: removing is the window's job.
    if (withHeader && !ctx.world.Has<EditorRuntimeGizmoTag>(entity) && BeginComponentContextMenu("##particles_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<ParticleEmitterComponent>(ctx, entity, "component.particles");
        ImGui::Separator();
        if (ImGui::MenuItem(TranslateLabel("component.remove_particles", "Partikel-Emitter entfernen").c_str()))
        {
            EditComponents<ParticleEmitterComponent>(ctx, "history.remove_component", entity, [&] { ctx.world.Remove<ParticleEmitterComponent>(entity); });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;
    ComponentUndoScope<ParticleEmitterComponent> undo(ctx, entity, "particle_emitter", "history.edit_particles");
    bool discreteEdit = false;

    // Wiedergabe
    value_ui::Checkbox(TranslateLabel("field.enabled", "Aktiv##pe_playing").c_str(), &emitter->playing);
    value_ui::Checkbox(TranslateLabel("field.loop", "Schleife##pe_loop").c_str(), &emitter->looping);
    // The effect file this emitter belongs to: an asset field, the icon opens the particle editor.
    if (!ctx.world.Has<EditorRuntimeGizmoTag>(entity))
        if (const std::string effect = ParticleEffectOf(ctx, entity); !effect.empty())
        {
            AssetFieldOptions options;
            options.hint = Translate("asset.field_tip_fixed");
            options.actionIcon = ICON_LC_EXTERNAL_LINK;
            options.actionTip = Translate("particle_editor.open");
            const AssetFieldResult field = DrawAssetField(ctx, (std::string(Translate("particles.effect")) + "##pe_effect").c_str(),
                                                          PathToUtf8(PathFromUtf8(effect).stem()), effect, options);
            if (field.action)
                (void)OpenParticleEffect(ctx, effect);
        }
    ImGui::BeginDisabled(!emitter->looping);
    value_ui::Checkbox(TranslateLabel("particles.prewarm", "Prewarm##pe_prewarm").c_str(), &emitter->prewarm);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(Translate("particles.prewarm_tip"));
    ImGui::EndDisabled();
    value_ui::DragFloat(TranslateLabel("particles.duration", "Dauer (s)##pe_duration").c_str(), &emitter->duration, 0.05f, 0.f, 600.f, "%.2f");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(emitter->looping
            ? Translate("particles.loop_duration_tip")
            : Translate("particles.duration_tip"));
    ImGui::BeginDisabled(emitter->looping && emitter->prewarm);
    value_ui::DragFloat(TranslateLabel("particles.start_delay", "Start Delay (s)##pe_delay").c_str(), &emitter->startDelay, 0.01f, 0.f, 600.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", Translate("particles.start_delay_tip"));
    ImGui::EndDisabled();
    // The playback action: full width under the playback rows (rule 4).
    const std::string restartLabel = std::string(ICON_LC_REFRESH_CW "  ") + Translate("common.restart") + "##pe_restart";
    ImGui::BeginDisabled(!ctx.restartParticleEmitter);
    if (EditorSectionButton(restartLabel.c_str(), -1.f) && ctx.restartParticleEmitter)
        ctx.restartParticleEmitter(entity);
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("%s", Translate("particles.restart_tip"));

    // The parts below fold like the components. Which ones are open counts for all
    // emitters, not only for the selected one.
    const ImU32 iconColor = IM_COL32(235, 160, 105, 255);
    const auto beginPart = [&](card::Card& part, const char* id, const char* titleKey, const char* glyph,
                               bool defaultOpen = true, bool* enabled = nullptr) {
        ImGui::PushOverrideID(ImHashStr("particle_parts"));
        const bool shown = enabled ? card::BeginToggle(part, id, Translate(titleKey), glyph, iconColor, enabled)
                                   : card::Begin(part, id, Translate(titleKey), glyph, iconColor, 0.f, defaultOpen);
        ImGui::PopID();
        return shown;
    };

    // Emission
    card::Card emission;
    if (beginPart(emission, "##pe_part_emission", "particles.emission", ICON_LC_SPARKLES))
    {
        value_ui::DragFloat(TranslateLabel("particles.rate", "Rate (pro s)##pe_rate").c_str(), &emitter->emitRate, 0.5f, 0.f, 10000.f, "%.1f");
        discreteEdit |= DrawParticleCountRow(Translate("particles.initial_burst"), "pe_burst", emitter->burstCount, emitter->burstCountMax, 100000);
        int maxParticles = static_cast<int>(emitter->maxParticles);
        if (value_ui::DragInt(TranslateLabel("particles.max_count", "Max. Partikel##pe_max").c_str(), &maxParticles, 10.f, 1, 100000))
            emitter->maxParticles = static_cast<uint32_t>(std::max(maxParticles, 1));
        discreteEdit |= DrawParticleRangeRow(Translate("particles.lifetime"), "pe_life", &emitter->particleLifetime, &emitter->lifetimeRandom,
                                             {.speed = 0.01f, .min = 0.01f, .max = 60.f, .relative = true});
    }
    card::End(emission);

    // Shape
    card::Card shape;
    if (beginPart(shape, "##pe_part_shape", "particles.shape", ICON_LC_CUBOID))
    {
        int spawnShape = static_cast<int>(emitter->spawnShape);
        const char* shapes[] = {Translate("particles.shape_sphere"), Translate("particles.shape_box"),
                                Translate("particles.shape_torus"), Translate("particles.shape_plane")};
        if (value_ui::Segmented(TranslateLabel("particles.spawn_shape", "Spawn Shape##pe_shape").c_str(),
                            &spawnShape, shapes, IM_ARRAYSIZE(shapes)))
            emitter->spawnShape = static_cast<ParticleSpawnShape>(spawnShape);
        // In the particle window the root shows this as its position.
        if (withHeader || ctx.world.Has<ParentComponent>(entity))
        {
            value_ui::DragFloat3(TranslateLabel("particles.spawn_offset", "Start Point##pe_offset").c_str(), &emitter->spawnOffset.x, 0.01f, 0.f, 0.f, "%.3f");
            value_ui::RowHint(Translate("particles.spawn_offset_tip"), ICON_LC_INFO);
        }
        switch (emitter->spawnShape)
        {
        case ParticleSpawnShape::Sphere:
            value_ui::DragFloat(TranslateLabel("field.radius", "Radius##pe_radius").c_str(), &emitter->emitterRadius, 0.01f, 0.f, 100.f, "%.2f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(Translate("particles.radius_tip"));
            break;
        case ParticleSpawnShape::Box:
            value_ui::DragFloat3(TranslateLabel("particles.box_size", "Size##pe_box").c_str(), &emitter->boxSize.x, 0.01f, 0.f, 200.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            break;
        case ParticleSpawnShape::Torus:
        {
            const bool ringChanged = value_ui::DragFloat(TranslateLabel("particles.torus_radius", "Ring Radius##pe_ring").c_str(), &emitter->torusRadius, 0.01f, 0.f, 100.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            const bool tubeChanged = value_ui::DragFloat(TranslateLabel("particles.torus_tube_radius", "Tube Radius##pe_tube").c_str(), &emitter->torusTubeRadius, 0.01f, 0.f, std::max(emitter->torusRadius, 0.f), "%.2f", ImGuiSliderFlags_AlwaysClamp);
            if (ringChanged || tubeChanged)
                emitter->torusTubeRadius = std::clamp(emitter->torusTubeRadius, 0.f, std::max(emitter->torusRadius, 0.f));
            break;
        }
        case ParticleSpawnShape::Plane:
            value_ui::DragFloat(TranslateLabel("particles.plane_width", "Width (X)##pe_plane_width").c_str(), &emitter->planeWidth, 0.01f, 0.f, 200.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            value_ui::DragFloat(TranslateLabel("particles.plane_depth", "Depth (Z)##pe_plane_depth").c_str(), &emitter->planeDepth, 0.01f, 0.f, 200.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            break;
        }
    }
    card::End(shape);

    // Bewegung
    card::Card motion;
    if (beginPart(motion, "##pe_part_motion", "particles.motion", ICON_LC_MOVE))
    {
        discreteEdit |= DrawParticleRangeRow(Translate("particles.velocity"), "pe_vel", &emitter->initialVelocity.x, &emitter->velocityRandom.x,
                                             {.components = 3, .speed = 0.05f, .min = -1000.f, .max = 1000.f});
        value_ui::RowHint(Translate("particles.local_velocity_tip"), ICON_LC_INFO);
        value_ui::DragFloat3(TranslateLabel("particles.gravity", "Schwerkraft##pe_gravity").c_str(), &emitter->gravity.x, 0.05f, -1000.f, 1000.f, "%.2f");
        value_ui::DragFloat(TranslateLabel("particles.drag", "Luftwiderstand##pe_drag").c_str(), &emitter->drag, 0.01f, 0.f, 50.f, "%.2f");
        value_ui::Checkbox(TranslateLabel("particles.local_space", "Follow Emitter##pe_local").c_str(), &emitter->localSpace);
        value_ui::RowHint(Translate("particles.local_space_tip"), ICON_LC_INFO);
        discreteEdit |= DrawParticleCurve(Translate("particles.speed_curve"), "pe_speed_curve", emitter->speedOverLifetime, 0.f, 2.f, "%.2fx",
                                          Translate("particles.speed_curve_tip"));
    }
    card::End(motion);

    // Noise
    card::Card noise;
    if (beginPart(noise, "##pe_part_noise", "particles.noise", ICON_LC_ACTIVITY, false))
    {
        value_ui::DragFloat(TranslateLabel("particles.noise_strength", "Strength##pe_noise").c_str(), &emitter->noiseStrength, 0.02f, 0.f, 1000.f, "%.2f m/s", ImGuiSliderFlags_AlwaysClamp);
        value_ui::RowHint(Translate("particles.noise_tip"), ICON_LC_INFO);
        ImGui::BeginDisabled(emitter->noiseStrength <= 0.f);
        value_ui::DragFloat(TranslateLabel("particles.noise_frequency", "Frequency##pe_noisefreq").c_str(), &emitter->noiseFrequency, 0.01f, 0.f, 100.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        value_ui::RowHint(Translate("particles.noise_frequency_tip"), ICON_LC_INFO);
        value_ui::DragFloat(TranslateLabel("particles.noise_scroll", "Scroll Speed##pe_noisescroll").c_str(), &emitter->noiseScroll, 0.01f, 0.f, 100.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        value_ui::RowHint(Translate("particles.noise_scroll_tip"), ICON_LC_INFO);
        ImGui::EndDisabled();
    }
    card::End(noise);

    // Boden
    card::Card floor;
    if (beginPart(floor, "##pe_part_floor", "particles.floor_collision", ICON_LC_SQUARE_DASHED, true, &emitter->collideWithFloor))
    {
        value_ui::Checkbox(TranslateLabel("particles.relative_floor", "Relativ zum Emitter##pe_floor_rel").c_str(), &emitter->floorRelative);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(Translate("particles.relative_floor_tip"));
        value_ui::DragFloat(emitter->floorRelative ? TranslateLabel("particles.relative_height", "Hoehe (relativ)##pe_floor_h").c_str() : TranslateLabel("particles.world_height", "Hoehe (Welt-Y)##pe_floor_h").c_str(),
                         &emitter->floorHeight, 0.01f, -1000.f, 1000.f, "%.2f m");
        value_ui::Checkbox(TranslateLabel("particles.die_on_floor", "Beim Aufprall verschwinden##pe_floor_die").c_str(), &emitter->dieOnFloor);
        if (!emitter->dieOnFloor)
        {
            value_ui::SliderFloat(TranslateLabel("particles.bounce", "Abprallen##pe_bounce").c_str(), &emitter->bounce, 0.f, 1.f, "%.2f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(Translate("particles.bounce_tip"));
            value_ui::SliderFloat(TranslateLabel("physics.friction", "Reibung##pe_floor_friction").c_str(), &emitter->floorFriction, 0.f, 1.f, "%.2f");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(Translate("particles.floor_friction_tip"));
        }
    }
    card::HeaderHint(floor, Translate("particles.floor_tip"));
    card::End(floor);

    // Aussehen
    card::Card appearance;
    if (beginPart(appearance, "##pe_part_appearance", "particles.appearance", ICON_LC_PALETTE))
    {
        int renderMode = static_cast<int>(emitter->renderMode);
        const char* renderModes[] = { Translate("particles.render_image"), Translate("particles.render_model") };
        if (value_ui::Combo(TranslateLabel("particles.render_mode", "Shows##pe_rendermode").c_str(), &renderMode, renderModes, IM_ARRAYSIZE(renderModes)))
            emitter->renderMode = static_cast<ParticleRenderMode>(renderMode);
        value_ui::RowHint(Translate("particles.render_mode_tip"), ICON_LC_INFO);
        if (emitter->renderMode == ParticleRenderMode::Model)
            discreteEdit |= DrawParticleModelRows(ctx, *emitter);
        int blend = static_cast<int>(emitter->blendMode);
        const char* blendModes[] = { Translate("particles.alpha"), Translate("particles.additive"),
                                     Translate("particles.premultiplied"), Translate("particles.multiply") };
        if (value_ui::Combo(TranslateLabel("particles.blending", "Mischung##pe_blend").c_str(), &blend, blendModes, IM_ARRAYSIZE(blendModes)))
            emitter->blendMode = static_cast<ParticleBlendMode>(blend);
        value_ui::RowHint(Translate("particles.blending_tip"), ICON_LC_INFO);
        discreteEdit |= DrawParticleMaterialRow(ctx, *emitter);
        DrawParticleMaterialValues(ctx, *emitter);
        discreteEdit |= DrawParticleRangeRow(Translate("particles.start_size"), "pe_startsize", &emitter->startSize, &emitter->sizeRandom,
                                             {.speed = 0.005f, .min = 0.f, .max = 10000.f, .format = "%.3f m", .relative = true});
        // Over the particle's life: left = born, right = dies.
        discreteEdit |= DrawParticleCurve(Translate("particles.size_curve"), "pe_size_curve", emitter->sizeOverLifetime, 0.f, 1.f, "%.2fx",
                                          Translate("particles.size_curve_tip"));
        discreteEdit |= DrawParticleGradient(Translate("particles.color_curve"), "pe_color_curve", emitter->colorOverLifetime,
                                             emitter->alphaOverLifetime);
        discreteEdit |= DrawParticleTintRow(Translate("particles.color_variation"), "pe_tint", emitter->tint, emitter->colorVariation);
        value_ui::RowHint(Translate("particles.color_variation_tip"), ICON_LC_INFO);
        value_ui::DragFloat(TranslateLabel("field.intensity", "Intensitaet##pe_intensity").c_str(), &emitter->intensity, 0.05f, 0.f, 100.f, "%.2f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(Translate("particles.bloom_tip"));
        value_ui::DragFloat(TranslateLabel("particles.soft_distance", "Soft Edge##pe_soft").c_str(), &emitter->softDistance, 0.01f, 0.f, 1000.f, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
        value_ui::RowHint(Translate("particles.soft_distance_tip"), ICON_LC_INFO);
        // A material decides itself: the row then shows what it does.
        const bool materialDecides = !emitter->materialPath.empty();
        bool lit = emitter->lit;
        if (materialDecides && ctx.particleMaterialLit)
            lit = ctx.particleMaterialLit(emitter->materialPath).value_or(emitter->lit);
        ImGui::BeginDisabled(materialDecides);
        value_ui::Checkbox(TranslateLabel("particles.lit", "Lit by the Scene##pe_lit").c_str(), &lit);
        ImGui::EndDisabled();
        if (!materialDecides)
            emitter->lit = lit;
        value_ui::RowHint(Translate(materialDecides ? "particles.lit_material_tip" : "particles.lit_tip"), ICON_LC_INFO);
    }
    card::End(appearance);

    // Ausrichtung
    card::Card orientation;
    if (beginPart(orientation, "##pe_part_orientation", "particles.orientation", ICON_LC_ROTATE_CW))
    {
        if (emitter->renderMode == ParticleRenderMode::Image)
        {
            int alignment = static_cast<int>(emitter->alignment);
            const char* alignments[] = {Translate("particles.align_camera"), Translate("particles.align_flight"),
                                        Translate("particles.align_upright"), Translate("particles.align_flat")};
            if (value_ui::Segmented(TranslateLabel("particles.align", "Align##pe_align").c_str(), &alignment, alignments, IM_ARRAYSIZE(alignments)))
                emitter->alignment = static_cast<ParticleAlignment>(alignment);
            value_ui::RowHint(Translate("particles.align_tip"), ICON_LC_INFO);
        }
        value_ui::DragFloat(TranslateLabel("particles.stretch", "Stretch along Flight##pe_stretch").c_str(), &emitter->velocityStretch, 0.001f, 0.f, 10.f, "%.3f s", ImGuiSliderFlags_AlwaysClamp);
        value_ui::RowHint(Translate("particles.stretch_tip"), ICON_LC_INFO);
        // An image along the flight has no angle of its own.
        const bool alongFlight = emitter->velocityStretch > 0.f ||
            (emitter->renderMode == ParticleRenderMode::Image && emitter->alignment == ParticleAlignment::Flight);
        ImGui::BeginDisabled(alongFlight);
        discreteEdit |= DrawParticleRangeRow(Translate("particles.start_rotation"), "pe_rot", &emitter->startRotation, &emitter->rotationRandom,
                                             {.speed = 1.f, .min = -360.f, .max = 360.f, .format = "%.0f°"});
        if (alongFlight)
            value_ui::RowHint(Translate("particles.rotation_stretched_tip"), ICON_LC_INFO);
        discreteEdit |= DrawParticleRangeRow(Translate("particles.rotation_speed"), "pe_rotspeed", &emitter->rotationSpeed, &emitter->rotationSpeedRandom,
                                             {.speed = 1.f, .min = -3600.f, .max = 3600.f, .format = "%.0f°/s"});
        if (alongFlight)
            value_ui::RowHint(Translate("particles.rotation_stretched_tip"), ICON_LC_INFO);
        if (emitter->renderMode != ParticleRenderMode::Image)
        {
            value_ui::Checkbox(TranslateLabel("particles.tumble", "Tumble##pe_tumble").c_str(), &emitter->tumble);
            value_ui::RowHint(Translate("particles.tumble_tip"), ICON_LC_INFO);
        }
        ImGui::EndDisabled();
    }
    card::End(orientation);

    // Textur: Textfeld + Drop-Ziel fuer Bilder aus dem Asset-Browser.
    // Custom frames are pixel rectangles of the old texture, so a new texture
    // starts again with the regular grid (one undo step restores them).
    const std::string previousTexture = emitter->texturePath;
    card::Card texture;
    if (beginPart(texture, "##pe_part_texture", "field.texture", ICON_LC_IMAGE))
    {
        float fieldX = ImGui::GetCursorScreenPos().x;
        {
            bool clear = false;
            AssetFieldOptions options;
            options.payload = "KROM_ASSET_TEXTURE";
            options.afterField = [&] { fieldX = ImGui::GetItemRectMin().x; };
            if (!emitter->texturePath.empty())
            {
                options.menu = [&] { clear = ImGui::MenuItem(TranslateLabel("common.remove", "Remove").c_str()); };
                options.actionIcon = ICON_LC_X;
                options.actionTip = Translate("common.remove");
            }
            else if (emitter->renderMode == ParticleRenderMode::Image)
                options.hint = Translate("particles.default_texture");
            const std::string shown = emitter->texturePath.empty() ? std::string(Translate("common.none"))
                                                                   : PathToUtf8(PathFromUtf8(emitter->texturePath).filename());
            const AssetFieldResult field = DrawAssetField(ctx, (std::string(Translate("field.file")) + "##pe_texture").c_str(),
                                                          shown, emitter->texturePath, options);
            clear |= field.action;
            if (!field.dropped.empty())
            {
                const std::filesystem::path dropped = PathFromUtf8(field.dropped).lexically_normal();
                emitter->texturePath = ctx.assetPipeline ? ctx.assetPipeline->ToAssetRelative(dropped)
                                                         : PathToGenericUtf8(dropped);
                discreteEdit = true;
            }
            if (clear)
            {
                emitter->texturePath.clear();
                discreteEdit = true;
            }
        }
        if (emitter->texturePath.empty())
        {
            // Bare checkerboard under the field: no image set.
            const float side = ImGui::GetFrameHeight() * 3.f;
            const ImVec2 min(fieldX, ImGui::GetCursorScreenPos().y);
            ImGui::RenderColorRectWithAlphaCheckerboard(ImGui::GetWindowDrawList(), min,
                ImVec2(min.x + side, min.y + side), IM_COL32(30, 34, 40, 155), 8.f, ImVec2(0.f, 0.f));
            ImGui::Dummy(ImVec2(side, side));
        }
        else
        {
            if (const auto* thumbnail = GetAssetTextureThumbnail(ctx, emitter->texturePath))
            {
                // The whole texture across the card, its flipbook cells marked by dashed lines.
                const float available = std::max(ImGui::GetContentRegionAvail().x, 1.f);
                const float aspect = std::max(thumbnail->aspect, 0.01f);
                float drawWidth = available, drawHeight = available / aspect;
                if (drawHeight > 240.f)
                {
                    drawHeight = 240.f;
                    drawWidth = drawHeight * aspect;
                }
                const ImVec2 size(drawWidth, drawHeight);
                const ImVec2 min = ImGui::GetCursorScreenPos();
                ImGui::RenderColorRectWithAlphaCheckerboard(ImGui::GetWindowDrawList(), min,
                    ImVec2(min.x + size.x, min.y + size.y), IM_COL32(30, 34, 40, 155), 8.f, ImVec2(0.f, 0.f));
                ImGui::Image(reinterpret_cast<ImTextureID>(thumbnail->imguiId), size);
                const bool openFrames = ImGui::IsItemClicked();
                DrawFlipbookCells(*emitter, *thumbnail, min, size);
                DrawParticleFrameEditor(*emitter, *thumbnail, openFrames, discreteEdit);
            }
        }

        if (emitter->texturePath != previousTexture && !emitter->frames.empty())
            emitter->frames.clear();

        // Always editable: changing the grid while custom frames exist switches
        // back to the grid, like "Use Grid" in the frame editor.
        int columns = static_cast<int>(emitter->flipbookColumns);
        int rows = static_cast<int>(emitter->flipbookRows);
        const bool customFrames = !emitter->frames.empty();
        bool gridChanged = false;
        std::string flipbookRowsId;
        const char* flipbookRowsLabel = value_ui::RowId(TranslateLabel("particles.flipbook", "Flipbook (Spalten x Zeilen)##pe_fb_rows").c_str(), flipbookRowsId);
        const float flipbookFieldWidth = std::max(1.f, (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f);
        ImGui::SetNextItemWidth(flipbookFieldWidth);
        if (value_ui::DragInt("##pe_fb_cols", &columns, 0.1f, 1, 64))
        {
            emitter->flipbookColumns = static_cast<uint32_t>(std::clamp(columns, 1, 64));
            gridChanged = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(Translate(customFrames ? "particles.flipbook_custom_tip" : "particles.flipbook_tip"));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(flipbookFieldWidth);
        if (value_ui::DragInt(flipbookRowsLabel, &rows, 0.1f, 1, 64))
        {
            emitter->flipbookRows = static_cast<uint32_t>(std::clamp(rows, 1, 64));
            gridChanged = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(Translate(customFrames ? "particles.flipbook_custom_tip" : "particles.flipbook_tip"));
        if (gridChanged && customFrames)
            emitter->frames.clear();
        if (customFrames && !gridChanged)
            value_ui::TextDisabled(Translate("particles.flipbook_custom_active"));
    }
    card::End(texture);

    card::Card animation;
    if (beginPart(animation, "##pe_part_animation", "particles.frame_animation", ICON_LC_PLAY))
        DrawEmitterFrameAnimation(*emitter);
    card::End(animation);
    if (discreteEdit) undo.CommitOnExit();
}

static void DrawOBBSection(EditorFrameContext& ctx, EntityID entity)
{
    // Sektion nur anzeigen wenn eine OBB-Komponente vorhanden ist.
    // Hinzufügen läuft über Rechtsklick im Inspector → "+ Komponente".
    auto* obb = ctx.world.Get<OBBComponent>(entity);
    if (!obb)
        return;

    const bool obbOpen = ComponentHeader(TranslateLabel(obb->isTrigger ? "physics.trigger_zone" : "physics.box",
                                                        "Kollision##obb_hdr").c_str(), ComponentIcon::Collider);
    if (BeginComponentContextMenu("##obb_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<OBBComponent>(ctx, entity, "physics.box");
        ImGui::Separator();
        if (ImGui::MenuItem(TranslateLabel(obb->isTrigger ? "physics.remove_trigger_zone" : "physics.remove_box",
                                           "Kollision entfernen").c_str()))
        {
            EditComponents<OBBComponent>(ctx, "history.remove_component", entity, [&] { ctx.world.Remove<OBBComponent>(entity); });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!obbOpen)
        return;
    ComponentUndoScope<OBBComponent, ObbEqual> undo(ctx, entity, "obb", "history.edit_box");

    value_ui::Checkbox(TranslateLabel("physics.box_visible", "Sichtbar (OBB anzeigen)##obb_vis").c_str(), &obb->showInEditor);
    value_ui::Checkbox("Trigger##obb_trigger", &obb->isTrigger);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(Translate("physics.trigger_tip"));

    if (!obb->isTrigger)
        DrawColliderOwnerInfo(ctx, entity, "obb");
    ImGui::Separator();

    // Vollgroesse anzeigen, intern als halfExtents speichern
    math::Vec3 size = obb->halfExtents * 2.f;
    value_ui::RowLabel(Translate("physics.box_size"));
    if (value_ui::DragFloat3("##obb_size", &size.x, 0.01f, 0.001f, 10000.f, "%.3f"))
    {
        obb->halfExtents.x = std::max(0.001f, size.x * 0.5f);
        obb->halfExtents.y = std::max(0.001f, size.y * 0.5f);
        obb->halfExtents.z = std::max(0.001f, size.z * 0.5f);
    }

    value_ui::RowLabel(Translate("physics.center_offset"));
    value_ui::DragFloat3("##obb_center", &obb->centerOffset.x, 0.01f, -10000.f, 10000.f, "%.3f");

    ImGui::Separator();
    if (ImGui::Button(TranslateLabel("physics.fit_mesh", "Aus Mesh berechnen##obb_auto").c_str()))
    {
        if (const auto* b = std::as_const(ctx.world).Get<BoundsComponent>(entity))
        {
            obb->centerOffset = b->centerLocal;
            obb->halfExtents  = b->extentsLocal;
            obb->orientation  = math::Quat::Identity();
        }
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(Translate("physics.fit_box_tip"));
}

struct InspectorDragResult { bool changed; bool labelClicked; };
static InspectorDragResult InspectorDragFloat3(const char* label, const char* id,
                                      float* v, float speed,
                                      const ImVec4* labelColor = nullptr,
                                      float vmin = 0.f, float vmax = 0.f)
{
    value_ui::InlineLabelScope rows;
    if (labelColor) ImGui::PushStyleColor(ImGuiCol_Text, *labelColor);
    value_ui::RowLabel(label);
    if (labelColor) ImGui::PopStyleColor();
    const bool labelClicked = ImGui::IsItemClicked();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(Translate("transform.change_tool"));
    ImGui::SetNextItemWidth(-FLT_MIN);
    const ImGuiSliderFlags clampFlag = (vmin < vmax) ? ImGuiSliderFlags_AlwaysClamp : ImGuiSliderFlags_None;
    return InspectorDragResult{ value_ui::DragFloat3(id, v, speed, vmin, vmax, "%.3f", clampFlag), labelClicked };
}

static bool MultiSelectionContains(EditorState& state, EntityID entity)
{
    return std::find(state.multiSelection.begin(), state.multiSelection.end(), entity) !=
           state.multiSelection.end();
}

static bool HasSelectedAncestor(EditorFrameContext& ctx, EntityID entity)
{
    const auto* parent = std::as_const(ctx.world).Get<ParentComponent>(entity);
    uint32_t depth = 0u;
    while (parent && parent->parent.IsValid() && ctx.world.IsAlive(parent->parent) && depth++ < 1024u)
    {
        if (MultiSelectionContains(ctx.state, parent->parent))
            return true;
        parent = ctx.world.Get<ParentComponent>(parent->parent);
    }
    return false;
}

static bool IsMultiTransformTarget(EditorFrameContext& ctx, EntityID entity)
{
    return entity.IsValid() && ctx.world.IsAlive(entity) && !HasSelectedAncestor(ctx, entity);
}

static bool IsHdrEnvironmentTexturePath(const std::filesystem::path& path)
{
    std::string ext = PathToUtf8(path.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return ext == ".hdr";
}

static void DrawSkyboxDropZone(EditorFrameContext& ctx)
{
    const auto& path = ctx.state.environmentTexturePath;
    const bool hasTexture = !path.empty();
    if (hasTexture)
    {
        char pathBuffer[512]{};
        std::snprintf(pathBuffer, sizeof(pathBuffer), "%s", path.c_str());
        value_ui::RowLabel("Skybox");
        value_ui::InputText("##EnvironmentTexturePath", pathBuffer, sizeof(pathBuffer), ImGuiInputTextFlags_ReadOnly);
    }

    const auto* thumbnail = GetAssetTextureThumbnail(ctx, path);
    const float aspect = thumbnail ? std::max(thumbnail->aspect, 0.01f) : 2.f;
    const float fontSize = ImGui::GetFontSize();
    const float buttonSize = ImGui::GetFrameHeight();
    const float inset = ImGui::GetStyle().FramePadding.x;
    const ImVec2 dropMin = ImGui::GetCursorScreenPos();
    const float dropWidth = std::max(1.f, ImGui::GetContentRegionAvail().x);
    const float dropHeight = hasTexture
        ? std::clamp(dropWidth / aspect, buttonSize + 2.f * inset, 16.f * fontSize)
        : 3.f * fontSize;
    const ImVec2 dropSize(dropWidth, dropHeight);
    ImGui::Dummy(dropSize);
    const ImVec2 dropMax(dropMin.x + dropSize.x, dropMin.y + dropSize.y);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float rounding = ImGui::GetStyle().FrameRounding;
    dl->AddRectFilled(dropMin, dropMax, ImGui::GetColorU32(ImGuiCol_FrameBg), rounding);
    if (thumbnail)
    {
        const float width = std::min(dropWidth, dropHeight * aspect);
        const ImVec2 padding((dropWidth - width) * 0.5f, (dropHeight - width / aspect) * 0.5f);
        dl->AddImageRounded(reinterpret_cast<ImTextureID>(thumbnail->imguiId),
                            ImVec2(dropMin.x + padding.x, dropMin.y + padding.y),
                            ImVec2(dropMax.x - padding.x, dropMax.y - padding.y),
                            ImVec2(0.f, 0.f), ImVec2(1.f, 1.f), IM_COL32_WHITE, rounding);
    }
    else
    {
        const char* text = Translate(hasTexture ? "environment.preview_unavailable" : "environment.drop_hdr");
        const ImVec2 textSize = ImGui::CalcTextSize(text);
        dl->PushClipRect(dropMin, dropMax, true);
        dl->AddText(ImVec2(dropMin.x + std::max(inset, (dropWidth - textSize.x) * 0.5f),
                           dropMin.y + (dropHeight - textSize.y) * 0.5f),
                    ImGui::GetColorU32(ImGuiCol_TextDisabled), text);
        dl->PopClipRect();
    }
    dl->AddRect(dropMin, dropMax, ImGui::GetColorU32(theme::kBorder), rounding);

    if (ImGui::BeginDragDropTarget())
    {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("KROM_ASSET_TEXTURE"))
        {
            const char* texPath = static_cast<const char*>(p->Data);
            if (texPath && texPath[0] != '\0')
            {
                const std::filesystem::path dropped = PathFromUtf8(texPath).lexically_normal();
                if (IsHdrEnvironmentTexturePath(dropped))
                {
                    ctx.state.environmentTexturePath = PathToUtf8(dropped);
                    ApplyEnvironmentFromState(ctx);
                }
            }
        }
        ImGui::EndDragDropTarget();
    }

    if (hasTexture)
    {
        const ImVec2 next = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(ImVec2(std::max(dropMin.x, dropMax.x - inset - buttonSize), dropMin.y + inset));
        ImGui::PushStyleColor(ImGuiCol_Button, theme::kPanel);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::kDanger);
        if (ImGui::Button(ICON_LC_TRASH_2 "##remove_environment_hdr", ImVec2(buttonSize, buttonSize)))
        {
            ctx.state.environmentTexturePath.clear();
            if (ctx.clearEditorEnvironment)
                ctx.clearEditorEnvironment();
        }
        ImGui::SetItemTooltip("%s", Translate("environment.remove_hdr"));
        ImGui::PopStyleColor(2);
        ImGui::SetCursorScreenPos(next);
    }
}

static void DrawEnvironmentInspector(EditorFrameContext& ctx)
{
    using AmbientSource = EditorState::AmbientSource;

    card::Card skyboxCard;
    if (card::Begin(skyboxCard, "##scene_environment", Translate("environment.title"),
                    ICON_LC_GLOBE, ComponentColor(ComponentIcon::Environment)))
    {
        DrawSkyboxDropZone(ctx);
        if (value_ui::Checkbox(TranslateLabel("environment.remove_sun", "Remove sun from lighting").c_str(),
                               &ctx.state.environmentRemoveSunFromLighting))
            ApplyEnvironmentFromState(ctx);
        ImGui::SetItemTooltip("%s", Translate("environment.remove_sun_tip"));

        value_ui::RowLabel(Translate("environment.rotation"));
        value_ui::DragFloat("##environmentRotation", &ctx.state.environmentRotationDeg, 0.5f, -180.f, 180.f, "%.1f°",
                            ImGuiSliderFlags_AlwaysClamp);
        if (ImGui::IsItemDeactivatedAfterEdit())   // bakes the lighting again: only on release
            ApplyEnvironmentFromState(ctx);
        ImGui::SetItemTooltip("%s", Translate("environment.rotation_tip"));
    }
    card::End(skyboxCard);

    card::Card lightingCard;
    if (card::Begin(lightingCard, "##scene_environment_lighting", Translate("environment.lighting"),
                    ICON_LC_LIGHTBULB, ComponentColor(ComponentIcon::Light)))
    {

        int src = static_cast<int>(ctx.state.ambientSource);
        const char* sources[] = { "Skybox", Translate("environment.gradient"), Translate("field.color") };
        if (value_ui::Segmented(TranslateLabel("environment.source", "Source").c_str(), &src, sources, IM_ARRAYSIZE(sources)))
        {
            ctx.state.ambientSource        = static_cast<AmbientSource>(src);
            ctx.state.environmentEnableIBL = (ctx.state.ambientSource == AmbientSource::Skybox);
            ApplyEnvironmentFromState(ctx);
        }

        // IBL Intensity – nur wenn Skybox-Quelle aktiv; Rebake nur beim Loslassen der Maus
        if (ctx.state.ambientSource == AmbientSource::Skybox)
        {
            float envIntensity = ctx.state.environmentIntensity;
            value_ui::RowLabel(Translate("environment.ibl_intensity"));
            value_ui::DragFloat("##iblIntensity", &envIntensity, 0.01f, 0.0f, 4.0f, "%.2f",
                             ImGuiSliderFlags_AlwaysClamp);
            ctx.state.environmentIntensity = envIntensity;   // immer State aktualisieren
            if (ImGui::IsItemDeactivatedAfterEdit())          // Rebake nur beim Loslassen
                ApplyEnvironmentFromState(ctx);
        }

        bool ambientChanged = false;

        // Farbfelder + Fallback-Intensität – nur relevant wenn IBL NICHT aktiv.
        // Bei Skybox (IBL aktiv): IBL ist das Ambient-Licht → ambientIntensity hat keine Wirkung.
        // Die IBL-Helligkeit wird ausschliesslich durch environmentIntensity (IBL Intensity, oben) gesteuert.
        if (ctx.state.ambientSource == AmbientSource::Gradient)
        {
            value_ui::RowLabel(Translate("environment.sky"));
            ambientChanged |= value_ui::ColorEdit3("##ambSky", &ctx.state.ambientColor.x,
                                                ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel);
            value_ui::RowLabel(Translate("environment.ground"));
            ambientChanged |= value_ui::ColorEdit3("##ambGnd", &ctx.state.ambientColorGround.x,
                                                ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel);

            float ambientIntensity = ctx.state.ambientIntensity;
            value_ui::RowLabel(Translate("environment.brightness"));
            if (value_ui::DragFloat("##ambientIntensity", &ambientIntensity, 0.02f, 0.0f, 10.0f, "%.2f",
                                 ImGuiSliderFlags_AlwaysClamp))
            {
                ctx.state.ambientIntensity = ambientIntensity;
                ambientChanged = true;
            }
        }
        else if (ctx.state.ambientSource == AmbientSource::Color)
        {
            value_ui::RowLabel(Translate("field.color"));
            ambientChanged |= value_ui::ColorEdit3("##ambColor", &ctx.state.ambientColor.x,
                                                ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel);

            float ambientIntensity = ctx.state.ambientIntensity;
            value_ui::RowLabel(Translate("environment.brightness"));
            if (value_ui::DragFloat("##ambientIntensity", &ambientIntensity, 0.02f, 0.0f, 10.0f, "%.2f",
                                 ImGuiSliderFlags_AlwaysClamp))
            {
                ctx.state.ambientIntensity = ambientIntensity;
                ambientChanged = true;
            }
        }
        // AmbientSource::Skybox → IBL aktiv: kein Fallback-Slider.
        // Helligkeit wird ausschliesslich durch IBL Intensity (oben) gesteuert.

        if (ambientChanged && ctx.setEditorAmbientLight)
        {
            // Gradient: Durchschnitt aus Sky und Ground als Näherung
            const math::Vec3 effectiveColor =
                (ctx.state.ambientSource == AmbientSource::Gradient)
                ? math::Vec3{
                    (ctx.state.ambientColor.x + ctx.state.ambientColorGround.x) * 0.5f,
                    (ctx.state.ambientColor.y + ctx.state.ambientColorGround.y) * 0.5f,
                    (ctx.state.ambientColor.z + ctx.state.ambientColorGround.z) * 0.5f }
                : ctx.state.ambientColor;
            ctx.setEditorAmbientLight(effectiveColor, ctx.state.ambientIntensity);
        }
    }

    card::End(lightingCard);

    // Exposure of the scene: fixed, or measured on the GPU (auto-exposure) with the
    // EV field as correction. The tonemap operator and the other render options
    // are project settings (Project Settings > Rendering).
    card::Card tonemapCard;
    if (card::Begin(tonemapCard, "##scene_tonemapping", Translate("tonemap.title"),
                    ICON_LC_SUN, ComponentColor(ComponentIcon::Environment)))
    {
        using namespace renderer::addons::forward;
        TonemapSettings& tonemap = ctx.state.tonemap;


        // Order of the list = ExposureMode ids.
        const char* modeNames[] = { Translate("exposure.mode_fixed"), Translate("exposure.mode_auto") };
        int mode = tonemap.exposureMode == ExposureMode::Auto ? 1 : 0;
        if (value_ui::Segmented(TranslateLabel("exposure.mode", "Mode").c_str(), &mode, modeNames, 2))
            tonemap.exposureMode = mode == 1 ? ExposureMode::Auto : ExposureMode::Fixed;
        ImGui::SetItemTooltip("%s", Translate("exposure.mode_tooltip"));
        const bool automatic = tonemap.exposureMode == ExposureMode::Auto;

        value_ui::RowLabel(Translate(automatic ? "exposure.correction" : "tonemap.exposure"));
        value_ui::DragFloat("##tonemapExposureEv", &tonemap.exposureEv, 0.05f,
                            kMinExposureEv, kMaxExposureEv, "%+.2f EV", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("%s", Translate(automatic ? "exposure.correction_tooltip" : "tonemap.exposure_tooltip"));

        if (automatic)
        {
            AutoExposureSettings& ae = tonemap.autoExposure;
            value_ui::RowLabel(Translate("exposure.min_ev"));
            if (value_ui::DragFloat("##autoExposureMinEv", &ae.minEv, 0.05f, kMinExposureEv, kMaxExposureEv,
                                    "%+.2f EV", ImGuiSliderFlags_AlwaysClamp))
                ae.maxEv = std::max(ae.maxEv, ae.minEv);
            ImGui::SetItemTooltip("%s", Translate("exposure.limits_tooltip"));
            value_ui::RowLabel(Translate("exposure.max_ev"));
            if (value_ui::DragFloat("##autoExposureMaxEv", &ae.maxEv, 0.05f, kMinExposureEv, kMaxExposureEv,
                                    "%+.2f EV", ImGuiSliderFlags_AlwaysClamp))
                ae.minEv = std::min(ae.minEv, ae.maxEv);
            ImGui::SetItemTooltip("%s", Translate("exposure.limits_tooltip"));
            value_ui::RowLabel(Translate("exposure.to_bright"));
            value_ui::DragFloat("##autoExposureToBright", &ae.toBrightSpeed, 0.05f, kMinAutoExposureSpeed,
                                kMaxAutoExposureSpeed, "%.2f EV/s", ImGuiSliderFlags_AlwaysClamp);
            ImGui::SetItemTooltip("%s", Translate("exposure.to_bright_tooltip"));
            value_ui::RowLabel(Translate("exposure.to_dark"));
            value_ui::DragFloat("##autoExposureToDark", &ae.toDarkSpeed, 0.05f, kMinAutoExposureSpeed,
                                kMaxAutoExposureSpeed, "%.2f EV/s", ImGuiSliderFlags_AlwaysClamp);
            ImGui::SetItemTooltip("%s", Translate("exposure.to_dark_tooltip"));

            // Editor only, not saved with the scene.
            value_ui::Checkbox(TranslateLabel("exposure.freeze", "Freeze exposure").c_str(), &tonemap.freezeAutoExposure);
            ImGui::SetItemTooltip("%s", Translate("exposure.freeze_tooltip"));

            value_ui::RowLabel(Translate("exposure.current"));
            if (ctx.autoExposureStatus && ctx.autoExposureStatus->valid.load(std::memory_order_relaxed))
                ImGui::Text("%+.2f EV", ctx.autoExposureStatus->currentEv.load(std::memory_order_relaxed));
            else
                ImGui::TextDisabled("%s", Translate("exposure.current_none"));
        }
    }
    card::End(tonemapCard);

    // Colour grading of the scene (tonemap pass, ForwardColorGrading.hpp). Saved
    // with the scene like the exposure; neutral values are not written.
    card::Card gradingCard;
    if (card::Begin(gradingCard, "##scene_color_grading", Translate("grading.title"),
                    ICON_LC_PALETTE, ComponentColor(ComponentIcon::Environment)))
    {
        using namespace renderer::addons::forward;
        ColorGradingSettings& g = ctx.state.tonemap.grading;


        // AgX looks belong to the AgX operator (Project Settings > Rendering).
        const bool agx = ctx.state.tonemap.op == TonemapOperator::AgX;
        const char* lookNames[kAgxLookCount] = {
            Translate("grading.look_none"), Translate("grading.look_punchy"), Translate("grading.look_golden"),
            Translate("grading.look_high_contrast"), Translate("grading.look_low_contrast") };
        int look = static_cast<int>(g.look);
        value_ui::RowLabel(Translate("grading.look"));
        if (!agx) ImGui::BeginDisabled();
        if (value_ui::Combo("##gradingLook", &look, lookNames, static_cast<int>(kAgxLookCount)))
            g.look = static_cast<AgxLook>(look);
        if (!agx) ImGui::EndDisabled();
        ImGui::SetItemTooltip("%s", Translate(agx ? "grading.look_tip" : "grading.look_needs_agx"));

        value_ui::RowLabel(Translate("grading.temperature"));
        value_ui::SliderFloat("##gradingTemperature", &g.temperature, -100.f, 100.f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("%s", Translate("grading.temperature_tip"));
        value_ui::RowLabel(Translate("grading.tint"));
        value_ui::SliderFloat("##gradingTint", &g.tint, -100.f, 100.f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("%s", Translate("grading.tint_tip"));
        value_ui::RowLabel(Translate("grading.color_filter"));
        value_ui::ColorEdit3("##gradingFilter", g.colorFilter.data(),
                             ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel);
        ImGui::SetItemTooltip("%s", Translate("grading.color_filter_tip"));
        value_ui::RowLabel(Translate("grading.hue_shift"));
        value_ui::SliderFloat("##gradingHue", &g.hueShift, -180.f, 180.f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("%s", Translate("grading.hue_shift_tip"));
        value_ui::RowLabel(Translate("grading.contrast"));
        value_ui::SliderFloat("##gradingContrast", &g.contrast, 0.f, 2.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("%s", Translate("grading.contrast_tip"));
        value_ui::RowLabel(Translate("grading.saturation"));
        value_ui::SliderFloat("##gradingSaturation", &g.saturation, 0.f, 2.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("%s", Translate("grading.saturation_tip"));

        if (ImGui::TreeNodeEx(Translate("grading.advanced"), ImGuiTreeNodeFlags_SpanAvailWidth))
        {
            const auto wheelRow = [](const char* label, const char* tip, const char* id, ColorGradingWheel& wheel)
            {
                ImGui::PushID(id);
                value_ui::RowLabel(label);
                value_ui::ColorEdit3("##color", wheel.color.data(),
                                     ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel);
                ImGui::SetItemTooltip("%s", tip);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(-1.f);
                ImGui::DragFloat("##value", &wheel.value, 2.f / 300.f, -1.f, 1.f, "%+.2f", ImGuiSliderFlags_AlwaysClamp);
                ImGui::SetItemTooltip("%s", tip);
                ImGui::PopID();
            };
            wheelRow(Translate("grading.lift"), Translate("grading.lift_tip"), "lift", g.lift);
            wheelRow(Translate("grading.gamma"), Translate("grading.gamma_tip"), "gamma", g.gamma);
            wheelRow(Translate("grading.gain"), Translate("grading.gain_tip"), "gain", g.gain);
            ImGui::TreePop();
        }

        const bool neutral = g.IsNeutral();
        if (neutral) ImGui::BeginDisabled();
        if (EditorSectionButton(Translate("grading.reset"), -1.f))
            g = ColorGradingSettings{};
        if (neutral) ImGui::EndDisabled();
    }
    card::End(gradingCard);

    // Reflection probes add-on: bake passes (saved with the scene) and baking.
    card::Card probeCard;
    if (card::Begin(probeCard, "##scene_reflection_probes", Translate("probe.scene_title"),
                    ICON_LC_SPARKLES, ComponentColor(ComponentIcon::Environment)))
    {

        int passes = ctx.state.probeBakePasses >= 2u ? 1 : 0;
        const char* passNames[] = { Translate("probe.passes_one"), Translate("probe.passes_two") };
        if (value_ui::Combo(TranslateLabel("probe.passes", "Bake passes").c_str(), &passes, passNames, 2))
            ctx.state.probeBakePasses = passes == 1 ? 2u : 1u;
        ImGui::SetItemTooltip("%s", Translate("probe.passes_tip"));
        const bool canBakeAll = static_cast<bool>(ctx.bakeAllReflectionProbes);
        if (!canBakeAll) ImGui::BeginDisabled();
        if (EditorSectionButton(TranslateLabel("probe.bake_all", "Bake all probes").c_str(), -1.f))
        {
            std::vector<EditorComponentTarget> targets;
            ctx.world.View<ReflectionProbeComponent>([&](EntityID entity, const ReflectionProbeComponent& probe) {
                if (!probe.bakeLocked)
                    targets.push_back({entity, ComponentTypeID<ReflectionProbeComponent>::Get()});
            });
            EditComponents(ctx, "history.probe_bake", targets, ctx.bakeAllReflectionProbes);
        }
        if (!canBakeAll) ImGui::EndDisabled();
        ImGui::SetItemTooltip("%s", Translate("probe.bake_all_tip"));
    }
    card::End(probeCard);

    if (!ctx.lastFileMessage.empty())
    {
        ImGui::Separator();
        ImGui::TextWrapped("%s", ctx.lastFileMessage.c_str());
    }
}

} // namespace

namespace detail {

namespace {
// Single file: the browser's move payload. Several files: one path per line.
constexpr const char* kScriptFilesPayload = "KROM_SCRIPT_FILES";

bool IsCppScriptFile(const std::filesystem::path& path)
{
    const std::string ext = PathToUtf8(path.extension());
    return ext == ".hpp" || ext == ".h" || ext == ".cpp" || ext == ".cxx";
}
} // namespace

bool IsScriptFileDragActive()
{
    const ImGuiPayload* active = ImGui::GetDragDropPayload();
    if (!active || !active->Data)
        return false;
    if (active->IsDataType(kScriptFilesPayload))
        return true;
    return active->IsDataType("KROM_MOVE_FILE") &&
           IsCppScriptFile(PathFromUtf8(static_cast<const char*>(active->Data)));
}

bool AcceptScriptFileDrop(EditorFrameContext& ctx, EntityID entity)
{
    if (!IsScriptFileDragActive())
        return false;
    const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kScriptFilesPayload);
    if (!payload)
        payload = ImGui::AcceptDragDropPayload("KROM_MOVE_FILE");
    if (!payload || !payload->Data)
        return false;

    // Header and source of one script may both be in the selection: add each class once.
    std::vector<std::string> classNames;
    std::istringstream lines(std::string(static_cast<const char*>(payload->Data)));
    for (std::string line; std::getline(lines, line);)
    {
        if (line.empty())
            continue;
        for (std::string& name : FindCppScriptClassNamesInFile(ctx, PathFromUtf8(line)))
        {
            if (std::find(classNames.begin(), classNames.end(), name) == classNames.end())
                classNames.push_back(std::move(name));
        }
    }

    if (classNames.empty())
    {
        ctx.lastFileMessage = Translate("script.drop_no_class");
        return true;
    }
    for (const std::string& name : classNames)
        AddScriptClassToEntity(ctx, entity, name);
    return true;
}

namespace {
constexpr const char* kUiLayoutPayload = "KROM_ASSET_UI";
constexpr const char* kAudioPayload = "KROM_ASSET_AUDIO";

template<typename T>
bool AcceptAssetAsComponent(EditorFrameContext& ctx, std::span<const EntityID> targets, const char* payloadType,
                            const char* editLabel, std::string T::* file)
{
    const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(payloadType);
    const char* path = payload ? static_cast<const char*>(payload->Data) : nullptr;
    if (!path || path[0] == '\0')
        return false;
    const std::string value = PathToGenericUtf8(PathFromUtf8(path).lexically_normal());
    const bool opened = targets.size() > 1 && BeginEditorTransaction(ctx, "history.add_component");
    for (const EntityID entity : targets)
    {
        // Folders have no transform and take no components.
        if (!ctx.world.IsAlive(entity) || ctx.world.Has<FolderComponent>(entity))
            continue;
        const bool present = ctx.world.Has<T>(entity);
        EditComponents<T>(ctx, present ? editLabel : "history.add_component", entity, [&] {
            if (!present)
                ctx.world.Add<T>(entity, T{});
            ctx.world.Get<T>(entity)->*file = value;
        });
    }
    if (opened)
        CommitEditorTransaction(ctx);
    return true;
}
} // namespace

bool IsComponentAssetDragActive()
{
    const ImGuiPayload* active = ImGui::GetDragDropPayload();
    return active && (active->IsDataType(kUiLayoutPayload) || active->IsDataType(kAudioPayload));
}

bool AcceptComponentAssetDrop(EditorFrameContext& ctx, std::span<const EntityID> targets)
{
    if (ctx.state.prefabModeReadOnly)
        return false;
    return AcceptAssetAsComponent<UiLayoutComponent>(ctx, targets, kUiLayoutPayload, "history.edit_ui_layout",
                                                     &UiLayoutComponent::layoutPath) ||
           AcceptAssetAsComponent<AudioSourceComponent>(ctx, targets, kAudioPayload, "history.edit_audio_source",
                                                        &AudioSourceComponent::clipPath);
}

// ── Physik (Rigidbody) ───────────────────────────────────────────────────────
// Regel wie im Physics-Addon: der oberste Rigidbody einer Hierarchie besitzt
// alle Collider darunter; Collider ohne Rigidbody sind statische Hindernisse.

EntityID FindRigidBodyAncestor(const ecs::World& world, EntityID entity)
{
    EntityID found = NULL_ENTITY;
    EntityID cursor = entity;
    for (uint32_t depth = 0u; cursor.IsValid() && depth < 1024u; ++depth)
    {
        const auto* parent = std::as_const(world).Get<ParentComponent>(cursor);
        if (!parent || !world.IsAlive(parent->parent))
            break;
        cursor = parent->parent;
        if (world.Has<RigidBodyComponent>(cursor))
            found = cursor;
    }
    return found;   // oberster Rigidbody oberhalb von entity
}

void ApplyEnvironmentFromState(EditorFrameContext& ctx)
{
    if (ctx.state.environmentTexturePath.empty() || !ctx.setEditorEnvironment)
        return;

    if (ctx.setEditorEnvironment(ctx.state.environmentTexturePath,
                                 ctx.state.environmentIntensity,
                                 ctx.state.environmentEnableIBL,
                                 ctx.state.environmentRemoveSunFromLighting,
                                 ctx.state.environmentRotationDeg))
    {
        ctx.lastFileMessage = Translate("environment.updated");
    }
    else
    {
        ctx.lastFileMessage = Translate("environment.load_failed");
    }
}

void DrawSceneSettingsPanel(EditorFrameContext& ctx)
{
    const auto inspectorLabel = TranslateLabel("panel.inspector", "Inspector##editor");
    const auto* settings = ImGui::FindWindowSettingsByID(ImHashStr(inspectorLabel.c_str()));
    // Layouts saved before this panel existed can use the Inspector's dock.
    if (settings && settings->DockId && ImGui::DockBuilderGetNode(settings->DockId))
        ImGui::SetNextWindowDockID(settings->DockId,
            ctx.dockSceneSettingsWithInspector ? ImGuiCond_Always : ImGuiCond_FirstUseEver);
    ctx.dockSceneSettingsWithInspector = false;

    SolidEditorPanelStyleScope solidPanelStyle;
    if (ctx.focusSceneSettingsPanel)
    {
        ImGui::SetNextWindowFocus();
        ctx.focusSceneSettingsPanel = false;
    }
    const std::string sceneTitle = TranslateLabel("panel.scene", "Scene##editor");
    KeepNextWindowInMainViewport(sceneTitle);
    if (ImGui::Begin(sceneTitle.c_str(), &ctx.sceneSettingsPanelVisible,
        kAlignedPanelFlags | ImGuiWindowFlags_NoFocusOnAppearing))
    {
        if (!ctx.inspectorPanelVisible)
            ctx.inspectorPanelWidth = ImGui::GetWindowWidth();
        value_ui::GridScope grid;   // same grid as the inspector
        DrawEnvironmentInspector(ctx);
    }
    ImGui::End();
}

// Draws the component cards of one entity. shown (21 entries, indexed like the
// drawers) limits which sections appear; null draws all of them.
// Components of addons this build lacks (UnknownComponentsComponent): what is
// kept, that saving keeps it, and how to drop it.
static void DrawKeptComponentsSection(EditorFrameContext& ctx, EntityID entity)
{
    const auto* kept = std::as_const(ctx.world).Get<UnknownComponentsComponent>(entity);
    if (!kept || kept->entries.empty())
        return;
    const bool open = ComponentHeaderBar(TranslateLabel("component.kept", "Nicht geladene Addons##kept_hdr").c_str(),
                                         ICON_LC_PACKAGE, ImGui::GetColorU32(theme::kWarning), true, 0);
    if (BeginComponentContextMenu("##kept_hdr_ctx"))
    {
        if (ImGui::MenuItem(TranslateLabel("kept.remove", "Aufbewahrte Daten entfernen").c_str()))
        {
            EditComponents<UnknownComponentsComponent>(ctx, "history.remove_component", entity,
                [&] { ctx.world.Remove<UnknownComponentsComponent>(entity); });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;
    value_ui::RowLabel(Translate("kept.status"), nullptr, false);
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, theme::kWarning);
    ImGui::TextUnformatted(Translate("kept.state_missing"));
    ImGui::PopStyleColor();
    ImGui::SetItemTooltip("%s", Translate("kept.help"));
    for (const UnknownComponentEntry& entry : kept->entries)
    {
        value_ui::RowLabel(Translate("kept.component"), nullptr, false);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(entry.type.c_str());
    }
    value_ui::TextDisabled(Translate("kept.help"));
}

// Sections of editor extensions and kept components, below the built-in ones.
// They take part in neither reordering nor multi-selection editing.
static void DrawExtensionSections(EditorFrameContext& ctx, EntityID selected)
{
    value_ui::GridScope grid;
    int section = 1000;   // outside the built-in order: reordering ignores it
    const auto drawOne = [&](const auto& draw) {
        currentInspectorSection = section++;
        sectionHeaderDrawn = false;
        ImGui::Indent(kSectionInset);
        draw();
        ImGui::Unindent(kSectionInset);
        if (sectionHeaderDrawn)
            ImGui::Dummy(ImVec2(0.f, 2.f));
    };
    for (const auto& extension : EditorExtensions())
    {
        ImGui::PushID(extension->Name());
        drawOne([&] { extension->DrawInspectorSections(ctx, selected); });
        ImGui::PopID();
    }
    drawOne([&] { DrawKeptComponentsSection(ctx, selected); });
}

static void DrawComponentSections(EditorFrameContext& ctx, EntityID selected, const bool* shown = nullptr)
{
    const bool isCamera = ctx.world.Has<CameraComponent>(selected);
    const auto* activeComp = std::as_const(ctx.world).Get<ActiveComponent>(selected);
    const bool isInactive = !isCamera && activeComp && !activeComp->active;
    if (isInactive) ImGui::BeginDisabled();

    using SectionDrawer = void (*)(EditorFrameContext&, EntityID);
    static constexpr std::array<SectionDrawer, 21> drawers = {
        DrawTransformSection, DrawCameraSection, DrawLightSection, DrawMeshSection,
        DrawMaterialSlotsSection, DrawRigidBodySection, DrawColliderSection,
        DrawOBBSection, DrawCharacterControllerSection,
        DrawAudioSourceSection, DrawAudioListenerSection, DrawParticleEmitterRows,
        DrawMaterialSection, DrawScriptSection, DrawAnimatorSection, DrawReflectionProbeSection,
        DrawPostProcessVolumeSection, DrawAimConstraintSection, DrawTwoBoneIkSection, DrawFootPlacementSection,
        DrawUiLayoutSection
    };
    static std::array<int, 21> order = {0, 1, 2, 15, 16, 3, 4, 5, 12, 14, 17, 18, 19, 6, 7, 8, 9, 10, 11, 20, 13};
    // Flat layout: every component is a header bar across the full width and
    // its fields below as rows divided by faint lines. Rows are more compact
    // than elsewhere in the editor and drag values are left-aligned.
    {
        value_ui::GridScope grid;
        for (int section : order)
        {
            if (shown && !shown[section])
                continue;
            currentInspectorSection = section;
            sectionHeaderDrawn = false;
            ImGui::Indent(kSectionInset);
            drawers[section](ctx, selected);
            ImGui::Unindent(kSectionInset);
            if (sectionHeaderDrawn)
                ImGui::Dummy(ImVec2(0.f, 2.f));
        }
    }
    if (!shown)
        DrawExtensionSections(ctx, selected);
    currentInspectorSection = -1;
    // Erst nach dem Zeichnen umordnen, damit keine Sektion doppelt erscheint.
    if (movedInspectorSection >= 0 && targetInspectorSection >= 0 &&
        movedInspectorSection != targetInspectorSection)
    {
        const auto source = std::find(order.begin(), order.end(), movedInspectorSection);
        const auto target = std::find(order.begin(), order.end(), targetInspectorSection);
        if (source != order.end() && target != order.end())
        {
            const auto destination = target + (insertInspectorSectionAfter ? 1 : 0);
            if (source < destination)
                std::rotate(source, source + 1, destination);
            else if (destination < source)
                std::rotate(destination, source, source + 1);
        }
    }
    movedInspectorSection = targetInspectorSection = -1;

    if (isInactive) ImGui::EndDisabled();
}

// Runs add on every target that lacks the component; with several targets all
// additions form one undo step.
static void AddComponentToTargets(EditorFrameContext& ctx, std::span<const EntityID> targets, const char* label,
                                  const std::function<bool(EntityID)>& lacks,
                                  const std::function<void(EntityID)>& add)
{
    const bool opened = targets.size() > 1 && BeginEditorTransaction(ctx, label);
    for (const EntityID entity : targets)
        if (ctx.world.IsAlive(entity) && lacks(entity))
            add(entity);
    if (opened)
        CommitEditorTransaction(ctx);
}

template<typename T>
static bool AllTargetsHave(EditorFrameContext& ctx, std::span<const EntityID> targets)
{
    return std::all_of(targets.begin(), targets.end(), [&](EntityID e) { return ctx.world.Has<T>(e); });
}

// What the "Add component" menu does for one entity, one undo step each.
// Shared with AddEditorComponent (MCP), so both create the same defaults.
static void AddMeshComponentTo(EditorFrameContext& ctx, EntityID e)
{
    // Empty component; the model is dropped onto the Mesh section afterwards.
    EditComponents<MeshComponent, BoundsComponent>(ctx, "history.add_component", e, [&] {
        ctx.world.Add<MeshComponent>(e, MeshComponent{});
        if (!ctx.world.Has<BoundsComponent>(e))
            ctx.world.Add<BoundsComponent>(e);
    });
}

static void AddAnimatorTo(EditorFrameContext& ctx, EntityID e)
{
    EditComponents<AnimationPlayerComponent>(ctx, "history.add_component", e, [&] {
        AnimationPlayerComponent player;
        player.playing = true;
        player.looping = true;
        ctx.world.Add<AnimationPlayerComponent>(e, player);
    });
}

// Starts with the nearest bone turning alone; the rest is ticked in the card.
static void AddAimConstraintTo(EditorFrameContext& ctx, EntityID e)
{
    EditComponents<AimConstraintComponent>(ctx, "history.add_component", e, [&] {
        AimConstraintComponent aim;
        const auto chain = ::engine::addons::animation::ListAimChainBones(ctx.world, ctx.registry, e);
        if (!chain.empty())
            aim.bones.push_back({chain.front(), 1.f});
        ctx.world.Add<AimConstraintComponent>(e, aim);
    });
}

// Starts with the two joints above the object's bone; target and pole are set in the card.
static void AddTwoBoneIkTo(EditorFrameContext& ctx, EntityID e)
{
    EditComponents<TwoBoneIkComponent>(ctx, "history.add_component", e,
                                       [&] { ctx.world.Add<TwoBoneIkComponent>(e, TwoBoneIkComponent{}); });
}

// Starts with pelvis and feet found by name, as Auto Fill in the card does.
static void AddFootPlacementTo(EditorFrameContext& ctx, EntityID e)
{
    EditComponents<FootPlacementComponent>(ctx, "history.add_component", e, [&] {
        FootPlacementComponent placement;
        namespace anim = ::engine::addons::animation;
        if (const EntityID animator = anim::FindAimAnimator(ctx.world, e); animator.IsValid())
            if (const auto* skeleton = anim::FindAnimatorSkeleton(ctx.world, ctx.registry, animator))
                (void)anim::AutoFillFootPlacement(*skeleton, placement);
        ctx.world.Add<FootPlacementComponent>(e, std::move(placement));
    });
}

static void AddTriggerZoneTo(EditorFrameContext& ctx, EntityID e)
{
    // Trigger zone (OBB with isTrigger), also without a mesh.
    OBBComponent fresh;
    fresh.isTrigger = true;
    fresh.showInEditor = true;
    if (const auto* b = std::as_const(ctx.world).Get<BoundsComponent>(e))
    {
        fresh.centerOffset = b->centerLocal;
        fresh.halfExtents  = b->extentsLocal;
    }
    EditComponents<OBBComponent>(ctx, "history.add_component", e, [&] { ctx.world.Add<OBBComponent>(e, fresh); });
}

static void AddCharacterControllerTo(EditorFrameContext& ctx, EntityID e)
{
    // Capsule around the mesh bounds, origin at the feet.
    CharacterControllerComponent fresh;
    if (const auto* bounds = std::as_const(ctx.world).Get<BoundsComponent>(e))
    {
        const math::Vec3 ext = bounds->extentsLocal;
        fresh.radius = std::max(0.05f, std::max(ext.x, ext.z));
        fresh.height = std::max(fresh.radius * 2.f, ext.y * 2.f);
    }
    EditComponents<CharacterControllerComponent>(ctx, "history.add_component", e,
        [&] { ctx.world.Add<CharacterControllerComponent>(e, fresh); });
}

template<typename T>
static void AddDefaultComponentTo(EditorFrameContext& ctx, EntityID e)
{
    EditComponents<T>(ctx, "history.add_component", e, [&] { ctx.world.Add<T>(e, T{}); });
}

static void AddReflectionProbeTo(EditorFrameContext& ctx, EntityID e)
{
    EditComponents<ReflectionProbeComponent>(ctx, "history.add_component", e, [&] {
        ReflectionProbeComponent fresh;
        fresh.probeId = engine::addons::probes::GenerateProbeId();
        ctx.world.Add<ReflectionProbeComponent>(e, fresh);
    });
}

static void AddRigidBodyTo(EditorFrameContext& ctx, EntityID e)
{
    // Adds a box collider from the mesh bounds when the object has none yet.
    EditComponents<ColliderComponent, RigidBodyComponent>(ctx, "history.add_rigidbody", e, [&] {
        uint32_t childColliders = 0u;
        CountChildColliders(ctx.world, e, childColliders);
        if (!HasPhysicsCollider(ctx.world, e) && childColliders == 0u)
        {
            const ColliderShape box = MakeFittedColliderShape(ColliderShapeType::Box,
                                                              ctx.world.Get<BoundsComponent>(e));
            if (auto* collider = ctx.world.Get<ColliderComponent>(e))
            {
                collider->shapes.push_back(box);
            }
            else
            {
                ColliderComponent fresh;
                fresh.shapes.push_back(box);
                ctx.world.Add<ColliderComponent>(e, std::move(fresh));
            }
            ctx.state.colliderEditShape = 0;
        }
        ctx.world.Add<RigidBodyComponent>(e, RigidBodyComponent{});
    });
}

static void AddDefaultMaterialTo(EditorFrameContext& ctx, EntityID e)
{
    EditComponents<MaterialComponent>(ctx, "history.assign_material", e, [&] { AssignDefaultMaterialToEntity(ctx, e); });
}

// "Add component" popup (right click or "+" button) for one or several entities.
static void DrawAddComponentPopup(EditorFrameContext& ctx, std::span<const EntityID> targets)
{
    if (targets.empty() || !ImGui::BeginPopup("AddComponentPopup##inspector"))
        return;
    value_ui::TextDisabled(Translate("inspector.add_component_title"));
    ImGui::Separator();
    if (targets.size() == 1)
    {
        DrawPasteComponentAsNewItem(ctx, targets[0]);
        DrawPasteScriptAsNewItem(ctx, targets[0]);
    }
    const char* addLabel = "history.add_component";

    // Mesh: empty component; the model is dropped onto the Mesh section afterwards.
    const bool hasMeshComponent = AllTargetsHave<MeshComponent>(ctx, targets);
    if (hasMeshComponent) ImGui::BeginDisabled();
    if (ImGui::MenuItem("Mesh"))
        AddComponentToTargets(ctx, targets, addLabel,
            [&](EntityID e) { return !ctx.world.Has<MeshComponent>(e); },
            [&](EntityID e) { AddMeshComponentTo(ctx, e); });
    if (hasMeshComponent) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", Translate(hasMeshComponent ? "mesh.exists" : "mesh.add_tip"));

    const bool hasAnimator = AllTargetsHave<AnimationPlayerComponent>(ctx, targets);
    if (hasAnimator) ImGui::BeginDisabled();
    if (ImGui::MenuItem(TranslateLabel("component.animator", "Animator##animator_hdr").c_str()))
        AddComponentToTargets(ctx, targets, addLabel,
            [&](EntityID e) { return !ctx.world.Has<AnimationPlayerComponent>(e); },
            [&](EntityID e) { AddAnimatorTo(ctx, e); });
    if (hasAnimator) ImGui::EndDisabled();

    const bool hasAim = AllTargetsHave<AimConstraintComponent>(ctx, targets);
    if (hasAim) ImGui::BeginDisabled();
    if (ImGui::MenuItem(TranslateLabel("component.aim_constraint", "Aim Constraint##aim_hdr").c_str()))
        AddComponentToTargets(ctx, targets, addLabel,
            [&](EntityID e) { return !ctx.world.Has<AimConstraintComponent>(e); },
            [&](EntityID e) { AddAimConstraintTo(ctx, e); });
    if (hasAim) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", Translate("aim.help"));

    const bool hasIk = AllTargetsHave<TwoBoneIkComponent>(ctx, targets);
    if (hasIk) ImGui::BeginDisabled();
    if (ImGui::MenuItem(TranslateLabel("component.two_bone_ik", "Two-Bone IK##ik_hdr").c_str()))
        AddComponentToTargets(ctx, targets, addLabel,
            [&](EntityID e) { return !ctx.world.Has<TwoBoneIkComponent>(e); },
            [&](EntityID e) { AddTwoBoneIkTo(ctx, e); });
    if (hasIk) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", Translate("ik.help"));

    const bool hasFootPlacement = AllTargetsHave<FootPlacementComponent>(ctx, targets);
    if (hasFootPlacement) ImGui::BeginDisabled();
    if (ImGui::MenuItem(TranslateLabel("component.foot_placement", "Foot Placement##foot_hdr").c_str()))
        AddComponentToTargets(ctx, targets, addLabel,
            [&](EntityID e) { return !ctx.world.Has<FootPlacementComponent>(e); },
            [&](EntityID e) { AddFootPlacementTo(ctx, e); });
    if (hasFootPlacement) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", Translate("foot.help"));

    auto hasMaterialAsset = [&](EntityID e) {
        const auto* mc = std::as_const(ctx.world).Get<MaterialComponent>(e);
        return mc && !mc->materialAssetPath.empty();
    };
    const bool hasMaterial = std::all_of(targets.begin(), targets.end(), hasMaterialAsset);

    // Kollision: Formen (Box/Kugel/Kapsel, beliebig viele) an den Mesh-Bounds.
    if (ImGui::BeginMenu(TranslateLabel("component.collider", "add_collider_menu").c_str()))
    {
        ColliderShapeType type = ColliderShapeType::Box;
        if (ColliderShapeTypeMenuItems(type))
            AddComponentToTargets(ctx, targets, "history.add_collider_shape",
                [](EntityID) { return true; },
                [&](EntityID e) { AddColliderShape(ctx, e, type); });
        ImGui::EndMenu();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate(AllTargetsHave<ColliderComponent>(ctx, targets)
                                              ? "collider.menu_add_tip" : "collider.menu_tip"));

    // Trigger-Zone (OBB mit isTrigger) — auch ohne Mesh.
    const bool hasOBB = AllTargetsHave<OBBComponent>(ctx, targets);
    if (hasOBB) ImGui::BeginDisabled();
    if (ImGui::MenuItem(TranslateLabel("physics.trigger_zone", "add_trigger_zone").c_str()))
        AddComponentToTargets(ctx, targets, addLabel,
            [&](EntityID e) { return !ctx.world.Has<OBBComponent>(e); },
            [&](EntityID e) { AddTriggerZoneTo(ctx, e); });
    if (hasOBB) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", Translate(hasOBB ? "physics.trigger_zone_exists" : "physics.trigger_zone_tip"));

    // Spielfigur — Kapsel um die Mesh-Bounds, Ursprung an den Fuessen.
    const bool hasCharacter = AllTargetsHave<CharacterControllerComponent>(ctx, targets);
    if (hasCharacter) ImGui::BeginDisabled();
    if (ImGui::MenuItem(TranslateLabel("component.character", "Spielfigur (Character Controller)").c_str()))
        AddComponentToTargets(ctx, targets, addLabel,
            [&](EntityID e) { return !ctx.world.Has<CharacterControllerComponent>(e); },
            [&](EntityID e) { AddCharacterControllerTo(ctx, e); });
    if (hasCharacter) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(hasCharacter ? Translate("physics.character_exists")
                                       : Translate("physics.character_help"));

    // Audio
    ImGui::Separator();
    const bool hasAudioSource = AllTargetsHave<AudioSourceComponent>(ctx, targets);
    if (hasAudioSource) ImGui::BeginDisabled();
    if (ImGui::MenuItem(TranslateLabel("component.audio_source", "Audio-Quelle").c_str()))
        AddComponentToTargets(ctx, targets, addLabel,
            [&](EntityID e) { return !ctx.world.Has<AudioSourceComponent>(e); },
            [&](EntityID e) { AddDefaultComponentTo<AudioSourceComponent>(ctx, e); });
    if (hasAudioSource) ImGui::EndDisabled();
    const bool hasAudioListener = AllTargetsHave<AudioListenerComponent>(ctx, targets);
    if (hasAudioListener) ImGui::BeginDisabled();
    if (ImGui::MenuItem(TranslateLabel("component.audio_listener", "Audio-Listener").c_str()))
        AddComponentToTargets(ctx, targets, addLabel,
            [&](EntityID e) { return !ctx.world.Has<AudioListenerComponent>(e); },
            [&](EntityID e) { AddDefaultComponentTo<AudioListenerComponent>(ctx, e); });
    if (hasAudioListener) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(Translate("audio.listener_tip"));
    ImGui::Separator();

    // Effekte
    const bool hasEmitter = AllTargetsHave<ParticleEmitterComponent>(ctx, targets);
    if (hasEmitter) ImGui::BeginDisabled();
    if (ImGui::MenuItem(TranslateLabel("component.particles", "Partikel-Emitter").c_str()))
        AddComponentToTargets(ctx, targets, addLabel,
            [&](EntityID e) { return !ctx.world.Has<ParticleEmitterComponent>(e); },
            [&](EntityID e) { AddDefaultComponentTo<ParticleEmitterComponent>(ctx, e); });
    if (hasEmitter) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(hasEmitter ? Translate("particles.exists")
                                     : Translate("particles.help"));
    const bool hasProbe = AllTargetsHave<ReflectionProbeComponent>(ctx, targets);
    if (hasProbe) ImGui::BeginDisabled();
    if (ImGui::MenuItem(TranslateLabel("component.reflection_probe", "Reflection Probe").c_str()))
        AddComponentToTargets(ctx, targets, addLabel,
            [&](EntityID e) { return !ctx.world.Has<ReflectionProbeComponent>(e); },
            [&](EntityID e) { AddReflectionProbeTo(ctx, e); });
    if (hasProbe) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", Translate("probe.help"));
    const bool hasVolume = AllTargetsHave<PostProcessVolumeComponent>(ctx, targets);
    if (hasVolume) ImGui::BeginDisabled();
    if (ImGui::MenuItem(TranslateLabel("component.post_process", "Post Process").c_str()))
        AddComponentToTargets(ctx, targets, addLabel,
            [&](EntityID e) { return !ctx.world.Has<PostProcessVolumeComponent>(e); },
            [&](EntityID e) { AddDefaultComponentTo<PostProcessVolumeComponent>(ctx, e); });
    if (hasVolume) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", Translate("ppv.help"));
    const bool hasUiLayout = AllTargetsHave<UiLayoutComponent>(ctx, targets);
    if (hasUiLayout) ImGui::BeginDisabled();
    if (ImGui::MenuItem(TranslateLabel("component.ui_layout", "UI Layout").c_str()))
        AddComponentToTargets(ctx, targets, addLabel,
            [&](EntityID e) { return !ctx.world.Has<UiLayoutComponent>(e); },
            [&](EntityID e) { AddDefaultComponentTo<UiLayoutComponent>(ctx, e); });
    if (hasUiLayout) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", Translate("ui_layout.help"));
    ImGui::Separator();

    // Rigidbody — legt bei Bedarf gleich eine Box-Kollision aus der Mesh-AABB an.
    const bool hasRigidBody = AllTargetsHave<RigidBodyComponent>(ctx, targets);
    if (hasRigidBody) ImGui::BeginDisabled();
    if (ImGui::MenuItem(TranslateLabel("component.rigidbody", "Rigidbody").c_str()))
        AddComponentToTargets(ctx, targets, "history.add_rigidbody",
            [&](EntityID e) { return !ctx.world.Has<RigidBodyComponent>(e); },
            [&](EntityID e) { AddRigidBodyTo(ctx, e); });
    if (hasRigidBody) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        if (hasRigidBody) ImGui::SetTooltip(Translate("physics.rigidbody_exists"));
        else              ImGui::SetTooltip(Translate("physics.dynamic_help"));
    }

    // Entries of editor extensions (2D and others).
    {
        std::vector<EditorAddComponentEntry> entries;
        for (const auto& extension : EditorExtensions())
            extension->AppendAddComponentEntries(entries);
        if (!entries.empty())
            ImGui::Separator();
        for (const EditorAddComponentEntry& entry : entries)
        {
            if (!entry.has || !entry.add)
                continue;
            const bool hasIt = std::all_of(targets.begin(), targets.end(),
                                           [&](EntityID e) { return entry.has(ctx, e); });
            if (hasIt) ImGui::BeginDisabled();
            if (ImGui::MenuItem(TranslateLabel(entry.labelKey.c_str(), entry.fallbackLabel.c_str()).c_str()))
                AddComponentToTargets(ctx, targets, addLabel,
                    [&](EntityID e) { return !entry.has(ctx, e); },
                    [&](EntityID e) { entry.add(ctx, e); });
            if (hasIt) ImGui::EndDisabled();
            if (!entry.tooltipKey.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", Translate(entry.tooltipKey.c_str()));
        }
    }

    ImGui::Separator();

    // Material
    if (hasMaterial) ImGui::BeginDisabled();
    if (ImGui::MenuItem("Material"))
        AddComponentToTargets(ctx, targets, "history.assign_material",
            [&](EntityID e) { return !hasMaterialAsset(e); },
            [&](EntityID e) { AddDefaultMaterialTo(ctx, e); });
    if (hasMaterial) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && hasMaterial)
        ImGui::SetTooltip(Translate("material.assigned_tip"));

    ImGui::EndPopup();
}

// Multi-selection: components every selected entity has are drawn with the
// values of the primary entity; changed fields go to all of them.
static void DrawSharedComponentSections(EditorFrameContext& ctx, std::span<const EntityID> selection)
{
    struct SharedSection { int section; uint32_t typeId; };
    const SharedSection candidates[] = {
        {1, ComponentTypeID<CameraComponent>::Get()},
        {2, ComponentTypeID<LightComponent>::Get()},
        {5, ComponentTypeID<RigidBodyComponent>::Get()},
        {6, ComponentTypeID<ColliderComponent>::Get()},
        {7, ComponentTypeID<OBBComponent>::Get()},
        {8, ComponentTypeID<CharacterControllerComponent>::Get()},
        {9, ComponentTypeID<AudioSourceComponent>::Get()},
        {10, ComponentTypeID<AudioListenerComponent>::Get()},
        {11, ComponentTypeID<ParticleEmitterComponent>::Get()},
        {15, ComponentTypeID<ReflectionProbeComponent>::Get()},
        {16, ComponentTypeID<PostProcessVolumeComponent>::Get()},
        {19, ComponentTypeID<FootPlacementComponent>::Get()},
        {20, ComponentTypeID<UiLayoutComponent>::Get()},
    };
    std::array<bool, 21> shown{};
    std::vector<uint32_t> types;
    for (const auto& candidate : candidates)
    {
        if (!std::all_of(selection.begin(), selection.end(),
                         [&](EntityID e) { return ctx.world.Get(e, candidate.typeId) != nullptr; }))
            continue;
        shown[candidate.section] = true;
        types.push_back(candidate.typeId);
    }
    if (types.empty())
        return;
    value_ui::TextDisabled(Translate("inspector.group_components"));
    BeginInspectorMultiEdit(ctx, selection[0], selection.subspan(1), types);
    DrawComponentSections(ctx, selection[0], shown.data());
    EndInspectorMultiEdit(ctx);
}

void DrawInspector(EditorFrameContext& ctx)
{
    SolidEditorPanelStyleScope solidPanelStyle;
    const std::string inspectorTitle = TranslateLabel("panel.inspector", "Inspector##editor");
    KeepNextWindowInMainViewport(inspectorTitle);
    if (!ImGui::Begin(inspectorTitle.c_str(), &ctx.inspectorPanelVisible, kAlignedPanelFlags))
    {
        ImGui::End();
        return;
    }
    ctx.inspectorPanelWidth = ImGui::GetWindowWidth();

    // A keyframe selected in the animation editor shows its values here, above the object.
    if (DrawAnimationKeyCard(ctx))
        ImGui::Dummy(ImVec2(0.f, 4.f));
    // A state or transition selected in the controller graph, likewise.
    if (DrawControllerGraphCard(ctx))
        ImGui::Dummy(ImVec2(0.f, 4.f));
    // Elements selected in the UI window, likewise.
    if (DrawUiElementCard(ctx))
        ImGui::Dummy(ImVec2(0.f, 4.f));
    // The emitter selected in the particle window, likewise.
    if (DrawParticleEffectCard(ctx))
        ImGui::Dummy(ImVec2(0.f, 4.f));

    if (!ctx.state.selectedEntity.IsValid())
    {
        if (!ctx.state.selectedPrefabAssetPath.empty())
        {
            const std::filesystem::path prefabPath = ResolveSelectedPrefabPath(ctx);
            engine::addons::prefab::PrefabAsset prefab;
            std::string error;
            const bool loaded =
                engine::addons::prefab::LoadPrefabFromFile(prefabPath, ctx.registry, prefab, &error);

            value_ui::TextDisabled("Prefab");
            ImGui::TextWrapped("%s", ctx.state.selectedPrefabAssetPath.c_str());
            ImGui::Separator();

            if (loaded)
            {
                value_ui::Text("Name: %s", prefab.name.c_str());
                value_ui::Text(Translate("prefab.entity_count"), prefab.records.size());
                value_ui::Text(Translate("prefab.root_index"), prefab.rootIndex);
                ImGui::Separator();
                if (ImGui::Button(TranslateLabel("assets.load_into_scene", "In Szene laden").c_str(), ImVec2(-1.f, 0.f)))
                    SpawnPrefabAsset(ctx, prefabPath);
            }
            else
            {
                ImGui::TextWrapped("%s", error.empty() ? Translate("prefab.read_failed") : error.c_str());
            }

            ImGui::End();
            return;
        }

        value_ui::TextDisabled(Translate("inspector.no_selection"));
        ImGui::End();
        return;
    }

    const EntityID selected = ctx.state.selectedEntity;

    // Kamera-Gizmo-Entities können nicht ausgewählt werden (Entity-Liste filtert sie aus),
    // aber sicherheitshalber auch hier abfangen.
    if (std::as_const(ctx.world).Get<EditorCameraGizmoComponent>(selected) != nullptr)
    {
        value_ui::TextDisabled(Translate("inspector.camera_gizmo"));
        ImGui::End();
        return;
    }
    if (std::as_const(ctx.world).Get<EditorRuntimeGizmoTag>(selected) != nullptr)
    {
        value_ui::TextDisabled(Translate("inspector.gizmo"));
        ImGui::End();
        return;
    }
    if (std::as_const(ctx.world).Get<EditorMaterialPreviewComponent>(selected) != nullptr)
    {
        value_ui::TextDisabled(Translate("inspector.material_preview"));
        ImGui::End();
        return;
    }
    if (std::as_const(ctx.world).Get<EditorAssetThumbnailComponent>(selected) != nullptr)
    {
        value_ui::TextDisabled(Translate("inspector.asset_preview"));
        ImGui::End();
        return;
    }

    if (!IsInPrefabMode(ctx.state))
    {
        EntityID prefabRoot=selected;
        for (size_t depth=0; prefabRoot.IsValid() && depth<=ctx.world.EntityCount(); ++depth)
        {
            if (const auto* link=std::as_const(ctx.world).Get<PrefabInstanceComponent>(prefabRoot))
            {
                // Reset/unpack live in the hierarchy context menu.
                value_ui::TextDisabled("Prefab: %s",PathToUtf8(PathFromUtf8(link->prefabAssetPath).filename()).c_str());
                engine::addons::editor::DrawOverrides(ctx, prefabRoot, selected);
                ImGui::Separator(); break;
            }
            const auto* parent=std::as_const(ctx.world).Get<ParentComponent>(prefabRoot);
            prefabRoot=parent ? parent->parent : NULL_ENTITY;
        }
    }

    // Multi-Selektion: Inspector zeigt Gruppeninfo + editierbare Transform
    if (ctx.state.multiSelection.size() >= 2)
    {
        value_ui::TextDisabled(Translate("inspector.group"), ctx.state.multiSelection.size());
        ImGui::Separator();

        // ── Position (Pivot verschieben → alle Entities um Delta bewegen) ────
        const bool mPosMode = ctx.state.gizmoMode == GizmoMode::Position;
        const bool mRotMode = ctx.state.gizmoMode == GizmoMode::Rotation;
        const bool mSclMode = ctx.state.gizmoMode == GizmoMode::Scale;
        const ImVec4 kPosActive{0.4f, 1.0f, 0.4f, 1.f};
        const ImVec4 kRotActive{0.4f, 0.6f, 1.0f, 1.f};
        const ImVec4 kSclActive{1.0f, 0.8f, 0.2f, 1.f};

        math::Vec3 pivot = ctx.state.multiSelectionPivot;
        auto mPosResult = InspectorDragFloat3("Position", "##mpos", &pivot.x, 0.1f,
                                              mPosMode ? &kPosActive : nullptr);
        if (mPosResult.labelClicked) ctx.state.gizmoMode = GizmoMode::Position;
        if (mPosResult.changed)
        {
            BeginPendingSelectionComponentEdit<TransformComponent>(ctx, "multisel.pivot.pos", "Gruppe bewegt");
            const math::Vec3 delta = pivot - ctx.state.multiSelectionPivot;
            for (EntityID e : ctx.state.multiSelection)
            {
                if (!IsMultiTransformTarget(ctx, e)) continue;
                auto* tc = ctx.world.Get<TransformComponent>(e);
                if (!tc) continue;
                SetWorldPosition(ctx, e, *tc, WorldPosition(ctx, e) + delta);
            }
            ctx.state.multiSelectionPivot = pivot;
        }
        if (ImGui::IsItemDeactivatedAfterEdit())
            CommitPendingComponentEdit(ctx, "multisel.pivot.pos");

        // ── Rotation (Delta um Pivot) — zeigt immer 0/0/0 (relativer Delta) ──
        math::Vec3 eulerDelta{0.f, 0.f, 0.f};
        auto mRotResult = InspectorDragFloat3("Rotation", "##mrot", &eulerDelta.x, 1.0f,
                                              mRotMode ? &kRotActive : nullptr);
        if (mRotResult.labelClicked) ctx.state.gizmoMode = GizmoMode::Rotation;
        if (mRotResult.changed)
        {
            BeginPendingSelectionComponentEdit<TransformComponent>(ctx, "multisel.pivot.rot", "Gruppe rotiert");
            const math::Quat deltaRot = math::Quat::FromEulerDeg(
                eulerDelta.x, eulerDelta.y, eulerDelta.z);
            for (EntityID e : ctx.state.multiSelection)
            {
                if (!IsMultiTransformTarget(ctx, e)) continue;
                auto* tc = ctx.world.Get<TransformComponent>(e);
                if (!tc) continue;
                const math::Vec3 offset   = WorldPosition(ctx, e) - ctx.state.multiSelectionPivot;
                const math::Vec3 newPos   = ctx.state.multiSelectionPivot + deltaRot.Rotate(offset);
                const math::Quat newRot   = (deltaRot * WorldRotation(ctx, e)).Normalized();
                const math::Mat4 world    = math::Mat4::TRS(newPos, newRot, WorldScale(ctx, e));
                SetWorldTransform(ctx, e, *tc, world);
            }
        }
        if (ImGui::IsItemDeactivatedAfterEdit())
            CommitPendingComponentEdit(ctx, "multisel.pivot.rot");

        // Scale: shows the first object that is scaled itself (not only through
        // a selected parent). A changed axis is set to the entered value on all.
        {
            math::Vec3 displayScale{1.f, 1.f, 1.f};
            for (EntityID e : ctx.state.multiSelection)
                if (IsMultiTransformTarget(ctx, e) && ctx.world.Has<TransformComponent>(e))
                {
                    displayScale = WorldScale(ctx, e);
                    break;
                }

            const math::Vec3 displayScaleBefore = displayScale;
            auto mSclResult = InspectorDragFloat3(Translate("transform.scale"), "##mscl", &displayScale.x, 0.01f,
                                                  mSclMode ? &kSclActive : nullptr, 0.001f, 1000.f);
            if (mSclResult.labelClicked) ctx.state.gizmoMode = GizmoMode::Scale;
            if (mSclResult.changed)
            {
                BeginPendingSelectionComponentEdit<TransformComponent>(ctx, "multisel.pivot.scl", "Gruppe skaliert");

                // A changed axis gets the entered value on every object (absolute,
                // like the other shared fields). Adding only the difference left
                // objects with another scale at a value nobody typed.
                const bool changedX = displayScale.x != displayScaleBefore.x;
                const bool changedY = displayScale.y != displayScaleBefore.y;
                const bool changedZ = displayScale.z != displayScaleBefore.z;

                for (EntityID e : ctx.state.multiSelection)
                {
                    if (!IsMultiTransformTarget(ctx, e)) continue;
                    auto* tc = ctx.world.Get<TransformComponent>(e);
                    if (!tc) continue;
                    math::Vec3 newScale = WorldScale(ctx, e);
                    if (changedX) newScale.x = std::max(0.0001f, displayScale.x);
                    if (changedY) newScale.y = std::max(0.0001f, displayScale.y);
                    if (changedZ) newScale.z = std::max(0.0001f, displayScale.z);
                    SetWorldScale(ctx, e, *tc, newScale);
                }
            }
            if (ImGui::IsItemDeactivatedAfterEdit())
                CommitPendingComponentEdit(ctx, "multisel.pivot.scl");
        }

        ImGui::Separator();

        // ── Active / Visible / Persistent ─────────────────────────────────────
        // Zeigt den Wert der ersten Entity; Änderung wird auf alle angewendet.
        {
            const EntityID first = ctx.state.multiSelection.empty()
                ? NULL_ENTITY : ctx.state.multiSelection[0];

            // Active
            bool activeVal = true;
            if (first.IsValid() && ctx.world.IsAlive(first))
                if (const auto* ac = std::as_const(ctx.world).Get<ActiveComponent>(first))
                    activeVal = ac->active;
            if (value_ui::Checkbox(TranslateLabel("field.active", "Active").c_str(), &activeVal))
            {
                BeginPendingSelectionComponentEdit<ActiveComponent>(ctx, "multisel.active", "history.active");
                for (EntityID e : ctx.state.multiSelection)
                {
                    if (!e.IsValid() || !ctx.world.IsAlive(e)) continue;
                    if (auto* ac = ctx.world.Get<ActiveComponent>(e))
                        ac->active = activeVal;
                }
                CommitPendingComponentEdit(ctx, "multisel.active");
            }

            ImGui::SameLine();

            // Visible (nur wenn erste Entity ein Mesh hat)
            const bool firstAlive = first.IsValid() && ctx.world.IsAlive(first);
            bool visibleVal = true;
            if (first.IsValid() && ctx.world.IsAlive(first))
                if (const auto* mc = std::as_const(ctx.world).Get<MeshComponent>(first))
                    visibleVal = mc->visible;
            if (const auto* visibility = std::as_const(ctx.world).Get<VisibilityComponent>(first))
                visibleVal = visibleVal && visibility->visible;
            if (!firstAlive) ImGui::BeginDisabled();
            if (value_ui::Checkbox(TranslateLabel("field.visible", "Visible").c_str(), &visibleVal))
            {
                std::vector<EditorComponentTarget> targets;
                for (EntityID e : ctx.state.multiSelection)
                    if (ctx.world.IsAlive(e))
                    {
                        targets.push_back({e, ComponentTypeID<MeshComponent>::Get()});
                        targets.push_back({e, ComponentTypeID<VisibilityComponent>::Get()});
                    }
                EditComponents(ctx, "history.visible", targets, [&] {
                    for (EntityID e : ctx.state.multiSelection)
                    {
                        if (!ctx.world.IsAlive(e)) continue;
                        ctx.world.SetComponent(e, VisibilityComponent{visibleVal});
                        if (auto* mesh = ctx.world.Get<MeshComponent>(e)) mesh->visible = visibleVal;
                    }
                });
            }
            if (!firstAlive) ImGui::EndDisabled();

            // Persistent
            bool persistVal = false;
            if (first.IsValid() && ctx.world.IsAlive(first))
                persistVal = ctx.world.Has<EditorPersistentComponent>(first);
            if (value_ui::Checkbox(TranslateLabel("field.persistent", "Persistent").c_str(), &persistVal))
            {
                BeginPendingSelectionComponentEdit<EditorPersistentComponent>(ctx, "multisel.persistent", "history.persistent");
                for (EntityID e : ctx.state.multiSelection)
                {
                    if (!e.IsValid() || !ctx.world.IsAlive(e)) continue;
                    if (persistVal && !ctx.world.Has<EditorPersistentComponent>(e))
                        ctx.world.Add<EditorPersistentComponent>(e);
                    else if (!persistVal && ctx.world.Has<EditorPersistentComponent>(e))
                        ctx.world.Remove<EditorPersistentComponent>(e);
                }
                CommitPendingComponentEdit(ctx, "multisel.persistent");
            }

            // Scale erben (nur relevant wenn mind. eine Entity einen Parent hat)
            bool anyHasParent = false;
            for (EntityID e : ctx.state.multiSelection)
                if (e.IsValid() && ctx.world.IsAlive(e) && ctx.world.Has<ParentComponent>(e))
                    { anyHasParent = true; break; }

            if (anyHasParent)
            {
                bool inheritVal = true;
                if (first.IsValid() && ctx.world.IsAlive(first))
                    if (const auto* tc = std::as_const(ctx.world).Get<TransformComponent>(first))
                        inheritVal = tc->inheritParentScale;
                if (value_ui::Checkbox(TranslateLabel("transform.inherit_scale", "Scale erben").c_str(), &inheritVal))
                {
                    BeginPendingSelectionComponentEdit<TransformComponent>(ctx, "multisel.inheritScale", "history.scale_inheritance");
                    for (EntityID e : ctx.state.multiSelection)
                    {
                        if (!e.IsValid() || !ctx.world.IsAlive(e)) continue;
                        if (!ctx.world.Has<ParentComponent>(e)) continue;
                        if (auto* tc = ctx.world.Get<TransformComponent>(e))
                        {
                            tc->inheritParentScale = inheritVal;
                            tc->dirty = true;
                        }
                    }
                    CommitPendingComponentEdit(ctx, "multisel.inheritScale");
                }
            }
        }

        ImGui::Separator();

        // Primary entity: the active one if it belongs to the group, else the first.
        std::vector<EntityID> group;
        if (IsEntityInMultiSelection(ctx.state, selected) && ctx.world.IsAlive(selected))
            group.push_back(selected);
        for (const EntityID e : ctx.state.multiSelection)
            if (e != selected && e.IsValid() && ctx.world.IsAlive(e))
                group.push_back(e);

        ImGui::PushID("##multi_selection");
        if (group.size() >= 2)
            DrawSharedComponentSections(ctx, group);

        ImGui::Separator();
        value_ui::TextDisabled(Translate("inspector.group_tip"));
        if (!group.empty() && !ctx.state.prefabModeReadOnly)
        {
            // Drop zone: one material for every selected object.
            {
                const ImVec2 size(std::max(1.f, ImGui::GetContentRegionAvail().x), 44.f);
                const ImVec2 min = ImGui::GetCursorScreenPos();
                ImGui::InvisibleButton("##GroupMaterialDrop", size);
                const ImGuiPayload* dragged = ImGui::GetDragDropPayload();
                const bool dragging = dragged && dragged->IsDataType("KROM_ASSET_MATERIAL");
                ImDrawList* drawList = ImGui::GetWindowDrawList();
                const ImVec2 max(min.x + size.x, min.y + size.y);
                drawList->AddRect(min, max, ImGui::GetColorU32(dragging ? ImGuiCol_DragDropTarget : ImGuiCol_Border),
                                  5.f, 0, dragging ? 2.f : 1.f);
                const char* hint = Translate("inspector.group_material_drop");
                const ImVec2 textSize = ImGui::CalcTextSize(hint);
                drawList->AddText(ImVec2(min.x + std::max(0.f, (size.x - textSize.x) * 0.5f),
                                         min.y + (size.y - textSize.y) * 0.5f),
                                  ImGui::GetColorU32(ImGuiCol_TextDisabled), hint);
                if (ImGui::BeginDragDropTarget())
                {
                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("KROM_ASSET_MATERIAL"))
                    {
                        const char* materialPath = static_cast<const char*>(payload->Data);
                        if (materialPath && materialPath[0] != '\0')
                            EditorActions(ctx).Material(group, PathFromUtf8(materialPath));
                    }
                    ImGui::EndDragDropTarget();
                }
            }
            if (EditorActionButton(TranslateLabel("inspector.add_component", "+ Komponente").c_str(),
                                   ImVec2(-1.f, 36.f), EditorButtonTone::Primary))
                ImGui::OpenPopup("AddComponentPopup##inspector");
            DrawAddComponentPopup(ctx, group);
            if (IsComponentAssetDragActive() &&
                ImGui::BeginDragDropTargetCustom(ImGui::GetCurrentWindow()->InnerRect,
                                                 ImGui::GetID("##InspectorGroupAssetDrop")))
            {
                AcceptComponentAssetDrop(ctx, group);
                ImGui::EndDragDropTarget();
            }
        }
        ImGui::PopID();
        ImGui::End();
        return;
    }
    const auto* prefabSource = IsInPrefabMode(ctx.state) ? std::as_const(ctx.world).Get<PrefabSourceComponent>(selected) : nullptr;
    if (prefabSource && !prefabSource->recordId.empty())
    {
        // Beim erneuten Oeffnen werden die Laufzeit-IDs neu vergeben.
        ImGui::PushOverrideID(ImHashStr(prefabSource->recordId.c_str(), 0,
            ImGui::GetID(ctx.state.prefabModePath.c_str())));
    }
    else
    {
        ImGui::PushID(static_cast<int>(GetStableEditorEntityId(ctx, selected)));
    }

    // Compact head: entity icon (type and components as tooltip), name, active toggle.
    const bool headIsCamera = ctx.world.Has<CameraComponent>(selected);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8, 7));
    {
        const float size = ImGui::GetFrameHeight();
        const ImVec2 iconMin = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(size, size));
        const ComponentIcon headIcon = headIsCamera ? ComponentIcon::Camera
            : ctx.world.Has<LightComponent>(selected) ? ComponentIcon::Light
            : ctx.world.Has<CharacterControllerComponent>(selected) ? ComponentIcon::Character
            : ctx.world.Has<MeshComponent>(selected) ? ComponentIcon::Mesh
            : ComponentIcon::Transform;
        ImDrawList* headDrawList = ImGui::GetWindowDrawList();
        headDrawList->AddRectFilled(iconMin, ImVec2(iconMin.x + size, iconMin.y + size),
                                    ImGui::GetColorU32(theme::kPanel), ImGui::GetStyle().FrameRounding);
        DrawIcon(headDrawList, ComponentGlyph(headIcon), ImVec2(iconMin.x + size * 0.5f, iconMin.y + size * 0.5f),
                 17.f, ComponentColor(headIcon));
        if (ImGui::BeginItemTooltip())
        {
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.f);
            ImGui::Text(Translate("inspector.type"), PrimaryEntityType(ctx, selected));
            ImGui::Text(Translate("inspector.components"), ComponentSummary(ctx, selected).c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
        ImGui::SameLine();
    }
    ImGui::SetNextItemWidth(std::max(1.f, ImGui::GetContentRegionAvail().x));
    engine::addons::editor::MarkOverride(selected, "/name");
    if (auto* nc = ctx.world.Get<NameComponent>(selected))
    {
        char nameBuffer[128]{};
        std::snprintf(nameBuffer, sizeof(nameBuffer), "%s", nc->name.c_str());
        const std::string nameKey = MakeEditHistoryKey(selected, "name");
        if (value_ui::InputText("##EntityName", nameBuffer, sizeof(nameBuffer)))
        {
            BeginPendingComponentEdit<NameComponent>(ctx, nameKey, "history.rename_entity", selected);
            nc->name = nameBuffer;
        }
        if (ImGui::IsItemDeactivatedAfterEdit())
            CommitPendingComponentEdit(ctx, nameKey);
    }
    else
    {
        char nameBuffer[128]{};
        std::snprintf(nameBuffer, sizeof(nameBuffer), "Entity %u", selected.Index());
        const std::string nameKey = MakeEditHistoryKey(selected, "name");
        if (value_ui::InputText("##EntityName", nameBuffer, sizeof(nameBuffer)))
        {
            BeginPendingComponentEdit<NameComponent>(ctx, nameKey, "history.rename_entity", selected);
            ctx.world.Add<NameComponent>(selected, NameComponent{nameBuffer});
        }
        if (ImGui::IsItemDeactivatedAfterEdit())
            CommitPendingComponentEdit(ctx, nameKey);
    }
    const float headNameBottom = ImGui::GetItemRectMax().y;
    ImGui::PopStyleVar();

    // State flags as grid rows, like every checkbox in the sections below
    // (doc/EDITOR_UI_RULES.md): label left, box in the value column.
    {
        value_ui::InlineLabelScope rows;
        value_ui::ActiveRowLayout().rowLines = true;
        value_ui::ActiveRowLayout().rowLeft = ImGui::GetCursorScreenPos().x;
        value_ui::ActiveRowLayout().noLineUntilY = headNameBottom;
    if (!headIsCamera)
    {
        engine::addons::editor::MarkOverride(selected, "/active");
        auto* activeComp = ctx.world.Get<ActiveComponent>(selected);
        bool isActive = (activeComp == nullptr) || activeComp->active;
        if (value_ui::Checkbox(TranslateLabel("field.active", "Active").c_str(), &isActive))
        {
            BeginPendingComponentEdit<ActiveComponent>(ctx, MakeEditHistoryKey(selected, "active"), "history.active", selected);
            if (activeComp)
                activeComp->active = isActive;
            else
                ctx.world.Add<ActiveComponent>(selected, ActiveComponent{isActive});
            CommitPendingComponentEdit(ctx, MakeEditHistoryKey(selected, "active"));
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(Translate("inspector.active_tip"));
    }

    // One "Visible" row: with a mesh it also switches the mesh.
    if (auto* meshComp = headIsCamera ? nullptr : ctx.world.Get<MeshComponent>(selected))
    {
        const auto* visibility = std::as_const(ctx.world).Get<VisibilityComponent>(selected);
        bool isVisible = meshComp->visible && (!visibility || visibility->visible);
        if (value_ui::Checkbox(TranslateLabel("field.visible", "Visible").c_str(), &isVisible))
        {
            const EditorComponentTarget targets[] = {
                {selected, ComponentTypeID<MeshComponent>::Get()},
                {selected, ComponentTypeID<VisibilityComponent>::Get()}
            };
            EditComponents(ctx, "history.visible", targets, [&] {
                ctx.world.SetComponent(selected, VisibilityComponent{isVisible});
                if (auto* mesh = ctx.world.Get<MeshComponent>(selected)) mesh->visible = isVisible;
            });
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(Translate("inspector.visible_tip"));
    }
    else if (!headIsCamera)
    {
        const auto* visibility = std::as_const(ctx.world).Get<VisibilityComponent>(selected);
        bool visible = !visibility || visibility->visible;
        if (value_ui::Checkbox(TranslateLabel("field.visible", "Visible").c_str(), &visible))
        {
            const std::string key = MakeEditHistoryKey(selected, "visibility");
            BeginPendingComponentEdit<VisibilityComponent>(ctx, key, "history.visible", selected);
            ctx.world.SetComponent(selected, VisibilityComponent{visible});
            CommitPendingComponentEdit(ctx, key);
        }
    }

    if (!ctx.world.Has<FolderComponent>(selected))
    {
        bool isPersistent = ctx.world.Has<EditorPersistentComponent>(selected);
        if (value_ui::Checkbox(TranslateLabel("field.persistent", "Persistent").c_str(), &isPersistent))
        {
            EditComponents<EditorPersistentComponent>(ctx, "history.persistent", selected, [&] {
                if (isPersistent)
                    ctx.world.Add<EditorPersistentComponent>(selected, EditorPersistentComponent{});
                else
                    ctx.world.Remove<EditorPersistentComponent>(selected);
            });
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(Translate("inspector.persistent_tip"));
    }
    }

    // A hierarchy folder only has a name and state flags: no transform,
    // no components.
    if (ctx.world.Has<FolderComponent>(selected))
    {
        ImGui::Spacing();
        value_ui::TextDisabled(Translate("inspector.folder_tip"));
        ImGui::PopID();
        ImGui::End();
        return;
    }

    // ── Tag | Layer  (eine Zeile, wie Unity) ─────────────────────────────────
    {
        auto* mesh = ctx.world.Get<MeshComponent>(selected);

        // Aktuellen Layer-Index bestimmen
        int layerIdx = 0;
        if (mesh)
        {
            mesh->layerMask = NormalizeSingleUserLayerMask(ctx, mesh->layerMask);
            layerIdx = LayerIndexFromSingleMask(mesh->layerMask);
        }

        // Tag and Layer as grid rows, like the flags above.
        value_ui::InlineLabelScope rows;
        value_ui::ActiveRowLayout().rowLines = true;
        value_ui::ActiveRowLayout().rowLeft = ImGui::GetCursorScreenPos().x;

        // ── Tag: Dropdown mit verwalteter Liste ──────────────────────────────
        value_ui::RowLabel("Tag");
        const float tagComboWidth = std::max(1.f, ImGui::GetContentRegionAvail().x);
        ImGui::SetNextItemWidth(tagComboWidth);
        const auto* tc = std::as_const(ctx.world).Get<TagComponent>(selected);
        const std::string currentTag = tc ? tc->tag : "";
        const std::string tagKey = MakeEditHistoryKey(selected, "tag");
        std::string pastedTag = currentTag;
        if (value_ui::StringMenu("##tag_value", pastedTag, "tag"))
        {
            EditComponents<TagComponent>(ctx, "history.tag", selected, [&] {
                ctx.world.SetComponent(selected, TagComponent{pastedTag});
            });
            if (!pastedTag.empty() && std::find(ctx.state.knownTags.begin(), ctx.state.knownTags.end(), pastedTag) == ctx.state.knownTags.end())
                ctx.state.knownTags.push_back(pastedTag);
            mesh = ctx.world.Get<MeshComponent>(selected);
        }
        value_ui::ForgetLabel();

        if (ImGui::BeginCombo("##TagCombo", currentTag.empty() ? "Untagged" : currentTag.c_str()))
        {
            // Bestehende Tags — Klick = zuweisen, Rechtsklick = löschen
            std::string tagToDelete;
            for (const auto& t : ctx.state.knownTags)
            {
                const bool sel = (currentTag == t || (currentTag.empty() && t == "Untagged"));
                if (ImGui::Selectable(t.c_str(), sel))
                {
                    BeginPendingComponentEdit<TagComponent>(ctx, tagKey, "history.tag", selected);
                    const std::string newTag = (t == "Untagged") ? "" : t;
                    if (!ctx.world.Has<TagComponent>(selected))
                        ctx.world.Add<TagComponent>(selected, TagComponent{newTag});
                    else
                        ctx.world.Get<TagComponent>(selected)->tag = newTag;
                    CommitPendingComponentEdit(ctx, tagKey);
                }
                if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                    ImGui::OpenPopup(("##del_" + t).c_str());
                if (ImGui::BeginPopup(("##del_" + t).c_str()))
                {
                    if (t != "Untagged" && ImGui::MenuItem(("Loeschen: " + t).c_str()))
                        tagToDelete = t;
                    ImGui::EndPopup();
                }
                if (sel) ImGui::SetItemDefaultFocus();
            }
            if (!tagToDelete.empty())
            {
                auto& tags = ctx.state.knownTags;
                tags.erase(std::remove(tags.begin(), tags.end(), tagToDelete), tags.end());
            }

            // Neuen Tag hinzufügen
            ImGui::Separator();
            static char newTagBuf[64]{};
            // Fixed width: the available width of an auto-sized popup grows
            // with its content, so "rest of the row" made it wider every frame.
            const float addWidth = ImGui::GetFrameHeight();
            ImGui::SetNextItemWidth(std::max(80.f, tagComboWidth - addWidth - ImGui::GetStyle().ItemSpacing.x -
                                                       ImGui::GetStyle().WindowPadding.x * 2.f));
            const bool enterPressed = ImGui::InputTextWithHint("##NewTagInput", Translate("inspector.new_tag"), newTagBuf,
                                                               sizeof(newTagBuf), ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::SameLine();
            if ((ImGui::Button(ICON_LC_PLUS "##add_tag", ImVec2(addWidth, 0.f)) || enterPressed) && newTagBuf[0] != '\0')
            {
                const std::string newT = newTagBuf;
                if (std::find(ctx.state.knownTags.begin(), ctx.state.knownTags.end(), newT)
                    == ctx.state.knownTags.end())
                    ctx.state.knownTags.push_back(newT);
                BeginPendingComponentEdit<TagComponent>(ctx, tagKey, "history.tag", selected);
                if (!ctx.world.Has<TagComponent>(selected))
                    ctx.world.Add<TagComponent>(selected, TagComponent{newT});
                else
                    ctx.world.Get<TagComponent>(selected)->tag = newT;
                CommitPendingComponentEdit(ctx, tagKey);
                newTagBuf[0] = '\0';
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndCombo();
        }
        // Adding a TagComponent moves the entity to another archetype: fetch again.
        mesh = ctx.world.Get<MeshComponent>(selected);

        // ── Layer: Dropdown mit editierbaren Namen ───────────────────────────
        value_ui::RowLabel("Layer");
        uint32_t layerMask = mesh ? mesh->layerMask : 0u;
        if (mesh && value_ui::ScalarMenu("##layer_value", &layerMask, "layer-mask"))
        {
            EditComponents<MeshComponent>(ctx, "history.layer", selected, [&] {
                mesh->layerMask = NormalizeSingleUserLayerMask(ctx, layerMask);
            });
            layerIdx = LayerIndexFromSingleMask(mesh->layerMask);
        }
        value_ui::ForgetLabel();
        ImGui::SetNextItemWidth(std::max(1.f, ImGui::GetContentRegionAvail().x));
        const std::string& layerPreview = ctx.state.layerNames[layerIdx];
        const std::string layerKey = MakeEditHistoryKey(selected, "layer");
        const bool noLayerSupport = (mesh == nullptr);
        if (noLayerSupport) ImGui::BeginDisabled();
        if (ImGui::BeginCombo("##LayerCombo", layerPreview.c_str()))
        {
            for (int b = 0; b < 32; ++b)
            {
                if (b == 1) continue; // EditorGizmo — niemals für User-Objekte
                const std::string& n = ctx.state.layerNames[b];
                if (n.empty() && b >= 8) continue;
                char label[48];
                std::snprintf(label, sizeof(label), "%d: %s", b, n.c_str());
                if (ImGui::Selectable(label, b == layerIdx))
                {
                    BeginPendingComponentEdit<MeshComponent>(ctx, layerKey, "history.layer", selected);
                    if (mesh) mesh->layerMask = (1u << b);
                    CommitPendingComponentEdit(ctx, layerKey);
                }
                if (b == layerIdx) ImGui::SetItemDefaultFocus();
            }
            ImGui::Separator();
            if (ImGui::Selectable(TranslateLabel("layer.edit", "Edit Layers...").c_str()))
                ctx.state.layerNamesWindowOpen = true;
            ImGui::EndCombo();
        }
        if (noLayerSupport) ImGui::EndDisabled();
    }

    DrawComponentSections(ctx, selected);

    // Separator and "+ Component" button at the bottom edge.
    constexpr float kAddButtonHeight = 36.f;
    const float addButtonArea = 1.f + ImGui::GetStyle().ItemSpacing.y + kAddButtonHeight;

    // ── Drag-Drop-Zone für Material ───────────────────────────────────────────
    // Füllt den restlichen freien Raum oberhalb des "+ Komponente"-Buttons.
    {
        const float remainingH = ImGui::GetContentRegionAvail().y - addButtonArea - ImGui::GetStyle().ItemSpacing.y;
        if (remainingH > 4.f)
        {
            ImGui::InvisibleButton("##InspectorFreeArea",
                ImVec2(std::max(1.f, ImGui::GetContentRegionAvail().x), remainingH));
            if (ImGui::BeginDragDropTarget())
            {
                if (const ImGuiPayload* payload =
                        ImGui::AcceptDragDropPayload("KROM_ASSET_MATERIAL"))
                {
                    const char* matPath = static_cast<const char*>(payload->Data);
                    if (matPath && matPath[0] != '\0')
                        EditorActions(ctx).Material({&selected, 1}, PathFromUtf8(matPath));
                }
                ImGui::EndDragDropTarget();
            }
            // Ein Modell hier ablegen: Mesh-Komponente anlegen bzw. ersetzen.
            if (ctx.assetPipeline && !ctx.state.prefabModeReadOnly)
            {
                if (const auto path = AcceptModelAssetDrop(ctx); !path.empty())
                {
                    const bool assigned = AssignModelMesh(ctx, selected, path);
                    ctx.lastFileMessage = TranslateWithValue(assigned ? "mesh.assigned" : "mesh.assign_failed",
                                                            PathToUtf8(path.filename()));
                }
            }
            // Rechtsklick auf freien Bereich → Popup öffnen
            if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                ImGui::OpenPopup("AddComponentPopup##inspector");
        }
    }

    // Script files from the asset browser can be dropped anywhere on the inspector.
    if (IsScriptFileDragActive() && !ctx.state.prefabModeReadOnly &&
        ImGui::BeginDragDropTargetCustom(ImGui::GetCurrentWindow()->InnerRect,
                                         ImGui::GetID("##InspectorScriptDrop")))
    {
        AcceptScriptFileDrop(ctx, selected);
        ImGui::EndDragDropTarget();
    }
    // So can UI layouts and sounds; their file fields are smaller targets and go first.
    if (IsComponentAssetDragActive() && !ctx.state.prefabModeReadOnly &&
        ImGui::BeginDragDropTargetCustom(ImGui::GetCurrentWindow()->InnerRect,
                                         ImGui::GetID("##InspectorAssetDrop")))
    {
        AcceptComponentAssetDrop(ctx, {&selected, 1});
        ImGui::EndDragDropTarget();
    }

    // "+" Button — am unteren Rand wenn Platz ist, aber niemals ueber Inhalt zeichnen.
    // Bei langen Inspector-Inhalten bleibt er im normalen Scroll-Flow unter den Controls.
    const float addButtonY = ImGui::GetWindowHeight() - ImGui::GetStyle().WindowPadding.y - addButtonArea;
    if (ImGui::GetCursorPosY() < addButtonY)
        ImGui::SetCursorPosY(addButtonY);
    ImGui::Separator();
    if (EditorActionButton(TranslateLabel("inspector.add_component", "+ Komponente").c_str(), ImVec2(-1.f, kAddButtonHeight), EditorButtonTone::Primary))
        ImGui::OpenPopup("AddComponentPopup##inspector");

    DrawAddComponentPopup(ctx, {&selected, 1});

    ImGui::PopID();
    ImGui::End();
}

} // namespace detail

namespace {

struct AddableComponent
{
    const char* name;
    uint32_t (*typeId)();
    void (*add)(EditorFrameContext&, EntityID);
};

template<typename T> uint32_t TypeIdOf() { return ComponentTypeID<T>::Get(); }

const AddableComponent kAddableComponents[] = {
    {"MeshComponent",                TypeIdOf<MeshComponent>,                detail::AddMeshComponentTo},
    {"AnimationPlayerComponent",     TypeIdOf<AnimationPlayerComponent>,     detail::AddAnimatorTo},
    {"AimConstraintComponent",       TypeIdOf<AimConstraintComponent>,       detail::AddAimConstraintTo},
    {"TwoBoneIkComponent",           TypeIdOf<TwoBoneIkComponent>,           detail::AddTwoBoneIkTo},
    {"FootPlacementComponent",       TypeIdOf<FootPlacementComponent>,       detail::AddFootPlacementTo},
    {"RigidBodyComponent",           TypeIdOf<RigidBodyComponent>,           detail::AddRigidBodyTo},
    {"OBBComponent",                 TypeIdOf<OBBComponent>,                 detail::AddTriggerZoneTo},
    {"CharacterControllerComponent", TypeIdOf<CharacterControllerComponent>, detail::AddCharacterControllerTo},
    {"AudioSourceComponent",         TypeIdOf<AudioSourceComponent>,         detail::AddDefaultComponentTo<AudioSourceComponent>},
    {"AudioListenerComponent",       TypeIdOf<AudioListenerComponent>,       detail::AddDefaultComponentTo<AudioListenerComponent>},
    {"ParticleEmitterComponent",     TypeIdOf<ParticleEmitterComponent>,     detail::AddDefaultComponentTo<ParticleEmitterComponent>},
    {"ReflectionProbeComponent",     TypeIdOf<ReflectionProbeComponent>,     detail::AddReflectionProbeTo},
    {"PostProcessVolumeComponent",   TypeIdOf<PostProcessVolumeComponent>,   detail::AddDefaultComponentTo<PostProcessVolumeComponent>},
    {"UiLayoutComponent",            TypeIdOf<UiLayoutComponent>,            detail::AddDefaultComponentTo<UiLayoutComponent>},
    {"MaterialComponent",            TypeIdOf<MaterialComponent>,            detail::AddDefaultMaterialTo},
};

} // namespace

std::string EnsureEditorEntityGuid(EditorFrameContext& ctx, EntityID entity)
{
    return EnsureEntityGuid(ctx.world, entity);
}

std::vector<std::string> AddableEditorComponents()
{
    std::vector<std::string> names{"ColliderComponent"};
    for (const auto& entry : kAddableComponents)
        names.emplace_back(entry.name);
    // Components of editor extensions (2D ...), as far as they name their type.
    std::vector<EditorAddComponentEntry> extra;
    for (const auto& extension : EditorExtensions())
        extension->AppendAddComponentEntries(extra);
    for (const EditorAddComponentEntry& entry : extra)
        if (!entry.typeName.empty() && std::find(names.begin(), names.end(), entry.typeName) == names.end())
            names.push_back(entry.typeName);
    return names;
}

bool AddEditorComponent(EditorFrameContext& ctx, EntityID entity, std::string_view name,
                        std::string_view colliderShape, std::string& outError)
{
    if (!ctx.world.IsAlive(entity))
    {
        outError = "entity not found";
        return false;
    }
    if (name == "ColliderComponent")
    {
        // A further shape is always possible, like the menu's Collider entries.
        ColliderShapeType type = ColliderShapeType::Box;
        if (colliderShape == "sphere") type = ColliderShapeType::Sphere;
        else if (colliderShape == "capsule") type = ColliderShapeType::Capsule;
        else if (!colliderShape.empty() && colliderShape != "box")
        {
            outError = "colliderShape must be box, sphere or capsule";
            return false;
        }
        AddColliderShape(ctx, entity, type);
        return true;
    }
    for (const auto& entry : kAddableComponents)
    {
        if (name != entry.name)
            continue;
        if (!ctx.world.GetComponentMetaRegistry().Get(entry.typeId()))
        {
            outError = std::string(name) + " is not available in this editor build";
            return false;
        }
        if (ctx.world.Get(entity, entry.typeId()) != nullptr)
        {
            outError = "the entity already has " + std::string(name);
            return false;
        }
        entry.add(ctx, entity);
        if (ctx.world.Get(entity, entry.typeId()) == nullptr)
        {
            outError = "the editor could not add " + std::string(name);
            return false;
        }
        return true;
    }
    std::vector<EditorAddComponentEntry> extra;
    for (const auto& extension : EditorExtensions())
        extension->AppendAddComponentEntries(extra);
    for (const EditorAddComponentEntry& entry : extra)
    {
        if (entry.typeName.empty() || name != entry.typeName || !entry.add)
            continue;
        const uint32_t typeId = FindComponentTypeId(ctx.world, name);
        if (typeId == UINT32_MAX)
        {
            outError = std::string(name) + " is not available in this editor build";
            return false;
        }
        if ((entry.has && entry.has(ctx, entity)) || ctx.world.Get(entity, typeId) != nullptr)
        {
            outError = "the entity already has " + std::string(name);
            return false;
        }
        entry.add(ctx, entity);
        if (ctx.world.Get(entity, typeId) == nullptr)
        {
            outError = "the editor could not add " + std::string(name);
            return false;
        }
        return true;
    }
    outError = "not an addable component: " + std::string(name);
    return false;
}

bool RemoveEditorComponent(EditorFrameContext& ctx, EntityID entity, std::string_view name, std::string& outError)
{
    std::vector<std::string> removable = AddableEditorComponents();
    for (const char* extra : {"LightComponent", "CameraComponent", "ScriptList"})
        removable.emplace_back(extra);
    if (std::find(removable.begin(), removable.end(), name) == removable.end())
    {
        outError = "this component cannot be removed this way: " + std::string(name);
        return false;
    }
    const uint32_t typeId = FindComponentTypeId(ctx.world, name);
    if (typeId == UINT32_MAX || !ctx.world.IsAlive(entity) || ctx.world.Get(entity, typeId) == nullptr)
    {
        outError = "the entity has no " + std::string(name);
        return false;
    }
    const EditorComponentTarget targets[] = {{entity, typeId}};
    EditComponents(ctx, "history.remove_component", targets, [&] { ctx.world.Remove(entity, typeId); });
    return ctx.world.Get(entity, typeId) == nullptr;
}

// Where the particles of the object start. The window's own undo covers the change.
static void DrawParticleObjectPlace(EditorFrameContext& ctx, EntityID entity)
{
    auto* t = ctx.world.Get<TransformComponent>(entity);
    if (!t)
        return;
    // The root is placed by the scene; its emitter carries the start point itself.
    auto* emitter = ctx.world.Has<ParentComponent>(entity) ? nullptr : ctx.world.Get<ParticleEmitterComponent>(entity);
    math::Vec3 position = emitter ? emitter->spawnOffset : t->localPosition;
    if (value_ui::DragFloat3(TranslateLabel("transform.position", "Position##pe_position").c_str(), &position.x, 0.01f, 0.f, 0.f, "%.3f"))
    {
        if (emitter)
            emitter->spawnOffset = position;
        else
        {
            t->localPosition = position;
            t->dirty = true;
        }
    }
    value_ui::RowHint(Translate("particles.place_tip"), ICON_LC_INFO);
    math::Quat rotation = t->localRotation;
    math::Vec3 euler = PrepareRotationEditEuler(ctx, entity, EditorTransformSpace::Local, rotation);
    if (value_ui::DragFloat3(TranslateLabel("transform.rotation", "Rotation##pe_rotation").c_str(), &euler.x, 1.f, 0.f, 360.f, "%.1f"))
    {
        rotation = math::Quat::FromEulerDeg(euler.x, euler.y, euler.z);
        t->localRotation = rotation;
        t->dirty = true;
    }
    CommitRotationEditState(ctx, entity, EditorTransformSpace::Local, euler, rotation);
}

// The emitter rows for the particle window's card (DrawParticleEffectCard).
void ::engine::renderer::addons::editor::detail::DrawParticleEmitterComponent(EditorFrameContext& ctx, EntityID entity)
{
    DrawParticleObjectPlace(ctx, entity);
    DrawParticleEmitterSection(ctx, entity, false);
}

bool EditorComponentHeader(const char* label, const char* iconGlyph, uint32_t iconColor)
{
    return ComponentHeaderBar(label, iconGlyph ? iconGlyph : ICON_LC_BOX, static_cast<ImU32>(iconColor), true, 0);
}

bool BeginEditorComponentMenu(const char* id)
{
    return BeginComponentContextMenu(id);
}

EditorAssetFieldResult EditorAssetField(EditorFrameContext& ctx, const char* label, const std::string& shown,
                                        const std::string& path, const EditorAssetFieldOptions& options)
{
    AssetFieldOptions inner;
    inner.payload = options.payload;
    inner.hint = options.hint;
    inner.actionIcon = options.actionIcon;
    inner.actionTip = options.actionTip;
    inner.actionEnabled = options.actionEnabled;
    inner.menu = options.menu;
    inner.afterField = options.afterField;
    const AssetFieldResult result = DrawAssetField(ctx, label, shown, path, inner);
    return EditorAssetFieldResult{result.clicked, result.action, result.dropped};
}

bool RevealEditorAsset(EditorFrameContext& ctx, const std::string& relativePath)
{
    return RevealAssetInBrowser(ctx, relativePath);
}

} // namespace engine::renderer::addons::editor

#endif // KROM_EDITOR_HAS_IMGUI
