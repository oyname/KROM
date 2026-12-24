#include "addons/editor/EditorParticleWindow.hpp"
#include <utility>

#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/editor/EditorAnimationWindow.hpp"
#include "addons/editor/EditorAssetBrowser.hpp"
#include "addons/editor/EditorCard.hpp"
#include "addons/editor/EditorCommands.hpp"
#include "addons/editor/EditorComponents.hpp"
#include "addons/editor/EditorFileHistory.hpp"
#include "addons/editor/EditorFileNaming.hpp"
#include "addons/editor/EditorIcons.hpp"
#include "addons/editor/EditorLocalization.hpp"
#include "addons/editor/EditorParticleTemplates.hpp"
#include "addons/editor/EditorPrefabWindow.hpp"
#include "addons/editor/EditorPreferences.hpp"
#include "addons/editor/EditorTheme.hpp"
#include "addons/editor/EditorUIInternal.hpp"
#include "addons/editor/EditorValueClipboard.hpp"
#include "addons/lighting/LightingComponents.hpp"
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "addons/particles/ParticleComponents.hpp"
#include "addons/particles/ParticleSystem.hpp"
#include "addons/prefab/Prefab.hpp"
#include "addons/prefab/PrefabInstanceComponent.hpp"
#include "assets/AssetPipeline.hpp"
#include "core/PathUtf8.hpp"
#include "ecs/Components.hpp"
#include "imgui_internal.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <random>
#include <unordered_map>
#include <unordered_set>

namespace engine::renderer::addons::editor {

namespace prefab = engine::addons::prefab;

namespace {

constexpr float kStep = 1.f / 60.f;          // fixed step of the preview simulation
constexpr uint32_t kSeed = 0x2545F491u;       // same seed every run: same picture at the same time
constexpr int kMaxStepsPerFrame = 1200;       // 20 s of effect time; longer jumps finish over several frames
constexpr float kFovDeg = 35.f;
constexpr std::array<float, 5> kSpeeds{0.1f, 0.25f, 0.5f, 1.f, 2.f};

struct Document
{
    uint64_t id = 0u;                         // undo steps refer to it; a path can change
    std::string path;                         // relative to Assets
    std::filesystem::path file;
    bool open = true;
    prefab::PrefabAsset prefab;               // working copy
    bool dirty = false;
    bool saveFailed = false;
    std::filesystem::file_time_type stamp{};
    std::string selected;                     // record id of the selected object
    std::unordered_set<std::string> hidden;   // record ids left out of the preview (not saved)

    // Undo: the state before the running edit, recorded once it rests.
    bool editing = false;
    bool dirtyBefore = false;
    prefab::PrefabAsset before;
};

struct ListEntry
{
    EntityID entity = NULL_ENTITY;
    std::string recordId;
    std::string name;
    int depth = 0;
    bool emitter = false;
};

struct WindowState
{
    std::vector<std::unique_ptr<Document>> docs;
    uint64_t nextId = 1u;
    uint64_t active = 0u;
    uint64_t bringToFront = 0u;
    int visibleFrame = -10;
    double nextCheck = 0.0;

    // Hidden copy of the active document
    uint64_t copyDoc = 0u;
    EntityID copyRoot = NULL_ENTITY;
    std::vector<ListEntry> list;
    int copyAge = 0;                          // frames since it was made (world transforms follow)
    std::vector<std::pair<EntityID, ParticleEmitterComponent>> shown;   // values the simulation last saw

    // Simulation and playback
    std::unique_ptr<particles::ParticleSystem> sim;
    std::unordered_set<EntityID> emitters;
    int steps = 0;                            // simulated steps since the start
    bool simStarted = false;                  // the update at time 0 (prewarm, first burst) ran
    float time = 0.f;                         // playhead, seconds
    double passed = 0.;                       // finished runs of the timeline before it (endless repeat)
    bool playing = true;
    bool repeat = true;
    int speed = 3;                            // index in kSpeeds
    double simMs = 0.0;

    std::unordered_set<EntityID> simulated;   // emitters the simulation runs (hidden ones left out)

    // List: renaming and dragging
    std::string renaming;                     // record id being renamed
    char renameText[128] = {};
    bool renameFocus = false;

    // Preview rectangle (last frame) and the gizmo on the selected object
    ImVec2 previewMin{0.f, 0.f};
    ImVec2 previewSize{1.f, 1.f};
    bool previewHovered = false;
    EntityID gizmoEntity = NULL_ENTITY;
    // Stands at the spawn point of the root for the gizmo: the root itself stays at the
    // origin, moving it changes the spawn offset of its emitter.
    EntityID rootHandle = NULL_ENTITY;
    math::Vec3 handlePosition{};   // as last set here; different = moved by the gizmo
    math::Quat handleRotation{};
    bool orbitBlocked = false;                // the press started on a gizmo handle

    // Camera
    float yawDeg = 30.f, pitchDeg = 18.f;
    float distance = 6.f;
    math::Vec3 center{0.f, 1.f, 0.f};
    bool framed = false;

