#include "addons/shadow/ShadowMaskChannels.hpp"
#include <algorithm>
#include <cmath>
#include <numeric>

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

float ShadowMaskScreenArea(float depth, float distance, float radius,
                           float projX, float projY, bool orthographic) noexcept
{
    if (radius <= 0.0f)
        return 0.0f;
    float scale = radius;
    if (!orthographic)
    {
        if (distance <= radius)
            return 1.0f;
        if (depth <= -radius)
            return 0.0f;   // behind the camera
        scale = radius / std::sqrt(distance * distance - radius * radius);
    }
    // Circle of this radius in clip space, relative to the 2 x 2 clip square.
    return std::min(0.78539816f * scale * projX * scale * projY, 1.0f);
}

namespace {

[[nodiscard]] bool Overlaps(const ShadowMaskChannelLight& a, const ShadowMaskChannelLight& b) noexcept
{
    if (a.directional || b.directional)
        return true;
    const float reach = a.radius + b.radius;
    return (a.center - b.center).LengthSq() < reach * reach;
}

// First free channel per light in the given order; false if a light got none.
bool AssignInOrder(std::span<const ShadowMaskChannelLight> lights, std::span<const size_t> order,
                   uint32_t channelCount, std::vector<int32_t>& channels)
{
    channels.assign(lights.size(), kShadowMaskNoChannel);
    std::vector<std::vector<size_t>> members(channelCount);
    bool complete = true;
    for (size_t i : order)
    {
        for (uint32_t c = 0u; c < channelCount && channels[i] == kShadowMaskNoChannel; ++c)
        {
            if (std::none_of(members[c].begin(), members[c].end(),
                             [&](size_t j) { return Overlaps(lights[i], lights[j]); }))
            {
                channels[i] = static_cast<int32_t>(c);
                members[c].push_back(i);
            }
        }
        complete = complete && channels[i] != kShadowMaskNoChannel;
    }
    return complete;
}

} // namespace

std::vector<int32_t> AssignShadowMaskChannels(std::span<const ShadowMaskChannelLight> lights, uint32_t channelCount)
{
    std::vector<size_t> order(lights.size());
    std::iota(order.begin(), order.end(), size_t(0));
    std::vector<int32_t> channels;
    if (!AssignInOrder(lights, order, channelCount, channels))
    {
        std::stable_sort(order.begin(), order.end(),
                         [&](size_t a, size_t b) { return lights[a].priority > lights[b].priority; });
        (void)AssignInOrder(lights, order, channelCount, channels);
    }
    return channels;
}

ShadowMaskChannelKeys DescribeSoftShadowLights(std::span<ShadowMaskSoftLight> lights, uint64_t world) noexcept
{
    ShadowMaskChannelKeys keys{};
    for (ShadowMaskSoftLight& light : lights)
    {
        if (light.channel < 0 || light.channel >= static_cast<int32_t>(kShadowMaskChannelCount))
            continue;
        const auto c = static_cast<size_t>(light.channel);
        // By rank, not by place in the list: the same lights keep their numbers,
        // which the history remembers per pixel, whatever order they come in.
        light.number = static_cast<uint32_t>(std::count_if(lights.begin(), lights.end(),
            [&](const ShadowMaskSoftLight& other) { return other.channel == light.channel && other.entity < light.entity; }))
            % kShadowMaskLightNumbers;
        uint64_t h = (world << 32u) ^ light.entity ^ 0x9E3779B97F4A7C15ull;
        h = (h ^ (h >> 30u)) * 0xBF58476D1CE4E5B9ull;
        h = (h ^ (h >> 27u)) * 0x94D049BB133111EBull;
        keys[c] += (h ^ (h >> 31u)) | 1ull;
    }
    return keys;
}

} // namespace engine::addons::shadow
