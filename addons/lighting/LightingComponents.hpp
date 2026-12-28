#pragma once

#include "addons/lighting/ShadowTypes.hpp"
#include "core/Math.hpp"
#include "ecs/ComponentMeta.hpp"
#include <algorithm>
#include <cstdint>

namespace engine {

enum class LightType : uint8_t { Directional = 0, Point = 1, Spot = 2, Area = 3 };

enum class AreaBeam : uint8_t { Open, Rectangle, Doors };

struct LightComponent
{
    LightType      type           = LightType::Point;
    math::Vec3     color          { 1.f, 1.f, 1.f };
    float          intensity      = 1.f;
    float          range          = 10.f;
    float          spotInnerDeg   = 15.f;
    float          spotOuterDeg   = 30.f;
    bool           castShadows    = false;
    uint32_t       layerMask      = 0xFFFFFFFFu;
    ShadowSettings shadowSettings;
    float          areaWidth      = 1.f;
    float          areaHeight     = 1.f;
    AreaBeam       areaBeam       = AreaBeam::Rectangle;
    float          doorAngleDeg   = 88.f;
    float          doorLength     = 0.2f;
    float          areaShadowScale = 0.1f; // fraction of each edge sampled for ray shadows
    float          areaFeather    = 0.18f; // relative to each half extent
};

// Shared by the desktop and web light buffers. Negative means open, [0,1]
// controls rectangular feather. Door angles in tenths of degrees and lengths
// in millimetres fit exactly into one float's 24 significant bits.
inline float PackAreaBeam(const LightComponent& light) noexcept
{
    if (light.areaBeam == AreaBeam::Rectangle)
        return std::clamp(light.areaFeather, 0.f, 1.f);
    if (light.areaBeam == AreaBeam::Open || light.doorAngleDeg >= 88.f || light.doorLength <= 0.f)
        return -1.f;
    const auto angle = static_cast<uint32_t>(std::clamp(light.doorAngleDeg, 0.f, 88.f) * 10.f + 0.5f);
    const auto length = static_cast<uint32_t>(std::clamp(light.doorLength, 0.f, 16.f) * 1000.f + 0.5f);
    return static_cast<float>(((angle + 1u) << 14u) | length);
}

inline void RegisterLightingComponents(ecs::ComponentMetaRegistry& registry)
{
    using namespace ecs;
    RegisterComponent<LightComponent>(registry, "LightComponent");
}

} // namespace engine