    // Question about unsaved changes
    uint64_t askDoc = 0u;
    bool askWindow = false;
    bool openQuestion = false;
};

WindowState& W()
{
    static WindowState state;
    return state;
}

Document* FindDoc(uint64_t id)
{
    for (const auto& doc : W().docs)
        if (doc->id == id)
            return doc.get();
    return nullptr;
}

Document* FindDoc(const std::string& path)
{
    for (const auto& doc : W().docs)
        if (doc->path == path)
            return doc.get();
    return nullptr;
}

Document* ActiveDoc()
{
    Document* doc = FindDoc(W().active);
    return doc && doc->open ? doc : nullptr;
}

bool WindowVisible()
{
    return W().visibleFrame >= ImGui::GetFrameCount() - 1;
}

std::filesystem::file_time_type StampOf(const std::filesystem::path& file)
{
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(file, ec);
    return ec ? std::filesystem::file_time_type{} : stamp;
}

// Same id as the copy's PrefabSourceComponent (older files have none stored).
prefab::PrefabEntityRecord* FindRecord(prefab::PrefabAsset& asset, const std::string& id)
{
    for (size_t i = 0; i < asset.records.size(); ++i)
    {
        prefab::PrefabEntityRecord& record = asset.records[i];
        if (record.id.empty() ? id == "legacy-" + std::to_string(i) : record.id == id)
            return &record;
    }
    return nullptr;
}

int IndexOf(prefab::PrefabAsset& asset, const std::string& id)
{
    const prefab::PrefabEntityRecord* record = FindRecord(asset, id);
    return record ? static_cast<int>(record - asset.records.data()) : -1;
}

// ---------------------------------------------------------------------------
// Building the effect: records are added, copied, removed and moved in the
// working copy; the list and the preview are made again from it.
// ---------------------------------------------------------------------------
std::string NewRecordId()
{
    static std::mt19937_64 random{std::random_device{}()};
    char text[32];
    std::snprintf(text, sizeof(text), "pe-%016llx", static_cast<unsigned long long>(random()));
    return text;
}

// Records without a stored id are known by their position ("legacy-<i>"), also to
// instances in scenes. Before records move they keep that id for good.
void PinRecordIds(prefab::PrefabAsset& asset)
{
    for (size_t i = 0; i < asset.records.size(); ++i)
        if (asset.records[i].id.empty())
            asset.records[i].id = "legacy-" + std::to_string(i);
}

bool InSubtree(const prefab::PrefabAsset& asset, int index, int top)
{
    for (size_t guard = 0; index >= 0 && static_cast<size_t>(index) < asset.records.size() && guard <= asset.records.size(); ++guard)
    {
        if (index == top)
            return true;
        index = asset.records[static_cast<size_t>(index)].parentIndex;
    }
    return false;
}

// Keeps the records in 'order' (old indices) in that order and drops the others.
void Permute(prefab::PrefabAsset& asset, const std::vector<int>& order)
{
    std::vector<int> newIndex(asset.records.size(), -1);
    for (size_t k = 0; k < order.size(); ++k)
        newIndex[static_cast<size_t>(order[k])] = static_cast<int>(k);
    std::vector<prefab::PrefabEntityRecord> records;
    records.reserve(order.size());
    for (const int old : order)
    {
        prefab::PrefabEntityRecord record = std::move(asset.records[static_cast<size_t>(old)]);
        record.parentIndex = record.parentIndex >= 0 && static_cast<size_t>(record.parentIndex) < newIndex.size()
            ? newIndex[static_cast<size_t>(record.parentIndex)] : -1;
        records.push_back(std::move(record));
    }
    const int root = asset.rootIndex < newIndex.size() ? newIndex[asset.rootIndex] : -1;
    asset.records = std::move(records);
    asset.rootIndex = root >= 0 ? static_cast<uint32_t>(root) : 0u;
}

// Hierarchy order: a parent before its children, siblings as they come.
void Normalize(prefab::PrefabAsset& asset)
{
    const int count = static_cast<int>(asset.records.size());
    std::vector<std::vector<int>> children(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i)
    {
        const int parent = asset.records[static_cast<size_t>(i)].parentIndex;
        if (parent >= 0 && parent < count && parent != i)
            children[static_cast<size_t>(parent)].push_back(i);
    }
    std::vector<int> order;
    std::vector<bool> seen(static_cast<size_t>(count), false);
    std::function<void(int)> visit = [&](int i) {
        if (seen[static_cast<size_t>(i)])
            return;
        seen[static_cast<size_t>(i)] = true;
        order.push_back(i);
        for (const int child : children[static_cast<size_t>(i)])
            visit(child);
    };
    if (asset.rootIndex < asset.records.size())
        visit(static_cast<int>(asset.rootIndex));
    for (int i = 0; i < count; ++i)
        visit(i);
    Permute(asset, order);
}

std::string UniqueName(const prefab::PrefabAsset& asset, const std::string& base)
{
    // The root carries the effect's name; objects below it may repeat it.
    const auto taken = [&](const std::string& name) {
        for (size_t i = 0; i < asset.records.size(); ++i)
            if (i != asset.rootIndex && asset.records[i].name == name)
                return true;
        return false;
    };
    if (!taken(base))
        return base;
    for (int n = 2;; ++n)
        if (const std::string name = base + " " + std::to_string(n); !taken(name))
            return name;
}

// Puts the object 'top' with everything below it under 'parent', before the
// sibling 'before' (-1: as the last child).
void PlaceSubtree(prefab::PrefabAsset& asset, int top, int parent, int before)
{
    asset.records[static_cast<size_t>(top)].parentIndex = parent;
    std::vector<int> moved, order;
    for (int i = 0; i < static_cast<int>(asset.records.size()); ++i)
        (InSubtree(asset, i, top) ? moved : order).push_back(i);
    const auto at = before >= 0 ? std::find(order.begin(), order.end(), before) : order.end();
    order.insert(at, moved.begin(), moved.end());
    Permute(asset, order);
    Normalize(asset);
}

// Adds records below the root; returns the id of the first.
std::string AddRecords(prefab::PrefabAsset& asset, std::vector<prefab::PrefabEntityRecord> records)
{
    PinRecordIds(asset);
    std::string first;
    for (auto& record : records)
    {
        record.id = NewRecordId();
        record.parentIndex = static_cast<int32_t>(asset.rootIndex);
        record.name = UniqueName(asset, record.name);
        if (first.empty())
            first = record.id;
        asset.records.push_back(std::move(record));
    }
    Normalize(asset);
    return first;
}

// Copies the object with everything below it, right after it; returns the copy's id.
std::string DuplicateRecord(prefab::PrefabAsset& asset, const std::string& id)
{
    PinRecordIds(asset);
    const int top = IndexOf(asset, id);
    if (top < 0 || top == static_cast<int>(asset.rootIndex))
        return {};
    const int parent = asset.records[static_cast<size_t>(top)].parentIndex;
    std::vector<int> source;
    for (int i = 0; i < static_cast<int>(asset.records.size()); ++i)
        if (InSubtree(asset, i, top))
            source.push_back(i);
    // The next sibling after the original (records are in hierarchy order).
    int before = -1;
    for (int i = source.back() + 1; i < static_cast<int>(asset.records.size()); ++i)
        if (asset.records[static_cast<size_t>(i)].parentIndex == parent)
        {
            before = i;
            break;
        }
    const int offset = static_cast<int>(asset.records.size());
    std::unordered_map<int, int> copyOf;
    for (size_t k = 0; k < source.size(); ++k)
        copyOf[source[k]] = offset + static_cast<int>(k);
    for (const int old : source)
    {
        prefab::PrefabEntityRecord copy = asset.records[static_cast<size_t>(old)];
        copy.id = NewRecordId();
        copy.sourceGuid.clear();   // references inside the prefab keep pointing at the original
        if (old == top)
            copy.name = UniqueName(asset, copy.name);
        else
            copy.parentIndex = copyOf[copy.parentIndex];
        asset.records.push_back(std::move(copy));
    }
    const std::string copyId = asset.records[static_cast<size_t>(offset)].id;
    PlaceSubtree(asset, offset, parent, before);
    return copyId;
}

bool DeleteRecord(prefab::PrefabAsset& asset, const std::string& id)
{
    PinRecordIds(asset);
    const int top = IndexOf(asset, id);
    if (top < 0 || top == static_cast<int>(asset.rootIndex))
        return false;
    std::vector<int> order;
    for (int i = 0; i < static_cast<int>(asset.records.size()); ++i)
        if (!InSubtree(asset, i, top))
            order.push_back(i);
    Permute(asset, order);
    return true;
}

// Drag in the list: before the target, as its sibling; on the root: last child of it.
bool MoveRecord(prefab::PrefabAsset& asset, const std::string& id, const std::string& targetId)
{
    PinRecordIds(asset);
    const int top = IndexOf(asset, id);
    const int target = IndexOf(asset, targetId);
    const int root = static_cast<int>(asset.rootIndex);
    if (top < 0 || target < 0 || top == root || top == target || InSubtree(asset, target, top))
        return false;
    if (target == root)
        PlaceSubtree(asset, top, root, -1);
    else
        PlaceSubtree(asset, top, asset.records[static_cast<size_t>(target)].parentIndex, target);
    return true;
}

// ---------------------------------------------------------------------------
// Hidden copy
// ---------------------------------------------------------------------------
void DestroyCopy(EditorFrameContext& ctx)
{
    WindowState& w = W();
    if (w.copyRoot.IsValid() && ctx.world.IsAlive(w.copyRoot) && ctx.world.Has<EditorRuntimeGizmoTag>(w.copyRoot))
        prefab::DestroyPrefabInstanceFromRoot(ctx.world, w.copyRoot);
    if (w.rootHandle.IsValid() && ctx.world.IsAlive(w.rootHandle) && ctx.world.Has<EditorRuntimeGizmoTag>(w.rootHandle))
        ctx.world.DestroyEntity(w.rootHandle);
    w.rootHandle = NULL_ENTITY;
    w.copyRoot = NULL_ENTITY;
    w.copyDoc = 0u;
    w.list.clear();
    w.shown.clear();
    w.emitters.clear();
    w.simulated.clear();
    w.gizmoEntity = NULL_ENTITY;
    w.sim.reset();
    w.steps = 0;
}

void CollectList(EditorFrameContext& ctx, EntityID entity, int depth)
{
    WindowState& w = W();
    ListEntry entry;
    entry.entity = entity;
    entry.depth = depth;
    if (const auto* source = std::as_const(ctx.world).Get<PrefabSourceComponent>(entity))
        entry.recordId = source->recordId;
    if (const auto* name = std::as_const(ctx.world).Get<NameComponent>(entity))
        entry.name = name->name;
    entry.emitter = ctx.world.Has<ParticleEmitterComponent>(entity);
    w.list.push_back(entry);
    if (entry.emitter)
        w.emitters.insert(entity);
    if (const auto* children = std::as_const(ctx.world).Get<ChildrenComponent>(entity))
        for (const EntityID child : children->children)
            CollectList(ctx, child, depth + 1);
}

// The copy lives in the scene world, but only the preview sees it: it is an editor
// object (no hierarchy, no saving, no scene particles) on the preview's render layer.
bool EnsureCopy(EditorFrameContext& ctx, Document& doc)
{
    WindowState& w = W();
    if (w.copyDoc == doc.id && w.copyRoot.IsValid() && ctx.world.IsAlive(w.copyRoot) &&
        ctx.world.Has<EditorRuntimeGizmoTag>(w.copyRoot))
        return true;
    DestroyCopy(ctx);
    if (doc.prefab.Empty() || doc.prefab.rootIndex >= doc.prefab.records.size())
        return false;

    const prefab::PrefabEntityRecord& rootRecord = doc.prefab.records[doc.prefab.rootIndex];
    prefab::PrefabInstantiateOptions options;
    options.replaceRootTransform = true;   // the effect stands at the origin of the preview
    options.rotation = rootRecord.localRotation;
    options.scale = rootRecord.localScale;
    const prefab::PrefabInstance instance = prefab::InstantiatePrefab(ctx.world, doc.prefab, options);
    if (!instance.IsValid())
        return false;
    for (const EntityID id : instance.entities)
    {
        if (!id.IsValid())
            continue;
        ctx.world.Add<EditorRuntimeGizmoTag>(id);
        if (!ctx.world.Has<WorldTransformComponent>(id))
            ctx.world.Add<WorldTransformComponent>(id);
        if (auto* transform = ctx.world.Get<TransformComponent>(id))
            transform->dirty = true;
        if (auto* mesh = ctx.world.Get<MeshComponent>(id))
        {
            mesh->layerMask = renderer::LAYER_EDITOR_PARTICLE_PREVIEW;
            mesh->castShadows = false;
        }
        if (auto* light = ctx.world.Get<LightComponent>(id))
            light->layerMask = renderer::LAYER_EDITOR_PARTICLE_PREVIEW;
    }
    w.copyRoot = instance.root;
    w.copyDoc = doc.id;
    w.copyAge = 0;
    CollectList(ctx, w.copyRoot, 0);
    for (const ListEntry& entry : w.list)
        if (const auto* emitter = std::as_const(ctx.world).Get<ParticleEmitterComponent>(entry.entity))
            w.shown.emplace_back(entry.entity, *emitter);
    const bool selectionExists = std::any_of(w.list.begin(), w.list.end(),
                                             [&](const ListEntry& e) { return e.recordId == doc.selected; });
    if (!selectionExists)
    {
        doc.selected.clear();
        for (const ListEntry& entry : w.list)
            if (entry.emitter)
            {
                doc.selected = entry.recordId;
                break;
            }
    }
    return true;
}

EntityID SelectedEntity(const Document& doc)
{
    for (const ListEntry& entry : W().list)
        if (entry.recordId == doc.selected)
            return entry.entity;
    return NULL_ENTITY;
}

// ---------------------------------------------------------------------------
// Simulation: the picture at a time is always the same number of fixed steps
// from a fresh start, so playing and dragging the playhead agree.
// ---------------------------------------------------------------------------
float EffectLength(EditorFrameContext& ctx)
{
    float length = 0.f;
    for (const EntityID id : W().emitters)
        if (const auto* emitter = std::as_const(ctx.world).Get<ParticleEmitterComponent>(id))
        {
            const float lifetime = emitter->particleLifetime * (1.f + std::clamp(emitter->lifetimeRandom, 0.f, 1.f));
            length = std::max(length, emitter->EffectiveStartDelay() + std::max(emitter->duration, 0.f) + std::max(lifetime, 0.f));
        }
    return std::clamp(length, 0.5f, 600.f);
}

void SetPlayhead(float time);

void RestartSimulation()
{
    WindowState& w = W();
    w.sim = std::make_unique<particles::ParticleSystem>(kSeed);
    w.steps = 0;
    w.passed = 0.;
    w.simStarted = false;
}

// Steps the simulation up to the playhead; going back starts it again.
void Simulate(EditorFrameContext& ctx)
{
    WindowState& w = W();
    if (w.copyAge < 2)
        return;   // world transforms of a new copy exist from the next transform update on
    const auto stepAt = [&] { return static_cast<int>(std::floor((w.passed + w.time) / kStep + 1e-3)); };
    if (!w.sim || stepAt() < w.steps)
        RestartSimulation();
    const int target = stepAt();
    const auto start = std::chrono::steady_clock::now();
    // Time 0 is the start as in the scene: prewarm and the first burst happen in an
    // update without time. Without it the effect would be empty at 0 (and blink when looping).
    if (!w.simStarted)
    {
        w.sim->Update(ctx.world, 0.f, &w.simulated);
        w.simStarted = true;
    }
    int budget = kMaxStepsPerFrame;
    while (w.steps < target && budget-- > 0)
    {
        w.sim->Update(ctx.world, kStep, &w.simulated);
        ++w.steps;
    }
    // Screens are faster than the steps: the picture shows the exact time.
    w.sim->SetPictureOffset(static_cast<float>(w.passed + w.time - double(w.steps) * kStep), kStep);
    w.simMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

// Values changed in the inspector: a paused picture is simulated again with them;
// while playing they apply from now on, as in the scene.
void FollowValues(EditorFrameContext& ctx)
{
    WindowState& w = W();
    bool changed = false;
    for (auto& [id, last] : w.shown)
        if (const auto* emitter = std::as_const(ctx.world).Get<ParticleEmitterComponent>(id); emitter && !(*emitter == last))
        {
            last = *emitter;
            changed = true;
        }
    if (changed && !w.playing)
        RestartSimulation();
}

// ---------------------------------------------------------------------------
// Files, edits and undo
// ---------------------------------------------------------------------------
bool ReadDoc(EditorFrameContext& ctx, Document& doc)
{
    prefab::PrefabAsset asset;
    std::string error;
    const auto stamp = StampOf(doc.file);
    if (!prefab::LoadPrefabFromFile(doc.file, ctx.registry, asset, &error))
    {
        ctx.lastFileMessage = TranslateWithValue("particle_editor.invalid", doc.path) + (error.empty() ? "" : " (" + error + ")");
        doc.stamp = stamp;   // no second try before the file changes
        return false;
    }
    doc.prefab = std::move(asset);
    doc.stamp = stamp;
    doc.dirty = false;
    doc.editing = false;
    if (W().copyDoc == doc.id)
        W().copyDoc = 0u;   // made again from the file
    return true;
}

bool SaveDoc(EditorFrameContext& ctx, Document& doc)
{
    std::string error;
    if (!prefab::SavePrefabToFile(doc.prefab, doc.file, &error))
    {
        doc.saveFailed = true;
        ctx.lastFileMessage = Translate("status.save_failed") + (error.empty() ? std::string{} : " (" + error + ")");
        return false;
    }
    doc.stamp = StampOf(doc.file);
    doc.dirty = false;
    doc.saveFailed = false;
    // Instances of the effect in the scene follow, as after the prefab mode.
    engine::addons::editor::ResolvePrefabBindings(ctx, doc.file);
    return true;
}

void ApplySnapshot(uint64_t id, const prefab::PrefabAsset& asset)
{
    Document* doc = FindDoc(id);
    if (!doc)
        return;
    doc->prefab = asset;
    doc->editing = false;
    doc->dirty = true;
    doc->saveFailed = false;
    if (W().copyDoc == id)
        W().copyDoc = 0u;   // the copy is made again from the restored state
    if (!doc->open || W().active != id)
        W().bringToFront = id;
    doc->open = true;
}

// Emitter values of the copy into the working copy; true if any changed.
bool TakeValuesFromCopy(EditorFrameContext& ctx, Document& doc)
{
    WindowState& w = W();
    if (w.copyDoc != doc.id)
        return false;
    bool changed = false;
    const auto beginEdit = [&] {
        if (!changed && !doc.editing)
        {
            doc.before = doc.prefab;
            doc.dirtyBefore = doc.dirty;
            doc.editing = true;
        }
        changed = true;
    };
    const auto near = [](const math::Vec3& a, const math::Vec3& b) { return (a - b).Length() <= 1e-5f; };
    for (const ListEntry& entry : w.list)
    {
        prefab::PrefabEntityRecord* record = FindRecord(doc.prefab, entry.recordId);
        if (!record)
            continue;
        if (const auto* emitter = std::as_const(ctx.world).Get<ParticleEmitterComponent>(entry.entity);
            emitter && !(record->particleEmitter && *record->particleEmitter == *emitter))
        {
            beginEdit();
            record->particleEmitter = *emitter;
        }
        // Offset and turn from the gizmo (of the root only the turn: it stands at the origin of the preview).
        const auto* transform = std::as_const(ctx.world).Get<TransformComponent>(entry.entity);
        if (!transform)
            continue;
        const bool root = entry.entity == w.copyRoot;
        const math::Quat& q = transform->localRotation;
        const math::Quat& r = record->localRotation;
        // By components (q and -q are the same turn): the dot product of a loaded quaternion
        // with itself may round to less than 1, which recorded an undo step every frame.
        const float side = q.x * r.x + q.y * r.y + q.z * r.z + q.w * r.w < 0.f ? -1.f : 1.f;
        const bool sameTurn = std::abs(q.x - side * r.x) <= 1e-6f && std::abs(q.y - side * r.y) <= 1e-6f &&
            std::abs(q.z - side * r.z) <= 1e-6f && std::abs(q.w - side * r.w) <= 1e-6f;
        if ((!root && !near(transform->localPosition, record->localPosition)) || !sameTurn)
        {
            beginEdit();
            if (!root)
                record->localPosition = transform->localPosition;
            record->localRotation = transform->localRotation;
        }
    }
    if (changed)
    {
        doc.dirty = true;
        doc.saveFailed = false;
    }
    return changed;
}

void FinishEdit(EditorFrameContext& ctx, Document& doc)
{
    if (!doc.editing)
        return;
    doc.editing = false;
    RecordEditorValueChange(ctx, "history.edit_particle_effect",
        [id = doc.id, asset = doc.before] { ApplySnapshot(id, asset); },
        [id = doc.id, asset = doc.prefab] { ApplySnapshot(id, asset); });
}

// A change of the effect's objects: one undo step; the copy is made again.
bool ChangeStructure(EditorFrameContext& ctx, Document& doc, const std::function<bool(prefab::PrefabAsset&)>& change)
{
    (void)TakeValuesFromCopy(ctx, doc);
    FinishEdit(ctx, doc);
    prefab::PrefabAsset before = doc.prefab;
    if (!change(doc.prefab))
        return false;
    doc.dirty = true;
    doc.saveFailed = false;
    if (W().copyDoc == doc.id)
        W().copyDoc = 0u;
    RecordEditorValueChange(ctx, "history.edit_particle_effect",
        [id = doc.id, asset = std::move(before)] { ApplySnapshot(id, asset); },
        [id = doc.id, asset = doc.prefab] { ApplySnapshot(id, asset); });
    return true;
}

// Hidden objects, and everything below them, are left out of the simulation.
void UpdateSimulated(const Document& doc)
{
    WindowState& w = W();
    std::unordered_set<EntityID> simulated;
    int hiddenDepth = -1;
    for (const ListEntry& entry : w.list)   // depth-first order
    {
        if (hiddenDepth >= 0 && entry.depth <= hiddenDepth)
            hiddenDepth = -1;
        if (hiddenDepth < 0 && doc.hidden.count(entry.recordId))
            hiddenDepth = entry.depth;
        if (hiddenDepth < 0 && entry.emitter)
            simulated.insert(entry.entity);
    }
    if (simulated != w.simulated || !w.sim)
    {
        w.simulated = std::move(simulated);
        RestartSimulation();
    }
}

// One undo step per finished edit (a drag, typing), then the automatic save.
void FinishRestingEdits(EditorFrameContext& ctx)
{
    if (Document* doc = ActiveDoc())
        (void)TakeValuesFromCopy(ctx, *doc);
    if (ImGui::IsAnyMouseDown() || ImGui::IsAnyItemActive())
        return;
    for (const auto& doc : W().docs)
    {
        FinishEdit(ctx, *doc);
        if (doc->dirty && !doc->saveFailed && GetEditorPreferences().autoSaveEditors)
            SaveDoc(ctx, *doc);
    }
}

// Follows files that were changed or deleted outside, and the open project.
void CheckFiles(EditorFrameContext& ctx)
{
    WindowState& w = W();
    if (!ctx.assetPipeline || ImGui::GetTime() < w.nextCheck)
        return;
    w.nextCheck = ImGui::GetTime() + 0.5;
    const std::filesystem::path root = ctx.assetPipeline->GetAssetRoot();
    std::erase_if(w.docs, [&](const std::unique_ptr<Document>& doc) {
        if (doc->file == root / PathFromUtf8(doc->path))
            return false;
        if (doc->dirty)
            SaveDoc(ctx, *doc);
        if (w.copyDoc == doc->id)
            DestroyCopy(ctx);
        return true;   // another project
    });
    for (const auto& doc : w.docs)
    {
        if (!doc->open || doc->dirty || doc->editing)
            continue;
        std::error_code ec;
        if (!std::filesystem::exists(doc->file, ec))
        {
            doc->open = false;   // deleted
            continue;
        }
        if (StampOf(doc->file) != doc->stamp)
            (void)ReadDoc(ctx, *doc);
    }
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------
void FrameEffect(EditorFrameContext& ctx)
{
    WindowState& w = W();
    math::Vec3 lo{1e9f, 1e9f, 1e9f}, hi{-1e9f, -1e9f, -1e9f};
    bool any = false;
    const auto grow = [&](const math::Vec3& p) {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
        any = true;
    };
    // Live particles with their size, so big flames early on still fit.
    if (w.sim)
        for (const EntityID id : w.emitters)
            if (const auto* list = w.sim->Particles(id))
            {
                const auto* emitter = std::as_const(ctx.world).Get<ParticleEmitterComponent>(id);
                for (const particles::Particle& particle : *list)
                {
                    const float half = emitter && particle.lifetime > 0.f
                        ? 0.5f * std::max(0.f, emitter->startSize * EvaluateParticleCurve(emitter->sizeOverLifetime, particle.age / particle.lifetime, 0.f))
                        : 0.f;
                    grow(particle.position - math::Vec3{half, half, half});
                    grow(particle.position + math::Vec3{half, half, half});
                }
            }
    if (!any)
    {
        // Nothing alive yet: the reach of the emitters from their values.
        for (const EntityID id : w.emitters)
        {
            const auto* emitter = std::as_const(ctx.world).Get<ParticleEmitterComponent>(id);
            const auto* world = std::as_const(ctx.world).Get<WorldTransformComponent>(id);
            if (!emitter || !world)
                continue;
            const float reach = std::max({emitter->emitterRadius, emitter->boxSize.x, emitter->boxSize.z,
                                          emitter->torusRadius, emitter->planeWidth * 0.5f, emitter->planeDepth * 0.5f, 0.25f}) +
                emitter->initialVelocity.Length() * emitter->particleLifetime * 0.5f;
            const math::Vec3 middle = world->position + world->rotation.Rotate(emitter->spawnOffset);
            grow(middle - math::Vec3{reach, reach, reach});
            grow(middle + math::Vec3{reach, reach, reach});
        }
    }
    if (!any)
    {
        w.center = {0.f, 1.f, 0.f};
        w.distance = 6.f;
        return;
    }
    w.center = (lo + hi) * 0.5f;
    const float radius = std::max(0.25f, (hi - lo).Length() * 0.5f);
    w.distance = std::clamp(radius / std::tan(kFovDeg * 0.5f * math::DEG_TO_RAD) * 1.15f, 0.5f, 500.f);
}

void StartRename(Document& doc, const std::string& id)
{
    WindowState& w = W();
    const prefab::PrefabEntityRecord* record = FindRecord(doc.prefab, id);
    if (!record)
        return;
    w.renaming = id;
    std::snprintf(w.renameText, sizeof(w.renameText), "%s", record->name.c_str());
    w.renameFocus = true;
}

bool RenameObject(EditorFrameContext& ctx, Document& doc, const std::string& id, const std::string& name)
{
    const prefab::PrefabEntityRecord* record = FindRecord(doc.prefab, id);
    if (!record || name.empty() || name == record->name)
        return false;
    return ChangeStructure(ctx, doc, [&](prefab::PrefabAsset& asset) {
        prefab::PrefabEntityRecord* target = FindRecord(asset, id);
        if (!target)
            return false;
        target->name = name;
        if (asset.records.data() + asset.rootIndex == target)
            asset.name = name;
        return true;
    });
}

bool DuplicateSelected(EditorFrameContext& ctx, Document& doc)
{
    std::string copy;
    if (!ChangeStructure(ctx, doc, [&](prefab::PrefabAsset& asset) { copy = DuplicateRecord(asset, doc.selected); return !copy.empty(); }))
        return false;
    doc.selected = copy;
    return true;
}

bool DeleteSelected(EditorFrameContext& ctx, Document& doc)
{
    if (!ChangeStructure(ctx, doc, [&](prefab::PrefabAsset& asset) { return DeleteRecord(asset, doc.selected); }))
        return false;
    doc.selected.clear();   // the first emitter is selected when the copy is made again
    return true;
}

bool AddFromTemplate(EditorFrameContext& ctx, Document& doc, ParticleTemplate kind)
{
    std::string first;
    if (!ChangeStructure(ctx, doc, [&](prefab::PrefabAsset& asset) {
            first = AddRecords(asset, ParticleTemplateRecords(kind));
            return !first.empty();
        }))
        return false;
    doc.selected = first;
    return true;
}

void DrawAddMenu(EditorFrameContext& ctx, Document& doc)
{
    if (ImGui::MenuItem(TranslateLabel("particle_editor.add_emitter", "Empty Emitter##pe_add_empty").c_str()))
        (void)AddFromTemplate(ctx, doc, ParticleTemplate::Empty);
    ImGui::Separator();
    value_ui::TextDisabled(Translate("particle_editor.add_template"));
    for (const ParticleTemplate kind : kParticleTemplates)
        if (ImGui::MenuItem(TranslateLabel(ParticleTemplateKey(kind), ParticleTemplateFallback(kind)).c_str()))
            (void)AddFromTemplate(ctx, doc, kind);
}

void DrawList(EditorFrameContext& ctx, Document& doc)
{
    WindowState& w = W();
    value_ui::TextDisabled(Translate("particle_editor.objects"));
    ImGui::Separator();
    const std::string rootId = doc.prefab.rootIndex < doc.prefab.records.size()
        ? (doc.prefab.records[doc.prefab.rootIndex].id.empty() ? "legacy-" + std::to_string(doc.prefab.rootIndex)
                                                                : doc.prefab.records[doc.prefab.rootIndex].id)
        : std::string{};
    std::string moveId, moveTarget, renameDone, renameTo;
    for (size_t i = 0; i < w.list.size(); ++i)
    {
        const ListEntry& entry = w.list[i];
        const bool isRoot = entry.recordId == rootId;
        const bool hidden = doc.hidden.count(entry.recordId) != 0u;
        ImGui::PushID(static_cast<int>(i));
        const float indent = static_cast<float>(entry.depth) * 12.f;
        if (indent > 0.f)
            ImGui::Indent(indent);
        if (w.renaming == entry.recordId)
        {
            if (w.renameFocus)
            {
                ImGui::SetKeyboardFocusHere();
                w.renameFocus = false;
            }
            ImGui::SetNextItemWidth(-1.f);
            const bool enter = ImGui::InputText("##pe_rename", w.renameText, sizeof(w.renameText),
                                                ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
            if (ImGui::IsKeyPressed(ImGuiKey_Escape))
                w.renaming.clear();
            else if (enter || ImGui::IsItemDeactivated())
            {
                renameDone = entry.recordId;
                renameTo = w.renameText;
            }
        }
        else
        {
            const std::string label = std::string(entry.emitter ? ICON_LC_SPARKLES : ICON_LC_BOX) + "  " +
                (entry.name.empty() ? std::string(Translate("particle_editor.unnamed")) : entry.name);
            if (hidden)
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            const float eyeWidth = ImGui::GetFrameHeight();
            if (ImGui::Selectable(label.c_str(), entry.recordId == doc.selected,
                                  ImGuiSelectableFlags_AllowOverlap | ImGuiSelectableFlags_AllowDoubleClick,
                                  ImVec2(ImGui::GetContentRegionAvail().x - eyeWidth, 0.f)))
            {
                doc.selected = entry.recordId;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                    StartRename(doc, entry.recordId);
            }
            if (hidden)
                ImGui::PopStyleColor();
            // Drag onto another object: before it; onto the root: at the end.
            if (!isRoot && ImGui::BeginDragDropSource())
            {
                ImGui::SetDragDropPayload("KROM_PARTICLE_OBJECT", entry.recordId.c_str(), entry.recordId.size() + 1u);
                ImGui::TextUnformatted(label.c_str());
                ImGui::EndDragDropSource();
            }
            if (ImGui::BeginDragDropTarget())
            {
                const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
                const float y = isRoot ? max.y : min.y;
                ImGui::GetWindowDrawList()->AddLine(ImVec2(min.x, y), ImVec2(max.x, y), IM_COL32(90, 175, 255, 255), 2.f);
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("KROM_PARTICLE_OBJECT", ImGuiDragDropFlags_AcceptNoDrawDefaultRect))
                {
                    moveId = static_cast<const char*>(payload->Data);
                    moveTarget = entry.recordId;
                }
                ImGui::EndDragDropTarget();
            }
            if (ImGui::BeginPopupContextItem("##pe_object_menu"))
            {
                doc.selected = entry.recordId;
                if (ImGui::MenuItem(TranslateLabel("common.rename", "Rename").c_str(), "F2"))
                    StartRename(doc, entry.recordId);
                if (ImGui::MenuItem(TranslateLabel("common.duplicate", "Duplicate").c_str(), "Ctrl+D", false, !isRoot))
                    (void)DuplicateSelected(ctx, doc);
                if (ImGui::MenuItem(TranslateLabel("common.delete", "Delete").c_str(), "Del", false, !isRoot))
                    (void)DeleteSelected(ctx, doc);
                ImGui::Separator();
                if (ImGui::MenuItem(TranslateLabel("particle_editor.hide", "Hide in Preview").c_str(), nullptr, hidden))
                    hidden ? (void)doc.hidden.erase(entry.recordId) : (void)doc.hidden.insert(entry.recordId);
                ImGui::EndPopup();
            }
            // Eye: hides the object in the preview only; nothing is saved.
            ImGui::SameLine(0.f, 0.f);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.f, 0.f, 0.f, 0.f));
            if (hidden)
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            if (ImGui::Button(hidden ? ICON_LC_EYE_OFF : ICON_LC_EYE, ImVec2(eyeWidth, ImGui::GetTextLineHeight())))
                hidden ? (void)doc.hidden.erase(entry.recordId) : (void)doc.hidden.insert(entry.recordId);
            if (hidden)
                ImGui::PopStyleColor();
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", Translate(hidden ? "particle_editor.show" : "particle_editor.hide"));
        }
        if (indent > 0.f)
            ImGui::Unindent(indent);
        ImGui::PopID();
    }
    if (w.emitters.empty())
    {
        ImGui::PushTextWrapPos(0.f);
        value_ui::TextDisabled(Translate("particle_editor.no_emitters"));
        ImGui::PopTextWrapPos();
    }

    // Buttons below the list.
    ImGui::Spacing();
    if (ImGui::Button((std::string(ICON_LC_PLUS) + "  " + Translate("particle_editor.add") + "##pe_add").c_str()))
        ImGui::OpenPopup("##pe_add_menu");
    if (ImGui::BeginPopup("##pe_add_menu"))
    {
        DrawAddMenu(ctx, doc);
        ImGui::EndPopup();
    }
    const bool canChange = !doc.selected.empty() && doc.selected != rootId;
    ImGui::SameLine();
    ImGui::BeginDisabled(!canChange);
    if (ImGui::Button(ICON_LC_COPY "##pe_duplicate"))
        (void)DuplicateSelected(ctx, doc);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s (Ctrl+D)", Translate("common.duplicate"));
    ImGui::SameLine();
    if (ImGui::Button(ICON_LC_TRASH_2 "##pe_delete"))
        (void)DeleteSelected(ctx, doc);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s (Del)", Translate("common.delete"));
    ImGui::EndDisabled();

    // Keys while the list has the focus.
    if (w.renaming.empty() && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput)
    {
        if (ImGui::IsKeyPressed(ImGuiKey_F2, false) && !doc.selected.empty())
            StartRename(doc, doc.selected);
        else if (canChange && ImGui::IsKeyPressed(ImGuiKey_Delete, false))
            (void)DeleteSelected(ctx, doc);
        else if (canChange && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false))
            (void)DuplicateSelected(ctx, doc);
    }

