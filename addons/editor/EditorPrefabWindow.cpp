// =============================================================================
// KROM Engine - addons/editor/EditorPrefabWindow.cpp
// Prefab Live-Link (ResolvePrefabBindings). Bearbeitet werden Prefabs im Prefab-Modus (EnterPrefabMode).
// =============================================================================
#include "EditorOverrideMarkers.hpp"
#include "EditorPrefabWindow.hpp"
#include <utility>
#include "addons/editor/EditorLocalization.hpp"
#include "core/PathUtf8.hpp"
#include "EditorFeature.hpp"
#include "EditorCommands.hpp"
#include "EditorComponents.hpp"
#include "EditorMaterialLibrary.hpp"

#include "addons/prefab/Prefab.hpp"
#include "addons/prefab/PrefabInstanceComponent.hpp"
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "addons/mesh_renderer/MeshRendererSerialization.hpp"
#include "assets/AssetRegistry.hpp"
#include "assets/AssetPipeline.hpp"
#include "ecs/World.hpp"
#include "core/Logger.hpp"
#include "renderer/RenderLayers.hpp"

#ifdef KROM_EDITOR_HAS_IMGUI
#include "imgui.h"
#endif

#include "core/AtomicTextFile.hpp"
#include <fstream>
#include <algorithm>
#include <unordered_set>
#include <cfloat>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace engine::addons::editor {

using renderer::addons::editor::Translate;

using EditorFrameContext = engine::renderer::addons::editor::EditorFrameContext;

// ============================================================================
//  Interne Hilfsfunktionen
// ============================================================================

namespace {

// Loest einen relativen Asset-Pfad zu einem absoluten Pfad auf.
std::filesystem::path ResolveAbsPath(const EditorFrameContext& ctx,
                                     const std::string& relPath)
{
    std::filesystem::path p = PathFromUtf8(relPath);
    if (p.is_absolute()) return p;
    if (!ctx.currentProjectRoot.empty())
        return PathFromUtf8(ctx.currentProjectRoot) / "Assets" / p;
    return p;
}

} // namespace

// ============================================================================
//  ResolvePrefabBindings — Live-Link Kern
// ============================================================================

namespace {
bool ReadOverrideSource(EditorFrameContext& ctx, EntityID root, OverridePreview& result,
                        prefab::OverridePlan& plan, int index, bool apply)
{
    const auto* link = std::as_const(ctx.world).Get<PrefabInstanceComponent>(root);
    if (!link || link->prefabAssetPath.empty()) return false;
    std::error_code ec;
    result.file = std::filesystem::canonical(ResolveAbsPath(ctx, link->prefabAssetPath), ec);
    if (ec || result.file.extension() != ".prefab") return false;
    if (!ctx.currentProjectRoot.empty())
    {
        const auto dir = std::filesystem::canonical(PathFromUtf8(ctx.currentProjectRoot) / "Assets", ec);
        const auto relative = result.file.lexically_relative(dir);
        if (ec || relative.empty() || *relative.begin() == "..") return false;
    }
    std::ifstream in(result.file, std::ios::binary);
    result.bytes.assign(std::istreambuf_iterator<char>(in), {});
    prefab::PrefabAsset source;
    if (!in || !prefab::DeserializePrefabFromJson(result.bytes, ctx.registry, source) ||
        !prefab::PlanOverrides(ctx.world, root, ctx.registry, ctx.scriptRegistry, source, plan, index, apply))
        return false;
    result.fields = plan.fields;
    return true;
}

bool WriteChecked(const std::filesystem::path& path, const std::string& expected, const std::string& next)
{
    std::ifstream in(path, std::ios::binary);
    std::string bytes(std::istreambuf_iterator<char>(in), {});
    if (!in || bytes != expected) return false;
    in.close();
    return WriteTextFileAtomically(path, next);
}
} // namespace

bool InspectOverrides(EditorFrameContext& ctx, EntityID root, OverridePreview& result)
{
    prefab::OverridePlan plan;
    return ReadOverrideSource(ctx, root, result, plan, -1, false);
}

