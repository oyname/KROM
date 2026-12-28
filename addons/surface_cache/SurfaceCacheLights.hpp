#pragma once
// Lighting state belongs to a world grid. Compare exactly the light prefix read
// by the cache, before filtering zero emitters (they still occupy a GPU slot).
#include "addons/lighting/LightingFrameData.hpp"
#include <algorithm>
#include <array>
#include <cmath>

namespace engine::renderer::addons::surface_cache {

struct CacheLights
{
    using Light = engine::addons::lighting::ExtractedLight;
    using Type = engine::addons::lighting::ExtractedLightType;
    std::array<Light, engine::addons::lighting::kMaxLightsPerFrame> entries{};
    size_t count = 0;

    static CacheLights Capture(const engine::addons::lighting::LightingFrameData* frame)
    {
        CacheLights out;
        if (frame)
            for (size_t i = 0; i < std::min(frame->lights.size(), out.entries.size()); ++i)
            {
                const auto& l = frame->lights[i];
                if (l.intensity > 0.f && std::max({ l.color.x, l.color.y, l.color.z }) > 0.f)
                    out.entries[out.count++] = l;
            }
        return out;
    }

    const Light* Find(EntityID id) const
    {
        for (size_t i = 0; i < count; ++i)
            if (entries[i].entity.value == id.value)
                return &entries[i];
        return nullptr;
    }
};

struct CacheLightChange
{
    // One enclosing sphere per endpoint keeps teleports local. A spotlight's
    // range sphere conservatively covers all cone directions. Negative = sun.
    struct Bounds
    {
        float xyzr[4]{};
        void Include(const CacheLights::Light& l)
        {
            if (l.type == CacheLights::Type::Directional || xyzr[3] < 0.f)
            {
                xyzr[3] = -1.f;
                return;
            }
            const auto& p = l.positionWorld;
            const float r = std::max(l.range, 0.001f);
            if (xyzr[3] == 0.f)
            {
                xyzr[0] = p.x; xyzr[1] = p.y; xyzr[2] = p.z;
                xyzr[3] = r;
                return;
            }
            const float x = p.x - xyzr[0], y = p.y - xyzr[1], z = p.z - xyzr[2];
            xyzr[3] = std::max(xyzr[3], r + std::sqrt(x*x + y*y + z*z));
        }
    };
    Bounds oldArea, newArea;
    enum Mode : uint32_t { None, Gradual, Abrupt, Unlit };
    Mode mode = None;

    // Compare physical quantities, not bit patterns. A one-step adjustment
    // of either door control must keep the temporal history.
    static float BeamDeltaSquared(float a, float b)
    {
        if (a == b) return 0.f;
        if ((a < 0.f) != (b < 0.f) || (a > 1.f) != (b > 1.f)) return 1.f;
        if (a <= 1.f) return (a-b)*(a-b);
        const int x = static_cast<int>(a), y = static_cast<int>(b);
        const float angle = float((x >> 14) - (y >> 14)) * 0.00174532925f;
        const float length = float((x & 16383) - (y & 16383)) * 0.001f;
        return angle*angle + length*length;
    }

    static CacheLightChange Compare(const CacheLights& before, const CacheLights& now)
    {
        using Type = CacheLights::Type;
        CacheLightChange d;
        const auto delta2 = [](const math::Vec3& a, const math::Vec3& b) {
            const float x = a.x-b.x, y = a.y-b.y, z = a.z-b.z;
            return x*x + y*y + z*z;
        };
        for (size_t i = 0; i < before.count; ++i)
        {
            const auto& a = before.entries[i];
            const auto* b = now.Find(a.entity);
            if (!b || a.type != b->type)
                d.mode = Abrupt;
            else
            {
                const bool local = a.type != Type::Directional;
                const bool spot = a.type == Type::Spot;
                const float move = local ? delta2(a.positionWorld, b->positionWorld) : 0.f;
                const float shape = a.type == Type::Area
                    ? delta2(a.areaHalfX, b->areaHalfX) + delta2(a.areaHalfY, b->areaHalfY)
                    + BeamDeltaSquared(a.packedBeam, b->packedBeam) : 0.f;
                const float turn = a.type == Type::Point ? 0.f : delta2(a.directionWorld, b->directionWorld) + shape;
                const float tint = delta2(a.color, b->color);
                const float range = local ? std::abs(a.range - b->range) : 0.f;
                const float cone = spot ? std::max(std::abs(a.spotInner - b->spotInner), std::abs(a.spotOuter - b->spotOuter)) : 0.f;
                const float power = std::abs(a.intensity - b->intensity);
                if (move == 0.f && turn == 0.f && tint == 0.f && range == 0.f && cone == 0.f && power == 0.f)
                    continue;
                // Slow motion (including a day/night cycle) only limits history.
                const float step = 0.25f * std::max(a.range, b->range);
                const bool jump = power >= 0.25f * std::max(a.intensity, b->intensity) ||
                    move > step*step || range > step || turn > 0.0625f || tint > 0.0625f || cone > 0.25f;
                d.mode = std::max(d.mode, jump ? Abrupt : Gradual);
            }
            d.oldArea.Include(a);
            if (b)
                d.newArea.Include(*b);
        }
        for (size_t i = 0; i < now.count; ++i)
            if (!before.Find(now.entries[i].entity))
            {
                d.newArea.Include(now.entries[i]);
                d.mode = Abrupt;
            }
        if (before.count && !now.count)
            d.mode = Unlit;
        return d;
    }
};

} // namespace engine::renderer::addons::surface_cache