    if (!renameDone.empty())
    {
        w.renaming.clear();
        (void)RenameObject(ctx, doc, renameDone, renameTo);
    }
    if (!moveId.empty())
        (void)ChangeStructure(ctx, doc, [&](prefab::PrefabAsset& asset) { return MoveRecord(asset, moveId, moveTarget); });
}

void DrawPreview(EditorFrameContext& ctx, Document& doc, float height)
{
    WindowState& w = W();
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 available = ImGui::GetContentRegionAvail();
    const float width = std::max(64.f, available.x);
    const float size = std::max(64.f, height);
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 max(min.x + width, min.y + size);
    ImGui::InvisibleButton("##particle_preview", ImVec2(width, size),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    w.previewMin = min;
    w.previewSize = ImVec2(width, size);
    w.previewHovered = hovered;
    const EditorState& gizmo = ctx.state;
    const bool handleBusy = gizmo.gizmoHoveredAxis >= 0 || gizmo.gizmoDragAxis >= 0 ||
        gizmo.rotGizmoHoveredAxis >= 0 || gizmo.rotGizmoDragAxis >= 0;
    if (ImGui::IsItemActivated())
        w.orbitBlocked = w.gizmoEntity.IsValid() && handleBusy;

    if (!w.framed && w.copyAge >= 3)
    {
        FrameEffect(ctx);
        w.framed = true;
    }
    if (hovered)
    {
        ImGui::SetKeyOwner(ImGuiKey_MouseWheelY, ImGui::GetItemID());
        if (io.MouseWheel != 0.f)
            w.distance = std::clamp(w.distance * std::pow(0.9f, io.MouseWheel), 0.2f, 1000.f);
        if (ImGui::IsKeyPressed(ImGuiKey_F, false))
            FrameEffect(ctx);
    }
    // Left or right drag turns around the effect, middle drag moves the view.
    if (ImGui::IsItemActive() && !w.orbitBlocked &&
        (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.f) || ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0.f)))
    {
        w.yawDeg -= io.MouseDelta.x * 0.4f;
        w.pitchDeg = std::clamp(w.pitchDeg + io.MouseDelta.y * 0.4f, -89.f, 89.f);
    }
    const float yaw = w.yawDeg * math::DEG_TO_RAD;
    const float pitch = w.pitchDeg * math::DEG_TO_RAD;
    const math::Vec3 toEye{std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw)};
    const bool clicked = ImGui::IsItemDeactivated() && !w.orbitBlocked && ImGui::IsMouseReleased(ImGuiMouseButton_Left) &&
        ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.f).x * ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.f).x +
        ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.f).y * ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.f).y < 9.f;
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.f))
    {
        const math::Vec3 right = math::Vec3::Cross(math::Vec3::Up(), toEye).Normalized();
        const math::Vec3 up = math::Vec3::Cross(toEye, right).Normalized();
        const float unitsPerPixel = 2.f * w.distance * std::tan(kFovDeg * 0.5f * math::DEG_TO_RAD) / size;
        w.center = w.center - right * (io.MouseDelta.x * unitsPerPixel) + up * (io.MouseDelta.y * unitsPerPixel);
    }

    EditorState& state = ctx.state;
    state.particlePreviewActive = true;
    state.particlePreviewEye = w.center + toEye * w.distance;
    state.particlePreviewTarget = w.center;
    state.particlePreviewAspect = width / size;
    state.particlePreviewFovDeg = kFovDeg;
    state.particlePreviewNear = std::max(0.01f, w.distance * 0.005f);
    state.particlePreviewFar = w.distance + 2000.f;

    ImDrawList* drawList = ImGui::GetWindowDrawList();
    drawList->AddRectFilled(min, max, IM_COL32(26, 28, 33, 255));
    if (void* texture = ctx.particlePreviewTexture ? ctx.particlePreviewTexture() : nullptr)
        drawList->AddImage(reinterpret_cast<ImTextureID>(texture), min, max);
    drawList->AddRect(min, max, ImGui::GetColorU32(theme::kBorder));

    // Where the objects sit: a dot per emitter, a ring on the selected one; a click picks one.
    const math::Mat4 viewProjection =
        math::Mat4::PerspectiveFovRH(kFovDeg * math::DEG_TO_RAD, state.particlePreviewAspect,
                                     state.particlePreviewNear, state.particlePreviewFar) *
        math::Mat4::LookAtRH(state.particlePreviewEye, w.center, math::Vec3::Up());
    const ImVec2 mouse = io.MousePos;
    std::string picked;
    float pickedDistance = 12.f * 12.f;
    drawList->PushClipRect(min, max, true);
    for (const ListEntry& entry : w.list)
    {
        const auto* world = std::as_const(ctx.world).Get<WorldTransformComponent>(entry.entity);
        if (!world || (!entry.emitter && entry.recordId != doc.selected))
            continue;
        const math::Vec4 clip = viewProjection * math::Vec4{world->position.x, world->position.y, world->position.z, 1.f};
        if (clip.w <= 1e-4f)
            continue;
        const ImVec2 point(min.x + (clip.x / clip.w * 0.5f + 0.5f) * width, min.y + (0.5f - clip.y / clip.w * 0.5f) * size);
        const bool selected = entry.recordId == doc.selected;
        const bool hidden = doc.hidden.count(entry.recordId) != 0u;
        if (selected)
            drawList->AddCircle(point, 6.f, ImGui::GetColorU32(theme::kAccentHover), 0, 2.f);
        else
            drawList->AddCircleFilled(point, 3.f, hidden ? IM_COL32(120, 125, 135, 160) : IM_COL32(235, 160, 105, 220));
        const float dx = mouse.x - point.x, dy = mouse.y - point.y;
        if (dx * dx + dy * dy < pickedDistance)
        {
            pickedDistance = dx * dx + dy * dy;
            picked = entry.recordId;
        }
    }
    drawList->PopClipRect();
    if (clicked && !picked.empty())
        doc.selected = picked;
    if (hovered)
        drawList->AddText(ImVec2(min.x + 8.f, max.y - ImGui::GetTextLineHeight() - 6.f),
                          IM_COL32(170, 178, 190, 255), Translate("particle_editor.preview_hint"));
}