bool EditOverrides(EditorFrameContext& ctx, EntityID root, const OverridePreview& preview, int index, bool apply)
{
    using namespace renderer::addons::editor;
    prefab::OverridePlan plan;
    OverridePreview now;
    if (ctx.playActive || IsInPrefabMode(ctx.state) || index < -1 || index >= int(preview.fields.size()) ||
        preview.fields.empty() || !ReadOverrideSource(ctx, root, now, plan, index, apply) ||
        preview.file != now.file || preview.bytes != now.bytes || preview.fields != now.fields) return false;
    for (size_t i = 0; i < now.fields.size(); ++i)
        if ((index < 0 || int(i) == index) && now.fields[i].conflict) return false;
    const char* label = apply ? "override.apply" : "override.revert";
    if (!BeginEditorTransaction(ctx, label)) return false;
    const auto after = apply ? prefab::SerializePrefabToJson(plan.source) : now.bytes;
    if (apply && !WriteChecked(now.file, now.bytes, after))
    {
        CommitEditorTransaction(ctx);
        return false;
    }
    const bool recorded = EditPrefabInstanceTree(ctx, label, root, [&] {
        prefab::CommitOverrides(ctx.world, root, ctx.registry, ctx.scriptRegistry, plan, index);
        if (!apply && ctx.assetPipeline)
        {
            auto affected = CollectPrefabInstanceEntities(ctx, root);
            engine::addons::mesh_renderer::ResolveMeshAssetBindings(*ctx.assetPipeline, ctx.registry, ctx.world, affected);
            ResolveMaterialAssetBindings(ctx, affected);
        }
        return true;
    });
    if (!recorded)
    {
        if (apply && !WriteChecked(now.file, after, now.bytes)) ctx.lastFileMessage = Translate("override.stale");
        CommitEditorTransaction(ctx);
        return false;
    }
    if (apply)
        AddEditorTransactionOperation(ctx, {
            [file = now.file, before = now.bytes, after](EditorFrameContext&) { return WriteChecked(file, after, before); },
            [file = now.file, before = now.bytes, after](EditorFrameContext&) { return WriteChecked(file, before, after); }});
    return CommitEditorTransaction(ctx);
}

#ifdef KROM_EDITOR_HAS_IMGUI
namespace {
const OverridePreview* markers = nullptr;
int markerFrame = -1;
}

void MarkOverride(EntityID entity, std::string_view property)
{
    if (!markers || markerFrame != ImGui::GetFrameCount()) return;
    for (const auto& field : markers->fields)
    {
        if (field.entity != entity || (field.path != property &&
            !(field.path.starts_with(property) && field.path[property.size()] == '/'))) continue;
        const auto p = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine({p.x-3, p.y+2}, {p.x-3, p.y+ImGui::GetFrameHeight()-2},
            field.conflict ? IM_COL32(245,108,76,255) : IM_COL32(88,185,255,255), 3.f);
        return;
    }
}

