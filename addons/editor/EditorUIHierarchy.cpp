// =============================================================================
// KROM Engine - addons/editor/EditorUIHierarchy.cpp
// Hierarchie-Panel (Entity-Liste, Drag & Drop, Kontextmenue).
// =============================================================================
#include "addons/editor/EditorExtension.hpp"
#include "addons/editor/EditorUIInternal.hpp"
#include <utility>
#include "core/PathUtf8.hpp"
#include "ecs/HierarchyState.hpp"
#include "addons/particles/ParticleComponents.hpp"
#include "addons/probes/ProbeComponents.hpp"

#include "imgui_internal.h"

#ifdef KROM_EDITOR_HAS_IMGUI

namespace engine::renderer::addons::editor {

using namespace detail;

namespace {

// Pfad aus dem Prefab-Drag-Payload (relativ zu Assets) als Dateipfad.
std::filesystem::path PrefabPayloadPath(const EditorFrameContext& ctx, const char* payloadPath)
{
    std::filesystem::path path = PathFromUtf8(payloadPath);
    if (path.is_relative() && !ctx.currentProjectRoot.empty())
        path = PathFromUtf8(ctx.currentProjectRoot) / "Assets" / path;
    return path;
}

} // namespace

namespace detail {

void FrameHierarchyEntity(EditorFrameContext& ctx, EntityID entity)
{
    if (ctx.world.Has<FolderComponent>(entity))
        return;
    math::Vec3 target = WorldPosition(ctx, entity);
    math::Vec3 lower, upper;
    bool hasMeshBounds = false;
    std::vector<EntityID> pending{entity};
    while (!pending.empty())
    {
        const EntityID id = pending.back();
        pending.pop_back();
        if (const auto* children = std::as_const(ctx.world).Get<ChildrenComponent>(id))
            pending.insert(pending.end(), children->children.begin(), children->children.end());

        const auto* mesh = std::as_const(ctx.world).Get<MeshComponent>(id);
        const auto* bounds = std::as_const(ctx.world).Get<BoundsComponent>(id);
        if (!mesh || !mesh->mesh.IsValid() || !mesh->visible || !bounds)
            continue;

        const math::Vec3 minPoint = bounds->centerWorld - bounds->extentsWorld;
        const math::Vec3 maxPoint = bounds->centerWorld + bounds->extentsWorld;
        if (hasMeshBounds)
        {
            lower = {std::min(lower.x, minPoint.x), std::min(lower.y, minPoint.y), std::min(lower.z, minPoint.z)};
            upper = {std::max(upper.x, maxPoint.x), std::max(upper.y, maxPoint.y), std::max(upper.z, maxPoint.z)};
        }
        else
        {
            lower = minPoint;
            upper = maxPoint;
            hasMeshBounds = true;
        }
    }

    float radius = 0.f;
    if (hasMeshBounds)
    {
        target = (lower + upper) * 0.5f;
        radius = (upper - lower).Length() * 0.5f;
    }

    EditorCameraState& cam = ctx.state.editorCamera;
    const math::Vec3 toTarget = target - cam.position;
    if (toTarget.LengthSq() > 1e-6f)
    {
        const math::Vec3 direction = toTarget.Normalized();
        cam.yawDeg = std::atan2(-direction.x, -direction.z) * math::RAD_TO_DEG;
        cam.pitchDeg = std::clamp(
            std::asin(std::clamp(direction.y, -1.f, 1.f)) * math::RAD_TO_DEG, -89.f, 89.f);
    }

    const float aspect = ctx.renderViewHeight > 0.f && ctx.renderViewWidth > 0.f
        ? ctx.renderViewWidth / ctx.renderViewHeight : 1.f;
    const float halfVerticalFov = cam.fovDeg * math::DEG_TO_RAD * 0.5f;
    const float halfFov = std::atan(std::tan(halfVerticalFov) * std::min(aspect, 1.f));
    const float distance = std::max({2.f, radius * 1.15f / std::sin(halfFov), radius + cam.nearPlane});
    const math::Vec3 forward =
        math::Quat::FromEulerDeg(cam.pitchDeg, cam.yawDeg, 0.f).Rotate({0.f, 0.f, -1.f});
    cam.position = target - forward * distance;
}

} // namespace

namespace detail {

// The shown rows of the hierarchy in display order, built only when the
// hierarchy changes (as Unity's TreeView and Unreal's Scene Outliner do):
// sorting, parent tables, filtering and foldout lookups then cost nothing per
// frame, and drawing walks only the rows in the visible part of the panel.
struct HierarchyRow
{
    EntityID id;
    ImGuiID  scope = 0u;            // ID of the parent's tree node (or the list): the row's ID seed
    uint16_t depth = 0u;
    bool     visibleSelf = false;   // passes the filter (else shown as a parent of a match)
    bool     hasChildren = false;   // has a shown descendant: gets a foldout arrow
    bool     open = false;
};

struct HierarchyRowCache
{
    const ecs::World*         world = nullptr;
    uint64_t                  signature = 0u;
    bool                      dirty = true;
    std::vector<HierarchyRow> rows;
    std::vector<EntityID>     shownRows;   // rows that pass the filter, for Shift+click ranges
};

static HierarchyRowCache& GetHierarchyRowCache()
{
    static HierarchyRowCache cache;
    return cache;
}

static void HashCombine(uint64_t& h, uint64_t v) noexcept
{
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6u) + (h >> 2u);
}

// Entries of addons (2D ...): group "camera" in the Camera submenu, "2d" in
// "2D Objects", the rest below the built-in ones.
static std::vector<EditorCreateEntry> ExtensionCreateEntries(std::string_view group)
{
    std::vector<EditorCreateEntry> all, entries;
    for (const auto& extension : EditorExtensions())
        extension->AppendCreateEntries(all);
    for (EditorCreateEntry& entry : all)
        if (entry.group == group)
            entries.push_back(std::move(entry));
    return entries;
}

static void DrawCreateEntryItems(EditorFrameContext& ctx, EntityID parent, const std::vector<EditorCreateEntry>& entries)
{
    for (const EditorCreateEntry& entry : entries)
        if (ImGui::MenuItem(TranslateLabel(entry.labelKey.c_str(), entry.fallbackLabel.c_str()).c_str()) && entry.create)
            (void)entry.create(ctx, parent);
}

static void DrawExtensionCreateEntries(EditorFrameContext& ctx, EntityID parent)
{
    const auto entries = ExtensionCreateEntries({});
    if (entries.empty())
        return;
    ImGui::Separator();
    DrawCreateEntryItems(ctx, parent, entries);
}

// "Camera", or a submenu "Camera" with 3D and the cameras of addons (2D).
static void DrawCreateCameraItems(EditorFrameContext& ctx, EntityID parent)
{
    const auto entries = ExtensionCreateEntries("camera");
    if (entries.empty())
    {
        if (ImGui::MenuItem(TranslateLabel("component.camera", "Camera").c_str()))
            CreateCameraEntity(ctx, parent);
        return;
    }
    if (!ImGui::BeginMenu(TranslateLabel("component.camera", "Camera").c_str()))
        return;
    if (ImGui::MenuItem(TranslateLabel("hierarchy.camera_3d", "3D Camera").c_str()))
        CreateCameraEntity(ctx, parent);
    DrawCreateEntryItems(ctx, parent, entries);
    ImGui::EndMenu();
}

static void DrawCreate2DMenu(EditorFrameContext& ctx, EntityID parent)
{
    const auto entries = ExtensionCreateEntries("2d");
    if (entries.empty() || !ImGui::BeginMenu(TranslateLabel("hierarchy.objects_2d", "2D Objects").c_str()))
        return;
    DrawCreateEntryItems(ctx, parent, entries);
    ImGui::EndMenu();
}

static void DrawCreateMeshMenu(EditorFrameContext& ctx, EntityID parent)
{
    if (!ImGui::BeginMenu(TranslateLabel("hierarchy.mesh_objects", "3D Objects").c_str()))
        return;
    for (const assets::BuiltinMesh shape : assets::kBuiltinMeshes)
        if (ImGui::MenuItem((BuiltinMeshLabel(shape) + "##" + assets::BuiltinMeshName(shape)).c_str()))
            CreateMeshEntity(ctx, shape, parent);
    ImGui::EndMenu();
}

void DrawEntityList(EditorFrameContext& ctx)
{
    auto& highlighted = ctx.state.hierarchyHighlightedEntity;
    if (!ctx.world.IsAlive(highlighted))
        highlighted = NULL_ENTITY;

    const EntityID reveal = ctx.state.hierarchyRevealEntity;
    const bool focusOnReveal = ctx.state.hierarchyRevealFocus;
    std::unordered_set<uint32_t> revealAncestors;
    if (ctx.world.IsAlive(reveal))
    {
        highlighted = reveal;
        for (EntityID ancestor = reveal; ctx.world.IsAlive(ancestor); )
        {
            if (!revealAncestors.insert(ancestor.value).second)
                break;
            const auto* parent = std::as_const(ctx.world).Get<ParentComponent>(ancestor);
            ancestor = parent ? parent->parent : NULL_ENTITY;
        }
        ImGui::SetNextWindowCollapsed(false);
        if (focusOnReveal)
            ImGui::SetNextWindowFocus();
    }
    else
        ctx.state.hierarchyRevealEntity = NULL_ENTITY;
    SolidEditorPanelStyleScope solidPanelStyle;
    // Im Prefab-Modus leicht blau, damit klar ist, dass man das Prefab bearbeitet (wie Unity).
    const bool prefabMode = IsInPrefabMode(ctx.state);
    if (prefabMode)
        ImGui::PushStyleColor(ImGuiCol_WindowBg, theme::Hex(0x13202C));
    const std::string hierarchyTitle = TranslateLabel("menu.hierarchy", "Hierarchie##editor");
    KeepNextWindowInMainViewport(hierarchyTitle);
    const bool hierarchyVisible = ImGui::Begin(hierarchyTitle.c_str(), &ctx.hierarchyPanelVisible, kAlignedPanelFlags);
    if (prefabMode)
        ImGui::PopStyleColor();
    if (!hierarchyVisible)
    {
        ImGui::End();
        return;
    }

    // Prefab-Modus: Name und Speichern. "Zur Szene" sitzt oben links im
    // Viewport, Partikel steuert die Leiste unten im Viewport.
    if (prefabMode)
    {
        const bool readOnly = ctx.state.prefabModeReadOnly;
        const std::string prefabName = PathToUtf8(PathFromUtf8(ctx.state.prefabModePath).filename());
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, theme::kAccentHover);
        ImGui::TextWrapped("%s", prefabName.c_str());
        ImGui::PopStyleColor();
        ImGui::TextDisabled(readOnly ? Translate("hierarchy.model_preview") : Translate("hierarchy.edit_prefab"));
        ImGui::Spacing();
        if (readOnly)
        {
            if (EditorActionButton(TranslateLabel("prefab.save_as", "Als Prefab speichern##model_view").c_str(), ImVec2(-1.f, 34.f), EditorButtonTone::Primary))
            {
                const EntityID modelRoot = PrefabModeRootEntity(ctx);
                if (modelRoot.IsValid())
                    SaveEntityAsPrefab(ctx, modelRoot);
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(Translate("hierarchy.model_to_prefab"));
        }
        else if (EditorActionButton(TranslateLabel("prefab.save", "Prefab speichern##prefab_mode").c_str(), ImVec2(-1.f, 34.f), EditorButtonTone::Primary))
        {
            SavePrefabMode(ctx);
        }
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
    }

    // Name search: shows matching entities with their parents, opened.
    static char searchText[128] = "";
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8, 6));
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
    ImGui::InputTextWithHint("##hierarchySearch", Translate("hierarchy.search_hint"), searchText, sizeof(searchText));
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("hierarchy.search_tip"));
    ImGui::PopStyleVar();
    // Case-insensitive (ASCII) substring match; names are UTF-8.
    auto lowerAscii = [](std::string text) {
        for (char& c : text)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
        return text;
    };
    const std::string searchLower = lowerAscii(searchText);
    const bool searching = !searchLower.empty();

    static bool showMeshes = true;
    static bool showCameras = true;
    static bool showLights = true;
    static bool showProbes = true;
    static bool showOther = true;
    if (focusOnReveal && !revealAncestors.empty())
        showMeshes = showCameras = showLights = showProbes = showOther = true;

    constexpr int kTypeCount = 5;
    const int visibleTypes = static_cast<int>(showMeshes) + static_cast<int>(showCameras) +
                             static_cast<int>(showLights) + static_cast<int>(showProbes) +
                             static_cast<int>(showOther);
    const bool filtered = visibleTypes != kTypeCount;
    const std::string summary = visibleTypes == kTypeCount ? "Alle Typen" :
        (visibleTypes == 0 ? "Keine Typen" :
         std::to_string(visibleTypes) + " von " + std::to_string(kTypeCount) + " Typen");
    const int filterIconSpaces = static_cast<int>(std::ceil(24.f / std::max(1.f, ImGui::CalcTextSize(" ").x)));
    const std::string preview = std::string(filterIconSpaces, ' ') + summary;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8, 6));
    if (filtered)
    {
        ImGui::PushStyleColor(ImGuiCol_FrameBg, theme::kSelected);
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, theme::kMenuOpen);
    }
    const ImVec2 filterPos = ImGui::GetCursorScreenPos();
    const float filterHeight = ImGui::GetFrameHeight();
    ImDrawList* filterDrawList = ImGui::GetWindowDrawList();
    const ImU32 filterColor = ImGui::GetColorU32(ImGuiCol_Text);
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
    const bool filterOpen = ImGui::BeginCombo("##hierarchyTypeFilter", preview.c_str());
    // Im Parent zeichnen: bei offenem Combo ist das aktuelle Fenster bereits das Popup.
    DrawIcon(filterDrawList, ICON_LC_FILTER, ImVec2(filterPos.x + 17.f, filterPos.y + filterHeight * 0.5f),
             16.f, filterColor);
    if (filterOpen)
    {
        ImGui::TextUnformatted(Translate("hierarchy.filters"));
        ImGui::Separator();
        ImGui::Checkbox("Meshes", &showMeshes);
        ImGui::Checkbox(TranslateLabel("hierarchy.cameras", "Kameras").c_str(), &showCameras);
        ImGui::Checkbox(TranslateLabel("hierarchy.lights", "Lichter").c_str(), &showLights);
        ImGui::Checkbox(TranslateLabel("hierarchy.reflection_probes", "Reflection Probes").c_str(), &showProbes);
        ImGui::Checkbox(TranslateLabel("hierarchy.other", "Sonstige Objekte").c_str(), &showOther);
        ImGui::Separator();
        if (ImGui::Button(TranslateLabel("hierarchy.show_all", "Alle anzeigen").c_str()))
            showMeshes = showCameras = showLights = showProbes = showOther = true;
        ImGui::SameLine();
        if (ImGui::Button(TranslateLabel("common.none", "Keine").c_str()))
            showMeshes = showCameras = showLights = showProbes = showOther = false;
        ImGui::EndCombo();
    }
    else if (ImGui::IsItemHovered())
        ImGui::SetTooltip(Translate("hierarchy.filter_tip"));
    if (filtered) ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();
    ImGui::Spacing();
    ImGui::Separator();

    // What the shown rows depend on. Component adds and removes (types, parents,
    // gizmo tags) change the structure version; reparenting and reordering only
    // change values, read here in one dense pass. Names matter only for a search,
    // which rebuilds every frame; the search state is part of the signature, so the
    // first frame after a search was cleared rebuilds the unfiltered rows.
    HierarchyRowCache& cache = GetHierarchyRowCache();
    uint64_t signature = ctx.world.StructureVersion();
    HashCombine(signature, ctx.world.EntityCount());
    ctx.world.View<ParentComponent>([&](EntityID id, const ParentComponent& parent) {
        HashCombine(signature, (static_cast<uint64_t>(id.value) << 32u) ^ parent.parent.value);
    });
    ctx.world.View<EditorHierarchyComponent>([&](EntityID id, const EditorHierarchyComponent& order) {
        HashCombine(signature, (static_cast<uint64_t>(id.value) << 32u) ^ order.order);
    });
    HashCombine(signature, (showMeshes ? 1u : 0u) | (showCameras ? 2u : 0u) | (showLights ? 4u : 0u) |
                           (showProbes ? 8u : 0u) | (showOther ? 16u : 0u) | (prefabMode ? 32u : 0u));
    HashCombine(signature, searching ? 1u + std::hash<std::string>{}(searchLower) : 0u);
    HashCombine(signature, highlighted.value);
    HashCombine(signature, reveal.value);
    HashCombine(signature, std::hash<std::string>{}(ctx.currentEditorSceneName));
    HashCombine(signature, ctx.loadedEditorScenes.size());
    HashCombine(signature, reinterpret_cast<uintptr_t>(ImGui::GetCurrentContext()));
    HashCombine(signature, ImGui::GetCurrentWindow()->ID);
    const bool rebuildRows = searching || cache.dirty || cache.world != &ctx.world || cache.signature != signature;

    // All entities in display order. The order is read once per entity, not in
    // the comparator: with thousands of entities the lookups dominate the sort.
    std::vector<EntityID> entities;
    if (rebuildRows)
    {
        std::vector<std::pair<uint32_t, EntityID>> ordered;
        ordered.reserve(ctx.world.EntityCount());
        ctx.world.ForEachAlive([&](EntityID id) {
            ordered.emplace_back(GetEntityHierarchyOrder(ctx, id), id);
        });
        std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
            if (a.first != b.first)
                return a.first < b.first;
            return a.second.value < b.second.value;
        });
        entities.reserve(ordered.size());
        for (const auto& entry : ordered)
            entities.push_back(entry.second);
    }

    auto passesFilter = [&](EntityID id) {
        // Laufzeit-Gizmo-Entities sind rein visuelle Hilfsobjekte — nie in der Liste anzeigen
        if (std::as_const(ctx.world).Get<EditorRuntimeGizmoTag>(id) != nullptr)
            return false;
        if (std::as_const(ctx.world).Get<EditorMaterialPreviewComponent>(id) != nullptr)
            return false;
        if (std::as_const(ctx.world).Get<EditorAssetThumbnailComponent>(id) != nullptr)
            return false;
        if (std::as_const(ctx.world).Get<EditorPreviewLightComponent>(id) != nullptr)
            return false;
        // Zweite Absicherung: Meshes auf dem Editor-Gizmo-Layer nie anzeigen
        if (const auto* mc = std::as_const(ctx.world).Get<MeshComponent>(id))
            if (mc->layerMask == renderer::LAYER_EDITOR_GIZMO ||
                mc->layerMask == renderer::LAYER_EDITOR_GIZMO_DEPTH ||
                mc->layerMask == renderer::LAYER_EDITOR_MATERIAL_PREVIEW ||
                mc->layerMask == renderer::LAYER_EDITOR_ASSET_THUMBNAIL)
                return false;
        // The highlighted row (just created or picked in the viewport) always shows.
        if (id == highlighted)
            return true;
        if (searching)
        {
            const auto* nc = std::as_const(ctx.world).Get<NameComponent>(id);
            if (!nc || lowerAscii(nc->name).find(searchLower) == std::string::npos)
                return false;
        }
        const bool isCamera = std::as_const(ctx.world).Get<CameraComponent>(id) != nullptr;
        const bool isLight = std::as_const(ctx.world).Get<LightComponent>(id) != nullptr;
        const bool isMesh = std::as_const(ctx.world).Get<MeshComponent>(id) != nullptr;
        const bool isProbe = std::as_const(ctx.world).Get<ReflectionProbeComponent>(id) != nullptr;
        const bool isOther = !isCamera && !isLight && !isMesh && !isProbe;
        // An object shows when any of its types is selected, so a mesh with a
        // reflection probe is found by "Reflection Probes" alone.
        return (isMesh && showMeshes) || (isCamera && showCameras) ||
               (isLight && showLights) || (isProbe && showProbes) ||
               (isOther && showOther);
    };

    if (ctx.state.assetBrowser)
        LoadEditorIcons(ctx, *ctx.state.assetBrowser);

    // Platz fuer das Symbol vor dem Namen: so viele Leerzeichen wie das Symbol breit ist
    const float iconSize = ImGui::GetFontSize();
    const float spaceWidth = std::max(1.f, ImGui::CalcTextSize(" ").x);
    const int iconSpaces = static_cast<int>(std::ceil((iconSize + 4.f) / spaceWidth));
    const int markerSpaces = static_cast<int>(std::ceil((iconSize * 0.6f + 4.f) / spaceWidth));

    // Liefert das Typ-Symbol oder nullptr, dann bleibt das Text-Praefix im Label.
    auto makeLabel = [&](EntityID id, int prefixSpaces, char* label, size_t labelSize) -> const AssetBrowserState::Icon* {
        // Rangfolge: Ordner, Prefab-Instanz, Camera, Light (nach Typ), Partikel, Audio, Probe,
        // Mesh, sonst Entity
        const AssetBrowserState::Icons* icons = ctx.state.assetBrowser ? &ctx.state.assetBrowser->icons : nullptr;
        const char* typePrefix = "[Entity]";
        const AssetBrowserState::Icon* icon = icons ? &icons->entity : nullptr;
        if (std::as_const(ctx.world).Get<FolderComponent>(id) != nullptr)
        {
            typePrefix = "[Folder]";
            icon = icons ? &icons->folder : nullptr;
        }
        else if (std::as_const(ctx.world).Get<PrefabInstanceComponent>(id) != nullptr)
        {
            typePrefix = "[Prefab]";
            icon = icons ? &icons->prefab : nullptr;
        }
        else if (std::as_const(ctx.world).Get<CameraComponent>(id) != nullptr)
        {
            typePrefix = "[Camera]";
            icon = icons ? &icons->camera : nullptr;
        }
        else if (const auto* light = std::as_const(ctx.world).Get<LightComponent>(id))
        {
            typePrefix = "[Light]";
            if (icons)
            {
                switch (light->type)
                {
                case LightType::Directional: icon = &icons->lightDirectional; break;
                case LightType::Spot:        icon = &icons->lightSpot;        break;
                case LightType::Area:        icon = nullptr; typePrefix = ICON_LC_SQUARE; break;
                default:                     icon = &icons->lightPoint;       break;
                }
            }
        }
        else if (std::as_const(ctx.world).Get<ParticleEmitterComponent>(id) != nullptr)
        {
            typePrefix = "[Particle]";
            icon = icons ? &icons->particleEmitter : nullptr;
        }
        else if (std::as_const(ctx.world).Get<AudioSourceComponent>(id) != nullptr)
        {
            typePrefix = "[Audio]";
            icon = icons ? &icons->audioSource : nullptr;
        }
        else if (std::as_const(ctx.world).Get<ReflectionProbeComponent>(id) != nullptr)
        {
            typePrefix = "[Probe]";
            icon = icons ? &icons->reflectionProbe : nullptr;
        }
        else if (std::as_const(ctx.world).Get<MeshComponent>(id) != nullptr)
        {
            typePrefix = "[Mesh]";
            icon = icons ? &icons->mesh : nullptr;
        }
        if (icon && !icon->imguiId)
            icon = nullptr;

        const char* name = nullptr;
        if (const auto* nc = std::as_const(ctx.world).Get<NameComponent>(id))
            name = nc->name.c_str();

        if (icon)
        {
            const int spaces = prefixSpaces + iconSpaces;
            if (name && name[0] != '\0')
                std::snprintf(label, labelSize, "%*s%s", spaces, "", name);
            else
                std::snprintf(label, labelSize, "%*sEntity %u", spaces, "", id.Index());
        }
        else if (name && name[0] != '\0')
            std::snprintf(label, labelSize, "%*s%s %s", prefixSpaces, "", typePrefix, name);
        else
            std::snprintf(label, labelSize, "%*s%s Entity %u", prefixSpaces, "", typePrefix, id.Index());
        return icon;
    };

    auto isDirectChildOf = [&](EntityID child, EntityID parent) {
        const auto* pc = std::as_const(ctx.world).Get<ParentComponent>(child);
        return pc && pc->parent == parent;
    };

    // Children per parent in display order. Scanning all entities for every row
    // instead costs entities^2 per frame (10000 entities: 3 fps).
    // A row is an index into entities. The children of an entity form a list of
    // rows (firstChild by entity index, then nextSibling), built in one pass.
    constexpr uint32_t kNoRow = UINT32_MAX;
    const uint32_t rowCount = static_cast<uint32_t>(entities.size());
    uint32_t indexEnd = 0u;
    for (EntityID id : entities)
        indexEnd = std::max(indexEnd, static_cast<uint32_t>(id.Index()) + 1u);
    std::vector<uint32_t> firstChild(indexEnd, kNoRow);
    std::vector<uint32_t> lastChild(indexEnd, kNoRow);
    std::vector<uint32_t> nextSibling(rowCount, kNoRow);
    for (uint32_t row = 0u; row < rowCount; ++row)
    {
        const auto* pc = std::as_const(ctx.world).Get<ParentComponent>(entities[row]);
        if (!pc || !pc->parent.IsValid() || pc->parent.Index() >= indexEnd)
            continue;
        const uint32_t parentIndex = static_cast<uint32_t>(pc->parent.Index());
        if (lastChild[parentIndex] == kNoRow)
            firstChild[parentIndex] = row;
        else
            nextSibling[lastChild[parentIndex]] = row;
        lastChild[parentIndex] = row;
    }
    auto firstChildRow = [&](EntityID parent) { return firstChild[parent.Index()]; };

    // Both answers are needed for a row and again for its parent: keep them.
    std::vector<int8_t> filterMemo(rowCount, -1);
    std::vector<int8_t> descendantMemo(rowCount, -1);
    auto rowPassesFilter = [&](uint32_t row) {
        if (filterMemo[row] < 0)
            filterMemo[row] = passesFilter(entities[row]) ? 1 : 0;
        return filterMemo[row] != 0;
    };

    auto hasVisibleDescendant = [&](auto&& self, uint32_t parentRow, uint32_t depth) -> bool {
        if (depth > 32u)
            return false;
        if (descendantMemo[parentRow] >= 0)
            return descendantMemo[parentRow] != 0;

        const EntityID parent = entities[parentRow];
        bool found = false;
        for (uint32_t row = firstChildRow(parent); row != kNoRow && !found; row = nextSibling[row])
        {
            if (!isDirectChildOf(entities[row], parent))
                continue;
            found = rowPassesFilter(row) || self(self, row, depth + 1u);
        }
        descendantMemo[parentRow] = found ? 1 : 0;
        return found;
    };

    // Set when the mouse is over a row; the panel-wide root drop then stays off,
    // so releasing a drag on its own row does not move the entity to the root.
    bool mouseOverRow = false;
    bool hierarchyStateChanged = false;

    // Foldout state saved with the scene (by GUID), or null.
    auto storedFoldout = [&](EntityID id) -> bool* {
        const auto* guid = !prefabMode ? std::as_const(ctx.world).Get<GuidComponent>(id) : nullptr;
        if (!guid || guid->guid.empty())
            return nullptr;
        const auto* origin = std::as_const(ctx.world).Get<EditorSceneTagComponent>(id);
        const std::string& scene = origin && !origin->sceneName.empty()
            ? origin->sceneName : ctx.currentEditorSceneName;
        const auto sceneIt = ctx.state.hierarchyOpenStates.find(scene);
        if (scene.empty() || sceneIt == ctx.state.hierarchyOpenStates.end())
            return nullptr;
        const auto entityIt = sceneIt->second.find(guid->guid);
        return entityIt != sceneIt->second.end() ? &entityIt->second : nullptr;
    };
    // Saves a foldout: with the scene when the entity has a GUID, else in ImGui's storage.
    auto saveFoldout = [&](EntityID id, ImGuiID nodeId, bool open) {
        const auto* guid = !prefabMode && !searching ? std::as_const(ctx.world).Get<GuidComponent>(id) : nullptr;
        const auto* origin = std::as_const(ctx.world).Get<EditorSceneTagComponent>(id);
        const std::string& scene = origin && !origin->sceneName.empty()
            ? origin->sceneName : ctx.currentEditorSceneName;
        if (guid && !guid->guid.empty() && !scene.empty())
        {
            ctx.state.hierarchyOpenStates[scene][guid->guid] = open;
            hierarchyStateChanged = true;
        }
        else
            ImGui::GetStateStorage()->SetInt(nodeId, open ? 1 : 0);
    };
    // The tree node ID as a pushed tree would give it: the stable entity id hashed
    // with the ID of the parent's node, so foldouts keep their ImGui state.
    auto foldoutNodeId = [&](EntityID id, ImGuiID scope) {
        const uintptr_t key = static_cast<uintptr_t>(GetStableEditorEntityId(ctx, id));
        return ImHashData(&key, sizeof(key), scope);
    };

    // Search results get their own tree state: every parent of a hit starts open,
    // and folding there leaves the saved foldouts of the scene unchanged.
    if (searching)
        ImGui::PushID("hierarchySearch");

    if (rebuildRows)
    {
        cache.rows.clear();
        cache.shownRows.clear();
        // Without a saved state a row starts closed (prefab instances, imported
        // models), except in search results and on the way to a revealed row.
        auto buildRows = [&](auto&& self, uint32_t entityRow, uint32_t depth, ImGuiID scope) -> void {
            if (depth > 32u)
                return;
            const EntityID id = entities[entityRow];
            const bool visibleSelf = rowPassesFilter(entityRow);
            const bool hasChildren = hasVisibleDescendant(hasVisibleDescendant, entityRow, depth);
            if (!visibleSelf && !hasChildren)
                return;
            bool open = false;
            const ImGuiID nodeId = foldoutNodeId(id, scope);
            if (hasChildren)
            {
                if (id != reveal && revealAncestors.count(id.value) > 0)
                {
                    open = true;
                    saveFoldout(id, nodeId, true);
                }
                else if (const bool* stored = searching ? nullptr : storedFoldout(id))
                    open = *stored;
                else
                    open = ImGui::GetStateStorage()->GetInt(nodeId, searching ? 1 : 0) != 0;
            }
            cache.rows.push_back({id, scope, static_cast<uint16_t>(depth), visibleSelf, hasChildren, open});
            if (visibleSelf)
                cache.shownRows.push_back(id);
            if (!open)
                return;
            for (uint32_t row = firstChildRow(id); row != kNoRow; row = nextSibling[row])
                if (isDirectChildOf(entities[row], id))
                    self(self, row, depth + 1u, nodeId);
        };
        const ImGuiID listScope = ImGui::GetCurrentWindow()->IDStack.back();
        for (uint32_t row = 0u; row < rowCount; ++row)
        {
            const auto* pc = std::as_const(ctx.world).Get<ParentComponent>(entities[row]);
            if (pc && pc->parent.IsValid() && ctx.world.IsAlive(pc->parent))
                continue;
            buildRows(buildRows, row, 0u, listScope);
        }
        cache.world = &ctx.world;
        cache.signature = signature;
        cache.dirty = false;
    }

    // Indent per depth level, as a pushed tree node would add it.
    const float indentStep = ImGui::GetStyle().IndentSpacing;
    auto drawRow = [&](const HierarchyRow& row) -> void {
        const EntityID id = row.id;
        if (!ctx.world.IsAlive(id))
            return;   // destroyed earlier in this frame; the rows are rebuilt next frame
        const bool visibleSelf = row.visibleSelf;
        const bool visibleDescendant = row.hasChildren;
        if (row.depth > 0u)
            ImGui::Indent(indentStep * static_cast<float>(row.depth));

        const auto* origin = std::as_const(ctx.world).Get<EditorSceneTagComponent>(id);
        const bool carriedOver = !prefabMode && !ctx.currentEditorSceneName.empty() &&
            origin && !origin->sceneName.empty() && origin->sceneName != ctx.currentEditorSceneName &&
            ctx.world.Has<EditorPersistentComponent>(id) &&
            std::find(ctx.loadedEditorScenes.begin(), ctx.loadedEditorScenes.end(), origin->sceneName) ==
                ctx.loadedEditorScenes.end();
        const int prefixSpaces = carriedOver ? markerSpaces : 0;

        char label[112];
        const AssetBrowserState::Icon* icon = makeLabel(id, prefixSpaces, label, sizeof(label));

        bool selected = (ctx.state.selectedEntity == id)
                     || IsEntityInMultiSelection(ctx.state, id);
        // The children are rows of their own (indented by depth): no tree push.
        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow |
                                   ImGuiTreeNodeFlags_SpanAvailWidth |
                                   ImGuiTreeNodeFlags_NoTreePushOnOpen;
        if (selected)
            flags |= ImGuiTreeNodeFlags_Selected;
        if (!visibleDescendant)
            flags |= ImGuiTreeNodeFlags_Leaf;

        const bool dimmed = !visibleSelf || !IsEntityActiveInHierarchy(ctx.world, id) ||
            !IsEntityVisibleInHierarchy(ctx.world, id) || !AllHierarchyAncestors(ctx.world, id, [&](EntityID ancestor) {
                const auto* mesh = std::as_const(ctx.world).Get<MeshComponent>(ancestor);
                return !mesh || mesh->visible;
            });
        if (dimmed)
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));

        // The open state comes from the rows (saved foldout, ImGui storage or a
        // reveal); a click on the arrow saves the new state and rebuilds the rows.
        if (visibleDescendant)
            ImGui::SetNextItemOpen(row.open);
        const ImGuiID nodeId = foldoutNodeId(id, row.scope);
        ImGui::PushOverrideID(row.scope);
        const bool open = ImGui::TreeNodeEx(
            reinterpret_cast<void*>(static_cast<uintptr_t>(GetStableEditorEntityId(ctx, id))),
            flags,
            "%s",
            label);
        ImGui::PopID();
        if (visibleDescendant && open != row.open)
        {
            saveFoldout(id, nodeId, open);
            cache.dirty = true;
        }
        const ImVec2 rowMin = ImGui::GetItemRectMin();
        const ImVec2 rowMax = ImGui::GetItemRectMax();
        const ImGuiID rowId = ImGui::GetItemID();
        // Drop area of the row: full panel width and half the item spacing above
        // and below, so the gaps between rows and the indent belong to a row and
        // never fall through to the panel-wide root target (that flickered).
        const float halfGap = ImGui::GetStyle().ItemSpacing.y * 0.5f + 1.f;
        const ImRect dropRect(ImVec2(ImGui::GetWindowPos().x, rowMin.y - halfGap),
                              ImVec2(std::max(rowMax.x, ImGui::GetWindowPos().x + ImGui::GetWindowWidth()),
                                     rowMax.y + halfGap));
        if (visibleSelf && ImGui::IsMouseHoveringRect(dropRect.Min, dropRect.Max, false))
            mouseOverRow = true;
        if (id == reveal)
        {
            const ImRect& clipRect = ImGui::GetCurrentWindow()->ClipRect;
            if (focusOnReveal || rowMin.y < clipRect.Min.y || rowMax.y > clipRect.Max.y)
                ImGui::SetScrollHereY(0.5f);
            ctx.state.hierarchyRevealEntity = NULL_ENTITY;
        }
        if (id == highlighted && ImGui::IsItemVisible())
        {
            ImGui::GetWindowDrawList()->AddRect(
                ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                ImGui::GetColorU32(theme::kAccentHover), 2.f, 2.f);
        }

        const float labelX = rowMin.x + iconSize + ImGui::GetStyle().FramePadding.x * 2.f;
        const float rowCenterY = (rowMin.y + rowMax.y) * 0.5f;
        if (carriedOver && ImGui::IsItemVisible())
        {
            ImGui::GetWindowDrawList()->AddCircleFilled(
                ImVec2(labelX + prefixSpaces * spaceWidth * 0.5f, rowCenterY),
                iconSize * 0.22f, ImGui::GetColorU32(theme::kWarning));
            ImGui::SetItemTooltip(Translate("hierarchy.carried_persistent"), origin->sceneName.c_str());
        }

        // Typ-Symbol an die Stelle der fuehrenden Leerzeichen zeichnen
        if (icon)
        {
            const float textX = labelX + prefixSpaces * spaceWidth;
            ImVec2 size(iconSize, iconSize);
            if (icon->aspect > 1.f)
                size.y = iconSize / icon->aspect;
            else
                size.x = iconSize * icon->aspect;
            const ImVec2 iconMin(textX + (iconSize - size.x) * 0.5f,
                                 rowCenterY - size.y * 0.5f);
            ImGui::GetWindowDrawList()->AddImage(
                reinterpret_cast<ImTextureID>(icon->imguiId),
                iconMin,
                ImVec2(iconMin.x + size.x, iconMin.y + size.y),
                ImVec2(0.f, 0.f),
                ImVec2(1.f, 1.f),
                !dimmed ? IM_COL32_WHITE : IM_COL32(255, 255, 255, 110));
        }

        // Rechtsklick-Kontextmenü pro Entity
        if (visibleSelf && ImGui::BeginPopupContextItem())
        {
            highlighted = NULL_ENTITY;
            if (ImGui::IsWindowAppearing() && ctx.state.selectedEntity != id &&
                !IsEntityInMultiSelection(ctx.state, id))
            {
                ClearMultiSelection(ctx);
                ctx.state.selectedEntity = id;
            }
            ctx.state.selectionSource = SelectionSource::Outliner;

            if (ImGui::MenuItem(TranslateLabel("common.duplicate", "Duplizieren").c_str()))
                DuplicateSelectedEntityHierarchies(ctx);
            if (ImGui::MenuItem(TranslateLabel("common.move_up", "Nach oben").c_str()))
            {
                MoveEntityInSiblingOrder(ctx, id, -1);
            }
            if (ImGui::MenuItem(TranslateLabel("common.move_down", "Nach unten").c_str()))
            {
                MoveEntityInSiblingOrder(ctx, id, 1);
            }
            ImGui::Separator();
            if (ImGui::MenuItem(TranslateLabel("common.delete", "Loeschen").c_str()))
                ctx.state.deleteConfirmOpen = true;
            if (FindOutermostPrefabInstanceRoot(ctx, id).IsValid())
            {
                if (ImGui::MenuItem(TranslateLabel("prefab.reset_instance", "Instanz auf Prefab zuruecksetzen").c_str()))
                    engine::addons::editor::ResetPrefabInstanceOverrides(ctx, id);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", Translate("prefab.reset_instance_tip"));
                if (ImGui::MenuItem(TranslateLabel("prefab.unpack", "Prefab entkoppeln").c_str()))
                    UnpackPrefabInstance(ctx, id);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", Translate("prefab.unpack_tip"));
            }
            ImGui::Separator();
            const EntityID createParent = id; // new entities become children of the clicked entity
            if (ImGui::BeginMenu(TranslateLabel("common.create", "Erstellen").c_str()))
            {
                if (ImGui::MenuItem(TranslateLabel("hierarchy.empty_entity", "Leere Entity").c_str()))
                    CreateEmptyEntity(ctx, "Entity", createParent);
                if (ImGui::MenuItem(TranslateLabel("hierarchy.folder", "Ordner").c_str()))
                    CreateFolderEntity(ctx, Translate("hierarchy.folder_name"), createParent);
                DrawCreateMeshMenu(ctx, createParent);
                DrawCreate2DMenu(ctx, createParent);
                ImGui::Separator();
                DrawCreateCameraItems(ctx, createParent);
                ImGui::Separator();
                if (ImGui::MenuItem(TranslateLabel("component.directional_light", "Directional Light").c_str()))
                    CreateLightEntity(ctx, LightType::Directional, createParent);
                if (ImGui::MenuItem(TranslateLabel("component.point_light", "Point Light").c_str()))
                    CreateLightEntity(ctx, LightType::Point, createParent);
                if (ImGui::MenuItem(TranslateLabel("component.spot_light", "Spot Light").c_str()))
                    CreateLightEntity(ctx, LightType::Spot, createParent);
                if (ImGui::MenuItem(TranslateLabel("component.area_light", "Area Light").c_str()))
                    CreateLightEntity(ctx, LightType::Area, createParent);
                ImGui::Separator();
                if (ImGui::MenuItem(TranslateLabel("hierarchy.post_process_volume", "Post-Process Volume").c_str()))
                    CreatePostProcessVolumeEntity(ctx, createParent);
                DrawExtensionCreateEntries(ctx, createParent);
                ImGui::EndMenu();
            }

            ImGui::EndPopup();
        }

        if (ImGui::IsItemHovered() &&
            ImGui::IsMouseReleased(ImGuiMouseButton_Left) &&
            ImGui::GetIO().MouseDragMaxDistanceSqr[ImGuiMouseButton_Left] < 36.0f &&
            visibleSelf &&
            !ShouldCancelSelectionChangeForActiveInput())
        {
            highlighted = NULL_ENTITY;
            const EntityID anchor = ctx.state.selectedEntity;
            if (ImGui::GetIO().KeyCtrl)
                AddToMultiSelection(ctx, id);
            else if (ImGui::GetIO().KeyShift && anchor.IsValid() && anchor != id && ctx.world.IsAlive(anchor))
            {
                // Range from the active row to the clicked one; the active row stays the anchor.
                const auto first = std::find(cache.shownRows.begin(), cache.shownRows.end(), anchor);
                const auto last  = std::find(cache.shownRows.begin(), cache.shownRows.end(), id);
                if (first != cache.shownRows.end() && last != cache.shownRows.end())
                {
                    std::vector<EntityID> range = first < last ? std::vector<EntityID>(first, last + 1)
                                                               : std::vector<EntityID>(last, first + 1);
                    SetMultiSelection(ctx, range, anchor);
                }
                ctx.state.selectionSource = SelectionSource::Outliner;
            }
            else
            {
                ClearMultiSelection(ctx);
                ctx.state.selectedEntity  = id;
                ctx.state.selectionSource = SelectionSource::Outliner;
            }
        }

        // Arrow-key navigation selects the row it lands on, like a click,
        // so the inspector follows the keyboard.
        if (visibleSelf && rowId != 0 && GImGui->NavJustMovedToId == rowId &&
            ctx.state.selectedEntity != id && !ShouldCancelSelectionChangeForActiveInput())
        {
            highlighted = NULL_ENTITY;
            ClearMultiSelection(ctx);
            ctx.state.selectedEntity  = id;
            ctx.state.selectionSource = SelectionSource::Outliner;
        }

        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
            visibleSelf && !ShouldCancelSelectionChangeForActiveInput())
        {
            highlighted = NULL_ENTITY;
            ClearMultiSelection(ctx);
            ctx.state.selectedEntity  = id;
            ctx.state.selectionSource = SelectionSource::Outliner;
            FrameHierarchyEntity(ctx, id);
        }

        if (visibleSelf && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID))
        {
            ImGui::SetDragDropPayload("KROM_EDITOR_ENTITY", &id, sizeof(EntityID));
            const char* dragLabel = label;
            while (*dragLabel == ' ')
                ++dragLabel;
            ImGui::TextUnformatted(dragLabel);
            ImGui::EndDragDropSource();
        }

        if (visibleSelf && ImGui::BeginDragDropTargetCustom(dropRect, rowId))
        {
            // Entity drag: upper quarter = insert before, lower quarter = insert
            // after (as sibling of this row), middle = become its last child.
            const ImGuiPayload* active = ImGui::GetDragDropPayload();
            const bool entityDrag = active && active->IsDataType("KROM_EDITOR_ENTITY") &&
                                    active->DataSize == sizeof(EntityID);
            const EntityID draggedPreview = entityDrag
                ? *static_cast<const EntityID*>(active->Data) : NULL_ENTITY;
            enum class DropZone { Before, Inside, After };
            DropZone zone = DropZone::Inside;
            if (entityDrag && draggedPreview != id)
            {
                const float rowHeight = rowMax.y - rowMin.y;
                const float mouseY = ImGui::GetIO().MousePos.y;
                if (mouseY < rowMin.y + rowHeight * 0.25f)
                    zone = DropZone::Before;
                else if (mouseY > rowMax.y - rowHeight * 0.25f)
                    zone = DropZone::After;
            }
            if (zone != DropZone::Inside)
            {
                const float lineY = zone == DropZone::Before ? rowMin.y : rowMax.y;
                ImGui::GetWindowDrawList()->AddLine(ImVec2(rowMin.x, lineY), ImVec2(rowMax.x, lineY),
                                                    ImGui::GetColorU32(theme::kAccentHover), 2.f);
            }
            const ImGuiDragDropFlags entityFlags =
                zone == DropZone::Inside ? ImGuiDragDropFlags_None : ImGuiDragDropFlags_AcceptNoDrawDefaultRect;
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("KROM_EDITOR_ENTITY", entityFlags))
            {
                if (payload->DataSize == sizeof(EntityID))
                {
                    const EntityID dragged = *static_cast<const EntityID*>(payload->Data);
                    if (zone == DropZone::Inside)
                        MoveEntityInHierarchy(ctx, dragged, id, NULL_ENTITY, true);
                    else
                        MoveEntityInHierarchy(ctx, dragged, GetEntityParent(ctx, id), id,
                                              zone == DropZone::After);
                }
            }
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("KROM_ASSET_PREFAB"))
            {
                // Prefab als Kind dieses Objekts anlegen.
                if (const char* prefabPath = static_cast<const char*>(payload->Data); prefabPath && prefabPath[0] != '\0')
                    SpawnPrefabAsset(ctx, PrefabPayloadPath(ctx, prefabPath), nullptr, id);
            }
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("KROM_ASSET_MATERIAL"))
            {
                const char* materialPath = static_cast<const char*>(payload->Data);
                if (materialPath && materialPath[0] != '\0')
                {
                    // Dropped on a row of the multi-selection: the whole selection gets it.
                    const std::vector<EntityID> targets = IsEntityInMultiSelection(ctx.state, id)
                        ? GetSelectedEntities(ctx) : std::vector<EntityID>{id};
                    EditorActions(ctx).Material(targets, PathFromUtf8(materialPath));
                }
            }
            AcceptScriptFileDrop(ctx, id);
            if (IsComponentAssetDragActive())
                AcceptComponentAssetDrop(ctx, IsEntityInMultiSelection(ctx.state, id)
                    ? GetSelectedEntities(ctx) : std::vector<EntityID>{id});
            ImGui::EndDragDropTarget();
        }

        if (dimmed)
            ImGui::PopStyleColor();

        if (row.depth > 0u)
            ImGui::Unindent(indentStep * static_cast<float>(row.depth));
    };

    // Only the rows in the visible part of the panel are drawn; the row to
    // reveal is always drawn, so it can scroll into view.
    int revealRow = -1;
    if (ctx.world.IsAlive(reveal))
        for (size_t i = 0; i < cache.rows.size(); ++i)
            if (cache.rows[i].id == reveal) { revealRow = static_cast<int>(i); break; }
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(cache.rows.size()));
    if (revealRow >= 0)
        clipper.IncludeItemByIndex(revealRow);
    while (clipper.Step())
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
            drawRow(cache.rows[static_cast<size_t>(i)]);
    clipper.End();
    if (searching)
        ImGui::PopID();

    // Always leave some empty space below the last row to drop onto.
    const ImVec2 listEnd = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(1.f, std::max(32.f, ImGui::GetContentRegionAvail().y)));

    // Fallback target covering the whole panel: anything not dropped onto a row
    // (empty space, header) goes to the scene root, appended at the end.
    // Rows are smaller targets and take precedence.
    ImGuiWindow* hierarchyWindow = ImGui::GetCurrentWindow();
    if (!mouseOverRow &&
        ImGui::BeginDragDropTargetCustom(hierarchyWindow->InnerRect, ImGui::GetID("##SceneRootDropZone")))
    {
        // No frame around the whole panel; a line at the end of the list shows
        // where the entity will land.
        if (const ImGuiPayload* active = ImGui::GetDragDropPayload();
            active && active->IsDataType("KROM_EDITOR_ENTITY"))
        {
            ImGui::GetWindowDrawList()->AddLine(
                ImVec2(hierarchyWindow->InnerRect.Min.x, listEnd.y),
                ImVec2(hierarchyWindow->InnerRect.Max.x, listEnd.y),
                ImGui::GetColorU32(theme::kAccentHover), 2.f);
        }
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(
                "KROM_EDITOR_ENTITY", ImGuiDragDropFlags_AcceptNoDrawDefaultRect))
        {
            if (payload->DataSize == sizeof(EntityID))
            {
                const EntityID dragged = *static_cast<const EntityID*>(payload->Data);
                MoveEntityInHierarchy(ctx, dragged, NULL_ENTITY, NULL_ENTITY, true);
            }
        }
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(
                "KROM_ASSET_PREFAB", ImGuiDragDropFlags_AcceptNoDrawDefaultRect))
        {
            // Prefab auf oberster Ebene anlegen.
            if (const char* prefabPath = static_cast<const char*>(payload->Data); prefabPath && prefabPath[0] != '\0')
                SpawnPrefabAsset(ctx, PrefabPayloadPath(ctx, prefabPath));
        }
        ImGui::EndDragDropTarget();
    }

    if (ImGui::BeginPopupContextWindow("SceneCreateContext##editor",
                                       ImGuiPopupFlags_MouseButtonRight))
    {
        if (ctx.state.selectedEntity.IsValid() &&
            ctx.world.IsAlive(ctx.state.selectedEntity))
        {
            if (ImGui::MenuItem(TranslateLabel("common.duplicate", "Duplizieren").c_str()))
                DuplicateSelectedEntityHierarchies(ctx);
            if (ImGui::MenuItem(TranslateLabel("common.move_up", "Nach oben").c_str()))
            {
                MoveEntityInSiblingOrder(ctx, ctx.state.selectedEntity, -1);
            }
            if (ImGui::MenuItem(TranslateLabel("common.move_down", "Nach unten").c_str()))
            {
                MoveEntityInSiblingOrder(ctx, ctx.state.selectedEntity, 1);
            }
            ImGui::Separator();
            if (ImGui::MenuItem(TranslateLabel("common.delete", "Loeschen").c_str()))
                ctx.state.deleteConfirmOpen = true;
            if (FindOutermostPrefabInstanceRoot(ctx, ctx.state.selectedEntity).IsValid())
            {
                if (ImGui::MenuItem(TranslateLabel("prefab.reset_instance", "Instanz auf Prefab zuruecksetzen").c_str()))
                    engine::addons::editor::ResetPrefabInstanceOverrides(ctx, ctx.state.selectedEntity);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", Translate("prefab.reset_instance_tip"));
                if (ImGui::MenuItem(TranslateLabel("prefab.unpack", "Prefab entkoppeln").c_str()))
                    UnpackPrefabInstance(ctx, ctx.state.selectedEntity);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", Translate("prefab.unpack_tip"));
            }
            ImGui::Separator();
        }

        // New entities become children of the selection, else go to the end of the root level.
        const EntityID createParent =
            ctx.state.selectedEntity.IsValid() && ctx.world.IsAlive(ctx.state.selectedEntity)
                ? ctx.state.selectedEntity : NULL_ENTITY;
        if (ImGui::BeginMenu(TranslateLabel("common.create", "Erstellen").c_str()))
        {
            if (ImGui::MenuItem(TranslateLabel("hierarchy.empty_entity", "Leere Entity").c_str()))
                CreateEmptyEntity(ctx, "Entity", createParent);
            if (ImGui::MenuItem(TranslateLabel("hierarchy.folder", "Ordner").c_str()))
                CreateFolderEntity(ctx, Translate("hierarchy.folder_name"), createParent);
            DrawCreateMeshMenu(ctx, createParent);
            DrawCreate2DMenu(ctx, createParent);

            ImGui::Separator();
            DrawCreateCameraItems(ctx, createParent);

            ImGui::Separator();
            if (ImGui::MenuItem(TranslateLabel("component.directional_light", "Directional Light").c_str()))
                CreateLightEntity(ctx, LightType::Directional, createParent);
            if (ImGui::MenuItem(TranslateLabel("component.point_light", "Point Light").c_str()))
                CreateLightEntity(ctx, LightType::Point, createParent);
            if (ImGui::MenuItem(TranslateLabel("component.spot_light", "Spot Light").c_str()))
                CreateLightEntity(ctx, LightType::Spot, createParent);
            if (ImGui::MenuItem(TranslateLabel("component.area_light", "Area Light").c_str()))
                CreateLightEntity(ctx, LightType::Area, createParent);

            ImGui::Separator();
            if (ImGui::MenuItem(TranslateLabel("hierarchy.post_process_volume", "Post-Process Volume").c_str()))
                CreatePostProcessVolumeEntity(ctx, createParent);
            DrawExtensionCreateEntries(ctx, createParent);
            ImGui::EndMenu();
        }
        ImGui::EndPopup();
    }

    // Auto-scroll while dragging an entity near the top or bottom edge.
    if (const ImGuiPayload* active = ImGui::GetDragDropPayload();
        active && active->IsDataType("KROM_EDITOR_ENTITY"))
    {
        const ImRect inner = hierarchyWindow->InnerRect;
        const ImGuiIO& io = ImGui::GetIO();
        const float edge = std::max(24.f, ImGui::GetFrameHeight() * 1.5f);
        if (io.MousePos.x >= inner.Min.x && io.MousePos.x <= inner.Max.x &&
            io.MousePos.y >= inner.Min.y && io.MousePos.y <= inner.Max.y)
        {
            float strength = 0.f;
            if (io.MousePos.y < inner.Min.y + edge)
                strength = -(inner.Min.y + edge - io.MousePos.y) / edge;
            else if (io.MousePos.y > inner.Max.y - edge)
                strength = (io.MousePos.y - (inner.Max.y - edge)) / edge;
            if (strength != 0.f)
            {
                constexpr float kMaxScrollSpeed = 900.f; // pixels per second at the very edge
                const float step = std::clamp(strength, -1.f, 1.f) * kMaxScrollSpeed * io.DeltaTime;
                ImGui::SetScrollY(std::clamp(ImGui::GetScrollY() + step, 0.f, ImGui::GetScrollMaxY()));
            }
        }
    }

    ctx.hierarchyPanelWidth = ImGui::GetWindowWidth();
    ImGui::End();
    if (hierarchyStateChanged && ctx.saveEditorSettings)
        ctx.saveEditorSettings();
}

} // namespace detail

} // namespace engine::renderer::addons::editor

#endif // KROM_EDITOR_HAS_IMGUI
