#include "addons/shadow/ShadowMaskChannels.hpp"
#include <algorithm>
#include <cmath>

namespace engine::addons::shadow {

ShadowMaskChannelLight SpotShadowMaskBounds(const math::Vec3& apex, const math::Vec3& direction,
                                            float range, float outerHalfAngleRad) noexcept
{
    // The cone ends in a cap of the range sphere. Wide cones: the circle of
    // the cap's rim; narrow ones: the sphere through apex and rim, centred on
    // the axis (both hold the whole cap).
    const float angle = std::clamp(outerHalfAngleRad, 0.0f, 1.5707963f);
    const float cosAngle = std::cos(angle);
    ShadowMaskChannelLight light{};
    if (angle > 0.78539816f)
    {
        light.center = apex + direction * (range * cosAngle);
        light.radius = range * std::sin(angle);
    }
    else
    {
        light.radius = range / (2.0f * std::max(cosAngle, 1e-4f));
        light.center = apex + direction * light.radius;
    }
    return light;
}

std::vector<int32_t> AssignShadowMaskChannels(std::span<const ShadowMaskChannelLight> lights, uint32_t channelCount)
{
    std::vector<int32_t> channels(lights.size(), kShadowMaskNoChannel);
    std::vector<std::vector<size_t>> members(channelCount);
    const auto overlaps = [&](const ShadowMaskChannelLight& a, const ShadowMaskChannelLight& b)
    {
        if (a.directional || b.directional)
            return true;
        const float reach = a.radius + b.radius;
        return (a.center - b.center).LengthSq() < reach * reach;
    };
    for (size_t i = 0u; i < lights.size(); ++i)
    {
        for (uint32_t c = 0u; c < channelCount; ++c)
        {
            const bool free = std::none_of(members[c].begin(), members[c].end(),
                                           [&](size_t j) { return overlaps(lights[i], lights[j]); });
            if (free)
            {
                channels[i] = static_cast<int32_t>(c);
                members[c].push_back(i);
                break;
            }
        }
    }
    return channels;
}

} // namespace engine::addons::shadow
