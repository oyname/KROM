#pragma once
#include "addons/animation/AnimationComponents.hpp"
#include <utility>
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "assets/AssetRegistry.hpp"
#include "collision/SceneQueries.hpp"
#include "ecs/Components.hpp"
#include <cstdint>
#include <functional>
#include <vector>

namespace engine::mesh_renderer {

struct MeshCollisionRaycastOptions
{
    bool boundsFallbackForMissingMesh = true;
    bool boundsFallbackAfterTriangleMiss = false;
    std::function<bool(EntityID)> includeEntity = {};
};

struct MeshCollisionRaycastStats
{
    uint32_t broadphaseCandidates = 0u;
    uint32_t triangleTests = 0u;
};

class MeshSceneQueries
{
public:
    // World position of vertex v as it is drawn: skinned with the palette the GPU
    // uses (same rules as the skinning shaders: indices outside the palette keep
    // the bind pose), placed like the skeleton (skeletonToMesh, see SkinComponent),
    // then the entity's world matrix.
    static math::Vec3 DrawnVertexWorld(const assets::SubMeshData& submesh,
                                       uint32_t v,
                                       const math::Mat4& world,
                                       const std::vector<math::Mat4>* palette,
                                       const math::Mat4& skeletonToMesh = math::Mat4::Identity()) noexcept
    {
        const math::Vec3 p{ submesh.positions[v * 3u], submesh.positions[v * 3u + 1u], submesh.positions[v * 3u + 2u] };
        if (!palette || palette->empty() ||
            submesh.boneWeights.size() < (static_cast<size_t>(v) + 1u) * 4u ||
            submesh.boneIndices.size() < (static_cast<size_t>(v) + 1u) * 4u)
            return world.TransformPoint(p);

        const float*    w   = &submesh.boneWeights[v * 4u];
        const uint32_t* idx = &submesh.boneIndices[v * 4u];
        for (uint32_t k = 0u; k < 4u; ++k)
            if (idx[k] >= palette->size())
                return world.TransformPoint(p);

        math::Vec3 skinned{ 0.f, 0.f, 0.f };
        for (uint32_t k = 0u; k < 4u; ++k)
            skinned = skinned + (*palette)[idx[k]].TransformPoint(p) * w[k];
        return world.TransformPoint(skeletonToMesh.TransformPoint(skinned));
    }

    static bool HasLoadedTriangleMeshForEntity(const ecs::World& world,
                                               const assets::AssetRegistry& registry,
                                               EntityID entity)
    {
        if (!entity.IsValid() || !world.IsAlive(entity))
            return false;

        const auto* mesh = std::as_const(world).Get<MeshComponent>(entity);
        if (!mesh || !mesh->mesh.IsValid())
            return false;

        const auto* asset = registry.meshes.Get(mesh->mesh);
        if (!asset || asset->state != assets::AssetState::Loaded)
            return false;

        for (const auto& submesh : asset->submeshes)
            if (submesh.positions.size() >= 9u)
                return true;

        return false;
    }

    static bool RaycastTrianglesForEntity(const ecs::World& world,
                                          const assets::AssetRegistry& registry,
                                          EntityID entity,
                                          const collision::Ray& ray,
                                          float maxDistance,
                                          collision::RaycastHit& outHit,
                                          MeshCollisionRaycastStats* stats = nullptr)
    {
        bool found = false;
        float best = maxDistance;

        if (!entity.IsValid() || !world.IsAlive(entity))
            return false;

        const auto* mesh = std::as_const(world).Get<MeshComponent>(entity);
        const auto* worldTransform = std::as_const(world).Get<WorldTransformComponent>(entity);
        if (!mesh || !worldTransform)
            return false;

        const auto* asset = registry.meshes.Get(mesh->mesh);
        if (!asset || asset->state != assets::AssetState::Loaded)
            return false;

        // A skinned mesh is tested where it is drawn, in its current pose.
        const auto* skin = std::as_const(world).Get<SkinComponent>(entity);
        const std::vector<math::Mat4>* palette =
            (skin && !skin->bonePalette.empty()) ? &skin->bonePalette : nullptr;
        std::vector<math::Vec3> drawn;

        for (uint32_t index = 0; index < asset->submeshes.size(); ++index)
        {
            const auto& submesh = asset->submeshes[index];
            const size_t vertexCount = submesh.positions.size() / 3u;
            const bool skinned = palette &&
                submesh.boneWeights.size() >= vertexCount * 4u &&
                submesh.boneIndices.size() >= vertexCount * 4u;
            if (skinned)
            {
                drawn.resize(vertexCount);
                for (uint32_t v = 0u; v < static_cast<uint32_t>(vertexCount); ++v)
                    drawn[v] = DrawnVertexWorld(submesh, v, worldTransform->matrix, palette, skin->skeletonToMesh);
            }

            auto testTriangle = [&](uint32_t v0, uint32_t v1, uint32_t v2)
            {
                if (v0 >= vertexCount || v1 >= vertexCount || v2 >= vertexCount)
                    return;

                collision::Triangle triangle = skinned
                    ? collision::Triangle{ drawn[v0], drawn[v1], drawn[v2] }
                    : collision::Triangle{
                        DrawnVertexWorld(submesh, v0, worldTransform->matrix, nullptr),
                        DrawnVertexWorld(submesh, v1, worldTransform->matrix, nullptr),
                        DrawnVertexWorld(submesh, v2, worldTransform->matrix, nullptr) };

                if (stats)
                    ++stats->triangleTests;

                float triT = 0.f;
                math::Vec3 triNormal{};
                if (!collision::SceneQueries::IntersectRayTriangle(ray, triangle, best, triT, triNormal))
                    return;

                best = triT;
                outHit.entity = entity;
                outHit.submeshIndex = index;
                outHit.distance = triT;
                outHit.position = ray.origin + ray.direction * triT;
                outHit.normal = triNormal;
                found = true;
            };

            if (!submesh.indices.empty())
            {
                for (size_t i = 0; i + 2 < submesh.indices.size(); i += 3)
                    testTriangle(submesh.indices[i + 0], submesh.indices[i + 1], submesh.indices[i + 2]);
            }
            else
            {
                for (uint32_t i = 0u; i + 2u < static_cast<uint32_t>(vertexCount); i += 3u)
                    testTriangle(i + 0u, i + 1u, i + 2u);
            }
        }

        return found;
    }