void DrawOverrides(EditorFrameContext& ctx, EntityID root, EntityID selected)
{
    const bool expanded = ImGui::CollapsingHeader(Translate("override.title"));
    const bool opened = ImGui::IsItemToggledOpen();
    static OverridePreview preview;
    static double refreshAt = 0;
    static std::string project, scene;
    static EntityID last = NULL_ENTITY;
    static bool valid = false;
    if ((expanded && ImGui::SmallButton(Translate("refs.refresh"))) || root != last || opened ||
        project != ctx.currentProjectRoot || scene != ctx.currentEditorSceneName ||
        (!ImGui::IsAnyItemActive() && (ImGui::GetTime() >= refreshAt || ImGui::IsMouseReleased(0))))
    {
        project = ctx.currentProjectRoot;
        scene = ctx.currentEditorSceneName;
        last = root;
        refreshAt = ImGui::GetTime() + 1.0;
        valid = InspectOverrides(ctx, root, preview);
    }
    markers = valid ? &preview : nullptr;
    markerFrame = ImGui::GetFrameCount();
    if (!expanded) return;
    if (!valid) { ImGui::TextWrapped("%s", Translate("override.stale")); return; }
    ImGui::SameLine();
    ImGui::TextDisabled("%zu", preview.fields.size());
    if (preview.fields.empty()) return;
    int index = -2;
    bool apply = false;
    const auto buttons = [&](int row, bool conflict) {
        ImGui::PushID(row);
        ImGui::BeginDisabled(conflict || ctx.playActive);
        if (ImGui::SmallButton(Translate(row < 0 ? "override.all" : "override.apply"))) { index = row; apply = true; }
        ImGui::SameLine();
        if (ImGui::SmallButton(Translate(row < 0 ? "override.reset" : "override.revert"))) index = row;
        ImGui::EndDisabled();
        ImGui::PopID();
    };
    buttons(-1, std::any_of(preview.fields.begin(), preview.fields.end(), [](const auto& f) {return f.conflict;}));
    for (size_t i = 0; i < preview.fields.size(); ++i)
    {
        const auto& field = preview.fields[i];
        const auto* name = ctx.world.IsAlive(field.entity) ? std::as_const(ctx.world).Get<NameComponent>(field.entity) : nullptr;
        ImGui::Separator();
        ImGui::TextColored(field.conflict ? ImVec4(1,.4f,.3f,1) : ImVec4(.4f,.8f,1,1),
            "%s %s %s", field.entity == selected ? "*" : "", name ? name->name.c_str() : field.record.c_str(), field.path.c_str());
        ImGui::TextWrapped("%s  %s", Translate("override.source"), field.source.c_str());
        ImGui::TextWrapped("%s  %s", Translate("override.local"), field.instance.c_str());
        if (field.conflict) ImGui::TextWrapped("%s", Translate("override.stale"));
        buttons(int(i), field.conflict);
    }
    if (index != -2)
    {
        valid = EditOverrides(ctx, root, preview, index, apply);
        if (valid) last = NULL_ENTITY;
        markers = nullptr;
    }
}
#endif

bool ResetPrefabInstanceOverrides(EditorFrameContext& ctx, EntityID entity)
{
    for (size_t depth=0; entity.IsValid() && depth<=ctx.world.EntityCount(); ++depth)
    {
        if (const auto* link=std::as_const(ctx.world).Get<PrefabInstanceComponent>(entity))
        {
            engine::addons::prefab::PrefabAsset prefab; std::string error;
            if (!engine::addons::prefab::LoadPrefabFromFile(ResolveAbsPath(ctx,link->prefabAssetPath),ctx.registry,prefab,&error))
            { ctx.lastFileMessage=Translate("prefab.load_failed_prefix")+error; return false; }
            using namespace engine::renderer::addons::editor;
            bool synchronized = false;
            const auto* sceneTag = std::as_const(ctx.world).Get<EditorSceneTagComponent>(entity);
            const std::string sceneName = sceneTag ? sceneTag->sceneName : std::string{};
            const bool changed = EditPrefabInstanceTree(ctx, "history.reset_prefab", entity, [&] {
                synchronized = engine::addons::prefab::SynchronizePrefabInstance(
                    ctx.world, entity, prefab, ctx.registry, ctx.scriptRegistry, &error, false);
                if (!synchronized)
                    return false;
                const auto affected = CollectPrefabInstanceEntities(ctx, entity);
                if (!sceneName.empty())
                {
                    for (const EntityID target : affected)
                        if (!ctx.world.Has<EditorSceneTagComponent>(target))
                            ctx.world.Add<EditorSceneTagComponent>(target, EditorSceneTagComponent{sceneName});
                }
                if (ctx.assetPipeline)
                    engine::addons::mesh_renderer::ResolveMeshAssetBindings(
                        *ctx.assetPipeline, ctx.registry, ctx.world, affected);
                ResolveMaterialAssetBindings(ctx, affected);
                return true;
            });
            if (!synchronized) ctx.lastFileMessage=Translate("prefab.reset_failed_prefix")+error;
            return changed && synchronized;
        }
        const auto* parent=std::as_const(ctx.world).Get<ParentComponent>(entity);
        entity=parent ? parent->parent : NULL_ENTITY;
    }
    return false;
}

