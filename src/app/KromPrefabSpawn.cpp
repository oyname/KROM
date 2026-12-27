#include "platform/AssetFile.hpp"
#include "KromPrefabSpawn.hpp"

#include "addons/camera/CameraComponents.hpp"
#include "addons/mesh_renderer/MeshAssetSceneBindings.hpp"
#include "addons/mesh_renderer/MeshBounds.hpp"
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "addons/mesh_renderer/MeshRendererSerialization.hpp"
#include "addons/prefab/PrefabSerialization.hpp"
#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"
#include "ecs/Components.hpp"

#include <algorithm>
#include <span>
#include <system_error>
#include <vector>

using engine::PathFromUtf8;
using engine::PathToGenericUtf8;
using engine::PathToUtf8;

namespace Krom::internal {

static PrefabRegistryCounts CountPrefabRegistryAssets(const engine::assets::AssetRegistry& registry) noexcept
{
    return {registry.meshes.Count(), registry.materials.Count(),
            registry.skeletons.Count(), registry.animations.Count()};
}

// A handle that parsing found must still name the asset registered under the
// record's path; a path without handle counts as unresolved.
template<typename Store, typename HandleT>
static bool PrefabReferenceStillValid(const Store& store, HandleT handle, const std::string& path,
                                      bool& unresolved) noexcept
{
    if (!handle.IsValid())
    {
        unresolved = unresolved || !path.empty();
        return true;
    }
    const auto* asset = store.Get(handle);
    return asset && asset->path == path;
}

// False when a registry handle of the parsed prefab no longer matches the registry.
static bool PrefabReferencesStillValid(const engine::addons::prefab::PrefabAsset& prefab,
                                       const engine::assets::AssetRegistry& registry,
                                       bool& outUnresolved) noexcept
{
    outUnresolved = false;
    for (const engine::addons::prefab::PrefabEntityRecord& record : prefab.records)
    {
        if (!PrefabReferenceStillValid(registry.meshes, record.mesh, record.meshAssetPath, outUnresolved) ||
            !PrefabReferenceStillValid(registry.materials, record.material, record.materialAssetPath, outUnresolved) ||
            !PrefabReferenceStillValid(registry.skeletons, record.skeleton, record.skeletonAssetPath, outUnresolved) ||
            !PrefabReferenceStillValid(registry.animations, record.animation, record.animationAssetPath, outUnresolved))
            return false;
        for (const auto& slot : record.slotOverrides)
            if (!PrefabReferenceStillValid(registry.materials, slot.material, slot.materialAssetPath, outUnresolved))
                return false;
    }
    return true;
}

// The parsed prefab file, from the cache while the file (write time, size) and the
// registry handles it holds are unchanged, otherwise parsed anew. Null on failure
// (not cached). A prefab file reads no other files: nested prefabs are embedded
// in its records.
static std::shared_ptr<const engine::addons::prefab::PrefabAsset> AcquireScriptPrefab(
    const PrefabSpawnContext& ctx, const std::filesystem::path& path)
{
    const std::string key = PathToUtf8(path);
    std::error_code ec;
    const std::filesystem::file_time_type writeTime = engine::platform::AssetTime(path, ec);
    const std::uintmax_t fileSize = ec ? 0u : engine::platform::AssetSize(path, ec);
    if (ec)
    {
        ctx.prefabCache.erase(key);
        engine::Debug::LogError("krom.h: Prefab konnte nicht geladen werden '%s': %s",
            key.c_str(), ec.message().c_str());
        return nullptr;
    }

    if (const auto it = ctx.prefabCache.find(key);
        it != ctx.prefabCache.end() && it->second.writeTime == writeTime && it->second.fileSize == fileSize)
    {
        PrefabCacheEntry& entry = it->second;
        bool unresolved = false;
        if (PrefabReferencesStillValid(*entry.prefab, ctx.assetRegistry, unresolved) &&
            (!unresolved || entry.registryCounts == CountPrefabRegistryAssets(ctx.assetRegistry)))
            return entry.prefab;
    }

    auto prefab = std::make_shared<engine::addons::prefab::PrefabAsset>();
    std::string error;
    if (!engine::addons::prefab::LoadPrefabFromFile(path, ctx.assetRegistry, *prefab, &error))
    {
        ctx.prefabCache.erase(key);
        engine::Debug::LogError("krom.h: Prefab konnte nicht geladen werden '%s': %s",
            key.c_str(), error.c_str());
        return nullptr;
    }
    PrefabCacheEntry entry;
    entry.prefab = prefab;
    entry.writeTime = writeTime;
    entry.fileSize = fileSize;
    // Counted after parsing: parsing itself may import skeletons and animations.
    entry.registryCounts = CountPrefabRegistryAssets(ctx.assetRegistry);
    ctx.prefabCache[key] = std::move(entry);
    return prefab;
}

// World transform and bounds of freshly instantiated entities, computed per
// entity instead of a whole-world update. The transforms stay dirty, so the
// frame's TransformSystem::Update still processes them and bumps their versions
// (which makes BoundsSystem::Update recompute the bounds afterwards).
static void UpdateSpawnedTransforms(engine::ecs::World& world, std::span<const LPENTITY> entities)
{
    for (const LPENTITY entity : entities)
    {
        if (!world.IsAlive(entity) || !world.Has<engine::TransformComponent>(entity))
            continue;
        if (auto* worldTransform = world.Get<engine::WorldTransformComponent>(entity))
            *worldTransform = engine::TransformSystem::ComputeCurrentWorldTransform(world, entity);
        if (world.Has<engine::BoundsComponent>(entity))
            engine::BoundsSystem::ComputeBoundsForEntity(world, entity);
    }
}

LPENTITY InstantiatePrefabForScript(const PrefabSpawnContext& ctx,
                                    std::string_view prefabAssetPath,
                                    const engine::math::Vec3& position,
                                    const engine::math::Quat& rotation,
                                    const engine::math::Vec3& scale,
                                    bool attachScripts)
{
    if (!ctx.world || prefabAssetPath.empty())
        return NULL_LPENTITY;

    std::filesystem::path path = PathFromUtf8(prefabAssetPath);
    if (path.is_relative() && !ctx.assetRoot.empty())
        path = ctx.assetRoot / path;

    const std::shared_ptr<const engine::addons::prefab::PrefabAsset> prefab = AcquireScriptPrefab(ctx, path);
    if (!prefab)
        return NULL_LPENTITY;

    engine::addons::prefab::PrefabInstantiateOptions options{};
    options.position = position;
    options.rotation = rotation;
    options.scale = scale;
    options.prefabAssetPath = std::string(prefabAssetPath);
    options.scriptRegistry = attachScripts ? &ctx.scriptAddonRegistry : nullptr;

    const engine::addons::prefab::PrefabInstance instance =
        engine::addons::prefab::InstantiatePrefab(*ctx.world, *prefab, options);
    if (!instance.IsValid())
    {
        engine::Debug::LogError("krom.h: Prefab konnte nicht instanziiert werden '%s'",
            PathToUtf8(path).c_str());
        return NULL_LPENTITY;
    }

    // Only the new entities (a valid instance is never empty; an empty span would mean the whole world).
    if (ctx.assetPipeline)
    {
        engine::addons::mesh_renderer::ResolveMeshAssetBindings(
            *ctx.assetPipeline,
            ctx.assetRegistry,
            *ctx.world,
            std::span<const LPENTITY>(instance.entities));
        ResolveRuntimeMaterialBindings(ctx.materials, instance.entities);
    }

    for (const LPENTITY entity : instance.entities)
    {
        if (!entity.IsValid() || !ctx.world->IsAlive(entity))
            continue;
        if (!ctx.world->Has<engine::WorldTransformComponent>(entity))
            ctx.world->Add<engine::WorldTransformComponent>(entity);
        if (auto* transform = ctx.world->Get<engine::TransformComponent>(entity))
        {
            transform->dirty = true;
            ++transform->localVersion;
        }
        if (ctx.world->Has<engine::MeshComponent>(entity))
            engine::mesh_renderer::UpdateLocalBoundsForEntity(*ctx.world, entity, ctx.assetRegistry);
    }

    // Usable right away (stored world transform and bounds), without a whole-world update.
    UpdateSpawnedTransforms(*ctx.world, instance.entities);
    return instance.root;
}

// Unit cube with its own normals and UVs per face (24 vertices), so the
// mesh layout matches imported models (normals + generated tangents).
static LPMESH CreateWarmupCubeMesh()
{
    using engine::math::Vec2;
    using engine::math::Vec3;
    struct Face { Vec3 normal, u, v; };
    const Face faces[6] = {
        {{ 1, 0, 0}, { 0, 0,-1}, {0, 1, 0}},
        {{-1, 0, 0}, { 0, 0, 1}, {0, 1, 0}},
        {{ 0, 1, 0}, { 1, 0, 0}, {0, 0,-1}},
        {{ 0,-1, 0}, { 1, 0, 0}, {0, 0, 1}},
        {{ 0, 0, 1}, { 1, 0, 0}, {0, 1, 0}},
        {{ 0, 0,-1}, {-1, 0, 0}, {0, 1, 0}},
    };
    std::vector<MeshVertex> vertices;
    std::vector<uint32_t> indices;
    vertices.reserve(24u);
    indices.reserve(36u);
    for (const Face& face : faces)
    {
        const uint32_t base = static_cast<uint32_t>(vertices.size());
        const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
        for (const auto& c : corners)
        {
            MeshVertex vertex{};
            vertex.position = (face.normal + face.u * c[0] + face.v * c[1]) * 0.5f;
            vertex.normal = face.normal;
            vertex.uv = Vec2{(c[0] + 1.0f) * 0.5f, 1.0f - (c[1] + 1.0f) * 0.5f};
            vertices.push_back(vertex);
        }
        for (const uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u})
            indices.push_back(base + i);
    }