    static bool RaycastTriangles(const ecs::World& world,
                                 const assets::AssetRegistry& registry,
                                 const collision::Ray& ray,
                                 float maxDistance,
                                 collision::RaycastHit& outHit)
    {
        bool found = false;
        float best = maxDistance;

        world.View<MeshComponent, WorldTransformComponent, BoundsComponent>(
            [&](EntityID id,
                const MeshComponent&,
                const WorldTransformComponent&,
                const BoundsComponent& bounds)
        {
            float sphereT = 0.f;
            if (!collision::SceneQueries::IntersectRaySphere(ray, { bounds.centerWorld, bounds.boundingSphere }, best, sphereT))
                return;

            collision::RaycastHit meshHit{};
            if (!RaycastTrianglesForEntity(world, registry, id, ray, best, meshHit))
                return;

            best = meshHit.distance;
            outHit = meshHit;
            found = true;
        });

        return found;
    }
};

class MeshCollisionPipeline
{
public:
    void Build(const ecs::World& world)
    {
        m_broadphase.Build(world);
    }

    bool Raycast(const ecs::World& world,
                 const assets::AssetRegistry& registry,
                 const collision::Ray& ray,
                 float maxDistance,
                 collision::RaycastHit& outHit,
                 const MeshCollisionRaycastOptions& options = {},
                 MeshCollisionRaycastStats* stats = nullptr) const
    {
        bool found = false;
        float best = maxDistance;

        // Bounds-Treffer nach Dreiecks-Fehlschlag sind nur ein Notnagel: sie duerfen
        // weder die Suche abbrechen noch einen echten Dreieckstreffer dahinter
        // verdecken. Sonst gewinnt z.B. eine grosse AABB, in der die Kamera steht
        // (boundsDistance == 0), jeden Klick.
        bool fallbackFound = false;
        float fallbackBest = maxDistance;
        collision::RaycastHit fallbackHit{};

        MeshCollisionRaycastStats localStats{};
        MeshCollisionRaycastStats& activeStats = stats ? *stats : localStats;

        const auto candidates = m_broadphase.CollectRaycastCandidates(ray, maxDistance);
        activeStats.broadphaseCandidates = static_cast<uint32_t>(candidates.size());

        for (const collision::RaycastCandidate& candidate : candidates)
        {
            if (candidate.boundsDistance > best)
                break;
            if (options.includeEntity && !options.includeEntity(candidate.entity))
                continue;

            collision::RaycastHit meshHit{};
            if (MeshSceneQueries::RaycastTrianglesForEntity(
                    world, registry, candidate.entity, ray, best, meshHit, &activeStats))
            {
                best = meshHit.distance;
                outHit = meshHit;
                found = true;
                continue;
            }

            const bool hasLoadedTriangleMesh =
                MeshSceneQueries::HasLoadedTriangleMeshForEntity(world, registry, candidate.entity);

            if (!hasLoadedTriangleMesh && options.boundsFallbackForMissingMesh)
            {
                // Ohne CPU-Mesh sind die Bounds die eigentliche Form.
                best = candidate.boundsDistance;
                outHit = {};
                outHit.entity = candidate.entity;
                outHit.distance = candidate.boundsDistance;
                outHit.position = ray.origin + ray.direction * candidate.boundsDistance;
                outHit.normal = (outHit.position - candidate.sphere.center).Normalized();
                found = true;
                continue;
            }

            if (hasLoadedTriangleMesh && options.boundsFallbackAfterTriangleMiss &&
                candidate.boundsDistance < fallbackBest)
            {
                fallbackBest = candidate.boundsDistance;
                fallbackHit.entity = candidate.entity;
                fallbackHit.distance = candidate.boundsDistance;
                fallbackHit.position = ray.origin + ray.direction * candidate.boundsDistance;
                fallbackHit.normal = (fallbackHit.position - candidate.sphere.center).Normalized();
                fallbackFound = true;
            }
        }

        if (!found && fallbackFound)
        {
            outHit = fallbackHit;
            found = true;
        }

        return found;
    }

private:
    collision::SceneQueries m_broadphase;
};

} // namespace engine::mesh_renderer
