#include "addons/shadow/ShadowViewBuilder.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace engine::addons::shadow {
namespace {

[[nodiscard]] math::Vec3 TransformOrigin(const WorldTransformComponent& worldTransform) noexcept
{
    return worldTransform.matrix.TransformPoint(math::Vec3::Zero());
}

[[nodiscard]] math::Vec3 TransformForward(const WorldTransformComponent& worldTransform) noexcept
{
    return worldTransform.matrix.TransformDirection(math::Vec3::Forward()).Normalized();
}

[[nodiscard]] collision::AABB SanitizeBounds(const collision::AABB& bounds) noexcept
{
    collision::AABB sanitized = bounds;
    if (sanitized.min.x > sanitized.max.x) std::swap(sanitized.min.x, sanitized.max.x);
    if (sanitized.min.y > sanitized.max.y) std::swap(sanitized.min.y, sanitized.max.y);
    if (sanitized.min.z > sanitized.max.z) std::swap(sanitized.min.z, sanitized.max.z);
    return sanitized;
}

[[nodiscard]] ShadowViewport MakeViewport(uint32_t resolution) noexcept
{
    const float size = static_cast<float>(std::max(1u, resolution));
    return ShadowViewport{0.f, 0.f, size, size};
}

[[nodiscard]] uint32_t ViewResolution(const ShadowRequest& request) noexcept
{
    return std::max(1u, request.effectiveResolution != 0u
        ? request.effectiveResolution : request.settings.resolution);
}

[[nodiscard]] ShadowScissorRect MakeScissor(uint32_t resolution) noexcept
{
    const uint32_t size = std::max(1u, resolution);
    return ShadowScissorRect{0, 0, size, size};
}

void FinalizeView(ShadowView& view, uint32_t resolution) noexcept
{
    view.viewProj = view.proj * view.view;
    view.viewport = MakeViewport(resolution);
    view.scissor = MakeScissor(resolution);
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

} // namespace

void ShadowViewBuilder::BuildViews(const LightComponent& light,
                                   const WorldTransformComponent& worldTransform,
                                   const collision::AABB& casterBoundsWorld,
                                   ShadowRequest& outRequest)
{
    outRequest.views.clear();
    switch (outRequest.technique)
    {
    case ShadowTechnique::ShadowMap2D:
        if (light.type == LightType::Directional)
            BuildDirectional(light, worldTransform, casterBoundsWorld, outRequest.receiverBoundsWorld, outRequest,
                             outRequest.cascadeFrustumCornersWorld.empty()
                                 ? nullptr
                                 : &outRequest.cascadeFrustumCornersWorld.front());
        else
            BuildSpot(light, worldTransform, outRequest);
        break;
    case ShadowTechnique::ShadowMapCube:
        BuildPoint(light, worldTransform, outRequest);
        break;
    case ShadowTechnique::CascadedShadowMap:
        if (!outRequest.cascadeReceiverBounds.empty())
        {
            for (size_t cascadeIndex = 0u; cascadeIndex < outRequest.cascadeReceiverBounds.size(); ++cascadeIndex)
            {
                const size_t viewsBefore = outRequest.views.size();
                const std::array<math::Vec3, 8>* fitCorners =
                    (cascadeIndex < outRequest.cascadeFrustumCornersWorld.size())
                        ? &outRequest.cascadeFrustumCornersWorld[cascadeIndex]
                        : nullptr;
                BuildDirectional(light, worldTransform, casterBoundsWorld,
                                 outRequest.cascadeReceiverBounds[cascadeIndex], outRequest, fitCorners);
                // Tag all views added by this cascade with their cascade index
                for (size_t vi = viewsBefore; vi < outRequest.views.size(); ++vi)
                    outRequest.views[vi].cascadeIndex = static_cast<uint32_t>(cascadeIndex);
            }
        }
        else
        {
            BuildDirectional(light, worldTransform, casterBoundsWorld, outRequest.receiverBoundsWorld, outRequest);
        }
        break;
    case ShadowTechnique::None:
    default:
        break;
    }

    outRequest.allocation.desc = BuildShadowMapDesc(outRequest);
}

void ShadowViewBuilder::BuildDirectional(const LightComponent& light,
                                         const WorldTransformComponent& worldTransform,
                                         const collision::AABB& casterBoundsWorld,
                                         const collision::AABB& receiverBoundsWorld,
                                         ShadowRequest& outRequest,
                                         const std::array<math::Vec3, 8>* fitCornersWorld)
{
    (void)light;
    collision::AABB fitBounds = receiverBoundsWorld;
    const bool hasReceiverBounds =
        fitBounds.min.x <= fitBounds.max.x &&
        fitBounds.min.y <= fitBounds.max.y &&
        fitBounds.min.z <= fitBounds.max.z &&
        (fitBounds.max - fitBounds.min).LengthSq() > 1e-6f;
    if (fitBounds.min.x > fitBounds.max.x ||
        fitBounds.min.y > fitBounds.max.y ||
        fitBounds.min.z > fitBounds.max.z)
    {
        fitBounds = casterBoundsWorld;
    }

    const collision::AABB bounds = SanitizeBounds(fitBounds);

    // XY-Einpassung erfolgt an `corners`: bei CSM die echten Frustum-Slice-Ecken,
    // sonst die AABB-Ecken (Standardverhalten — identisch zu vorher).
    std::array<math::Vec3, 8> corners{};
    if (fitCornersWorld != nullptr)
        corners = *fitCornersWorld;
    else
        BuildAABBCorners(bounds, corners);

    // ===== Stabiler Bounding-Sphere-Fit (nur CSM-Cascade) =====
    // Der frühere Frustum-Ecken-AABB-Fit war zwar maximal scharf, aber NICHT
    // rotations-/translationsstabil → der Schatten "schwimmt"/slidet beim
    // Kamerabewegen. Lösung (Industriestandard "Stable CSM"):
    //   • Radius der Bounding-Sphere des Slice ist rotationsinvariant (starres
    //     Eckenset) → konstante Cascade-Größe, kein Resize-Flimmern.
    //   • Zentrum wird auf das Texel-Grid entlang der Licht-Achsen eingerastet →
    //     die Cascade bewegt sich nur in GANZEN Texel-Schritten → kein Schwimmen.
    if (fitCornersWorld != nullptr)
    {
        const math::Vec3 lightDir = TransformForward(worldTransform);
        const math::Vec3 lightUp0 = (std::fabs(lightDir.y) < 0.999f) ? math::Vec3::Up() : math::Vec3::Right();
        // Licht-Basis exakt wie in LookAtRH (r = cross(f,up), u = cross(r,f)).
        const math::Vec3 axisR = math::Vec3::Cross(lightDir, lightUp0).Normalized();
        const math::Vec3 axisU = math::Vec3::Cross(axisR, lightDir);

        math::Vec3 sphereCenter(0.f, 0.f, 0.f);
        for (const math::Vec3& c : corners) sphereCenter = sphereCenter + c;
        sphereCenter = sphereCenter * (1.0f / static_cast<float>(corners.size()));
        float radius = 1.0f;
        for (const math::Vec3& c : corners)
            radius = std::max(radius, (c - sphereCenter).Length());

        // Reserve texels for center snapping and the filter footprint (the 7x7 tent
        // reaches 3.5 texels out). Quantizing the radius prevents floating point
        // noise from resizing a stable slice.
        const uint32_t resolution = ViewResolution(outRequest);
        radius = std::ceil(radius * 16.f) / 16.f;
        constexpr uint32_t kBorderTexels = 10u;   // both sides together
        if (resolution > 4u * kBorderTexels)
            radius *= static_cast<float>(resolution) / static_cast<float>(resolution - kBorderTexels);
        const float texelSize = (2.0f * radius) / static_cast<float>(resolution);

        // Zentrum entlang der Licht-XY-Achsen auf Texel-Grid einrasten.
        const float cR = std::round(math::Vec3::Dot(axisR, sphereCenter) / texelSize) * texelSize;
        const float cU = std::round(math::Vec3::Dot(axisU, sphereCenter) / texelSize) * texelSize;
        const float cF = math::Vec3::Dot(lightDir, sphereCenter);
        const math::Vec3 snappedCenter = axisR * cR + axisU * cU + lightDir * cF;

        // Include upstream casters in depth, including backends without depth
        // clamp. A fixed radius*6 range both wasted precision and lost casters.
        float minAlongLight = std::numeric_limits<float>::max();
        float maxAlongLight = -std::numeric_limits<float>::max();
        auto includeDepth = [&](const math::Vec3& corner)
        {
            const float distance = math::Vec3::Dot(lightDir, corner - snappedCenter);
            minAlongLight = std::min(minAlongLight, distance);
            maxAlongLight = std::max(maxAlongLight, distance);
        };
        for (const auto& corner : corners) includeDepth(corner);
        std::array<math::Vec3, 8> casterCorners{};
        BuildAABBCorners(SanitizeBounds(casterBoundsWorld), casterCorners);
        for (const auto& corner : casterCorners) includeDepth(corner);
        constexpr float kDepthMargin = 2.f;
        const float eyeDistance = std::max(0.f, -minAlongLight) + kDepthMargin;
        const math::Vec3 eye = snappedCenter - lightDir * eyeDistance;

        ShadowView view{};
        view.view = math::Mat4::LookAtRH(eye, snappedCenter, lightUp0);

        view.nearPlane = 0.1f;
        view.farPlane = std::max(view.nearPlane + 1.f, eyeDistance + maxAlongLight + kDepthMargin);
        view.proj = math::Mat4::OrthoRH(-radius, radius, -radius, radius, view.nearPlane, view.farPlane);
        FinalizeView(view, resolution);
        outRequest.views.push_back(view);
        return;
    }

    // Zentrum/Radius aus den tatsächlichen Fit-Ecken (bei AABB-Ecken == bounds-Zentrum).
    math::Vec3 fitMin(std::numeric_limits<float>::max());
    math::Vec3 fitMax(-std::numeric_limits<float>::max());
    for (const math::Vec3& corner : corners)
    {
        fitMin.x = std::min(fitMin.x, corner.x);
        fitMin.y = std::min(fitMin.y, corner.y);
        fitMin.z = std::min(fitMin.z, corner.z);
        fitMax.x = std::max(fitMax.x, corner.x);
        fitMax.y = std::max(fitMax.y, corner.y);
        fitMax.z = std::max(fitMax.z, corner.z);
    }
    const math::Vec3 sceneCenter = (fitMin + fitMax) * 0.5f;
    const math::Vec3 sceneExtents = (fitMax - fitMin) * 0.5f;
    const float sceneRadius = std::max(sceneExtents.Length(), 1.0f);

    const math::Vec3 dir = TransformForward(worldTransform);
    const math::Vec3 up = (std::fabs(dir.y) < 0.999f) ? math::Vec3::Up() : math::Vec3::Right();
    float eyeDistance = std::max(sceneRadius * 2.5f, 10.0f);
    if (hasReceiverBounds)
    {
        std::array<math::Vec3, 8> casterCorners{};
        BuildAABBCorners(SanitizeBounds(casterBoundsWorld), casterCorners);
        for (const auto& corner : casterCorners)
            eyeDistance = std::max(eyeDistance, -math::Vec3::Dot(dir, corner - sceneCenter) + 2.f);
    }
    const math::Vec3 eye = sceneCenter - dir * eyeDistance;

    ShadowView view{};
    view.view = math::Mat4::LookAtRH(eye, sceneCenter, up);

    math::Vec3 minView(std::numeric_limits<float>::max());
    math::Vec3 maxView(-std::numeric_limits<float>::max());
    for (const math::Vec3& corner : corners)
    {
        const math::Vec3 cornerView = view.view.TransformPoint(corner);
        minView.x = std::min(minView.x, cornerView.x);
        minView.y = std::min(minView.y, cornerView.y);
        minView.z = std::min(minView.z, cornerView.z);
        maxView.x = std::max(maxView.x, cornerView.x);
        maxView.y = std::max(maxView.y, cornerView.y);
        maxView.z = std::max(maxView.z, cornerView.z);
    }

    if (hasReceiverBounds)
    {
        std::array<math::Vec3, 8> casterCorners{};
        BuildAABBCorners(SanitizeBounds(casterBoundsWorld), casterCorners);
        for (const math::Vec3& corner : casterCorners)
        {
            const math::Vec3 casterView = view.view.TransformPoint(corner);
            minView.z = std::min(minView.z, casterView.z);
            maxView.z = std::max(maxView.z, casterView.z);
        }
    }

    const float extentX = std::max(0.5f, (maxView.x - minView.x) * 0.5f);
    const float extentY = std::max(0.5f, (maxView.y - minView.y) * 0.5f);
    const float centerX = (minView.x + maxView.x) * 0.5f;
    const float centerY = (minView.y + maxView.y) * 0.5f;

    constexpr float kXYMargin = 0.5f;
    constexpr float kZMargin = 2.0f;
    const uint32_t resolution = ViewResolution(outRequest);
    const float worldUnitsPerTexelX = ((extentX * 2.0f) + (kXYMargin * 2.0f)) / static_cast<float>(resolution);
    const float worldUnitsPerTexelY = ((extentY * 2.0f) + (kXYMargin * 2.0f)) / static_cast<float>(resolution);
    const float snappedCenterX = std::round(centerX / worldUnitsPerTexelX) * worldUnitsPerTexelX;
    const float snappedCenterY = std::round(centerY / worldUnitsPerTexelY) * worldUnitsPerTexelY;

    const float left = snappedCenterX - extentX - kXYMargin;
    const float right = snappedCenterX + extentX + kXYMargin;
    const float bottom = snappedCenterY - extentY - kXYMargin;
    const float top = snappedCenterY + extentY + kXYMargin;
    view.nearPlane = std::max(0.1f, -std::max(minView.z, maxView.z) - kZMargin);
    view.farPlane = std::max(view.nearPlane + 1.0f, -std::min(minView.z, maxView.z) + kZMargin);
    view.proj = math::Mat4::OrthoRH(left, right, bottom, top, view.nearPlane, view.farPlane);
    FinalizeView(view, resolution);
    outRequest.views.push_back(view);
}

void ShadowViewBuilder::BuildSpot(const LightComponent& light,
                                  const WorldTransformComponent& worldTransform,
                                  ShadowRequest& outRequest)
{
    const math::Vec3 position = TransformOrigin(worldTransform);
    const math::Vec3 direction = TransformForward(worldTransform);
    const math::Vec3 up = (std::fabs(direction.y) < 0.999f) ? math::Vec3::Up() : math::Vec3::Right();
    const float maxShadowDistance = std::max(outRequest.settings.maxDistance, 0.1f);

    ShadowView view{};
    view.view = math::Mat4::LookAtRH(position, position + direction, up);
    view.nearPlane = 0.1f;
    // farPlane richtet sich nach maxShadowDistance, NICHT nach light.range.
    // light.range steuert die Attenuation (Helligkeit), nicht die Schattenreichweite.
    // So können Schatten auch sichtbar bleiben, wenn das Spotlight weit entfernt ist.
    view.farPlane = std::max(1.0f, maxShadowDistance);
    const float fovRadians = std::max(light.spotOuterDeg * 2.0f * math::DEG_TO_RAD, 0.1f);
    view.proj = math::Mat4::PerspectiveFovRH(fovRadians, 1.0f, view.nearPlane, view.farPlane);
    FinalizeView(view, ViewResolution(outRequest));
    outRequest.views.push_back(view);
}

void ShadowViewBuilder::BuildPoint(const LightComponent& light,
                                   const WorldTransformComponent& worldTransform,
                                   ShadowRequest& outRequest)
{
    const math::Vec3 position = TransformOrigin(worldTransform);
    const float nearPlane = 0.1f;
    const float maxShadowDistance = std::max(outRequest.settings.maxDistance, 0.1f);
    // Konsistent mit BuildSpot: farPlane = maxDistance, nicht range-limitiert.
    const float farPlane = std::max(1.0f, maxShadowDistance);
    const uint32_t resolution = ViewResolution(outRequest);
    // The shader selects a cube face before applying the receiver's normal
    // offset. At a seam that offset can move both the numerator and the
    // denominator of x/w or y/w. Leave room for both and the 5x5 PCF taps.
    const float size = static_cast<float>(resolution);
    const float border = std::min(0.25f * size, 2.f * std::max(outRequest.settings.normalBias, 0.f) + 3.f);
    const float halfExtent = size / (size - 2.f * border);
    const math::Mat4 proj = math::Mat4::PerspectiveFovRH(2.f * std::atan(halfExtent), 1.0f, nearPlane, farPlane);

    static const std::array<math::Vec3, 6> kDirections = {
        math::Vec3{ 1.f,  0.f,  0.f},
        math::Vec3{-1.f,  0.f,  0.f},
        math::Vec3{ 0.f,  1.f,  0.f},
        math::Vec3{ 0.f, -1.f,  0.f},
        math::Vec3{ 0.f,  0.f,  1.f},
        math::Vec3{ 0.f,  0.f, -1.f},
    };
    static const std::array<math::Vec3, 6> kUpVectors = {
        math::Vec3{0.f, -1.f,  0.f},
        math::Vec3{0.f, -1.f,  0.f},
        math::Vec3{0.f,  0.f,  1.f},
        math::Vec3{0.f,  0.f, -1.f},
        math::Vec3{0.f, -1.f,  0.f},
        math::Vec3{0.f, -1.f,  0.f},
    };

    outRequest.views.reserve(6u);
    for (uint32_t faceIndex = 0u; faceIndex < 6u; ++faceIndex)
    {
        ShadowView view{};
        view.faceIndex = faceIndex;
        view.arrayLayer = faceIndex;
        view.nearPlane = nearPlane;
        view.farPlane = farPlane;
        view.view = math::Mat4::LookAtRH(position, position + kDirections[faceIndex], kUpVectors[faceIndex]);
        view.proj = proj;
        FinalizeView(view, resolution);
        outRequest.views.push_back(view);
    }
}

} // namespace engine::addons::shadow
