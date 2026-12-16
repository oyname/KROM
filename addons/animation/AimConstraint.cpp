// =============================================================================
// KROM Engine - addons/animation/AimConstraint.cpp
// =============================================================================
#include "addons/animation/AimConstraint.hpp"
#include <utility>

#include "ecs/Components.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace engine {

math::Vec3 AimAxisVector(AimAxis axis) noexcept
{
    switch (axis)
    {
    case AimAxis::PlusX:  return {1.f, 0.f, 0.f};
    case AimAxis::MinusX: return {-1.f, 0.f, 0.f};
    case AimAxis::PlusY:  return {0.f, 1.f, 0.f};
    case AimAxis::MinusY: return {0.f, -1.f, 0.f};
    case AimAxis::MinusZ: return {0.f, 0.f, -1.f};
    case AimAxis::PlusZ:  break;
    }
    return {0.f, 0.f, 1.f};
}

namespace {
constexpr const char* kAxisNames[] = {"+X", "-X", "+Y", "-Y", "+Z", "-Z"};
}

const char* AimAxisName(AimAxis axis) noexcept
{
    const auto index = static_cast<size_t>(axis);
    return index < std::size(kAxisNames) ? kAxisNames[index] : "+Z";
}

AimAxis AimAxisFromName(std::string_view name) noexcept
{
    for (size_t i = 0; i < std::size(kAxisNames); ++i)
        if (name == kAxisNames[i])
            return static_cast<AimAxis>(i);
    return AimAxis::PlusZ;
}

void WriteAimConstraintFields(serialization::JsonWriter& w, const AimConstraintComponent& c)
{
    w.WriteString("target", c.targetGuid);
    w.WriteString("axis", AimAxisName(c.axis));
    w.BeginArray("bones");
    for (const AimConstraintComponent::Bone& bone : c.bones)
    {
        w.BeginObject();
        w.WriteString("name", bone.name);
        w.WriteFloat("weight", bone.weight);
        w.EndObject();
    }
    w.EndArray();
    w.WriteFloat("maxYaw", c.maxYaw);
    w.WriteFloat("maxPitch", c.maxPitch);
    w.WriteFloat("turnSpeed", c.turnSpeed);
    w.WriteFloat("weight", c.weight);
    w.WriteString("weightParameter", c.weightParameter);
}

AimConstraintComponent ReadAimConstraintFields(const serialization::JsonValue& v)
{
    AimConstraintComponent c{};
    const auto readFloat = [&v](const char* key, float& out) {
        if (const auto* value = v.Get(key); value && value->IsNumber())
            out = value->AsFloat();
    };
    if (const auto* t = v.Get("target"); t && t->IsString()) c.targetGuid = t->AsString();
    if (const auto* a = v.Get("axis"); a && a->IsString()) c.axis = AimAxisFromName(a->AsString());
    if (const auto* list = v.Get("bones"); list && list->IsArray())
        for (const serialization::JsonValue& item : list->arrayVal)
        {
            if (!item.IsObject())
                continue;
            AimConstraintComponent::Bone bone;
            if (const auto* n = item.Get("name"); n && n->IsString()) bone.name = n->AsString();
            if (const auto* wgt = item.Get("weight"); wgt && wgt->IsNumber()) bone.weight = wgt->AsFloat();
            bone.weight = std::clamp(bone.weight, 0.f, 1.f);
            if (!bone.name.empty())
                c.bones.push_back(std::move(bone));
        }
    readFloat("maxYaw", c.maxYaw);
    readFloat("maxPitch", c.maxPitch);
    readFloat("turnSpeed", c.turnSpeed);
    readFloat("weight", c.weight);
    if (const auto* p = v.Get("weightParameter"); p && p->IsString()) c.weightParameter = p->AsString();

    c.maxYaw = std::clamp(c.maxYaw, 0.f, 180.f);
    c.maxPitch = std::clamp(c.maxPitch, 0.f, 90.f);
    c.turnSpeed = std::max(c.turnSpeed, 0.f);
    c.weight = std::clamp(c.weight, 0.f, 1.f);
    return c;
}

