#include "renderer/SceneLightingBindings.hpp"
#include "ecs/HierarchyState.hpp"
#include "addons/shadow/ShadowExtraction.hpp"

#include "addons/camera/CameraViewBuilder.hpp"
#include "addons/lighting/LightingComponents.hpp"
#include "addons/lighting/LightingFrameData.hpp"
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "addons/mesh_renderer/MeshSceneCache.hpp"
#include "addons/shadow/ShadowAtlasLayout.hpp"
#include "addons/shadow/ShadowCasterCulling.hpp"
#include "addons/shadow/ShadowFrameData.hpp"
#include "addons/shadow/ShadowMaskChannels.hpp"
#include "addons/shadow/ShadowViewBuilder.hpp"
#include "addons/scene_bvh/SceneBvhFeature.hpp"
#include "collision/SceneQueries.hpp"
#include "ecs/Components.hpp"
#include "renderer/RenderFrameTypes.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

namespace engine::addons::shadow {
namespace {


[[nodiscard]] bool IsEntityActive(const ecs::World& world, EntityID entity) noexcept
{
    return IsEntityActiveInHierarchy(world, entity) && IsEntityVisibleInHierarchy(world, entity);
}

// The mesh entities with a box, from the static cache (MeshSceneCache) instead
// of a walk over the world with the parent chain per entity. ExtractShadow
// updates the cache first; the update here is then free.
struct ShadowMeshView
{
    MeshHandle mesh;
    bool       visible;
    bool       castShadows;
    bool       receiveShadows;
    uint32_t   layerMask;
};
struct ShadowBoundsView
{
    math::Vec3 centerWorld;
    math::Vec3 extentsWorld;
    float      boundingSphere;
};

template<typename Fn>
void ForEachShadowMesh(const ecs::World& world, Fn&& fn)
{
    ::engine::mesh_renderer::MeshSceneCache& cache = ::engine::mesh_renderer::MeshSceneCache::For(world);
    cache.Update(world, cache.Registry());
    for (const ::engine::mesh_renderer::MeshSceneEntry& entry : cache.Entries())
    {
        if (!entry.hasBounds)
            continue;
        const ShadowMeshView mesh{entry.mesh, entry.visible, entry.castShadows, entry.receiveShadows,
                                  entry.layerMask};
        const ShadowBoundsView bounds{entry.boundsCenter, entry.boundsExtents, entry.boundsRadius};
        fn(entry, mesh, bounds);
    }
}

void ExpandMinMax(const math::Vec3& point, math::Vec3& minPoint, math::Vec3& maxPoint) noexcept
{
    minPoint.x = std::min(minPoint.x, point.x);
    minPoint.y = std::min(minPoint.y, point.y);
    minPoint.z = std::min(minPoint.z, point.z);
    maxPoint.x = std::max(maxPoint.x, point.x);
    maxPoint.y = std::max(maxPoint.y, point.y);
    maxPoint.z = std::max(maxPoint.z, point.z);
}

[[nodiscard]] collision::AABB ComputeSceneCasterBounds(
    const ecs::World& world, uint32_t viewLayers = renderer::LAYER_ALL) noexcept
{
    collision::AABB bounds{};
    bool hasBounds = false;
    math::Vec3 minPoint(std::numeric_limits<float>::max());
    math::Vec3 maxPoint(-std::numeric_limits<float>::max());

    ForEachShadowMesh(world, [&](const ::engine::mesh_renderer::MeshSceneEntry& entry,
                                 const ShadowMeshView& mesh,
                                 const ShadowBoundsView& meshBounds)
    {
        if (!entry.activeVisible || !mesh.castShadows || !mesh.mesh.IsValid() ||
            !renderer::MatchesShadowCasterLayers(mesh.layerMask, viewLayers))
            return;

        const float radius = meshBounds.boundingSphere > 0.f
            ? meshBounds.boundingSphere
            : meshBounds.extentsWorld.Length();
        const math::Vec3 radiusVec(radius, radius, radius);
        ExpandMinMax(meshBounds.centerWorld - radiusVec, minPoint, maxPoint);
        ExpandMinMax(meshBounds.centerWorld + radiusVec, minPoint, maxPoint);
        hasBounds = true;
    });

    if (!hasBounds)
    {
        bounds.min = math::Vec3(-1.f, -1.f, -1.f);
        bounds.max = math::Vec3(1.f, 1.f, 1.f);
        return bounds;
    }

    bounds.min = minPoint;
    bounds.max = maxPoint;
    return bounds;
}


[[nodiscard]] collision::AABB ComputeFrustumSliceBounds(const renderer::RenderView& renderView,
                                                       float nearDist,
                                                       float farDist,
                                                       std::array<math::Vec3, 8>& outCorners) noexcept;

[[nodiscard]] collision::AABB ComputePrimaryCameraFrustumBounds(const ecs::World& world,
                                                               const renderer::RenderView* currentView,
                                                               float maxShadowDistance) noexcept
{
    renderer::RenderView renderView{};
    if (currentView)
    {
        renderView = *currentView;
    }
    else if (!camera::BuildPrimaryRenderView(world, 0u, 0u, renderView))
    {
        return ComputeSceneCasterBounds(world);
    }

    const float effectiveFar = std::max(renderView.nearPlane,
                                        std::min(renderView.farPlane, std::max(maxShadowDistance, renderView.nearPlane)));
    std::array<math::Vec3, 8> corners{};
    return ComputeFrustumSliceBounds(renderView, renderView.nearPlane, effectiveFar, corners);
}

// Berechnet AABB + die 8 Welt-Ecken eines Frustum-Slice im Bereich
// [nearDist, farDist] in camera view depth, matching shader cascade selection.
[[nodiscard]] collision::AABB ComputeFrustumSliceBounds(const renderer::RenderView& renderView,
                                                        float nearDist,
                                                        float farDist,
                                                        std::array<math::Vec3, 8>& outCorners) noexcept
{
    const math::Mat4 invProjection = renderView.projection.Inverse();
    const math::Mat4 invView = renderView.view.InverseAffine();
    math::Vec3 minPoint(std::numeric_limits<float>::max());
    math::Vec3 maxPoint(-std::numeric_limits<float>::max());
    uint32_t cornerIndex = 0u;

    auto addCorner = [&](float x, float y, float z)
    {
        const math::Vec4 nearCS = invProjection * math::Vec4{x, y, 0.f, 1.f};
        const math::Vec4 farCS = invProjection * math::Vec4{x, y, 1.f, 1.f};
        const math::Vec3 nearVS = nearCS.xyz() * (1.f / nearCS.w);
        const math::Vec3 farVS = farCS.xyz() * (1.f / farCS.w);
        const float depth = z > 0.5f ? farDist : nearDist;
        const float t = (-depth - nearVS.z) / (farVS.z - nearVS.z);
        // Interpolating the unprojected ray also preserves orthographic XY.
        const math::Vec3 wsPos = invView.TransformPoint(nearVS + (farVS - nearVS) * t);

        if (cornerIndex < outCorners.size())
            outCorners[cornerIndex++] = wsPos;
        ExpandMinMax(wsPos, minPoint, maxPoint);
    };

    for (float z : {0.0f, 1.0f})
    {
        addCorner(-1.0f, -1.0f, z);
        addCorner( 1.0f, -1.0f, z);
        addCorner(-1.0f,  1.0f, z);
        addCorner( 1.0f,  1.0f, z);
    }

    collision::AABB bounds{};
    bounds.min = minPoint;
    bounds.max = maxPoint;
    return bounds;
}

// Berechnet N Cascade-Frustum-Bounds mit Practical Split Scheme (lambda-Blend log/uniform).
[[nodiscard]] std::vector<collision::AABB> ComputeCascadeBounds(const ecs::World& world,
                                                                const renderer::RenderView* currentView,
                                                                uint32_t cascadeCount,
                                                                float shadowMaxDistance,
                                                                float cascadeLambda,
                                                                std::vector<std::array<math::Vec3, 8>>& outCorners) noexcept
{
    std::vector<collision::AABB> result;
    outCorners.clear();
    if (cascadeCount == 0u)
        return result;

    renderer::RenderView renderView{};
    if (currentView)
    {
        renderView = *currentView;
    }
    else if (!camera::BuildPrimaryRenderView(world, 0u, 0u, renderView))
    {
        return result;
    }

    const float camNear = std::max(renderView.nearPlane, 1e-4f);
    const float camFar  = std::min(renderView.farPlane, std::max(shadowMaxDistance, camNear + 1.0f));
    const float N       = static_cast<float>(cascadeCount);

    // Compute N+1 split distances
    std::vector<float> splits(cascadeCount + 1u);
    splits[0] = camNear;
    splits[cascadeCount] = camFar;
    for (uint32_t i = 1u; i < cascadeCount; ++i)
    {
        const float fi = static_cast<float>(i) / N;
        const float splitLog     = camNear * std::pow(camFar / std::max(camNear, 1e-4f), fi);
        const float splitUniform = camNear + (camFar - camNear) * fi;
        splits[i] = splitUniform + (splitLog - splitUniform) * std::clamp(cascadeLambda, 0.f, 1.f);
    }

    // In the last kCascadeBlendBand of a cascade the PBR shaders mix in the
    // next one (kKromCascadeBlendBand in pbr_lit/pbr_forward_plus).
    // Every cascade after the first starts that much earlier so it covers the band.
    constexpr float kCascadeBlendBand = 0.2f;

    result.reserve(cascadeCount);
    outCorners.reserve(cascadeCount);
    for (uint32_t i = 0u; i < cascadeCount; ++i)
    {
        const float sliceNear = i == 0u
            ? splits[0]
            : splits[i] - kCascadeBlendBand * (splits[i] - splits[i - 1u]);
        std::array<math::Vec3, 8> corners{};
        result.push_back(ComputeFrustumSliceBounds(renderView, sliceNear, splits[i + 1u], corners));
        outCorners.push_back(corners);
    }

    return result;
}

[[nodiscard]] bool SupportsCurrentRenderPath(const ShadowRequest& request) noexcept
{
    if (request.technique == ShadowTechnique::RayTraced)
        return request.rayTraceActive;
    return (request.technique == ShadowTechnique::ShadowMap2D ||
            request.technique == ShadowTechnique::ShadowMapCube ||
            request.technique == ShadowTechnique::CascadedShadowMap) &&
           !request.views.empty();
}

[[nodiscard]] bool SupportsCurrentRenderPathCandidate(const ShadowRequest& request) noexcept
{
    return request.technique == ShadowTechnique::ShadowMap2D ||
           request.technique == ShadowTechnique::ShadowMapCube ||
           request.technique == ShadowTechnique::CascadedShadowMap ||
           request.technique == ShadowTechnique::RayTraced;
}

[[nodiscard]] math::Vec3 TransformForward(const WorldTransformComponent& worldTransform) noexcept
{
    return worldTransform.matrix.TransformDirection(math::Vec3::Forward()).Normalized();
}

void BuildAABBCorners(const collision::AABB& bounds, std::array<math::Vec3, 8>& corners) noexcept
{
    const math::Vec3& min = bounds.min;
    const math::Vec3& max = bounds.max;
    corners = {{
        { min.x, min.y, min.z },
        { max.x, min.y, min.z },
        { min.x, max.y, min.z },
        { max.x, max.y, min.z },
        { min.x, min.y, max.z },
        { max.x, min.y, max.z },
        { min.x, max.y, max.z },
        { max.x, max.y, max.z },
    }};
}

struct LightSpaceRect
{
    float minR = std::numeric_limits<float>::max();
    float maxR = -std::numeric_limits<float>::max();
    float minU = std::numeric_limits<float>::max();
    float maxU = -std::numeric_limits<float>::max();
};

[[nodiscard]] bool Overlaps(const LightSpaceRect& a, const LightSpaceRect& b) noexcept
{
    return a.minR <= b.maxR && a.maxR >= b.minR &&
           a.minU <= b.maxU && a.maxU >= b.minU;
}

[[nodiscard]] LightSpaceRect ComputeLightSpaceRect(const collision::AABB& bounds,
                                                   const math::Vec3& axisR,
                                                   const math::Vec3& axisU) noexcept
{
    LightSpaceRect rect{};
    std::array<math::Vec3, 8> corners{};
    BuildAABBCorners(bounds, corners);
    for (const math::Vec3& corner : corners)
    {
        const float r = math::Vec3::Dot(axisR, corner);
        const float u = math::Vec3::Dot(axisU, corner);
        rect.minR = std::min(rect.minR, r);
        rect.maxR = std::max(rect.maxR, r);
        rect.minU = std::min(rect.minU, u);
        rect.maxU = std::max(rect.maxU, u);
    }
    return rect;
}

[[nodiscard]] collision::AABB ComputeDirectionalCasterBounds(const ecs::World& world,
                                                            const collision::AABB& receiverBoundsWorld,
                                                            const WorldTransformComponent& lightTransform,
                                                            uint32_t viewLayers) noexcept
{
    const math::Vec3 lightDir = TransformForward(lightTransform);
    const math::Vec3 up = (std::fabs(lightDir.y) < 0.999f) ? math::Vec3::Up() : math::Vec3::Right();
    const math::Vec3 axisR = math::Vec3::Cross(lightDir, up).Normalized();
    const math::Vec3 axisU = math::Vec3::Cross(axisR, lightDir);

    LightSpaceRect receiverRect = ComputeLightSpaceRect(receiverBoundsWorld, axisR, axisU);
    constexpr float kReceiverMargin = 2.0f;
    receiverRect.minR -= kReceiverMargin;
    receiverRect.maxR += kReceiverMargin;
    receiverRect.minU -= kReceiverMargin;
    receiverRect.maxU += kReceiverMargin;

    bool hasBounds = false;
    math::Vec3 minPoint(std::numeric_limits<float>::max());
    math::Vec3 maxPoint(-std::numeric_limits<float>::max());
    ForEachShadowMesh(world, [&](const ::engine::mesh_renderer::MeshSceneEntry& entry,
                                 const ShadowMeshView& mesh,
                                 const ShadowBoundsView& meshBounds)
    {
        if (!entry.activeVisible || !mesh.castShadows || !mesh.mesh.IsValid() ||
            !renderer::MatchesShadowCasterLayers(mesh.layerMask, viewLayers))
            return;

        const float radius = meshBounds.boundingSphere > 0.f
            ? meshBounds.boundingSphere
            : meshBounds.extentsWorld.Length();
        const float centerR = math::Vec3::Dot(axisR, meshBounds.centerWorld);
        const float centerU = math::Vec3::Dot(axisU, meshBounds.centerWorld);
        const LightSpaceRect casterRect{
            centerR - radius,
            centerR + radius,
            centerU - radius,
            centerU + radius
        };
        if (!Overlaps(receiverRect, casterRect))
            return;

        const math::Vec3 radiusVec(radius, radius, radius);
        ExpandMinMax(meshBounds.centerWorld - radiusVec, minPoint, maxPoint);
        ExpandMinMax(meshBounds.centerWorld + radiusVec, minPoint, maxPoint);
        hasBounds = true;
    });

    if (!hasBounds)
        return receiverBoundsWorld;

    return collision::AABB{minPoint, maxPoint};
}

struct ViewFrustumCull
{
    bool valid = false;
    math::Mat4 view = math::Mat4::Identity();
    std::array<math::Vec4, 6> planes{};
    std::array<math::Vec3, 8> corners{};
    float projX = 1.0f;
    float projY = 1.0f;
    float nearPlane = 0.1f;
    float farPlane = 100.0f;
};

void ExtractFrustumPlanes(const math::Mat4& viewProj,
                          std::array<math::Vec4, 6>& planes) noexcept
{
    ExtractShadowFrustumPlanes(viewProj, planes);
}

void BuildFrustumCorners(const math::Mat4& viewProj,
                         std::array<math::Vec3, 8>& corners) noexcept
{
    const math::Mat4 invViewProj = viewProj.Inverse();
    uint32_t index = 0u;
    for (float z : {0.0f, 1.0f})
    {
        for (float y : {-1.0f, 1.0f})
        {
            for (float x : {-1.0f, 1.0f})
            {
                math::Vec4 clip{x, y, z, 1.0f};
                math::Vec4 world = invViewProj * clip;
                const float invW = std::fabs(world.w) > 1e-6f ? (1.0f / world.w) : 1.0f;
                corners[index++] = world.xyz() * invW;
            }
        }
    }
}

[[nodiscard]] bool FrustumCornersInsidePlanes(const std::array<math::Vec3, 8>& corners,
                                              const std::array<math::Vec4, 6>& planes) noexcept
{
    constexpr float kFrustumIntersectionMargin = 0.5f;
    for (const math::Vec4& plane : planes)
    {
        bool anyInside = false;
        for (const math::Vec3& corner : corners)
        {
            const float distance =
                plane.x * corner.x + plane.y * corner.y + plane.z * corner.z + plane.w;
            if (distance >= -kFrustumIntersectionMargin)
            {
                anyInside = true;
                break;
            }
        }
        if (!anyInside)
            return false;
    }
    return true;
}

[[nodiscard]] bool FrustumsIntersect(const std::array<math::Vec3, 8>& aCorners,
                                     const std::array<math::Vec4, 6>& aPlanes,
                                     const std::array<math::Vec3, 8>& bCorners,
                                     const std::array<math::Vec4, 6>& bPlanes) noexcept
{
    return FrustumCornersInsidePlanes(aCorners, bPlanes) &&
           FrustumCornersInsidePlanes(bCorners, aPlanes);
}

[[nodiscard]] ViewFrustumCull BuildViewFrustumCull(const renderer::RenderView* renderView) noexcept
{
    ViewFrustumCull result{};
    if (!renderView)
        return result;

    result.valid = true;
    result.view = renderView->view;
    const math::Mat4 viewProj = renderView->projection * renderView->view;
    ExtractFrustumPlanes(viewProj, result.planes);
    BuildFrustumCorners(viewProj, result.corners);
    result.projX = std::max(std::fabs(renderView->projection.m[0][0]), 1e-4f);
    result.projY = std::max(std::fabs(renderView->projection.m[1][1]), 1e-4f);
    result.nearPlane = std::max(renderView->nearPlane, 1e-4f);
    result.farPlane = std::max(result.nearPlane + 0.1f, renderView->farPlane);
    return result;
}

[[nodiscard]] bool ShadowViewsIntersectCameraFrustum(const ShadowRequest& request,
                                                     const ViewFrustumCull& cameraFrustum) noexcept
{
    if (!cameraFrustum.valid || request.lightType == LightType::Directional)
        return true;

    for (const ShadowView& shadowView : request.views)
    {
        std::array<math::Vec4, 6> shadowPlanes{};
        std::array<math::Vec3, 8> shadowCorners{};
        ExtractFrustumPlanes(shadowView.viewProj, shadowPlanes);
        BuildFrustumCorners(shadowView.viewProj, shadowCorners);
        if (FrustumsIntersect(shadowCorners, shadowPlanes, cameraFrustum.corners, cameraFrustum.planes))
            return true;
    }
    return false;
}

[[nodiscard]] bool SphereIntersectsViewFrustum(const ViewFrustumCull& frustum,
                                               const collision::Sphere& sphere) noexcept
{
    if (!frustum.valid)
        return true;

    const math::Vec3 centerView = frustum.view.TransformPoint(sphere.center);
    const float depth = -centerView.z;
    const float radius = std::max(sphere.radius, 0.0f);
    if (depth + radius < frustum.nearPlane)
        return false;
    if (depth - radius > frustum.farPlane)
        return false;

    const float clampedDepth = std::max(depth, frustum.nearPlane);
    const float halfWidth = clampedDepth / frustum.projX;
    const float halfHeight = clampedDepth / frustum.projY;
    if (centerView.x + radius < -halfWidth || centerView.x - radius > halfWidth)
        return false;
    if (centerView.y + radius < -halfHeight || centerView.y - radius > halfHeight)
        return false;
    return true;
}

[[nodiscard]] bool HasShadowReceiverInViewFrustum(const ecs::World& world,
                                                  const ViewFrustumCull& frustum,
                                                  uint32_t visibilityLayerMask) noexcept
{
    if (!frustum.valid)
        return true;

    bool hasReceiver = false;
    ForEachShadowMesh(world, [&](const ::engine::mesh_renderer::MeshSceneEntry& entry,
                                 const ShadowMeshView& mesh,
                                 const ShadowBoundsView& meshBounds)
    {
        if (hasReceiver)
            return;
        if (!entry.activeVisible ||
            !mesh.visible ||
            !mesh.receiveShadows ||
            !mesh.mesh.IsValid() ||
            (mesh.layerMask & visibilityLayerMask) == 0u)
        {
            return;
        }

        const float radius = meshBounds.boundingSphere > 0.f
            ? meshBounds.boundingSphere
            : meshBounds.extentsWorld.Length();
        hasReceiver = SphereIntersectsViewFrustum(
            frustum,
            collision::Sphere{meshBounds.centerWorld, std::max(radius, 0.05f)});
    });
    return hasReceiver;
}

[[nodiscard]] bool LocalShadowRequestIntersectsReceiver(const ShadowRequest& request,
                                                        const LightComponent& light,
                                                        const WorldTransformComponent& worldTransform,
                                                        const collision::Sphere& receiverSphere) noexcept
{
    if (request.lightType == LightType::Point || request.lightType == LightType::Area)
    {
        const math::Vec3 lightPosition = worldTransform.matrix.TransformPoint(math::Vec3(0.f, 0.f, 0.f));
        const float shadowRange = std::max(request.settings.maxDistance, 0.1f);
        const float maxDistance = shadowRange + receiverSphere.radius;
        return (receiverSphere.center - lightPosition).LengthSq() <= maxDistance * maxDistance;
    }

    if (request.lightType == LightType::Spot)
    {
        const math::Vec3 lightPosition = worldTransform.matrix.TransformPoint(math::Vec3(0.f, 0.f, 0.f));
        const math::Vec3 forward = TransformForward(worldTransform);
        const float shadowRange = std::max(request.settings.maxDistance, 0.1f);
        const float halfAngleRad = std::max(0.1f, light.spotOuterDeg) * math::DEG_TO_RAD;
        const float coneTan = std::tan(halfAngleRad);
        const math::Vec3 toReceiver = receiverSphere.center - lightPosition;
        const float distanceAlongCone = math::Vec3::Dot(toReceiver, forward);
        if (distanceAlongCone + receiverSphere.radius < 0.f ||
            distanceAlongCone - receiverSphere.radius > shadowRange)
        {
            return false;
        }

        const math::Vec3 closestOnAxis = lightPosition + forward * std::clamp(distanceAlongCone, 0.f, shadowRange);
        const float radialDistance = (receiverSphere.center - closestOnAxis).Length();
        const float coneRadius = std::max(distanceAlongCone, 0.f) * coneTan;
        return radialDistance <= coneRadius + receiverSphere.radius;
    }

    return true;
}

[[nodiscard]] bool LocalShadowRequestCanAffectVisibleReceiver(const ecs::World& world,
                                                             const ShadowRequest& request,
                                                             const ViewFrustumCull& frustum,
                                                             uint32_t visibilityLayerMask,
                                                             const LightComponent& light,
                                                             const WorldTransformComponent& worldTransform) noexcept
{
    if (!frustum.valid)
        return true;
    if (request.lightType == LightType::Directional)
        return true;

    bool affectsReceiver = false;
    ForEachShadowMesh(world, [&](const ::engine::mesh_renderer::MeshSceneEntry& entry,
                                 const ShadowMeshView& mesh,
                                 const ShadowBoundsView& meshBounds)
    {
        if (affectsReceiver)
            return;
        if (!entry.activeVisible ||
            !mesh.visible ||
            !mesh.receiveShadows ||
            !mesh.mesh.IsValid() ||
            (mesh.layerMask & visibilityLayerMask) == 0u)
        {
            return;
        }

        const float radius = meshBounds.boundingSphere > 0.f
            ? meshBounds.boundingSphere
            : meshBounds.extentsWorld.Length();
        const collision::Sphere receiverSphere{meshBounds.centerWorld, std::max(radius, 0.05f)};
        if (!SphereIntersectsViewFrustum(frustum, receiverSphere))
            return;

        affectsReceiver = LocalShadowRequestIntersectsReceiver(
            request,
            light,
            worldTransform,
            receiverSphere);
    });
    return affectsReceiver;
}

[[nodiscard]] collision::AABB ComputeRequestCasterBounds(const ecs::World& world,
                                                        const ShadowRequest& request,
                                                        const collision::AABB& receiverBoundsWorld,
                                                        const collision::AABB& fallbackCasterBoundsWorld,
                                                        const WorldTransformComponent& lightTransform,
                                                        uint32_t viewLayers) noexcept
{
    if (request.lightType == LightType::Directional)
        return ComputeDirectionalCasterBounds(world, receiverBoundsWorld, lightTransform, viewLayers);
    return fallbackCasterBoundsWorld;
}

[[nodiscard]] uint32_t GetRetentionFrames(const ShadowExtractionTemporalState* state,
                                          EntityID entity) noexcept
{
    if (!state)
        return 0u;
    for (const auto& entry : state->localShadowRetention)
    {
        if (entry.first == entity)
            return entry.second;
    }
    return 0u;
}

void SetRetentionFrames(ShadowExtractionTemporalState* state, EntityID entity, uint32_t frames)
{
    if (!state)
        return;
    for (auto& entry : state->localShadowRetention)
    {
        if (entry.first == entity)
        {
            entry.second = frames;
            return;
        }
    }
    state->localShadowRetention.push_back({entity, frames});
}

void DecayUnusedRetentions(ShadowExtractionTemporalState* state)
{
    if (!state)
        return;
    for (auto& entry : state->localShadowRetention)
    {
        if (entry.second > 0u)
            --entry.second;
    }
    state->localShadowRetention.erase(
        std::remove_if(state->localShadowRetention.begin(),
                       state->localShadowRetention.end(),
                       [](const auto& entry) { return entry.second == 0u; }),
        state->localShadowRetention.end());
}

[[nodiscard]] bool ShadowRequestCanAffectReceivers(const ShadowRequest& request,
                                                   const collision::AABB& receiverBoundsWorld,
                                                   const ViewFrustumCull& viewFrustum,
                                                   bool hasDirectionalReceiver,
                                                   const LightComponent& light,
                                                   const WorldTransformComponent& worldTransform) noexcept
{
    // Only the sun uses a camera-relative shadow distance. Local requests
    // already passed the light-volume test against individual visible meshes.
    if (request.lightType == LightType::Directional)
        return !viewFrustum.valid || hasDirectionalReceiver;

    const math::Vec3 lightPosition = worldTransform.matrix.TransformPoint(math::Vec3(0.f, 0.f, 0.f));
    const float shadowRange = std::max(request.settings.maxDistance, 0.1f);
    const float margin = std::max(1.0f, shadowRange * 0.05f);
    if (request.lightType == LightType::Spot)
    {
        const math::Vec3 forward = TransformForward(worldTransform);
        const float coneTan = std::tan(std::max(0.1f, light.spotOuterDeg) * math::DEG_TO_RAD);
        const collision::Sphere apexSphere{lightPosition, margin};
        if (viewFrustum.valid
                ? SphereIntersectsViewFrustum(viewFrustum, apexSphere)
                : collision::SceneQueries::Intersects(apexSphere, receiverBoundsWorld))
        {
            return true;
        }
        for (float t : {0.2f, 0.4f, 0.6f, 0.8f, 1.0f})
        {
            const float distance = shadowRange * t;
            const math::Vec3 center = lightPosition + forward * distance;
            const float radius = distance * coneTan + margin;
            const collision::Sphere sampleSphere{center, radius};
            if (viewFrustum.valid
                    ? SphereIntersectsViewFrustum(viewFrustum, sampleSphere)
                    : collision::SceneQueries::Intersects(sampleSphere, receiverBoundsWorld))
            {
                return true;
            }
        }
        return false;
    }

    const collision::Sphere influenceSphere{ lightPosition, shadowRange + margin };
    return viewFrustum.valid
        ? SphereIntersectsViewFrustum(viewFrustum, influenceSphere)
        : collision::SceneQueries::Intersects(influenceSphere, receiverBoundsWorld);
}

} // namespace

bool ShadowRayRequested(const ShadowRayState* state) noexcept
{
    if (!state)
        return false;
    const uint64_t requestFrame = state->requestFrame.load(std::memory_order_relaxed);
    const uint64_t latestFrame = state->latestFrame.load(std::memory_order_relaxed);
    return requestFrame != ShadowRayState::kNever &&
           (latestFrame <= requestFrame || latestFrame - requestFrame <= kShadowRayRequestHoldFrames);
}

bool ShadowRayShadersReady(const ShadowRayState* state, uint64_t frameId) noexcept
{
    if (!state)
        return false;
    if (!state->checkShaders.load(std::memory_order_relaxed))
        return true;
    if (state->shadersFailed.load(std::memory_order_relaxed))
        return false;
    const uint64_t ready = state->shadersReadyFrame.load(std::memory_order_relaxed);
    const uint64_t pending = state->shadersPendingFrame.load(std::memory_order_relaxed);
    return ready != ShadowRayState::kNever && ready + kShadowRayReadyMaxAge >= frameId &&
           (pending == ShadowRayState::kNever || pending + kShadowRayReadyHoldFrames < frameId);
}

bool ShadowRayBvhUsable(const renderer::addons::scene_bvh::SceneBvhWorld* world) noexcept
{
    return world && world->ready && world->gpu.tlasNodeCount > 0u &&
           world->gpu.tlasNodes.IsValid() && world->gpu.blasNodes.IsValid() &&
           world->gpu.blasTriangles.IsValid() && world->gpu.instances.IsValid() &&
           world->bvh.BuildingShadowCasters() == 0u;
}

bool ShadowRayTracingAvailable(const ShadowRayState* state,
                               const renderer::addons::scene_bvh::SceneBvhWorld* world) noexcept
{
    return state && state->capable.load(std::memory_order_relaxed) && ShadowRayBvhUsable(world);
}

namespace {

// Priority bonus of a light that already has a mask channel.
constexpr float kShadowMaskKeepFactor = 1.25f;
// Histories of views not rendered for this long are dropped.
constexpr uint64_t kShadowMaskHistoryFrames = 120u;

// Added to the priority of ray-traced lights: they go before all others. A mask
// with some of the lights only pays off when it takes the whole tracing out of
// the opaque pass (ShadowFrameData::MaskPlan). Also while the light still waits
// on its shadow map, so the channels stay when it starts to be traced.
constexpr float kShadowMaskRayPriority = 1000.0f;

// Rough cost per pixel of a light's shadow in the opaque pass.
[[nodiscard]] float ShadowMaskCost(const ShadowRequest& request) noexcept
{
    switch (request.settings.filter)
    {
    case ShadowFilter::PCSS:    return 6.0f;
    case ShadowFilter::Poisson: return 3.0f;
    case ShadowFilter::Tent7x7: return 3.0f;
    case ShadowFilter::Tent5x5: return 2.0f;
    default:                    return 1.0f;
    }
}

[[nodiscard]] float LightScreenArea(const ShadowMaskChannelLight& light, const renderer::RenderView* view) noexcept
{
    if (!view)
        return 1.0f;
    const math::Vec3 center = view->view.TransformPoint(light.center);
    return ShadowMaskScreenArea(-center.z, center.Length(), light.radius,
                                std::fabs(view->projection.m[0][0]), std::fabs(view->projection.m[1][1]),
                                std::fabs(view->projection.m[3][3]) > 0.5f);
}

// Views have no id: target and layer masks tell the editor view, the game view
// and previews apart. Two views mixed up only weaken the hold.
[[nodiscard]] ShadowMaskChannelHistory* FindMaskChannelHistory(ShadowExtractionTemporalState* state,
                                                               const ecs::World& world,
                                                               const renderer::RenderView* view, uint64_t frameId)
{
    if (!state)
        return nullptr;
    auto& histories = state->maskChannels;
    std::erase_if(histories, [&](const ShadowMaskChannelHistory& h) {
        return h.lastFrame + kShadowMaskHistoryFrames < frameId;
    });
    const uint64_t viewKey = !view ? 0u
        : static_cast<uint64_t>(view->sceneOutputRT.value) * 0x9E3779B97F4A7C15ull ^
          (static_cast<uint64_t>(view->visibilityLayerMask) << 32u | view->lightLayerMask);
    const uint64_t worldKey = world.InstanceId();
    auto it = std::find_if(histories.begin(), histories.end(), [&](const ShadowMaskChannelHistory& h) {
        return h.world == worldKey && h.view == viewKey;
    });
    if (it == histories.end())
        it = histories.insert(histories.end(), ShadowMaskChannelHistory{ worldKey, viewKey, frameId, {} });
    it->lastFrame = frameId;
    return &*it;
}

// The newest frame seen and, with a Ray light in this view, the request (an
// OR over the views of a frame: other views never clear it).
void NoteShadowRayRequest(ShadowRayState* state, uint64_t frameId, bool requested) noexcept
{
    if (!state)
        return;
    uint64_t latest = state->latestFrame.load(std::memory_order_relaxed);
    while (latest < frameId &&
           !state->latestFrame.compare_exchange_weak(latest, frameId, std::memory_order_relaxed))
    {
    }
    if (requested)
        state->requestFrame.store(std::max(frameId, state->latestFrame.load(std::memory_order_relaxed)),
                                  std::memory_order_relaxed);
}

} // namespace

void ExtractShadow(const renderer::SceneExtractionContext& context,
                   ShadowExtractionConfig config,
                   ShadowExtractionTemporalState* temporalState)
{
    auto& bindings = context.GetOrCreateFrameData<renderer::SceneLightingBindings>(
        renderer::SceneLightingBindings::kFrameDataName);
    bindings.gpu = {};
    DecayUnusedRetentions(temporalState);
    // maxShadowViews 0 still allows ray-traced lights (they need no views); map
    // lights then fail the view budget below.
    if (config.maxShadowLights == 0u)
    {
        NoteShadowRayRequest(config.ray.get(), context.frameId, false);
        renderer::RenderExtractionView extraction = context.extractionView;
        ShadowFrameData& shadowData =
            extraction.GetOrCreateFrameData<ShadowFrameData>("shadow.frame_data");
        shadowData.Reset();
        extraction.SetActiveShadowResolution(0u);
        return;
    }

    const ecs::World& world = context.world;
    ::engine::mesh_renderer::MeshSceneCache::For(world).Update(world, context.assetRegistry);
    renderer::RenderExtractionView extraction = context.extractionView;
    ShadowFrameData& shadowData =
        extraction.GetOrCreateFrameData<ShadowFrameData>("shadow.frame_data");
    shadowData.Reset();
    if (context.view && !context.view->enableShadows)
    {
        extraction.SetActiveShadowResolution(0u);
        return;
    }

    const lighting::LightingFrameData* lighting =
        extraction.GetFrameData<lighting::LightingFrameData>();
    if (!lighting)
        return;

    const uint32_t viewLayers = context.view ? context.view->visibilityLayerMask : renderer::LAYER_ALL;
    const collision::AABB casterBoundsWorld = ComputeSceneCasterBounds(world, viewLayers);

    // Baue zuerst alle Requests ohne receiverBounds auf (brauchen shadowDistance des gewählten Lichts)
    ShadowLightID nextShadowLightId = 1u;
    // The scene BVH of this view (its extraction runs first: the shadow feature
    // depends on it). Missing in views without it (previews, probes without a
    // depth prepass): there Ray lights keep their shadow maps.
    const auto* bvhFrame = extraction.GetFrameData<renderer::addons::scene_bvh::SceneBvhFrameData>();
    // Until the ray shaders are built they keep them too: decided here, before
    // budget and atlas, so no light is drawn without shadow meanwhile.
    const bool rayAvailable =
        ShadowRayTracingAvailable(config.ray.get(), bvhFrame ? bvhFrame->world.get() : nullptr) &&
        ShadowRayShadersReady(config.ray.get(), context.frameId);
    bool rayRequested = false;
    for (size_t lightIndex = 0; lightIndex < lighting->lights.size(); ++lightIndex)
    {
        const lighting::ExtractedLight& extractedLight = lighting->lights[lightIndex];
        const auto* lightComponent = std::as_const(world).Get<LightComponent>(extractedLight.entity);
        const auto* worldTransform = std::as_const(world).Get<WorldTransformComponent>(extractedLight.entity);
        if (!lightComponent || !worldTransform)
            continue;
        if (!lightComponent->castShadows || !lightComponent->shadowSettings.enabled)
            continue;
        if (!IsEntityActive(world, extractedLight.entity))
            continue;

        ShadowRequest request{};
        request.id = nextShadowLightId++;
        request.lightEntity = extractedLight.entity;
        request.visibleLightIndex = static_cast<uint32_t>(lightIndex);
        request.lightType = lightComponent->type;
        request.technique = ChooseShadowTechnique(*lightComponent, rayAvailable);
        request.rayRequested = lightComponent->shadowSettings.method == ShadowMethod::Ray &&
                               lightComponent->type != LightType::Directional;
        rayRequested = rayRequested || request.rayRequested;
        request.settings = lightComponent->shadowSettings;
        if (request.lightType == LightType::Area)
        {
            request.settings.lightSize = std::max({lightComponent->areaWidth, lightComponent->areaHeight, 0.01f});
            if (request.technique == ShadowTechnique::RayTraced)
                request.settings.lightSize *= std::clamp(lightComponent->areaShadowScale, 0.f, 1.f);
        }
        if (config.quality)
        {
            request.settings.resolution = request.lightType == LightType::Directional
                ? config.quality->directionalResolution : config.quality->localResolution;
            request.settings.filter = config.quality->filter;
        }
        request.casterBoundsWorld = casterBoundsWorld;
        request.cacheable = false;
        request.needsUpdate = true;

        if (request.technique == ShadowTechnique::None)
            continue;

        shadowData.AddShadowedLightIndex(request.visibleLightIndex);
        shadowData.requests.push_back(std::move(request));
    }

    NoteShadowRayRequest(config.ray.get(), context.frameId, rayRequested);

    // Wähle das erste kompatible Request — dessen maxDistance bestimmt die receiverBounds
    for (size_t i = 0; i < shadowData.requests.size(); ++i)
    {
        if (SupportsCurrentRenderPathCandidate(shadowData.requests[i]))
        {
            shadowData.AddCurrentRenderPathRequest(i, shadowData.requests[i].visibleLightIndex);
        }
    }

    // receiverBounds mit shadowDistance des gewählten Lichts berechnen und nachträglich setzen
    float shadowDistance = 0.0f;
    for (const ShadowRequest& req : shadowData.requests)
    {
        if (SupportsCurrentRenderPathCandidate(req))
            shadowDistance = std::max(shadowDistance, std::max(req.settings.maxDistance, 0.1f));
    }
    if (shadowDistance <= 0.0f)
        shadowDistance = 100.0f;

    const collision::AABB receiverBoundsWorld = ComputePrimaryCameraFrustumBounds(world, context.view, shadowDistance);
    // A point or spot shadow range starts at the light. The light and its
    // receivers can be much farther from the eye than that range.
    const ViewFrustumCull viewFrustum = BuildViewFrustumCull(context.view);
    ViewFrustumCull directionalFrustum = viewFrustum;
    directionalFrustum.farPlane = std::clamp(shadowDistance, viewFrustum.nearPlane + 0.1f, viewFrustum.farPlane);
    const bool hasDirectionalReceiver = HasShadowReceiverInViewFrustum(
        world,
        directionalFrustum,
        context.view ? context.view->visibilityLayerMask : 0xFFFFFFFFu);
    for (auto& req : shadowData.requests)
    {
        req.receiverBoundsWorld = receiverBoundsWorld;
        req.views.clear();
        req.rayTraceActive = false;
        req.cascadeReceiverBounds.clear();
        req.cascadeFrustumCornersWorld.clear();

        // A single sun map is one slice over the whole shadow distance: it needs the
        // same stable fit as the cascades, or its texels resize and slide over the
        // scene with every camera move.
        if (req.lightType == LightType::Directional)
        {
            req.cascadeReceiverBounds = ComputeCascadeBounds(
                world,
                context.view,
                std::max(req.settings.cascadeCount, 1u),
                req.settings.maxDistance,
                req.settings.cascadeLambda,
                req.cascadeFrustumCornersWorld);
        }

        const auto* lightComponent = std::as_const(world).Get<LightComponent>(req.lightEntity);
        const auto* worldTransform = std::as_const(world).Get<WorldTransformComponent>(req.lightEntity);
        if (!lightComponent || !worldTransform)
            continue;
        const bool affectsVisibleReceiver =
            !context.view ||
            LocalShadowRequestCanAffectVisibleReceiver(
                world,
                req,
                viewFrustum,
                context.view ? context.view->visibilityLayerMask : 0xFFFFFFFFu,
                *lightComponent,
                *worldTransform);
        const bool affectsReceivers =
            !context.view ||
            (affectsVisibleReceiver &&
             ShadowRequestCanAffectReceivers(req, receiverBoundsWorld, viewFrustum, hasDirectionalReceiver, *lightComponent, *worldTransform));
        const uint32_t existingRetention = GetRetentionFrames(temporalState, req.lightEntity);
        const bool allowRetention = !viewFrustum.valid || affectsVisibleReceiver || existingRetention > 0u;
        const uint32_t retainedFrames = allowRetention ? existingRetention : 0u;
        if (!affectsReceivers && retainedFrames == 0u)
        {
            ++shadowData.culledReceiverCount;
            continue;
        }
        if (req.technique == ShadowTechnique::RayTraced)
        {
            // No views: the shaders trace the scene BVH towards the light.
            req.rayTraceActive = true;
            if (allowRetention && affectsVisibleReceiver)
                SetRetentionFrames(temporalState, req.lightEntity, config.hysteresisFrames);
            continue;
        }
        const collision::AABB requestCasterBoundsWorld =
            ComputeRequestCasterBounds(world, req, receiverBoundsWorld, casterBoundsWorld, *worldTransform, viewLayers);
        req.casterBoundsWorld = requestCasterBoundsWorld;
        ShadowViewBuilder::BuildViews(*lightComponent, *worldTransform, requestCasterBoundsWorld, req);
        const bool shadowViewsIntersectCamera = ShadowViewsIntersectCameraFrustum(req, viewFrustum);
        if (!shadowViewsIntersectCamera && retainedFrames == 0u)
        {
            req.views.clear();
            ++shadowData.culledReceiverCount;
            continue;
        }
        if (req.lightType == LightType::Directional)
        {
            // Short hysteresis so the cascades do not toggle when the last
            // receiver leaves the view for a single frame.
            if (affectsReceivers)
                SetRetentionFrames(temporalState, req.lightEntity, config.hysteresisFrames);
        }
        else if (allowRetention && shadowViewsIntersectCamera)
        {
            SetRetentionFrames(temporalState, req.lightEntity, config.hysteresisFrames);
        }
    }

    shadowData.ClearCurrentRenderPathRequests();
    uint32_t selectedShadowLights = 0u;
    uint32_t selectedShadowViews = 0u;
    for (size_t i = 0; i < shadowData.requests.size(); ++i)
    {
        if (!SupportsCurrentRenderPath(shadowData.requests[i]))
            continue;

        const uint32_t requestViewCount = static_cast<uint32_t>(
            std::min<size_t>(shadowData.requests[i].views.size(), UINT32_MAX));
        if (selectedShadowLights >= config.maxShadowLights ||
            requestViewCount > config.maxShadowViews - selectedShadowViews)
        {
            ++shadowData.culledBudgetCount;
            continue;
        }

        shadowData.AddCurrentRenderPathRequest(i, shadowData.requests[i].visibleLightIndex);
        ++selectedShadowLights;
        selectedShadowViews += requestViewCount;
    }

    // Shadow mask channels of the drawn lights: lights that do not reach the
    // same place share one. With more overlapping lights than channels the ones
    // that cost most on screen get them (ShadowMaskChannelLight::priority).
    {
        ShadowMaskChannelHistory* history = FindMaskChannelHistory(temporalState, world, context.view, context.frameId);
        std::vector<ShadowMaskChannelLight> bounds;
        bounds.reserve(shadowData.currentRenderPath.requestIndices.size());
        for (size_t requestIndex : shadowData.currentRenderPath.requestIndices)
        {
            const ShadowRequest& request = shadowData.requests[requestIndex];
            const auto* light = std::as_const(world).Get<LightComponent>(request.lightEntity);
            const auto* transform = std::as_const(world).Get<WorldTransformComponent>(request.lightEntity);
            ShadowMaskChannelLight b{};
            if (!light || !transform || request.lightType == LightType::Directional)
                b.directional = true;   // reach unknown or everywhere: a channel of its own
            else
            {
                const math::Vec3 position = transform->matrix.TransformPoint(math::Vec3(0.f, 0.f, 0.f));
                const float range = std::max(light->range, 0.0f);
                if (request.lightType == LightType::Spot)
                    b = SpotShadowMaskBounds(position, TransformForward(*transform), range,
                                             light->spotOuterDeg * math::DEG_TO_RAD);
                else
                {
                    b.center = position;
                    b.radius = range;
                }
            }
            b.priority = ShadowMaskCost(request) *
                (b.directional ? 1.0f : LightScreenArea(b, context.view));
            if (history && std::find(history->lights.begin(), history->lights.end(), request.lightEntity) !=
                               history->lights.end())
                b.priority *= kShadowMaskKeepFactor;
            if (request.rayRequested || request.technique == ShadowTechnique::RayTraced)
                b.priority += kShadowMaskRayPriority;
            bounds.push_back(b);
        }
        const std::vector<int32_t> channels = AssignShadowMaskChannels(bounds);
        // Ray-traced lights get channels too: the mask pass traces them.
        shadowData.maskChannelsComplete = true;
        for (size_t k = 0u; k < channels.size(); ++k)
        {
            shadowData.requests[shadowData.currentRenderPath.requestIndices[k]].maskChannel = channels[k];
            if (channels[k] < 0)
                shadowData.maskChannelsComplete = false;
        }
        std::vector<ShadowMaskSoftLight> softLights;
        std::vector<size_t> softRequests;
        for (size_t requestIndex : shadowData.currentRenderPath.requestIndices)
        {
            const ShadowRequest& request = shadowData.requests[requestIndex];
            if (request.technique != ShadowTechnique::RayTraced || request.settings.lightSize <= 0.0f)
                continue;
            softLights.push_back({ request.maskChannel, request.lightEntity.value });
            softRequests.push_back(requestIndex);
        }
        shadowData.maskChannelKeys = DescribeSoftShadowLights(softLights, world.InstanceId());
        for (size_t k = 0u; k < softLights.size(); ++k)
            shadowData.requests[softRequests[k]].maskLightNumber = softLights[k].number;
        if (history)
            history->lights.clear();
        if (history && !shadowData.maskChannelsComplete)
            for (size_t k = 0u; k < channels.size(); ++k)
                if (channels[k] >= 0)
                    history->lights.push_back(
                        shadowData.requests[shadowData.currentRenderPath.requestIndices[k]].lightEntity);
    }

    // Auflösung des gewählten Requests in die Queue schreiben — wird von Pipeline-Aufbau gelesen
    uint32_t activeShadowResolution = 0u;
    if (shadowData.HasCurrentRenderPathRequests())
    {
        // Tiles of different sizes in one square atlas (ShadowAtlasLayout):
        // each light keeps its own resolution as far as the atlas cap allows.
        std::vector<size_t> packedRequests;
        std::vector<ShadowAtlasLayoutRequest> layoutRequests;
        for (size_t requestIndex : shadowData.currentRenderPath.requestIndices)
        {
            if (requestIndex >= shadowData.requests.size())
                continue;
            const ShadowRequest& request = shadowData.requests[requestIndex];
            if (request.technique == ShadowTechnique::RayTraced)
                continue;   // no atlas tile
            packedRequests.push_back(requestIndex);
            layoutRequests.push_back(ShadowAtlasLayoutRequest{
                std::max(1u, request.settings.resolution),
                static_cast<uint32_t>(request.views.size()),
                request.lightType == LightType::Directional});
        }

        // The atlas grows at once but shrinks only after it was too large for
        // a while, so a light switching on and off does not rebuild the frame
        // graph every frame.
        uint32_t minAtlasSize = 0u;
        if (temporalState)
        {
            const uint32_t needed =
                BuildShadowAtlasLayout(layoutRequests, config.maxShadowAtlasResolution).atlasSize;
            if (needed >= temporalState->stableAtlasSize ||
                ++temporalState->framesAtlasTooLarge > kShadowAtlasShrinkDelayFrames)
            {
                temporalState->stableAtlasSize = needed;
                temporalState->framesAtlasTooLarge = 0u;
            }
            minAtlasSize = temporalState->stableAtlasSize;
        }
        const ShadowAtlasLayout layout =
            BuildShadowAtlasLayout(layoutRequests, config.maxShadowAtlasResolution, minAtlasSize);
        activeShadowResolution = layout.atlasSize;

        for (size_t packed = 0; packed < packedRequests.size(); ++packed)
        {
            auto& request = shadowData.requests[packedRequests[packed]];
            const uint32_t tileResolution = packed < layout.tileSizes.size() ? layout.tileSizes[packed] : 0u;
            request.effectiveResolution = tileResolution;
            if (tileResolution != 0u && tileResolution != request.settings.resolution)
            {
                const auto* light = std::as_const(world).Get<LightComponent>(request.lightEntity);
                const auto* transform = std::as_const(world).Get<WorldTransformComponent>(request.lightEntity);
                if (light && transform)
                    ShadowViewBuilder::BuildViews(*light, *transform, request.casterBoundsWorld, request);
            }
            if (packed >= layout.tiles.size())
                continue;
            const auto& tiles = layout.tiles[packed];
            for (size_t vi = 0; vi < request.views.size() && vi < tiles.size(); ++vi)
            {
                request.views[vi].atlasX = tiles[vi].x;
                request.views[vi].atlasY = tiles[vi].y;
            }
        }
    }
    else if (temporalState)
    {
        temporalState->stableAtlasSize = 0u;
        temporalState->framesAtlasTooLarge = 0u;
    }
    extraction.SetActiveShadowResolution(activeShadowResolution);
}

} // namespace engine::addons::shadow
