#pragma once
// =============================================================================
// KROM Engine - animation/RootMotion.hpp
// Root motion of skeletal clips: the motion of one bone (RootMotionSettings of
// the clip) is taken out of the pose and moves the animated object instead.
//
// Spaces: the root bone's pose lives in its parent's space (for a skeleton root
// the skin's space). RootMotionSpace maps that space into the animator object's
// local space, where the parts are split along `up` (world up seen from the
// animator; local Y for an upright object): horizontal, vertical and yaw
// (rotation about up). A rig turned upright on its mesh object (Z-up models)
// therefore splits the same way as an upright one.
//
// A delta over a time step is expressed in the object's heading at the start of
// the step, so applying it as  position += rotation * delta.position,
// rotation = rotation * delta.rotation  follows turns in the clip. Steps across
// the loop point are split at the clip end, so a looping walk never jumps back.
// =============================================================================
#include "animation/AnimationEvaluator.hpp"
#include "animation/AnimationSampler.hpp"
#include "assets/AnimationClip.hpp"
#include "assets/SkeletonAsset.hpp"
#include "core/Math.hpp"

#include <cmath>
#include <cstdint>
#include <string>

namespace engine::animation {

struct RootMotionDelta
{
    math::Vec3 position = math::Vec3::Zero();
    math::Quat rotation = math::Quat::Identity();