namespace addons::animation {
namespace {

using engine::animation::BonePose;
using math::Quat;
using math::Vec3;

float AngleBetween(const Vec3& a, const Vec3& b) noexcept
{
    return std::acos(std::clamp(Vec3::Dot(a, b), -1.f, 1.f));
}

// Any unit vector at a right angle to v.
Vec3 Perpendicular(const Vec3& v) noexcept
{
    const Vec3 other = std::abs(v.x) < 0.9f ? Vec3{1.f, 0.f, 0.f} : Vec3{0.f, 1.f, 0.f};
    return Vec3::Cross(v, other).Normalized();
}

// Rotation axis and angle (radians) that turn unit vector a onto unit vector b.
void ArcBetween(const Vec3& a, const Vec3& b, Vec3& axis, float& angle) noexcept
{
    angle = AngleBetween(a, b);
    const Vec3 cross = Vec3::Cross(a, b);
    axis = cross.Length() > 1e-6f ? cross.Normalized() : Perpendicular(a);
}

Quat AxisAngle(const Vec3& axis, float angle) noexcept
{
    const float s = std::sin(angle * 0.5f);
    return {axis.x * s, axis.y * s, axis.z * s, std::cos(angle * 0.5f)};
}

// Unit vector `from` turned towards `to` by at most maxAngle (radians).
Vec3 TurnTowards(const Vec3& from, const Vec3& to, float maxAngle) noexcept
{
    Vec3 axis;
    float angle = 0.f;
    ArcBetween(from, to, axis, angle);
    if (angle <= maxAngle)
        return to;
    return AxisAngle(axis, maxAngle).Rotate(from).Normalized();
}

} // namespace

AimSolveResult SolveAim(const assets::SkeletonAsset& skeleton, std::vector<BonePose>& pose,
                        const AimSolveSettings& settings, const std::vector<AimChainBone>& chain,
                        Vec3& smoothedDirection, bool& hasSmoothed, AimScratch& scratch)
{
    AimSolveResult result;
    const size_t boneCount = std::min(skeleton.bones.size(), pose.size());
    if (settings.tipBone < 0 || static_cast<size_t>(settings.tipBone) >= boneCount || settings.weight <= 0.f)
        return result;

    // The bones from the root down to the tip bone.
    scratch.path.clear();
    for (int32_t b = settings.tipBone; b >= 0 && static_cast<size_t>(b) < boneCount && scratch.path.size() <= boneCount;
         b = skeleton.bones[static_cast<size_t>(b)].parentIndex)
        scratch.path.push_back(b);
    std::reverse(scratch.path.begin(), scratch.path.end());
    const size_t pathCount = scratch.path.size();

    // The chosen bones that lie on that path, top first, weights as shares.
    scratch.chain.clear();
    float weightSum = 0.f;
    for (size_t k = 0; k < pathCount; ++k)
        for (const AimChainBone& entry : chain)
            if (entry.bone == scratch.path[k] && entry.weight > 0.f)
            {
                scratch.chain.push_back({static_cast<int32_t>(k), entry.weight});   // bone = index into the path
                weightSum += entry.weight;
                break;
            }
    if (scratch.chain.empty() || weightSum <= 0.f)
        return result;

    scratch.world.resize(pathCount);
    scratch.rotation.resize(pathCount);
    Vec3 origin, direction;
    // Forward kinematics along the path: where the pointing object is and where its axis points.
    const auto evaluate = [&] {
        for (size_t k = 0; k < pathCount; ++k)
        {
            const BonePose& p = pose[static_cast<size_t>(scratch.path[k])];
            const math::Mat4 local = math::Mat4::TRS(p.position, p.rotation, p.scale);
            scratch.world[k] = k > 0 ? scratch.world[k - 1] * local : local;
            scratch.rotation[k] = k > 0 ? (scratch.rotation[k - 1] * p.rotation).Normalized() : p.rotation.Normalized();
        }
        const math::Mat4 tip = scratch.world[pathCount - 1] * settings.tipOffset;
        origin = tip.TransformPoint(Vec3::Zero());
        direction = tip.TransformDirection(settings.axis).Normalized();
    };
    evaluate();
    if (direction.LengthSq() < 0.5f)
        return result;

    // Frame of the animated direction: limits and turn speed are measured in it.
    const Vec3 forward = direction;
    Vec3 right = Vec3::Cross(settings.up, forward);
    right = right.Length() > 1e-4f ? right.Normalized() : Perpendicular(forward);
    const Vec3 upward = Vec3::Cross(forward, right);
    result.animatedDirection = forward;

    const float maxYaw = std::clamp(settings.maxYawDeg, 0.f, 180.f) * math::DEG_TO_RAD;
    const float maxPitch = std::clamp(settings.maxPitchDeg, 0.f, 90.f) * math::DEG_TO_RAD;
    const Vec3 startDirection = hasSmoothed ? smoothedDirection : Vec3{0.f, 0.f, 1.f};
    const float weight = std::min(settings.weight, 1.f);
    Vec3 shown = startDirection;

    // The pointing object moves a little when the bones above it turn, so a few
    // passes are needed until the axis runs through the target.
    for (int pass = 0; pass < 6; ++pass)
    {
        Vec3 goal{0.f, 0.f, 1.f};
        if (!settings.release)
        {
            const Vec3 toTarget = settings.target - origin;
            if (toTarget.Length() < 1e-6f)
                break;
            const Vec3 wanted = toTarget.Normalized();
            const Vec3 local{Vec3::Dot(wanted, right), Vec3::Dot(wanted, upward), Vec3::Dot(wanted, forward)};
            const float yaw = std::clamp(std::atan2(local.x, local.z), -maxYaw, maxYaw);
            const float pitch = std::clamp(std::asin(std::clamp(local.y, -1.f, 1.f)), -maxPitch, maxPitch);
            goal = {std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw)};
        }
        if (settings.maxStepDeg >= 0.f)
            goal = TurnTowards(startDirection, goal, settings.maxStepDeg * math::DEG_TO_RAD);
        shown = goal;
        if (weight < 1.f)
            goal = TurnTowards({0.f, 0.f, 1.f}, goal, AngleBetween({0.f, 0.f, 1.f}, goal) * weight);
        const Vec3 goalDirection = (right * goal.x + upward * goal.y + forward * goal.z).Normalized();

        Vec3 axis;
        float angle = 0.f;
        ArcBetween(direction, goalDirection, axis, angle);
        if (angle < 1e-4f)
            break;

        // Top first; `applied` is what the bones above have already turned.
        Quat applied = Quat::Identity();
        for (const AimChainBone& entry : scratch.chain)
        {
            const size_t k = static_cast<size_t>(entry.bone);
            const Quat turn = AxisAngle(axis, angle * entry.weight / weightSum);
            const Quat parent = k > 0 ? (applied * scratch.rotation[k - 1]).Normalized() : Quat::Identity();
            BonePose& p = pose[static_cast<size_t>(scratch.path[k])];
            p.rotation = (parent.Conjugate() * turn * parent * p.rotation).Normalized();
            applied = (turn * applied).Normalized();
        }
        evaluate();
    }

    smoothedDirection = shown;
    hasSmoothed = true;
    const Vec3 toTarget = settings.target - origin;
    if (!settings.release && toTarget.Length() >= 1e-6f)
        result.residualDegrees = AngleBetween(direction, toTarget.Normalized()) * math::RAD_TO_DEG;
    result.atRest = settings.release && AngleBetween({0.f, 0.f, 1.f}, shown) < 1e-3f;
    result.solved = true;
    return result;
}

math::Mat4 WorldFromLocalTransforms(const ecs::World& world, EntityID entity)
{
    math::Mat4 matrix = math::Mat4::Identity();
    for (uint32_t depth = 0u; entity.IsValid() && world.IsAlive(entity) && depth < 1024u; ++depth)
    {
        if (const auto* tf = std::as_const(world).Get<TransformComponent>(entity))
            matrix = math::Mat4::TRS(tf->localPosition, tf->localRotation, tf->localScale) * matrix;
        const auto* parent = std::as_const(world).Get<ParentComponent>(entity);
        entity = parent ? parent->parent : NULL_ENTITY;
    }
    return matrix;
}

} // namespace addons::animation
} // namespace engine