void DrawTimeline(EditorFrameContext& ctx)
{
    WindowState& w = W();
    const float length = EffectLength(ctx);
    const auto iconButton = [](const char* id, const char* icon, const char* tip, bool selected) {
        if (selected)
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        const bool clicked = ImGui::Button((std::string(icon) + "##" + id).c_str());
        if (selected)
            ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tip);
        return clicked;
    };
    if (iconButton("pe_play", w.playing ? ICON_LC_PAUSE : ICON_LC_PLAY,
                   Translate(w.playing ? "particle_editor.pause" : "particle_editor.play"), false))
    {
        if (!w.playing && w.time >= length - 1e-3f)
            SetPlayhead(0.f);
        w.playing = !w.playing;
    }
    ImGui::SameLine();
    if (iconButton("pe_restart", ICON_LC_REFRESH_CW, Translate("particle_editor.restart"), false))
    {
        w.time = 0.f;
        RestartSimulation();
        w.playing = true;
    }
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    value_ui::Text("%6.2f s", w.time);
    ImGui::SameLine();

    const float rightPart = 262.f;
    ImGui::SetNextItemWidth(std::max(80.f, ImGui::GetContentRegionAvail().x - rightPart));
    float time = w.time;
    char format[32];
    std::snprintf(format, sizeof(format), "/ %.2f s", length);
    if (ImGui::SliderFloat("##pe_time", &time, 0.f, length, format, ImGuiSliderFlags_NoInput))
    {
        SetPlayhead(std::clamp(time, 0.f, length));
        w.playing = false;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70.f);
    char speedLabel[16];
    std::snprintf(speedLabel, sizeof(speedLabel), "%gx", kSpeeds[static_cast<size_t>(w.speed)]);
    if (ImGui::BeginCombo("##pe_speed", speedLabel))
    {
        for (size_t i = 0; i < kSpeeds.size(); ++i)
        {
            std::snprintf(speedLabel, sizeof(speedLabel), "%gx", kSpeeds[i]);
            if (ImGui::Selectable(speedLabel, static_cast<int>(i) == w.speed))
                w.speed = static_cast<int>(i);
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("particle_editor.speed"));
    ImGui::SameLine();
    value_ui::Checkbox(TranslateLabel("particle_editor.repeat", "Repeat##pe_repeat").c_str(), &w.repeat);
    ImGui::SameLine();
    if (iconButton("pe_frame", ICON_LC_SCAN_EYE, Translate("particle_editor.frame"), false))
        FrameEffect(ctx);
    ImGui::SameLine();
    if (iconButton("pe_background", ICON_LC_CONTRAST,
                   Translate(ctx.state.particlePreviewLight ? "particle_editor.background_dark" : "particle_editor.background_light"),
                   ctx.state.particlePreviewLight))
        ctx.state.particlePreviewLight = !ctx.state.particlePreviewLight;

    const uint32_t count = w.sim ? w.sim->ParticleCount() : 0u;
    uint32_t maximum = 0u;
    for (const EntityID id : w.simulated)
        if (const auto* emitter = std::as_const(ctx.world).Get<ParticleEmitterComponent>(id))
            maximum += emitter->maxParticles;
    value_ui::TextDisabled(Translate("particle_editor.stats"), count, maximum, static_cast<uint32_t>(w.emitters.size()), w.simMs);
}