    // this, then `next` (next is expressed in the heading after this).
    [[nodiscard]] RootMotionDelta Then(const RootMotionDelta& next) const noexcept
    {
        return {position + rotation.Rotate(next.position), (rotation * next.rotation).Normalized()};
    }
    [[nodiscard]] RootMotionDelta Inverse() const noexcept
    {
        const math::Quat inv = rotation.Conjugate();
        return {inv.Rotate(position) * -1.f, inv};
    }
};

// Weighted mix of two deltas (cross-fades): weight 0 = a, 1 = b.
[[nodiscard]] inline RootMotionDelta BlendRootMotion(const RootMotionDelta& a, const RootMotionDelta& b, float weight) noexcept
{
    return {math::Vec3::Lerp(a.position, b.position, weight), math::Quat::Slerp(a.rotation, b.rotation, weight).Normalized()};
}

// Bone parent space -> animator space.
struct RootMotionSpace
{
    math::Mat4 matrix  = math::Mat4::Identity();
    math::Mat4 inverse = math::Mat4::Identity();
    math::Quat rotation = math::Quat::Identity();
    math::Vec3 up{0.f, 1.f, 0.f};   // unit, animator space
};

// Rotation part of q about `up` (swing-twist); identity when q has none.
[[nodiscard]] inline math::Quat YawOf(const math::Quat& q, const math::Vec3& up = {0.f, 1.f, 0.f}) noexcept
{
    const float d = q.x * up.x + q.y * up.y + q.z * up.z;
    const float len = std::sqrt(d * d + q.w * q.w);
    if (len < 1e-6f)
        return math::Quat::Identity();
    return {up.x * d / len, up.y * d / len, up.z * d / len, q.w / len};
}

// Vertical part of v along `up`.
[[nodiscard]] inline math::Vec3 VerticalPart(const math::Vec3& v, const math::Vec3& up) noexcept
{
    return up * math::Vec3::Dot(v, up);
}

// Bone index for the settings: the named bone, else the first skeleton root that
// has a translation channel in the clip, else the first root. -1 when none.
[[nodiscard]] inline int32_t FindRootMotionBone(const assets::AnimationClip& clip, const assets::SkeletonAsset& skeleton)
{
    const std::string& name = clip.rootMotion.bone;
    if (!name.empty())
    {
        for (size_t i = 0; i < skeleton.bones.size(); ++i)
            if (skeleton.bones[i].name == name)
                return static_cast<int32_t>(i);
        return -1;
    }
    int32_t firstRoot = -1;
    for (size_t i = 0; i < skeleton.bones.size(); ++i)
    {
        if (skeleton.bones[i].parentIndex >= 0)
            continue;
        if (firstRoot < 0)
            firstRoot = static_cast<int32_t>(i);
        for (const assets::AnimationChannel& ch : clip.channels)
            if (ch.targetIndex == static_cast<int32_t>(i) && ch.property == assets::AnimationTargetProperty::Translation)
                return static_cast<int32_t>(i);
    }
    return firstRoot;
}

// Local pose of one bone at clip time t (channels missing: identity, as the sampler).
[[nodiscard]] inline BonePose SampleBonePose(const assets::AnimationClip& clip, int32_t bone, float t) noexcept
{
    BonePose pose;
    for (const assets::AnimationChannel& ch : clip.channels)
        if (ch.targetIndex == bone)
            (void)EvaluateChannel(ch, t, pose.position, pose.rotation, pose.scale);
    return pose;
}

// The root bone's parent chain (sampled at clip start) followed by `skinToAnimator`.
[[nodiscard]] inline RootMotionSpace MakeRootMotionSpace(const assets::AnimationClip& clip, const assets::SkeletonAsset& skeleton,
                                                         int32_t bone, const math::Mat4& skinToAnimator,
                                                         const math::Quat& skinToAnimatorRotation,
                                                         const math::Vec3& up = {0.f, 1.f, 0.f})
{
    math::Mat4 parent = math::Mat4::Identity();
    math::Quat parentRotation = math::Quat::Identity();
    int32_t p = bone >= 0 && static_cast<size_t>(bone) < skeleton.bones.size() ? skeleton.bones[static_cast<size_t>(bone)].parentIndex : -1;
    for (uint32_t depth = 0; p >= 0 && static_cast<size_t>(p) < skeleton.bones.size() && depth < 256u; ++depth)
    {
        const BonePose pose = SampleBonePose(clip, p, 0.f);
        parent = math::Mat4::TRS(pose.position, pose.rotation, pose.scale) * parent;
        parentRotation = pose.rotation * parentRotation;
        p = skeleton.bones[static_cast<size_t>(p)].parentIndex;
    }
    RootMotionSpace space;
    space.matrix = skinToAnimator * parent;
    space.inverse = space.matrix.Inverse();
    space.rotation = (skinToAnimatorRotation * parentRotation).Normalized();
    const math::Vec3 unitUp = up.Normalized();
    if (unitUp.LengthSq() > 0.5f)
        space.up = unitUp;
    return space;
}

// Delta of the root bone between two clip times inside one pass (a, b in [0, duration]).
[[nodiscard]] inline RootMotionDelta RootMotionBetween(const assets::AnimationClip& clip, int32_t bone,
                                                       const RootMotionSpace& space, float a, float b) noexcept
{
    const assets::RootMotionSettings& s = clip.rootMotion;
    const BonePose pa = SampleBonePose(clip, bone, a);
    const BonePose pb = SampleBonePose(clip, bone, b);
    const math::Quat headingA = s.yaw ? YawOf(space.rotation * pa.rotation, space.up) : math::Quat::Identity();
    const math::Quat headingB = s.yaw ? YawOf(space.rotation * pb.rotation, space.up) : math::Quat::Identity();
    const math::Vec3 full = space.matrix.TransformPoint(pb.position) - space.matrix.TransformPoint(pa.position);
    const math::Vec3 vertical = VerticalPart(full, space.up);
    math::Vec3 move{};
    if (s.horizontal) move += full - vertical;
    if (s.vertical)   move += vertical;
    // The pose keeps the heading of the clip start, the object carries every turn
    // since: express the move relative to that turn.
    const math::Quat headingStart = s.yaw ? YawOf(space.rotation * SampleBonePose(clip, bone, 0.f).rotation, space.up)
                                          : math::Quat::Identity();
    RootMotionDelta delta;
    delta.position = (headingStart * headingA.Conjugate()).Rotate(move);
    delta.rotation = (headingA.Conjugate() * headingB).Normalized();
    return delta;
}

// Delta over the unwrapped clip times from -> to (seconds; to < from plays
// backwards). A looping clip is split at its end; a clip that does not loop
// holds at its ends.
[[nodiscard]] inline RootMotionDelta ComputeRootMotion(const assets::AnimationClip& clip, int32_t bone,
                                                       const RootMotionSpace& space, float duration, bool looping,
                                                       float from, float to) noexcept
{
    if (bone < 0 || !(duration > 0.f) || !std::isfinite(from) || !std::isfinite(to) || from == to)
        return {};
    if (to < from)
        return ComputeRootMotion(clip, bone, space, duration, looping, to, from).Inverse();
    if (!looping)
    {
        const float a = from < 0.f ? 0.f : (from > duration ? duration : from);
        const float b = to < 0.f ? 0.f : (to > duration ? duration : to);
        return a < b ? RootMotionBetween(clip, bone, space, a, b) : RootMotionDelta{};
    }
    RootMotionDelta total;
    float pass = std::floor(from / duration);
    float local = from - pass * duration;
    float remaining = to - from;
    RootMotionDelta whole;
    bool wholeKnown = false;
    for (uint32_t guard = 0; remaining > 0.f && guard < 4096u; ++guard)
    {
        if (local <= 0.f && remaining >= duration)
        {
            // A full pass: the same delta every time.
            if (!wholeKnown)
            {
                whole = RootMotionBetween(clip, bone, space, 0.f, duration);
                wholeKnown = true;
            }
            total = total.Then(whole);
            remaining -= duration;
            continue;
        }
        const float end = local + remaining < duration ? local + remaining : duration;
        total = total.Then(RootMotionBetween(clip, bone, space, local, end));
        remaining -= end - local;
        local = 0.f;
    }
    return total;
}

// Takes the extracted parts out of a sampled local pose of the root bone: they
// stay at their values at clip start.
inline void RemoveRootMotion(const assets::AnimationClip& clip, int32_t bone, const RootMotionSpace& space, BonePose& pose) noexcept
{
    const assets::RootMotionSettings& s = clip.rootMotion;
    const BonePose start = SampleBonePose(clip, bone, 0.f);
    if (s.horizontal || s.vertical)
    {
        math::Vec3 p = space.matrix.TransformPoint(pose.position);
        const math::Vec3 offset = p - space.matrix.TransformPoint(start.position);
        const math::Vec3 vertical = VerticalPart(offset, space.up);
        if (s.horizontal) p -= offset - vertical;
        if (s.vertical)   p -= vertical;
        pose.position = space.inverse.TransformPoint(p);
    }
    if (s.yaw)
    {
        const math::Quat r = space.rotation * pose.rotation;
        const math::Quat turn = YawOf(r, space.up) * YawOf(space.rotation * start.rotation, space.up).Conjugate();
        pose.rotation = (space.rotation.Conjugate() * turn.Conjugate() * r).Normalized();
    }
}

} // namespace engine::animation
