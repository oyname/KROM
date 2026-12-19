#pragma once
#include "core/Math.hpp"
#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace engine::addons::shadow {

// Channels of the shadow mask (RGBA8): the visibility of one light per channel
// and pixel. Lights whose reach does not overlap share a channel, as Unreal's
// forward shadow map channels do, so the limit is four shadowed lights at one
// place, not four in the frame.
inline constexpr uint32_t kShadowMaskChannelCount = 4u;
inline constexpr int32_t  kShadowMaskNoChannel = -1;

// The space a light reaches: everything for a directional light, else a sphere
// that holds its range (point) or its cone (spot).
struct ShadowMaskChannelLight
{
    bool       directional = false;
    math::Vec3 center{};
    float      radius = 0.0f;
    // Only used when not every light gets a channel: the lights that gain most
    // from the mask go first (screen area times cost of the shadow).
    float      priority = 0.0f;
};

// Share of the screen a light's sphere covers (0..1), 1 with the camera inside.
// depth: distance of the centre along the view axis, distance: straight line;
// projX/projY: projection scale; orthographic: no perspective division.
[[nodiscard]] float ShadowMaskScreenArea(float depth, float distance, float radius,
                                         float projX, float projY, bool orthographic) noexcept;

// Bounding sphere of a spot light's cone: apex, unit direction, length and
// half angle of the outer cone.
[[nodiscard]] ShadowMaskChannelLight SpotShadowMaskBounds(const math::Vec3& apex, const math::Vec3& direction,
                                                          float range, float outerHalfAngleRad) noexcept;

// One channel per light, in the given order (the more important lights first):
// the lowest channel none of whose lights overlaps it; a directional light
// needs a channel of its own. If some light finds none, the channels are given
// out again by priority (equal ones keep their order); a light that still finds
// none gets kShadowMaskNoChannel and the opaque pass shades it itself.
[[nodiscard]] std::vector<int32_t> AssignShadowMaskChannels(std::span<const ShadowMaskChannelLight> lights,
                                                            uint32_t channelCount = kShadowMaskChannelCount);

// Which soft ray-traced lights each channel holds (0 = none), for the denoiser's
// history: another key, other lights.
using ShadowMaskChannelKeys = std::array<uint64_t, kShadowMaskChannelCount>;
// Numbers of the lights within a channel (shadow_penumbra_code.hlsl).
inline constexpr uint32_t kShadowMaskLightNumbers = 8u;

struct ShadowMaskSoftLight
{
    int32_t  channel = kShadowMaskNoChannel;
    uint32_t entity = 0u;
    // Out: tells this light from the others of its channel; the same as long
    // as the channel's key is. More than kShadowMaskLightNumbers repeat.
    uint32_t number = 0u;
};
// Numbers the lights and returns the keys, which do not depend on their order.
[[nodiscard]] ShadowMaskChannelKeys DescribeSoftShadowLights(std::span<ShadowMaskSoftLight> lights,
                                                             uint64_t world) noexcept;

} // namespace engine::addons::shadow
