#pragma once

#include "addons/particles/ParticleTypes.hpp"
#include <algorithm>

namespace engine::particles {

struct ParticleFrameRange
{
    uint32_t first = 0u, last = 0u;
    [[nodiscard]] uint64_t Count() const noexcept
    {
        return uint64_t(std::max(first, last)) - std::min(first, last) + 1u;
    }
};

[[nodiscard]] inline ParticleFrameRange ResolveParticleFrameRange(uint32_t first, uint32_t last, uint32_t frameCount) noexcept
{
    const uint32_t max = std::max(frameCount, 1u) - 1u;
    return {std::min(first, max), std::min(last, max)};
}

// A frame and how far the animation is on its way to the next one.
struct ParticleFramePosition
{
    uint32_t frame = 0u, next = 0u;
    float    blend = 0.f;   // 0 = frame .. 1 = next
};

[[nodiscard]] inline ParticleFramePosition ResolveParticleFramePosition(ParticleFrameAnimation mode, uint32_t first, uint32_t last,
    double fps, bool loop, double time, double length, uint32_t frameCount, uint32_t randomOffset = 0u) noexcept
{
    const auto range = ResolveParticleFrameRange(first, last, frameCount);
    if (std::isnan(time)) return {range.first, range.first, 0.f};
    const uint64_t count = range.Count();
    double step = 0., blend = 0.;
    bool wraps = false;
    switch (mode)
    {
    case ParticleFrameAnimation::OverLifetime:
    {
        const double progress = length > 0. ? std::clamp(time / length, 0., 1.) : 1.;
        step = std::min(std::floor(progress * count), double(count - 1u));
        blend = std::min(progress * count - step, 1.);
        break;
    }
    case ParticleFrameAnimation::Rate:
        if (std::isfinite(fps) && fps > 0. && std::isfinite(time))
        {
            const double position = std::max(time, 0.) * fps;
            const double elapsed = std::floor(position);
            if (std::isfinite(elapsed))
            {
                step = loop ? std::fmod(elapsed, double(count)) : std::min(elapsed, double(count - 1u));
                blend = position - elapsed;
                wraps = loop;
            }
        }
        break;
    case ParticleFrameAnimation::Random:
        step = double(randomOffset % count);
        break;
    case ParticleFrameAnimation::Fixed: break;
    }
    const auto offset = static_cast<uint32_t>(step);
    const uint32_t following = offset + 1u < count ? offset + 1u : wraps ? 0u : offset;
    const auto at = [&](uint32_t value) { return range.first <= range.last ? range.first + value : range.first - value; };
    return {at(offset), at(following), following == offset ? 0.f : static_cast<float>(blend)};
}

// Shared by the simulation, script-driven progress, and the Inspector preview.
[[nodiscard]] inline uint32_t ResolveParticleFrame(ParticleFrameAnimation mode, uint32_t first, uint32_t last,
    double fps, bool loop, double time, double length, uint32_t frameCount, uint32_t randomOffset = 0u) noexcept
{
    return ResolveParticleFramePosition(mode, first, last, fps, loop, time, length, frameCount, randomOffset).frame;
}

} // namespace engine::particles