// Does an emitter of the preview emit without end? Starting it again at the end of
// the timeline would interrupt a steady fire each time.
bool ContinuesAtEnd(EditorFrameContext& ctx)
{
    const WindowState& w = W();
    return w.sim && w.simStarted && std::any_of(w.simulated.begin(), w.simulated.end(), [&](EntityID id) {
        const auto* emitter = std::as_const(ctx.world).Get<ParticleEmitterComponent>(id);
        return emitter && emitter->playing && emitter->looping;
    });
}

// The picture at a time is always the one of the first run.
void SetPlayhead(float time)
{
    WindowState& w = W();
    if (w.passed > 0.)
        RestartSimulation();
    w.time = time;
}

void Advance(EditorFrameContext& ctx)
{
    WindowState& w = W();
    if (!w.playing || w.copyAge < 2)
        return;
    const float length = EffectLength(ctx);
    w.time += std::min(ImGui::GetIO().DeltaTime, 0.1f) * kSpeeds[static_cast<size_t>(w.speed)];
    if (w.time >= length)
    {
        if (w.repeat && ContinuesAtEnd(ctx))
        {
            // Emitters that emit without end play on; the others start again.
            w.passed += length;
            w.time = std::fmod(w.time, length);
            for (const EntityID id : w.simulated)
                if (const auto* emitter = std::as_const(ctx.world).Get<ParticleEmitterComponent>(id); emitter && !emitter->looping)
                    w.sim->Restart(id);
        }
        else if (w.repeat)
        {
            w.time = 0.f;
            RestartSimulation();
        }
        else
        {
            w.time = length;
            w.playing = false;
        }
    }
}