    MeshData data{};
    data.name = "__WarmupCube";
    data.vertices = vertices.data();
    data.vertexCount = static_cast<uint32_t>(vertices.size());
    data.indices = indices.data();
    data.indexCount = static_cast<uint32_t>(indices.size());
    data.generateNormals = false;
    data.generateTangents = true;
    return Krom::CreateMeshAsset(data);
}

int SpawnShaderWarmupAssets(const WarmupContext& ctx)
{
    if (!ctx.initialized || !ctx.spawn.world || !ctx.spawn.assetPipeline || ctx.spawn.assetRoot.empty())
        return 0;

    std::vector<std::string> prefabs;
    std::vector<std::string> materials;
    std::vector<std::string> paths;
    if (!engine::platform::ListPacked(ctx.spawn.assetRoot, nullptr, paths, true))
    {
        std::error_code ec;
        for (std::filesystem::recursive_directory_iterator it(ctx.spawn.assetRoot, ec), end; !ec && it != end; it.increment(ec))
            if (it->is_regular_file(ec)) paths.push_back(PathToUtf8(it->path()));
    }
    for (const auto& full : paths)
    {
        const auto path = engine::PathFromUtf8(full);
        const std::string ext = PathToUtf8(path.extension());
        if (ext != ".prefab" && ext != ".mat") continue;
        const std::string relative = PathToGenericUtf8(path.lexically_relative(ctx.spawn.assetRoot));
        (ext == ".prefab" ? prefabs : materials).push_back(relative);
    }
    std::sort(prefabs.begin(), prefabs.end());
    std::sort(materials.begin(), materials.end());

    // Everything goes a few units in front of the main camera: inside the view
    // frustum and the first shadow cascade. Overlap does not matter, every
    // object is still drawn once per pass.
    engine::math::Vec3 origin{0.0f, 0.0f, 0.0f};
    const LPENTITY camera = Krom::GetMainCamera();
    if (camera.IsValid())
    {
        ctx.transformSystem.Update(*ctx.spawn.world);
        if (const auto* world = ctx.spawn.world->Get<engine::WorldTransformComponent>(camera))
            origin = world->position + world->rotation.Rotate(engine::math::Vec3::Forward()) * 4.0f;
    }

    int spawned = 0;
    for (const std::string& prefab : prefabs)
    {
        // Scripts stay off: the warm-up must not run game logic (scene loads,
        // spawns) of objects that are not in the scene.
        const LPENTITY root = InstantiatePrefabForScript(ctx.spawn, prefab, origin,
            engine::math::Quat::Identity(), engine::math::Vec3{1.0f, 1.0f, 1.0f}, false);
        if (!root.IsValid())
            continue;
        ++spawned;

        // A camera inside a prefab must not take over the view.
        std::vector<LPENTITY> stack{root};
        while (!stack.empty())
        {
            const LPENTITY entity = stack.back();
            stack.pop_back();
            if (auto* cameraComponent = ctx.spawn.world->Get<engine::CameraComponent>(entity))
                cameraComponent->isMainCamera = false;
            for (int i = 0, n = Krom::CountChildren(entity); i < n; ++i)
                stack.push_back(Krom::GetChild(entity, i));
        }
    }

    if (!materials.empty())
    {
        const LPMESH cube = CreateWarmupCubeMesh();
        for (const std::string& path : materials)
        {
            const LPMATERIAL material = Krom::LoadMaterial(path.c_str());
            if (!material.IsValid())
                continue;
            const LPENTITY entity = internal::CreateProceduralEntity(ctx.assets, cube, "__WarmupMaterial");
            if (!entity.IsValid())
                continue;
            (void)Krom::SetMaterial(entity, material);
            (void)Krom::SetPosition(entity, origin);
            ++spawned;
        }
    }

    // Set back main camera, in case a prefab camera was the first one found.
    if (camera.IsValid())
    {
        if (auto* cameraComponent = ctx.spawn.world->Get<engine::CameraComponent>(camera))
            cameraComponent->isMainCamera = true;
    }

    ctx.transformSystem.Update(*ctx.spawn.world);
    ctx.boundsSystem.Update(*ctx.spawn.world);
    engine::Debug::Log("krom.h: shader warm-up spawned %d prefab/material objects (%zu prefabs, %zu materials)",
        spawned, prefabs.size(), materials.size());
    return spawned;
}

} // namespace Krom::internal