void ResolvePrefabBindings(EditorFrameContext& ctx, const std::filesystem::path& changedPath)
{
    std::vector<EntityID> roots;
    ctx.world.ForEachAlive([&](EntityID id) {
        if (const auto* link = std::as_const(ctx.world).Get<PrefabInstanceComponent>(id); link && !link->prefabAssetPath.empty())
            roots.push_back(id);
    });
    // Outer instances first; refresh nested instances after their parent hierarchy.
    auto depth = [&](EntityID id) {
        size_t d = 0;
        while (const auto* parent = std::as_const(ctx.world).Get<ParentComponent>(id))
        {
            id = parent->parent;
            if (++d > ctx.world.EntityCount()) break;
        }
        return d;
    };
    std::stable_sort(roots.begin(), roots.end(), [&](EntityID a, EntityID b) { return depth(a) < depth(b); });
    std::vector<EntityID> synchronized;
    std::unordered_set<uint32_t> synchronizedSet;
    for (size_t i = 0; i < roots.size(); ++i)
    {
        const auto root = roots[i];
        const auto* link = std::as_const(ctx.world).Get<PrefabInstanceComponent>(root);
        if (!link) continue;
        const auto path = ResolveAbsPath(ctx, link->prefabAssetPath);
        bool recursive = false;
        auto cursor = root;
        size_t ancestryDepth = 0;
        while (const auto* parent = std::as_const(ctx.world).Get<ParentComponent>(cursor))
        {
            cursor = parent->parent;
            if (++ancestryDepth > ctx.world.EntityCount()) { recursive = true; break; }
            if (const auto* ancestor = std::as_const(ctx.world).Get<PrefabInstanceComponent>(cursor))
            {
                std::error_code ec;
                if (std::filesystem::equivalent(path, ResolveAbsPath(ctx, ancestor->prefabAssetPath), ec))
                { recursive = true; break; }
            }
        }
        if (recursive)
        {
            Debug::LogWarning("ResolvePrefabBindings: rekursive Prefab-Verknuepfung '%s'", PathToUtf8(path).c_str());
            continue;
        }
        if (!changedPath.empty())
        {
            std::error_code ec;
            if (!std::filesystem::equivalent(path, changedPath, ec)) continue;
        }
        engine::addons::prefab::PrefabAsset prefab;
        std::string error;
        const auto* sceneTag = std::as_const(ctx.world).Get<renderer::addons::editor::EditorSceneTagComponent>(root);
        const std::string sceneName = sceneTag ? sceneTag->sceneName : std::string{};
        if (!engine::addons::prefab::LoadPrefabFromFile(path, ctx.registry, prefab, &error) ||
            !engine::addons::prefab::SynchronizePrefabInstance(ctx.world, root, prefab, ctx.registry, ctx.scriptRegistry, &error))
            Debug::LogWarning("ResolvePrefabBindings: '%s': %s", PathToUtf8(path).c_str(), error.c_str());
        // Keep newly inherited nodes in the same editor scene as their root, and
        // remember the instance's nodes for the asset pass below.
        {
            std::vector<EntityID> stack{root};
            while (!stack.empty())
            {
                const auto entity = stack.back(); stack.pop_back();
                if (!ctx.world.IsAlive(entity))
                    continue;
                // A nested instance synchronized later may have gained new children.
                if (synchronizedSet.insert(entity.value).second)
                    synchronized.push_back(entity);
                if (!sceneName.empty() && !ctx.world.Has<renderer::addons::editor::EditorSceneTagComponent>(entity))
                    ctx.world.Add<renderer::addons::editor::EditorSceneTagComponent>(entity,
                        renderer::addons::editor::EditorSceneTagComponent{sceneName});
                if (const auto* children = std::as_const(ctx.world).Get<ChildrenComponent>(entity))
                    stack.insert(stack.end(), children->children.begin(), children->children.end());
            }
        }
        // A source update may have introduced nested instances.
        ctx.world.ForEachAlive([&](EntityID id) {
            if (ctx.world.Has<PrefabInstanceComponent>(id) && std::find(roots.begin(), roots.end(), id) == roots.end())
                roots.push_back(id);
        });
    }
    // Only the synchronized instances changed; an empty span would mean the whole scene.
    if (synchronized.empty())
        return;
    if (ctx.assetPipeline)
        engine::addons::mesh_renderer::ResolveMeshAssetBindings(*ctx.assetPipeline, ctx.registry, ctx.world, synchronized);
    ResolveMaterialAssetBindings(ctx, synchronized);
}

} // namespace engine::addons::editor
