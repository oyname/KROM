#pragma once
// =============================================================================
// KROM Engine - addons/animation/TwoBoneIk.hpp
// Two-bone IK: bends a chain of three joints (root, mid, tip) so that an object
// reaches a target ("hand reaches a grip", "foot stands on a point").
//
// The component sits on the object that shall reach the target: a bone object
// (hand, foot) or anything below one (an empty "Grip" under the hand). It works
// on animators with a controller and a skeleton;
// AnimationSystem::ApplyPoseCorrections solves it after the aim constraints.
// =============================================================================
#include "animation/AnimationSampler.hpp"
#include "assets/SkeletonAsset.hpp"
#include "core/Math.hpp"
#include "core/Types.hpp"
#include "ecs/World.hpp"
#include "serialization/SceneSerializer.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace engine {

struct TwoBoneIkComponent
{
    // --- Saved ---------------------------------------------------------------
    // GuidComponent of the target object (as script entity fields); empty: none.
    std::string targetGuid;
    // GuidComponent of the object the mid joint (knee, elbow) bends towards;
    // empty: the bend direction of the animated pose stays.
    std::string poleGuid;
    // The joints that bend. Empty: the parent of the object's bone (mid) and the
    // parent of that one (root). Named for rigs with bones in between (twist
    // bones); bones between the joints stay rigid with the joint above them.
    std::string midBone;
    std::string rootBone;
    bool        matchRotation = false;   // the object takes the rotation of the target object
    float       weight = 1.f;            // 0..1 against the animated pose
    // Optional controller parameter whose value (0..1) multiplies the weight.
    std::string weightParameter;

    // --- Runtime (not saved) ---------------------------------------------------
    EntityID   targetEntity = NULL_ENTITY;   // cache of targetGuid, or set by a script
    uint32_t   targetRetry = 0;              // frames until a missing target is searched again
    EntityID   poleEntity = NULL_ENTITY;     // cache of poleGuid
    uint32_t   poleRetry = 0;
    bool       hasTargetPoint = false;       // a script gave a world point: it wins over the object
    math::Vec3 targetPoint = math::Vec3::Zero();
    // Result of the last solve (debug lines, MCP animation_pose).
    bool       solved = false;
    bool       reached = false;              // the object is at the target
    float      distanceLeft = 0.f;           // world distance between object and target
    math::Vec3 targetWorld = math::Vec3::Zero();
    math::Vec3 tipWorld = math::Vec3::Zero();   // where the object is after the solve
    math::Vec3 midWorld = math::Vec3::Zero();
    math::Vec3 rootWorld = math::Vec3::Zero();

    // Drops everything that is not saved (copies for prefabs, duplicates).
    void ResetRuntime() noexcept
    {
        targetEntity = NULL_ENTITY;
        targetRetry = 0;
        poleEntity = NULL_ENTITY;
        poleRetry = 0;
        hasTargetPoint = false;
        solved = false;
        reached = false;
    }
};

void WriteTwoBoneIkFields(serialization::JsonWriter& w, const TwoBoneIkComponent& c);
[[nodiscard]] TwoBoneIkComponent ReadTwoBoneIkFields(const serialization::JsonValue& v);

namespace addons::animation {

// --- Solver (pure, skeleton space) -------------------------------------------

// Buffers reused between solves.
struct TwoBoneIkScratch
{
    std::vector<int32_t>    path;       // skeleton root ... tip bone
    std::vector<math::Mat4> world;
    std::vector<math::Quat> rotation;
};

struct TwoBoneIkSettings
{
    int32_t    rootBone = -1;                              // first joint (shoulder, hip)
    int32_t    midBone = -1;                               // bending joint (elbow, knee)
    int32_t    tipBone = -1;                               // bone the reaching object hangs on
    math::Mat4 tipOffset = math::Mat4::Identity();         // reaching object in the tip bone's space
    math::Quat tipOffsetRotation = math::Quat::Identity(); // its rotation alone
    math::Vec3 target = math::Vec3::Zero();                // skeleton space
    bool       hasPole = false;
    math::Vec3 pole = math::Vec3::Zero();                  // skeleton space
    bool       matchRotation = false;
    math::Quat targetRotation = math::Quat::Identity();    // skeleton space, for matchRotation
    float      weight = 1.f;
};

struct TwoBoneIkResult
{
    bool       solved = false;
    bool       inReach = false;                  // the chain is long (and short) enough for the target
    math::Vec3 root = math::Vec3::Zero();        // joints after the solve, skeleton space
    math::Vec3 mid = math::Vec3::Zero();
    math::Vec3 tip = math::Vec3::Zero();         // the reaching object
};

// Turns the root and the mid joint in `pose` so that the reaching object is at
// the target; with matchRotation the tip bone turns too. A target out of reach
// stretches the chain towards it. The lengths are measured in the posed
// skeleton, so scaled rigs hold. With a weight below 1 the joint rotations are
// blended between the animated and the solved pose.
TwoBoneIkResult SolveTwoBoneIk(const assets::SkeletonAsset& skeleton, std::vector<engine::animation::BonePose>& pose,
                               const TwoBoneIkSettings& settings, TwoBoneIkScratch& scratch);

// --- Hierarchy helpers ---------------------------------------------------------

// The joints of a chain that ends at `tipBone`: the named bones, or for an empty
// name the parent (mid) and the parent of the mid joint (root). False when a
// name is unknown, not above the tip, or the skeleton is too short.
[[nodiscard]] bool ResolveTwoBoneIkChain(const assets::SkeletonAsset& skeleton, int32_t tipBone,
                                         const std::string& midName, const std::string& rootName,
                                         int32_t& midBone, int32_t& rootBone);
// World rotation from the local rotations of the parent chain (scale ignored;
// valid before the transform system ran this frame).
[[nodiscard]] math::Quat WorldRotationFromLocalTransforms(const ecs::World& world, EntityID entity);

} // namespace addons::animation
} // namespace engine
