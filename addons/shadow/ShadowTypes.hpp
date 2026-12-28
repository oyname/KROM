#pragma once
// =============================================================================
// KROM Engine - addons/shadow/ShadowTypes.hpp
// Gemeinsame, backend-neutrale Shadow-Datenstrukturen.
// Render-/Backend-spezifische Umsetzung lebt bewusst außerhalb dieses Headers.
// =============================================================================
#include "addons/lighting/LightingComponents.hpp"
#include "addons/lighting/ShadowTypes.hpp"
#include "collision/SceneQueries.hpp"
#include "core/Math.hpp"
#include "core/Types.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace engine::addons::shadow {

struct ShadowViewport
{
    float x = 0.f;
    float y = 0.f;
    float width = 0.f;
    float height = 0.f;
};

struct ShadowScissorRect
{
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0u;
    uint32_t height = 0u;
};

enum class ShadowTechnique : uint8_t
{
    None = 0,
    ShadowMap2D,
    ShadowMapCube,
    CascadedShadowMap,
    // Point/spot light with ShadowMethod::Ray: no views, no atlas tile; the
    // Forward+ shaders trace the scene BVH (KROM_SHADOW_RAY).
    RayTraced,
};

enum class ShadowMapDimension : uint8_t
{
    Tex2D = 0,
    Tex2DArray,
    Cube,
};

struct ShadowMapDesc
{
    ShadowMapDimension dimension = ShadowMapDimension::Tex2D;
    uint32_t width = 1024u;
    uint32_t height = 1024u;
    uint32_t layers = 1u;
    bool comparisonSampling = true;
};

struct ShadowMapHandle
{
    uint32_t index = 0u;
    bool valid = false;
};

struct ShadowAllocation
{
    ShadowMapHandle handle{};
    ShadowMapDesc desc{};
};

struct ShadowView
{
    math::Mat4 view = math::Mat4::Identity();
    math::Mat4 proj = math::Mat4::Identity();
    math::Mat4 viewProj = math::Mat4::Identity();

    uint32_t arrayLayer = 0u;
    uint32_t faceIndex = 0u;
    uint32_t cascadeIndex = 0u;

    float nearPlane = 0.1f;
    float farPlane = 100.f;

    ShadowViewport viewport{};
    ShadowScissorRect scissor{};

    // Top-left texel of this view's tile in the shadow atlas (ShadowAtlasLayout).
    uint32_t atlasX = 0u;
    uint32_t atlasY = 0u;
};

using ShadowLightID = uint32_t;

struct ShadowRequest
{
    ShadowLightID id = 0u;
    EntityID lightEntity = NULL_ENTITY;
    uint32_t visibleLightIndex = UINT32_MAX;

    LightType lightType = LightType::Point;
    ShadowTechnique technique = ShadowTechnique::None;

    ShadowSettings settings{};
    // Actual tile resolution after the shared atlas budget is applied. Zero
    // means the requested resolution (before atlas allocation).
    uint32_t effectiveResolution = 0u;
    ShadowAllocation allocation{};
    std::vector<ShadowView> views;

    collision::AABB casterBoundsWorld{};
    collision::AABB receiverBoundsWorld{};
    // Directional lights: one frustum slice per cascade, a single map has one.
    // Empty without a camera (BuildViews then fits receiverBoundsWorld).
    std::vector<collision::AABB> cascadeReceiverBounds;
    // The 8 world corners of each slice (parallel to cascadeReceiverBounds), for
    // the stable sphere fit in BuildDirectional.
    std::vector<std::array<math::Vec3, 8>> cascadeFrustumCornersWorld;
    // RayTraced: still affects a visible receiver this frame (no views to tell).
    bool rayTraceActive = false;
    // The light asks for ray tracing (ShadowMethod::Ray, point and spot lights),
    // also while it takes a shadow map (technique) because that is not ready.
    bool rayRequested = false;
    // Channel of the shadow mask (ShadowMaskChannels.hpp) for the requests drawn
    // this frame; -1: none free, the opaque pass filters or traces this light.
    int32_t maskChannel = -1;
    // Number of a soft ray-traced light within its channel (DescribeSoftShadowLights).
    uint32_t maskLightNumber = 0u;
    bool cacheable = false;
    bool needsUpdate = true;
};

// rayTracingAvailable: ray-traced shadows can be drawn this frame (scene BVH
// built, compute backend, Forward+). Otherwise Ray lights use Map.
[[nodiscard]] inline ShadowTechnique ChooseShadowTechnique(const LightComponent& light,
                                                           bool rayTracingAvailable = false) noexcept
{
    if (!light.castShadows || !light.shadowSettings.enabled)
        return ShadowTechnique::None;
    if (rayTracingAvailable && light.shadowSettings.method == ShadowMethod::Ray &&
        (light.type == LightType::Point || light.type == LightType::Spot || light.type == LightType::Area))
        return ShadowTechnique::RayTraced;

    switch (light.type)
    {
    case LightType::Directional:
        return (light.shadowSettings.cascadeCount > 1u)
            ? ShadowTechnique::CascadedShadowMap
            : ShadowTechnique::ShadowMap2D;
    case LightType::Spot:        return ShadowTechnique::ShadowMap2D;
    case LightType::Area:
    case LightType::Point:       return ShadowTechnique::ShadowMapCube;
    default:                     return ShadowTechnique::None;
    }
}

[[nodiscard]] inline ShadowMapDesc BuildShadowMapDesc(const ShadowRequest& request) noexcept
{
    ShadowMapDesc desc{};
    desc.width = std::max(1u, request.effectiveResolution != 0u
        ? request.effectiveResolution : request.settings.resolution);
    desc.height = desc.width;
    desc.comparisonSampling = true;

    switch (request.technique)
    {
    case ShadowTechnique::ShadowMapCube:
        desc.dimension = ShadowMapDimension::Cube;
        desc.layers = 6u;
        break;
    case ShadowTechnique::CascadedShadowMap:
        desc.dimension = ShadowMapDimension::Tex2DArray;
        desc.layers = static_cast<uint32_t>(std::max<size_t>(1u, request.views.size()));
        break;
    case ShadowTechnique::ShadowMap2D:
    default:
        desc.dimension = ShadowMapDimension::Tex2D;
        desc.layers = 1u;
        break;
    }

    return desc;
}

} // namespace engine::addons::shadow