// Gizmo of the root: moves the spawn point of its emitter, turns the root.
EntityID RootHandle(EditorFrameContext& ctx)
{
    WindowState& w = W();
    auto* root = ctx.world.Get<TransformComponent>(w.copyRoot);
    const auto* shown = std::as_const(ctx.world).Get<ParticleEmitterComponent>(w.copyRoot);
    if (!root || !shown)
        return NULL_ENTITY;
    if (!w.rootHandle.IsValid() || !ctx.world.IsAlive(w.rootHandle))
    {
        w.rootHandle = ctx.world.CreateEntity();
        ctx.world.Add<EditorRuntimeGizmoTag>(w.rootHandle);
        ctx.world.Add<TransformComponent>(w.rootHandle);
        ctx.world.Add<WorldTransformComponent>(w.rootHandle);
        root = ctx.world.Get<TransformComponent>(w.copyRoot);
        shown = std::as_const(ctx.world).Get<ParticleEmitterComponent>(w.copyRoot);
    }
    else if (const auto* handle = std::as_const(ctx.world).Get<TransformComponent>(w.rootHandle))
    {
        const math::Quat& q = handle->localRotation;
        const math::Quat& r = w.handleRotation;
        const bool turned = q.x != r.x || q.y != r.y || q.z != r.z || q.w != r.w;
        const math::Vec3 moved = handle->localPosition - w.handlePosition;
        if (moved.LengthSq() > 0.f)
            ctx.world.Get<ParticleEmitterComponent>(w.copyRoot)->spawnOffset =
                root->localRotation.Conjugate().Rotate(handle->localPosition);
        if (turned)
        {
            root->localRotation = q;
            root->dirty = true;
            if (!w.playing)
                RestartSimulation();
        }
    }
    w.handleRotation = root->localRotation;
    w.handlePosition = root->localRotation.Rotate(shown->spawnOffset);
    if (auto* handle = ctx.world.Get<TransformComponent>(w.rootHandle))
    {
        handle->localPosition = w.handlePosition;
        handle->localRotation = w.handleRotation;
        handle->dirty = true;
    }
    return w.rootHandle;
}

