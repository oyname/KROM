// =============================================================================
// KROM Engine - addons/animation/TwoBoneIk.cpp
// =============================================================================
#include "addons/animation/TwoBoneIk.hpp"
#include <utility>

#include "ecs/Components.hpp"

#include <algorithm>
#include <cmath>

namespace engine {

void WriteTwoBoneIkFields(serialization::JsonWriter& w, const TwoBoneIkComponent& c)
{
    w.WriteString("target", c.targetGuid);
    w.WriteString("pole", c.poleGuid);
    w.WriteString("midBone", c.midBone);
    w.WriteString("rootBone", c.rootBone);
    w.WriteBool("matchRotation", c.matchRotation);
    w.WriteFloat("weight", c.weight);
    w.WriteString("weightParameter", c.weightParameter);
}

TwoBoneIkComponent ReadTwoBoneIkFields(const serialization::JsonValue& v)
{
    TwoBoneIkComponent c{};
    const auto readString = [&v](const char* key, std::string& out) {
        if (const auto* value = v.Get(key); value && value->IsString())
            out = value->AsString();
    };
    readString("target", c.targetGuid);
    readString("pole", c.poleGuid);
    readString("midBone", c.midBone);
    readString("rootBone", c.rootBone);
    if (const auto* m = v.Get("matchRotation"); m && m->IsBool()) c.matchRotation = m->AsBool();
    if (const auto* wgt = v.Get("weight"); wgt && wgt->IsNumber()) c.weight = wgt->AsFloat();
    readString("weightParameter", c.weightParameter);
    c.weight = std::clamp(c.weight, 0.f, 1.f);
    return c;
}

namespace addons::animation {
namespace {

using engine::animation::BonePose;
using math::Quat;
using math::Vec3;

// Any unit vector at a right angle to v.
Vec3 IkPerpendicular(const Vec3& v) noexcept
{
    const Vec3 other = std::abs(v.x) < 0.9f ? Vec3{1.f, 0.f, 0.f} : Vec3{0.f, 1.f, 0.f};
    return Vec3::Cross(v, other).Normalized();
}

// The shortest rotation that turns unit vector a onto unit vector b.
Quat IkArc(const Vec3& a, const Vec3& b) noexcept
{
    const float angle = std::acos(std::clamp(Vec3::Dot(a, b), -1.f, 1.f));
    if (angle < 1e-7f)
        return Quat::Identity();
    const Vec3 cross = Vec3::Cross(a, b);
    const Vec3 axis = cross.Length() > 1e-6f ? cross.Normalized() : IkPerpendicular(a);
    const float s = std::sin(angle * 0.5f);
    return {axis.x * s, axis.y * s, axis.z * s, std::cos(angle * 0.5f)};
}

} // namespace

TwoBoneIkResult SolveTwoBoneIk(const assets::SkeletonAsset& skeleton, std::vector<BonePose>& pose,
                               const TwoBoneIkSettings& settings, TwoBoneIkScratch& scratch)
{
    TwoBoneIkResult result;
    const size_t boneCount = std::min(skeleton.bones.size(), pose.size());
    const auto valid = [boneCount](int32_t bone) { return bone >= 0 && static_cast<size_t>(bone) < boneCount; };
    const float weight = std::clamp(settings.weight, 0.f, 1.f);
    if (!valid(settings.rootBone) || !valid(settings.midBone) || !valid(settings.tipBone) || weight <= 0.f)
        return result;

    // The bones from the skeleton's root down to the tip bone, and the joints on that path.
    scratch.path.clear();
    for (int32_t b = settings.tipBone; valid(b) && scratch.path.size() <= boneCount;
         b = skeleton.bones[static_cast<size_t>(b)].parentIndex)
        scratch.path.push_back(b);
    std::reverse(scratch.path.begin(), scratch.path.end());
    const size_t pathCount = scratch.path.size();
    const size_t kTip = pathCount - 1;
    size_t kRoot = pathCount, kMid = pathCount;
    for (size_t k = 0; k < pathCount; ++k)
    {
        if (scratch.path[k] == settings.rootBone) kRoot = k;
        if (scratch.path[k] == settings.midBone) kMid = k;
    }
    if (!(kRoot < kMid && kMid < kTip))
        return result;

    scratch.world.resize(pathCount);
    scratch.rotation.resize(pathCount);
    Vec3 rootAt, midAt, tipBoneAt, objectAt;
    // Forward kinematics along the path.
    const auto evaluate = [&] {
        for (size_t k = 0; k < pathCount; ++k)
        {
            const BonePose& p = pose[static_cast<size_t>(scratch.path[k])];
            const math::Mat4 local = math::Mat4::TRS(p.position, p.rotation, p.scale);
            scratch.world[k] = k > 0 ? scratch.world[k - 1] * local : local;
            scratch.rotation[k] = k > 0 ? (scratch.rotation[k - 1] * p.rotation).Normalized() : p.rotation.Normalized();
        }
        rootAt = scratch.world[kRoot].TransformPoint(Vec3::Zero());
        midAt = scratch.world[kMid].TransformPoint(Vec3::Zero());
        tipBoneAt = scratch.world[kTip].TransformPoint(Vec3::Zero());
        objectAt = (scratch.world[kTip] * settings.tipOffset).TransformPoint(Vec3::Zero());
    };
    // Turns the bone at path index k by `turn` (skeleton space).
    const auto turnBone = [&](size_t k, const Quat& turn) {
        const Quat parent = k > 0 ? scratch.rotation[k - 1] : Quat::Identity();
        BonePose& p = pose[static_cast<size_t>(scratch.path[k])];
        p.rotation = (parent.Conjugate() * turn * parent * p.rotation).Normalized();
    };

    BonePose& rootPose = pose[static_cast<size_t>(settings.rootBone)];
    BonePose& midPose = pose[static_cast<size_t>(settings.midBone)];
    BonePose& tipPose = pose[static_cast<size_t>(settings.tipBone)];
    const Quat animatedRoot = rootPose.rotation;
    const Quat animatedMid = midPose.rotation;
    const Quat animatedTip = tipPose.rotation;
    evaluate();

    // The point the two joints carry to the goal. Without matchRotation the tip
    // bone keeps its animated local rotation, so the object is rigid with the mid
    // joint. With it the tip bone gets the target's rotation, which fixes where
    // the tip bone has to be for the object to sit on the target.
    Vec3 goal = settings.target;
    Quat tipRotationWanted = Quat::Identity();
    if (settings.matchRotation)
    {
        tipRotationWanted = (settings.targetRotation * settings.tipOffsetRotation.Conjugate()).Normalized();
        const Quat turn = (tipRotationWanted * scratch.rotation[kTip].Conjugate()).Normalized();
        goal = settings.target - turn.Rotate(objectAt - tipBoneAt);
    }
    const auto carried = [&]() -> const Vec3& { return settings.matchRotation ? tipBoneAt : objectAt; };

    // The bend of the animated pose: where the mid joint lies beside the line root -> carried point.
    const Vec3 animatedAxis = (carried() - rootAt).Normalized();
    Vec3 animatedBend = (midAt - rootAt) - animatedAxis * Vec3::Dot(midAt - rootAt, animatedAxis);
    const bool hasAnimatedBend = animatedAxis.LengthSq() > 0.5f &&
                                 animatedBend.Length() > 1e-4f * (midAt - rootAt).Length();
    animatedBend = animatedBend.Normalized();

    // With scale that is not uniform a bone's length changes a little when it
    // turns, so the solve repeats until the point is at the goal.
    for (int pass = 0; pass < 4; ++pass)
    {
        const Vec3 carriedAt = carried();
        const float upper = (midAt - rootAt).Length();
        const float lower = (carriedAt - midAt).Length();
        const float maxReach = upper + lower;
        if (upper < 1e-6f || lower < 1e-6f)
        {
            if (pass == 0)
                return result;
            break;
        }
        const Vec3 toGoal = goal - rootAt;
        const float distance = toGoal.Length();
        const float minReach = std::abs(upper - lower);
        if (pass == 0)
            result.inReach = distance <= maxReach * (1.f + 1e-4f) && distance >= minReach - maxReach * 1e-4f;
        Vec3 direction = distance > 1e-6f * maxReach ? toGoal * (1.f / distance) : (carriedAt - rootAt).Normalized();
        if (direction.LengthSq() < 0.5f)
            direction = animatedAxis.LengthSq() > 0.5f ? animatedAxis : Vec3{0.f, 1.f, 0.f};
        const float reach = std::clamp(distance, std::max(minReach, 1e-5f * maxReach), maxReach);

        // Which side the mid joint bends to.
        Vec3 bend = Vec3::Zero();
        if (settings.hasPole)
        {
            const Vec3 toPole = settings.pole - rootAt;
            bend = toPole - direction * Vec3::Dot(toPole, direction);
            bend = bend.Length() > 1e-5f * maxReach ? bend.Normalized() : Vec3::Zero();
        }
        if (bend.LengthSq() < 0.5f && hasAnimatedBend)
        {
            bend = IkArc(animatedAxis, direction).Rotate(animatedBend);
            bend = (bend - direction * Vec3::Dot(bend, direction)).Normalized();
        }
        if (bend.LengthSq() < 0.5f)
            bend = IkPerpendicular(direction);

        // The triangle root, mid, carried point with the side `reach` opposite the mid joint.
        const float cosRoot = std::clamp((upper * upper + reach * reach - lower * lower) / (2.f * upper * reach), -1.f, 1.f);
        const float sinRoot = std::sqrt(std::max(0.f, 1.f - cosRoot * cosRoot));
        const Vec3 midWanted = rootAt + direction * (upper * cosRoot) + bend * (upper * sinRoot);
        const Vec3 carriedWanted = rootAt + direction * reach;

        turnBone(kRoot, IkArc((midAt - rootAt).Normalized(), (midWanted - rootAt).Normalized()));
        evaluate();
        const Vec3 lowerNow = carried() - midAt;
        const Vec3 lowerWanted = carriedWanted - midAt;
        if (lowerNow.Length() > 1e-6f && lowerWanted.Length() > 1e-6f)
        {
            turnBone(kMid, IkArc(lowerNow.Normalized(), lowerWanted.Normalized()));
            evaluate();
        }
        if ((carried() - carriedWanted).Length() < 1e-5f * maxReach)
            break;
    }

    if (settings.matchRotation)
    {
        tipPose.rotation = (scratch.rotation[kTip - 1].Conjugate() * tipRotationWanted).Normalized();
        evaluate();
    }
    if (weight < 1.f)
    {
        rootPose.rotation = Quat::Slerp(animatedRoot, rootPose.rotation, weight).Normalized();
        midPose.rotation = Quat::Slerp(animatedMid, midPose.rotation, weight).Normalized();
        if (settings.matchRotation)
            tipPose.rotation = Quat::Slerp(animatedTip, tipPose.rotation, weight).Normalized();
        evaluate();
    }

    result.root = rootAt;
    result.mid = midAt;
    result.tip = objectAt;
    result.solved = true;
    return result;
}

bool ResolveTwoBoneIkChain(const assets::SkeletonAsset& skeleton, int32_t tipBone,
                           const std::string& midName, const std::string& rootName,
                           int32_t& midBone, int32_t& rootBone)
{
    midBone = rootBone = -1;
    const auto valid = [&skeleton](int32_t bone) { return bone >= 0 && static_cast<size_t>(bone) < skeleton.bones.size(); };
    // The bone above `from`: its parent, or for a name the first bone of that name on the way up.
    const auto above = [&](int32_t from, const std::string& name) {
        if (!valid(from))
            return -1;
        int32_t bone = skeleton.bones[static_cast<size_t>(from)].parentIndex;
        if (name.empty())
            return valid(bone) ? bone : -1;
        for (size_t guard = 0; valid(bone) && guard <= skeleton.bones.size(); ++guard)
        {
            if (skeleton.bones[static_cast<size_t>(bone)].name == name)
                return bone;
            bone = skeleton.bones[static_cast<size_t>(bone)].parentIndex;
        }
        return -1;
    };
    midBone = above(tipBone, midName);
    rootBone = above(midBone, rootName);
    return midBone >= 0 && rootBone >= 0;
}

math::Quat WorldRotationFromLocalTransforms(const ecs::World& world, EntityID entity)
{
    Quat rotation = Quat::Identity();
    for (uint32_t depth = 0u; entity.IsValid() && world.IsAlive(entity) && depth < 1024u; ++depth)
    {
        if (const auto* tf = std::as_const(world).Get<TransformComponent>(entity))
            rotation = (tf->localRotation * rotation).Normalized();
        const auto* parent = std::as_const(world).Get<ParentComponent>(entity);
        entity = parent ? parent->parent : NULL_ENTITY;
    }
    return rotation;
}

} // namespace addons::animation
} // namespace engine
