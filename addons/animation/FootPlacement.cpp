// =============================================================================
// KROM Engine - addons/animation/FootPlacement.cpp
// =============================================================================
#include "addons/animation/FootPlacement.hpp"

#include "addons/animation/AnimationRetarget.hpp"

#include <algorithm>
#include <cmath>

namespace engine {

void WriteFootPlacementFields(serialization::JsonWriter& w, const FootPlacementComponent& c)
{
    w.WriteString("pelvisBone", c.pelvisBone);
    w.BeginArray("feet");
    for (const FootPlacementComponent::Foot& foot : c.feet)
    {
        w.BeginObject();
        w.WriteString("bone", foot.bone);
        w.WriteString("midBone", foot.midBone);
        w.WriteString("rootBone", foot.rootBone);
        w.EndObject();
    }
    w.EndArray();
    w.WriteFloat("traceUp", c.traceUp);
    w.WriteFloat("traceDown", c.traceDown);
    w.WriteFloat("maxPelvisOffset", c.maxPelvisOffset);
    w.WriteFloat("maxFootTilt", c.maxFootTilt);
    w.WriteFloat("footSpeed", c.footSpeed);
    w.WriteFloat("pelvisSpeed", c.pelvisSpeed);
    w.WriteFloat("weight", c.weight);
    w.WriteString("weightParameter", c.weightParameter);
}

FootPlacementComponent ReadFootPlacementFields(const serialization::JsonValue& v)
{
    FootPlacementComponent c{};
    const auto readString = [](const serialization::JsonValue& from, const char* key, std::string& out) {
        if (const auto* value = from.Get(key); value && value->IsString())
            out = value->AsString();
    };
    const auto readFloat = [&v](const char* key, float& out) {
        if (const auto* value = v.Get(key); value && value->IsNumber())
            out = value->AsFloat();
    };
    readString(v, "pelvisBone", c.pelvisBone);
    if (const auto* list = v.Get("feet"); list && list->IsArray())
        for (const serialization::JsonValue& item : list->arrayVal)
        {
            if (!item.IsObject())
                continue;
            FootPlacementComponent::Foot foot;
            readString(item, "bone", foot.bone);
            readString(item, "midBone", foot.midBone);
            readString(item, "rootBone", foot.rootBone);
            c.feet.push_back(std::move(foot));
        }
    readFloat("traceUp", c.traceUp);
    readFloat("traceDown", c.traceDown);
    readFloat("maxPelvisOffset", c.maxPelvisOffset);
    readFloat("maxFootTilt", c.maxFootTilt);
    readFloat("footSpeed", c.footSpeed);
    readFloat("pelvisSpeed", c.pelvisSpeed);
    readFloat("weight", c.weight);
    readString(v, "weightParameter", c.weightParameter);

    c.traceUp = std::max(c.traceUp, 0.f);
    c.traceDown = std::max(c.traceDown, 0.f);
    c.maxPelvisOffset = std::max(c.maxPelvisOffset, 0.f);
    c.maxFootTilt = std::clamp(c.maxFootTilt, 0.f, 90.f);
    c.footSpeed = std::max(c.footSpeed, 0.f);
    c.pelvisSpeed = std::max(c.pelvisSpeed, 0.f);
    c.weight = std::clamp(c.weight, 0.f, 1.f);
    return c;
}

namespace addons::animation {
namespace {

using engine::animation::BonePose;
using math::Mat4;
using math::Quat;
using math::Vec3;

// Seconds the placement takes to fade out once the figure leaves the ground,
// and to fade back in after landing.
constexpr float kAirFadeSeconds = 0.2f;

struct Leg
{
    size_t  foot = 0;          // index into component.feet
    int32_t tipBone = -1;
    int32_t midBone = -1;
    int32_t rootBone = -1;
    Vec3    animated = Vec3::Zero();           // foot bone in the animated pose, skeleton space
    Quat    animatedRotation = Quat::Identity();
};

int32_t BoneByName(const assets::SkeletonAsset& skeleton, const std::string& name, size_t boneCount) noexcept
{
    if (name.empty())
        return -1;
    for (size_t b = 0; b < boneCount; ++b)
        if (skeleton.bones[b].name == name)
            return static_cast<int32_t>(b);
    return -1;
}

// Matrix and rotation of a bone in skeleton space.
void BoneInSkeleton(const assets::SkeletonAsset& skeleton, const std::vector<BonePose>& pose, int32_t bone,
                    std::vector<int32_t>& path, Mat4& matrix, Quat& rotation)
{
    const size_t boneCount = std::min(skeleton.bones.size(), pose.size());
    path.clear();
    for (int32_t b = bone; b >= 0 && static_cast<size_t>(b) < boneCount && path.size() <= boneCount;
         b = skeleton.bones[static_cast<size_t>(b)].parentIndex)
        path.push_back(b);
    matrix = Mat4::Identity();
    rotation = Quat::Identity();
    for (auto it = path.rbegin(); it != path.rend(); ++it)
    {
        const BonePose& p = pose[static_cast<size_t>(*it)];
        matrix = matrix * Mat4::TRS(p.position, p.rotation, p.scale);
        rotation = (rotation * p.rotation).Normalized();
    }
}

// How far a smoothed value goes towards its target this frame.
float FollowShare(float speed, float dt) noexcept
{
    return speed <= 0.f ? 1.f : 1.f - std::exp(-speed * std::max(dt, 0.f));
}

void DropState(FootPlacementComponent& component) noexcept
{
    for (FootPlacementComponent::Foot& foot : component.feet)
    {
        foot.hasState = false;
        foot.offset = 0.f;
        foot.normal = {0.f, 1.f, 0.f};
    }
    component.hasPelvisState = false;
    component.pelvisOffset = 0.f;
}

} // namespace

bool SolveFootPlacement(const assets::SkeletonAsset& skeleton, std::vector<BonePose>& pose,
                        FootPlacementComponent& component, const FootPlacementFrame& frame,
                        const IFootGroundQuery& ground, TwoBoneIkScratch& scratch)
{
    component.solved = false;
    for (FootPlacementComponent::Foot& foot : component.feet)
    {
        foot.traced = false;
        foot.hit = false;
        foot.reached = false;
    }

    // In the air the placement fades out, back on the ground it fades in again.
    const float dt = std::max(frame.dt, 0.f);
    const float fade = dt / kAirFadeSeconds;
    component.groundedBlend = ground.IsAirborne(frame.figure) ? std::max(0.f, component.groundedBlend - fade)
                                                              : std::min(1.f, component.groundedBlend + fade);
    const float weight = std::clamp(frame.weight, 0.f, 1.f) * component.groundedBlend;
    component.appliedWeight = weight;
    const size_t boneCount = std::min(skeleton.bones.size(), pose.size());
    const int32_t pelvisBone = BoneByName(skeleton, component.pelvisBone, boneCount);
    if (weight <= 0.f || pelvisBone < 0)
    {
        DropState(component);
        return false;
    }

    const Vec3 up{0.f, 1.f, 0.f};
    const Vec3 down{0.f, -1.f, 0.f};
    const Mat4 worldToSkeleton = frame.skeletonWorld.Inverse();

    // 1) Per foot: where it is in the animated pose and what the ground is like under it.
    static thread_local std::vector<Leg> legs;
    legs.clear();
    const float footShare = FollowShare(component.footSpeed, dt);
    for (size_t i = 0; i < component.feet.size(); ++i)
    {
        FootPlacementComponent::Foot& foot = component.feet[i];
        Leg leg;
        leg.foot = i;
        leg.tipBone = BoneByName(skeleton, foot.bone, boneCount);
        if (leg.tipBone < 0 ||
            !ResolveTwoBoneIkChain(skeleton, leg.tipBone, foot.midBone, foot.rootBone, leg.midBone, leg.rootBone))
        {
            foot.hasState = false;
            continue;
        }
        Mat4 footMatrix;
        BoneInSkeleton(skeleton, pose, leg.tipBone, scratch.path, footMatrix, leg.animatedRotation);
        leg.animated = footMatrix.TransformPoint(Vec3::Zero());
        foot.animatedWorld = frame.skeletonWorld.TransformPoint(leg.animated);

        foot.rayStart = foot.animatedWorld + up * component.traceUp;
        const float reach = component.traceUp + component.traceDown;
        foot.rayEnd = foot.rayStart + down * reach;
        FootGroundHit hit;
        foot.hit = reach > 0.f && ground.Raycast(frame.figure, foot.rayStart, down, reach, hit);
        // Without ground the foot stays at the animated pose.
        float targetOffset = 0.f;
        Vec3 targetNormal = up;
        if (foot.hit)
        {
            foot.hitPoint = hit.position;
            // The foot keeps its animated height above the ground: it moves by how
            // much higher or lower the ground is here than under the figure.
            targetOffset = hit.position.y - frame.figureOrigin.y;
            if (hit.normal.y > 1e-3f)
                targetNormal = hit.normal.Normalized();
        }
        foot.groundOffset = targetOffset;
        if (!foot.hasState)
        {
            foot.offset = targetOffset;
            foot.normal = targetNormal;
            foot.hasState = true;
        }
        else
        {
            foot.offset += (targetOffset - foot.offset) * footShare;
            const Vec3 blended = foot.normal + (targetNormal - foot.normal) * footShare;
            foot.normal = blended.LengthSq() > 1e-8f ? blended.Normalized() : targetNormal;
        }
        foot.traced = true;
        legs.push_back(leg);
    }
    if (legs.empty())
    {
        component.hasPelvisState = false;
        component.pelvisOffset = 0.f;
        return false;
    }

    // 2) Pelvis: follows the lowest foot so that it reaches the ground; the leg
    // on the higher ground bends.
    float lowest = component.feet[legs.front().foot].offset;
    for (const Leg& leg : legs)
        lowest = std::min(lowest, component.feet[leg.foot].offset);
    const float pelvisTarget = std::clamp(lowest, -component.maxPelvisOffset, component.maxPelvisOffset);
    if (!component.hasPelvisState)
    {
        component.pelvisOffset = pelvisTarget;
        component.hasPelvisState = true;
    }
    else
        component.pelvisOffset += (pelvisTarget - component.pelvisOffset) * FollowShare(component.pelvisSpeed, dt);

    bool changed = false;
    constexpr float kSmallest = 1e-5f;   // world units
    const float pelvisMove = component.pelvisOffset * weight;
    if (std::abs(pelvisMove) > kSmallest)
    {
        Vec3 move = worldToSkeleton.TransformDirection(up * pelvisMove);
        if (const int32_t parent = skeleton.bones[static_cast<size_t>(pelvisBone)].parentIndex; parent >= 0)
        {
            Mat4 parentMatrix;
            Quat parentRotation;
            BoneInSkeleton(skeleton, pose, parent, scratch.path, parentMatrix, parentRotation);
            move = parentMatrix.Inverse().TransformDirection(move);
        }
        pose[static_cast<size_t>(pelvisBone)].position += move;
        changed = true;
    }

    // 3) Legs: each foot goes to its place over the ground and tilts to it.
    for (const Leg& leg : legs)
    {
        FootPlacementComponent::Foot& foot = component.feet[leg.foot];
        const float footMove = foot.offset * weight;
        const Vec3 target = leg.animated + worldToSkeleton.TransformDirection(up * footMove);
        foot.targetWorld = frame.skeletonWorld.TransformPoint(target);

        const float tiltDeg = std::min(std::acos(std::clamp(Vec3::Dot(up, foot.normal), -1.f, 1.f)) * math::RAD_TO_DEG,
                                       component.maxFootTilt) * weight;
        const Vec3 tiltAxis = Vec3::Cross(up, foot.normal);
        const bool tilts = tiltDeg > 1e-3f && tiltAxis.LengthSq() > 1e-12f;

        // A foot that moves like the pelvis and does not tilt is already there.
        foot.footWorld = foot.targetWorld;
        foot.reached = true;
        if (std::abs(footMove - pelvisMove) <= kSmallest && !tilts)
            continue;

        TwoBoneIkSettings settings;
        settings.rootBone = leg.rootBone;
        settings.midBone = leg.midBone;
        settings.tipBone = leg.tipBone;
        settings.target = target;
        // The foot keeps the direction it has in the animated pose, however the
        // leg bends, plus the tilt of the ground.
        settings.matchRotation = true;
        settings.targetRotation = leg.animatedRotation;
        if (tilts)
        {
            const Quat tiltWorld = Quat::FromAxisAngleDeg(tiltAxis, tiltDeg);
            settings.targetRotation =
                (frame.skeletonRotation.Conjugate() * tiltWorld * frame.skeletonRotation * leg.animatedRotation).Normalized();
        }
        const TwoBoneIkResult result = SolveTwoBoneIk(skeleton, pose, settings, scratch);
        if (!result.solved)
        {
            foot.reached = false;
            continue;
        }
        changed = true;
        foot.footWorld = frame.skeletonWorld.TransformPoint(result.tip);
        const float legLength = (frame.skeletonWorld.TransformPoint(result.mid) - frame.skeletonWorld.TransformPoint(result.root)).Length() +
                                (foot.footWorld - frame.skeletonWorld.TransformPoint(result.mid)).Length();
        foot.reached = (foot.footWorld - foot.targetWorld).Length() <= 0.005f * legLength;
    }

    component.solved = changed;
    return changed;
}

bool AutoFillFootPlacement(const assets::SkeletonAsset& skeleton, FootPlacementComponent& component)
{
    const int32_t left = FindBoneByRole(skeleton, "foot", 'L');
    const int32_t right = FindBoneByRole(skeleton, "foot", 'R');
    if (left < 0 && right < 0)
        return false;

    std::vector<FootPlacementComponent::Foot> feet;
    for (const int32_t bone : {left, right})
        if (bone >= 0)
        {
            FootPlacementComponent::Foot foot;
            foot.bone = skeleton.bones[static_cast<size_t>(bone)].name;
            feet.push_back(std::move(foot));
        }

    int32_t pelvis = FindBoneByRole(skeleton, "hips", 0);
    if (pelvis < 0)
    {
        // No bone called hips or pelvis: the bone the first leg hangs on.
        int32_t mid = -1, root = -1;
        if (ResolveTwoBoneIkChain(skeleton, left >= 0 ? left : right, {}, {}, mid, root))
            pelvis = skeleton.bones[static_cast<size_t>(root)].parentIndex;
    }
    if (pelvis < 0 || static_cast<size_t>(pelvis) >= skeleton.bones.size())
        return false;

    component.pelvisBone = skeleton.bones[static_cast<size_t>(pelvis)].name;
    component.feet = std::move(feet);
    return true;
}

} // namespace addons::animation
} // namespace engine