void DrawDocument(EditorFrameContext& ctx, Document& doc)
{
    WindowState& w = W();
    if (!EnsureCopy(ctx, doc))
    {
        value_ui::TextDisabled(Translate("particle_editor.empty_effect"));
        return;
    }
    ++w.copyAge;
    // The gizmo moves and turns the selected object.
    if (const EntityID selected = SelectedEntity(doc); selected.IsValid() && w.copyAge >= 2)
        w.gizmoEntity = selected == w.copyRoot ? RootHandle(ctx) : selected;
    UpdateSimulated(doc);
    FollowValues(ctx);
    Advance(ctx);
    Simulate(ctx);

    const float timeline = ImGui::GetFrameHeightWithSpacing() + ImGui::GetTextLineHeightWithSpacing() + 6.f;
    const float listWidth = std::min(220.f, ImGui::GetContentRegionAvail().x * 0.3f);
    if (ImGui::BeginChild("##pe_list", ImVec2(listWidth, -timeline), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX))
        DrawList(ctx, doc);
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::BeginChild("##pe_preview", ImVec2(0.f, -timeline), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
        DrawPreview(ctx, doc, ImGui::GetContentRegionAvail().y);
    ImGui::EndChild();
    DrawTimeline(ctx);
}

void DrawUnsavedQuestion(EditorFrameContext& ctx)
{
    WindowState& w = W();
    if (w.openQuestion)
    {
        w.openQuestion = false;
        ImGui::OpenPopup("##pe_unsaved");
    }
    if (!ImGui::BeginPopupModal("##pe_unsaved", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar))
        return;
    std::vector<Document*> docs;
    for (const auto& doc : w.docs)
        if (doc->open && doc->dirty && (w.askWindow || doc->id == w.askDoc))
            docs.push_back(doc.get());
    ImGui::TextUnformatted(Translate("ui_editor.unsaved"));
    for (const Document* doc : docs)
        ImGui::BulletText("%s", doc->path.c_str());
    const auto close = [&] {
        ImGui::CloseCurrentPopup();
        if (w.askWindow)
            ctx.state.particleWindowOpen = false;
        else if (Document* doc = FindDoc(w.askDoc))
            doc->open = false;
    };
    if (ImGui::Button(TranslateLabel("common.save", "Save##pe_unsaved_save").c_str()) &&
        std::all_of(docs.begin(), docs.end(), [&](Document* doc) { return SaveDoc(ctx, *doc); }))
        close();
    ImGui::SameLine();
    if (ImGui::Button(TranslateLabel("animation.discard", "Discard").c_str()))
    {
        for (Document* doc : docs)
            (void)ReadDoc(ctx, *doc);
        close();
    }
    ImGui::SameLine();
    if (ImGui::Button(TranslateLabel("common.cancel", "Cancel").c_str()))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void DrawTabs(EditorFrameContext& ctx)
{
    WindowState& w = W();
    if (!ImGui::BeginTabBar("##pe_docs", ImGuiTabBarFlags_Reorderable | ImGuiTabBarFlags_AutoSelectNewTabs | ImGuiTabBarFlags_FittingPolicyScroll))
        return;
    Document* shown = nullptr;
    const uint64_t front = w.bringToFront;
    w.bringToFront = 0u;
    for (const auto& doc : w.docs)
    {
        if (!doc->open)
            continue;
        bool keep = true;
        ImGuiTabItemFlags flags = doc->dirty ? ImGuiTabItemFlags_UnsavedDocument : 0;
        if (doc->id == front)
            flags |= ImGuiTabItemFlags_SetSelected;
        const std::string label = PathToUtf8(doc->file.stem()) + "###pe_doc_" + std::to_string(doc->id);
        if (ImGui::BeginTabItem(label.c_str(), &keep, flags))
        {
            shown = doc.get();
            ImGui::EndTabItem();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", doc->path.c_str());
        if (keep)
            continue;
        FinishEdit(ctx, *doc);
        if (doc->dirty && GetEditorPreferences().autoSaveEditors)
            SaveDoc(ctx, *doc);
        if (doc->dirty)
        {
            w.askDoc = doc->id;
            w.askWindow = false;
            w.openQuestion = true;
        }
        else
            doc->open = false;
    }
    ImGui::EndTabBar();
    if (!shown || !shown->open)
        return;
    if (w.active != shown->id)
    {
        w.active = shown->id;
        w.framed = false;
        SetPlayhead(0.f);
        w.playing = true;
    }
    ImGui::PushID(static_cast<int>(shown->id));
    DrawDocument(ctx, *shown);
    ImGui::PopID();
}

} // namespace

// ---------------------------------------------------------------------------
// Public functions
// ---------------------------------------------------------------------------
bool IsParticleEffectFile(const std::filesystem::path& file)
{
    // The inspector asks every frame: read a file again only when it changed.
    struct Known { std::filesystem::file_time_type stamp; bool effect; };
    static std::unordered_map<std::string, Known> known;
    const std::string key = PathToGenericUtf8(file.lexically_normal());
    const auto stamp = StampOf(file);
    if (const auto it = known.find(key); it != known.end() && it->second.stamp == stamp)
        return it->second.effect;
    std::ifstream stream(file, std::ios::binary);
    const std::string text = stream ? std::string((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>()) : std::string{};
    const bool effect = !text.empty() && IsParticleEffectPrefabJson(text);
    known[key] = {stamp, effect};
    return effect;
}

std::string CreateParticleEffectAsset(EditorFrameContext& ctx, const std::filesystem::path& directory)
{
    return CreateParticleEffectAsset(ctx, directory, ParticleTemplate::Empty);
}

std::string CreateParticleEffectAsset(EditorFrameContext& ctx, const std::filesystem::path& directory, ParticleTemplate kind,
                                      const std::string& name)
{
    if (!ctx.assetPipeline)
        return {};
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    const std::string base = !name.empty() ? name
        : kind == ParticleTemplate::Empty ? std::string("NewEffect") : std::string(Translate(ParticleTemplateKey(kind)));
    const std::filesystem::path file = MakeUniqueFilesystemPath(directory, base, ".prefab");
    prefab::PrefabAsset asset;
    asset.name = PathToUtf8(file.stem());
    prefab::PrefabEntityRecord root;
    root.id = NewRecordId();
    root.name = asset.name;
    if (kind == ParticleTemplate::Empty)
        root.particleEmitter = ParticleEmitterComponent{};
    asset.records.push_back(std::move(root));
    if (kind != ParticleTemplate::Empty)
        (void)AddRecords(asset, ParticleTemplateRecords(kind));
    std::string error;
    if (!prefab::SavePrefabToFile(asset, file, &error))
    {
        ctx.lastFileMessage = Translate("status.save_failed");
        return {};
    }
    return PathToGenericUtf8(file.lexically_relative(ctx.assetPipeline->GetAssetRoot()));
}

bool OpenParticleEffect(EditorFrameContext& ctx, const std::string& assetPath)
{
    if (!ctx.assetPipeline || assetPath.empty())
        return false;
    if (ctx.playActive)
    {
        ctx.lastFileMessage = Translate("particle_editor.blocked_during_play");
        return false;
    }
    WindowState& w = W();
    const std::string path = PathToGenericUtf8(PathFromUtf8(assetPath).lexically_normal());
    const std::filesystem::path file = ctx.assetPipeline->GetAssetRoot() / PathFromUtf8(path);
    Document* doc = FindDoc(path);
    if (doc && doc->file != file)   // of a project that was open before
    {
        if (doc->dirty)
            SaveDoc(ctx, *doc);
        if (w.copyDoc == doc->id)
            DestroyCopy(ctx);
        std::erase_if(w.docs, [&](const auto& each) { return each.get() == doc; });
        doc = nullptr;
    }
    if (!doc || !doc->open)
    {
        std::unique_ptr<Document> fresh;
        if (!doc)
        {
            fresh = std::make_unique<Document>();
            fresh->id = w.nextId++;
            fresh->path = path;
            fresh->file = file;
            doc = fresh.get();
        }
        if (!doc->dirty && !ReadDoc(ctx, *doc))
            return false;
        if (fresh)
            w.docs.push_back(std::move(fresh));
        doc->open = true;
    }
    w.bringToFront = doc->id;
    ctx.state.particleWindowOpen = true;
    if (ImGui::GetCurrentContext())
        ImGui::SetWindowFocus(TranslateLabel("particle_editor.title", "Particles##editor_particles").c_str());
    return true;
}

bool SaveOpenParticleEffectsIfChanged(EditorFrameContext& ctx)
{
    bool saved = false;
    for (const auto& doc : W().docs)
    {
        if (W().active == doc->id)
            (void)TakeValuesFromCopy(ctx, *doc);
        FinishEdit(ctx, *doc);
        if (doc->dirty)
            saved |= SaveDoc(ctx, *doc);
    }
    return saved;
}

void RelocateOpenParticleEffects(const AssetPathRelocation& relocation)
{
    for (const auto& doc : W().docs)
    {
        for (auto& record : doc->prefab.records)
            if (record.particleEmitter)
                for (std::string* path : {&record.particleEmitter->texturePath, &record.particleEmitter->materialPath})
                    if (auto moved = RelocateAssetReference(*path, relocation))
                        *path = *moved;
        if (auto path = RelocateAssetReference(doc->path, relocation))
        {
            std::filesystem::path root = doc->file;
            for (const auto& part : PathFromUtf8(doc->path))
            {
                (void)part;
                root = root.parent_path();
            }
            doc->path = *path;
            doc->file = root / PathFromUtf8(*path);
        }
        if (W().copyDoc == doc->id)
            W().copyDoc = 0u;   // texture paths of the copy follow
    }
}

bool DrawParticleEffectCard(EditorFrameContext& ctx)
{
    WindowState& w = W();
    Document* doc = ActiveDoc();
    if (!ctx.state.particleWindowOpen || !WindowVisible() || !doc || w.copyDoc != doc->id || ctx.playActive)
        return false;
    const EntityID entity = SelectedEntity(*doc);
    if (!entity.IsValid() || !ctx.world.Has<ParticleEmitterComponent>(entity))
        return false;
    const auto* name = std::as_const(ctx.world).Get<NameComponent>(entity);
    const std::string title = std::string(Translate("particle_editor.title_short")) + ": " +
        (name && !name->name.empty() ? name->name : std::string(Translate("particle_editor.unnamed")));
    value_ui::GridScope grid;   // same grid as the inspector
    card::Card c;
    if (card::Begin(c, "##particle_effect_card", title.c_str(), ICON_LC_SPARKLES, IM_COL32(235, 160, 105, 255)))
    {
        // The rows restart the preview, not a scene emitter.
        auto restart = std::move(ctx.restartParticleEmitter);
        ctx.restartParticleEmitter = [](EntityID) {
            W().time = 0.f;
            RestartSimulation();
            W().playing = true;
        };
        ImGui::PushID(static_cast<int>(doc->id));
        ImGui::PushID(doc->selected.c_str());
        detail::DrawParticleEmitterComponent(ctx, entity);
        ImGui::PopID();
        ImGui::PopID();
        ctx.restartParticleEmitter = std::move(restart);
    }
    card::End(c);
    return true;
}

const particles::ParticleSystem* ParticleWindowSystem()
{
    const WindowState& w = W();
    return WindowVisible() && w.sim && w.copyAge >= 2 ? w.sim.get() : nullptr;
}

void DrawParticlePreviewGrid(EditorFrameContext& ctx, engine::addons::debug_draw::DebugDrawRenderer& debugDraw)
{
    detail::DrawGridLines(ctx, debugDraw, ctx.state.particlePreviewEye, 0.f);
}

bool ParticlePreviewOwnsGizmos()
{
    const WindowState& w = W();
    // The animation preview keeps them when both windows show at once.
    return w.gizmoEntity.IsValid() && WindowVisible() && !AnimationPreviewOwnsGizmos();
}

void RunInParticlePreview(EditorFrameContext& ctx, const std::function<void()>& gizmoWork)
{
    WindowState& w = W();
    EditorState& state = ctx.state;
    const EditorCameraState savedCamera = state.editorCamera;
    const EntityID savedSelection = state.selectedEntity;
    const auto savedMultiSelection = state.multiSelection;
    const float savedScale = state.gizmoScaleFactor;
    const float savedX = ctx.renderViewX, savedY = ctx.renderViewY;
    const float savedWidth = ctx.renderViewWidth, savedHeight = ctx.renderViewHeight;
    const bool savedHovered = ctx.sceneViewHovered;
    // Scene icons are not drawn in the preview, so they must not catch the gizmo's clicks.
    const bool savedIcons = state.showEditorIcons;
    state.showEditorIcons = false;

    state.editorCamera.position = state.particlePreviewEye;
    state.editorCamera.yawDeg = w.yawDeg;
    state.editorCamera.pitchDeg = -w.pitchDeg;
    state.editorCamera.fovDeg = kFovDeg;
    state.editorCamera.nearPlane = state.particlePreviewNear;
    state.editorCamera.farPlane = state.particlePreviewFar;
    // The gizmo size follows the camera distance; keep it constant on screen for this lens.
    state.gizmoScaleFactor = std::tan(kFovDeg * 0.5f * math::DEG_TO_RAD) / std::tan(30.f * math::DEG_TO_RAD);
    ctx.renderViewX = w.previewMin.x;
    ctx.renderViewY = w.previewMin.y;
    ctx.renderViewWidth = w.previewSize.x;
    ctx.renderViewHeight = w.previewSize.y;
    const bool dragging = state.gizmoDragAxis >= 0 || state.rotGizmoDragAxis >= 0 || state.sclGizmoDragAxis >= 0;
    ctx.sceneViewHovered = w.previewHovered || dragging;
    state.selectedEntity = w.gizmoEntity;
    state.multiSelection.clear();

    gizmoWork();

    state.editorCamera = savedCamera;
    state.selectedEntity = savedSelection;
    state.multiSelection = savedMultiSelection;
    state.gizmoScaleFactor = savedScale;
    ctx.renderViewX = savedX;
    ctx.renderViewY = savedY;
    ctx.renderViewWidth = savedWidth;
    ctx.renderViewHeight = savedHeight;
    state.showEditorIcons = savedIcons;
    ctx.sceneViewHovered = savedHovered;
}

void DrawParticlePreviewGizmos(EditorFrameContext& ctx, engine::addons::debug_draw::DebugDrawRenderer& debugDraw)
{
    RunInParticlePreview(ctx, [&] {
        auto* const sceneDebugDraw = ctx.debugDraw;
        ctx.debugDraw = &debugDraw;
        // The preview gizmo set of the animation window: only one preview owns it at a time.
        ctx.drawingAnimationPreviewGizmos = true;
        // The spawn shape and floor of the selected emitter, as in the scene view.
        const EntityID handle = ctx.state.selectedEntity;
        if (handle == W().rootHandle)
            ctx.state.selectedEntity = W().copyRoot;
        detail::DrawParticleEmitterGizmo(ctx);
        ctx.state.selectedEntity = handle;
        detail::DrawTransformGizmo(ctx);
        detail::DrawRotationGizmo(ctx);
        ctx.drawingAnimationPreviewGizmos = false;
        ctx.debugDraw = sceneDebugDraw;
    });
}

std::string ActiveParticleEffect()
{
    const Document* doc = ActiveDoc();
    return doc ? doc->path : std::string{};
}

bool ParticleEffectDirty(const std::string& assetPath)
{
    const Document* doc = FindDoc(assetPath);
    return doc && doc->open && doc->dirty;
}

float ParticleWindowTime() { return W().time; }

float ParticleWindowLength()
{
    float length = 0.f;
    // Without a frame context: the values the simulation last saw.
    for (const auto& [id, emitter] : W().shown)
    {
        const float lifetime = emitter.particleLifetime * (1.f + std::clamp(emitter.lifetimeRandom, 0.f, 1.f));
        length = std::max(length, emitter.EffectiveStartDelay() + std::max(emitter.duration, 0.f) + std::max(lifetime, 0.f));
    }
    return std::clamp(length, 0.5f, 600.f);
}

void SetParticleWindowTime(float seconds)
{
    WindowState& w = W();
    SetPlayhead(std::isfinite(seconds) ? std::clamp(seconds, 0.f, ParticleWindowLength()) : 0.f);
    w.playing = false;
}

void SetParticleWindowPlaying(bool playing) { W().playing = playing; }
bool ParticleWindowPlaying() { return W().playing; }

std::vector<std::string> ParticleWindowObjects()
{
    std::vector<std::string> names;
    for (const ListEntry& entry : W().list)
        names.push_back(entry.name);
    return names;
}

void SelectParticleWindowObject(int index)
{
    WindowState& w = W();
    Document* doc = ActiveDoc();
    if (doc && index >= 0 && static_cast<size_t>(index) < w.list.size())
        doc->selected = w.list[static_cast<size_t>(index)].recordId;
}

int SelectedParticleWindowObject()
{
    const WindowState& w = W();
    const Document* doc = ActiveDoc();
    if (!doc)
        return -1;
    for (size_t i = 0; i < w.list.size(); ++i)
        if (w.list[i].recordId == doc->selected)
            return static_cast<int>(i);
    return -1;
}

uint32_t ParticleWindowParticleCount()
{
    const WindowState& w = W();
    return w.sim ? w.sim->ParticleCount() : 0u;
}

namespace particle_effect {
std::string Add(prefab::PrefabAsset& asset, std::vector<prefab::PrefabEntityRecord> records) { return AddRecords(asset, std::move(records)); }
std::string Duplicate(prefab::PrefabAsset& asset, const std::string& id) { return DuplicateRecord(asset, id); }
bool Delete(prefab::PrefabAsset& asset, const std::string& id) { return DeleteRecord(asset, id); }
bool Move(prefab::PrefabAsset& asset, const std::string& id, const std::string& targetId)
{
    PinRecordIds(asset);
    if (!targetId.empty())
        return MoveRecord(asset, id, targetId);
    return asset.rootIndex < asset.records.size() && MoveRecord(asset, id, asset.records[asset.rootIndex].id);
}
std::string RecordId(const prefab::PrefabAsset& asset, size_t index)
{
    if (index >= asset.records.size())
        return {};
    return asset.records[index].id.empty() ? "legacy-" + std::to_string(index) : asset.records[index].id;
}
} // namespace particle_effect

bool ChangeParticleEffect(EditorFrameContext& ctx, const std::string& assetPath,
                          const std::function<bool(prefab::PrefabAsset&, std::string&)>& change)
{
    if (!OpenParticleEffect(ctx, assetPath))
        return false;
    Document* doc = FindDoc(PathToGenericUtf8(PathFromUtf8(assetPath).lexically_normal()));
    if (!doc)
        return false;
    std::string selected = doc->selected;
    // All of it or nothing: the change works on a copy.
    if (!ChangeStructure(ctx, *doc, [&](prefab::PrefabAsset& asset) {
            prefab::PrefabAsset work = asset;
            if (!change(work, selected))
                return false;
            asset = std::move(work);
            return true;
        }))
        return false;
    doc->selected = selected;
    return true;
}

const prefab::PrefabAsset* ParticleEffectWorkingCopy(EditorFrameContext& ctx, const std::string& assetPath)
{
    Document* doc = FindDoc(PathToGenericUtf8(PathFromUtf8(assetPath).lexically_normal()));
    if (!doc || !doc->open)
        return nullptr;
    if (W().active == doc->id)
        (void)TakeValuesFromCopy(ctx, *doc);   // edits in the card that have not rested yet
    return &doc->prefab;
}

std::string ParticleEffectSelected(const std::string& assetPath)
{
    const Document* doc = FindDoc(PathToGenericUtf8(PathFromUtf8(assetPath).lexically_normal()));
    return doc ? doc->selected : std::string{};
}

void SelectParticleEffectObject(const std::string& assetPath, const std::string& recordId)
{
    if (Document* doc = FindDoc(PathToGenericUtf8(PathFromUtf8(assetPath).lexically_normal())))
        doc->selected = recordId;
}

bool ParticleEffectObjectHidden(const std::string& assetPath, const std::string& recordId)
{
    const Document* doc = FindDoc(PathToGenericUtf8(PathFromUtf8(assetPath).lexically_normal()));
    return doc && doc->hidden.count(recordId) != 0u;
}

void SetParticleEffectObjectHidden(const std::string& assetPath, const std::string& recordId, bool hidden)
{
    if (Document* doc = FindDoc(PathToGenericUtf8(PathFromUtf8(assetPath).lexically_normal())))
        hidden ? (void)doc->hidden.insert(recordId) : (void)doc->hidden.erase(recordId);
}

bool SaveParticleEffect(EditorFrameContext& ctx, const std::string& assetPath)
{
    Document* doc = FindDoc(PathToGenericUtf8(PathFromUtf8(assetPath).lexically_normal()));
    if (!doc)
        return false;
    if (W().active == doc->id)
        (void)TakeValuesFromCopy(ctx, *doc);
    FinishEdit(ctx, *doc);
    return !doc->dirty || SaveDoc(ctx, *doc);
}

bool AddParticleWindowTemplate(EditorFrameContext& ctx, ParticleTemplate kind)
{
    Document* doc = ActiveDoc();
    return doc && AddFromTemplate(ctx, *doc, kind);
}

bool DuplicateParticleWindowObject(EditorFrameContext& ctx)
{
    Document* doc = ActiveDoc();
    return doc && DuplicateSelected(ctx, *doc);
}

bool DeleteParticleWindowObject(EditorFrameContext& ctx)
{
    Document* doc = ActiveDoc();
    return doc && DeleteSelected(ctx, *doc);
}

bool RenameParticleWindowObject(EditorFrameContext& ctx, const std::string& name)
{
    Document* doc = ActiveDoc();
    return doc && RenameObject(ctx, *doc, doc->selected, name);
}

bool MoveParticleWindowObject(EditorFrameContext& ctx, int index, int target)
{
    WindowState& w = W();
    Document* doc = ActiveDoc();
    const auto valid = [&](int i) { return i >= 0 && static_cast<size_t>(i) < w.list.size(); };
    if (!doc || !valid(index) || !valid(target))
        return false;
    const std::string id = w.list[static_cast<size_t>(index)].recordId;
    const std::string targetId = w.list[static_cast<size_t>(target)].recordId;
    return ChangeStructure(ctx, *doc, [&](prefab::PrefabAsset& asset) { return MoveRecord(asset, id, targetId); });
}

void SetParticleWindowObjectHidden(int index, bool hidden)
{
    WindowState& w = W();
    Document* doc = ActiveDoc();
    if (!doc || index < 0 || static_cast<size_t>(index) >= w.list.size())
        return;
    const std::string& id = w.list[static_cast<size_t>(index)].recordId;
    hidden ? (void)doc->hidden.insert(id) : (void)doc->hidden.erase(id);
}

uint32_t ParticleWindowSimulatedEmitters()
{
    return static_cast<uint32_t>(W().simulated.size());
}

void DrawParticleWindow(EditorFrameContext& ctx)
{
    WindowState& w = W();
    ctx.state.particlePreviewActive = false;
    w.gizmoEntity = NULL_ENTITY;   // set again while the window shows an object to move
    FinishRestingEdits(ctx);
    CheckFiles(ctx);
    // Play runs the game in this world: the copy would play there as well.
    if (ctx.playActive)
    {
        DestroyCopy(ctx);
        if (!ctx.state.particleWindowOpen)
            return;
    }
    if (!ctx.state.particleWindowOpen)
    {
        const bool unsaved = std::any_of(w.docs.begin(), w.docs.end(), [](const auto& doc) { return doc->open && doc->dirty; });
        if (unsaved && !GetEditorPreferences().autoSaveEditors && WindowVisible())
        {
            ctx.state.particleWindowOpen = true;   // closing waits for the answer
            w.askWindow = true;
            w.openQuestion = true;
        }
        else
        {
            DestroyCopy(ctx);
            return;
        }
    }

    // First use: a tab beside the viewport, where the preview has room.
    if (const auto* viewport = ImGui::FindWindowSettingsByID(ImHashStr("Viewport##editor"));
        viewport && viewport->DockId && ImGui::DockBuilderGetNode(viewport->DockId))
        ImGui::SetNextWindowDockID(viewport->DockId, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(1000.f, 640.f), ImGuiCond_FirstUseEver);
    auto& placement = ctx.state.particleWindowPlacement;
    const auto flags = detail::PrepareEditorWindowPlacement(placement);
    const bool visible = ImGui::Begin(TranslateLabel("particle_editor.title", "Particles##editor_particles").c_str(),
                                      &ctx.state.particleWindowOpen, flags);
    if (visible)
    {
        w.visibleFrame = ImGui::GetFrameCount();
        detail::DrawEditorWindowSizeButton(placement);
        if (ctx.playActive)
            value_ui::TextDisabled(Translate("particle_editor.blocked_during_play"));
        else if (std::any_of(w.docs.begin(), w.docs.end(), [](const auto& doc) { return doc->open; }))
            DrawTabs(ctx);
        else
        {
            DestroyCopy(ctx);
            ImGui::PushTextWrapPos(0.f);
            ImGui::TextUnformatted(Translate("particle_editor.empty_hint"));
            ImGui::PopTextWrapPos();
        }
        DrawUnsavedQuestion(ctx);
    }
    ImGui::End();
}

} // namespace engine::renderer::addons::editor

#else

#include "addons/prefab/Prefab.hpp"

namespace engine::renderer::addons::editor {
void DrawParticleWindow(EditorFrameContext&) {}
bool OpenParticleEffect(EditorFrameContext&, const std::string&) { return false; }
bool IsParticleEffectFile(const std::filesystem::path&) { return false; }
std::string CreateParticleEffectAsset(EditorFrameContext&, const std::filesystem::path&) { return {}; }
std::string CreateParticleEffectAsset(EditorFrameContext&, const std::filesystem::path&, ParticleTemplate, const std::string&) { return {}; }
bool DrawParticleEffectCard(EditorFrameContext&) { return false; }
bool SaveOpenParticleEffectsIfChanged(EditorFrameContext&) { return false; }
void RelocateOpenParticleEffects(const AssetPathRelocation&) {}
const engine::particles::ParticleSystem* ParticleWindowSystem() { return nullptr; }
void DrawParticlePreviewGrid(EditorFrameContext&, engine::addons::debug_draw::DebugDrawRenderer&) {}
bool ParticlePreviewOwnsGizmos() { return false; }
void RunInParticlePreview(EditorFrameContext&, const std::function<void()>& work) { work(); }
void DrawParticlePreviewGizmos(EditorFrameContext&, engine::addons::debug_draw::DebugDrawRenderer&) {}
std::string ActiveParticleEffect() { return {}; }
bool ParticleEffectDirty(const std::string&) { return false; }
float ParticleWindowTime() { return 0.f; }
float ParticleWindowLength() { return 0.f; }
void SetParticleWindowTime(float) {}
void SetParticleWindowPlaying(bool) {}
bool ParticleWindowPlaying() { return false; }
std::vector<std::string> ParticleWindowObjects() { return {}; }
void SelectParticleWindowObject(int) {}
int SelectedParticleWindowObject() { return -1; }
uint32_t ParticleWindowParticleCount() { return 0u; }
bool AddParticleWindowTemplate(EditorFrameContext&, ParticleTemplate) { return false; }
bool ChangeParticleEffect(EditorFrameContext&, const std::string&,
                          const std::function<bool(engine::addons::prefab::PrefabAsset&, std::string&)>&) { return false; }
const engine::addons::prefab::PrefabAsset* ParticleEffectWorkingCopy(EditorFrameContext&, const std::string&) { return nullptr; }
std::string ParticleEffectSelected(const std::string&) { return {}; }
void SelectParticleEffectObject(const std::string&, const std::string&) {}
bool ParticleEffectObjectHidden(const std::string&, const std::string&) { return false; }
void SetParticleEffectObjectHidden(const std::string&, const std::string&, bool) {}
bool SaveParticleEffect(EditorFrameContext&, const std::string&) { return false; }
namespace particle_effect {
std::string Add(engine::addons::prefab::PrefabAsset&, std::vector<engine::addons::prefab::PrefabEntityRecord>) { return {}; }
std::string Duplicate(engine::addons::prefab::PrefabAsset&, const std::string&) { return {}; }
bool Delete(engine::addons::prefab::PrefabAsset&, const std::string&) { return false; }
bool Move(engine::addons::prefab::PrefabAsset&, const std::string&, const std::string&) { return false; }
std::string RecordId(const engine::addons::prefab::PrefabAsset&, size_t) { return {}; }
} // namespace particle_effect
bool DuplicateParticleWindowObject(EditorFrameContext&) { return false; }
bool DeleteParticleWindowObject(EditorFrameContext&) { return false; }
bool RenameParticleWindowObject(EditorFrameContext&, const std::string&) { return false; }
bool MoveParticleWindowObject(EditorFrameContext&, int, int) { return false; }
void SetParticleWindowObjectHidden(int, bool) {}
uint32_t ParticleWindowSimulatedEmitters() { return 0u; }
} // namespace engine::renderer::addons::editor

#endif
