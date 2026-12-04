#pragma once
// =============================================================================
// KROM Engine - addons/animation/AimConstraint.hpp
// Aim constraint: turns a chain of bones so that one axis of an object points at
// a target ("head looks at", "weapon aims" are settings of the same component).
//
// The component sits on the object that shall point: a bone object or anything
// below one (an empty "Muzzle" under the hand). It works on animators with a
// controller and a skeleton; AnimationSystem::ApplyPoseCorrections solves it
// after the controller pose of the frame is known.
// =============================================================================
#include "animation/AnimationSampler.hpp"
#include "assets/AssetRegistry.hpp"
#include "assets/SkeletonAsset.hpp"
#include "core/Math.hpp"
#include "core/Types.hpp"
#include "ecs/World.hpp"
#include "serialization/SceneSerializer.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace engine {

enum class AimAxis : uint8_t { PlusX, MinusX, PlusY, MinusY, PlusZ, MinusZ };

[[nodiscard]] math::Vec3 AimAxisVector(AimAxis axis) noexcept;
[[nodiscard]] const char* AimAxisName(AimAxis axis) noexcept;          // "+X" ... "-Z"
[[nodiscard]] AimAxis     AimAxisFromName(std::string_view name) noexcept;   // unknown: +Z

struct AimConstraintComponent
{
    struct Bone
    {
        std::string name;
        float       weight = 1.f;   // share of the rotation, relative to the other bones

        bool operator==(const Bone&) const = default;
    };

    // --- Saved ---------------------------------------------------------------
    // GuidComponent of the target object (as script entity fields); empty: none.
    std::string       targetGuid;
    AimAxis           axis = AimAxis::PlusZ;
    // The bones that turn: the object's own bone and bones above it, up to the animator.
    std::vector<Bone> bones;
    // Limits in degrees against the animated pose; beyond them the chain stays at the stop.
    float maxYaw = 70.f;      // sideways, around the figure's up axis
    float maxPitch = 40.f;    // up / down
    float turnSpeed = 360.f;  // degrees per second, 0 = at once
    float weight = 1.f;       // 0..1 against the animated pose
    // Optional controller parameter whose value (0..1) multiplies the weight.
    std::string weightParameter;

    // --- Runtime (not saved) ---------------------------------------------------
    EntityID   targetEntity = NULL_ENTITY;   // cache of targetGuid, or set by a script
    uint32_t   targetRetry = 0;              // frames until a missing target is searched again
    bool       hasTargetPoint = false;       // a script gave a world point: it wins over the object
    math::Vec3 targetPoint = math::Vec3::Zero();
    // Direction shown last frame, in the frame of the animated direction
    // (x sideways, y up, z along the animated direction).
    math::Vec3 smoothedDirection{0.f, 0.f, 1.f};
    bool       hasSmoothed = false;
    // Result of the last solve (debug lines, MCP animation_pose).
    bool       solved = false;
    float      residualDegrees = 0.f;                    // angle left between axis and target
    math::Vec3 animatedDirectionWorld{0.f, 0.f, 1.f};    // axis before the correction
    math::Vec3 targetWorld = math::Vec3::Zero();

    // Drops everything that is not saved (copies for prefabs, duplicates).
    void ResetRuntime() noexcept
    {
        targetEntity = NULL_ENTITY;
        targetRetry = 0;
        hasTargetPoint = false;
        hasSmoothed = false;
        solved = false;
    }
};

void WriteAimConstraintFields(serialization::JsonWriter& w, const AimConstraintComponent& c);
[[nodiscard]] AimConstraintComponent ReadAimConstraintFields(const serialization::JsonValue& v);

namespace addons::animation {

// --- Solver (pure, skeleton space) -------------------------------------------

struct AimChainBone
{
    int32_t bone = -1;
    float   weight = 1.f;
};

// Buffers reused between solves.
struct AimScratch
{
    std::vector<int32_t>      path;       // root ... tip
    std::vector<math::Mat4>   world;
    std::vector<math::Quat>   rotation;
    std::vector<AimChainBone> chain;      // on the path, top first
};

struct AimSolveSettings
{
    int32_t    tipBone = -1;                              // bone the pointing object hangs on
    math::Mat4 tipOffset = math::Mat4::Identity();        // pointing object in the tip bone's space
    math::Vec3 axis{0.f, 0.f, 1.f};                       // in the pointing object's space
    math::Vec3 target = math::Vec3::Zero();               // skeleton space
    math::Vec3 up{0.f, 1.f, 0.f};                         // the figure's up, skeleton space
    float      maxYawDeg = 180.f;
    float      maxPitchDeg = 90.f;
    float      weight = 1.f;
    float      maxStepDeg = -1.f;                         // turn allowed this frame; < 0: no limit
    // No target any more: turn back to the animated direction at the turn speed.
    bool       release = false;
};

struct AimSolveResult
{
    bool       solved = false;
    bool       atRest = false;                            // released and back at the animated direction
    float      residualDegrees = 0.f;                     // between the axis and the target afterwards
    math::Vec3 animatedDirection{0.f, 0.f, 1.f};          // axis before the correction, skeleton space
};

// Turns the bones of `chain` (any order; bones that are not the tip bone or
// above it are ignored) in `pose` so that the axis points at the target. Each
// bone takes its weight's share of the missing rotation. `smoothedDirection` /
// `hasSmoothed` carry the turn speed limit from frame to frame.
AimSolveResult SolveAim(const assets::SkeletonAsset& skeleton, std::vector<engine::animation::BonePose>& pose,
                        const AimSolveSettings& settings, const std::vector<AimChainBone>& chain,
                        math::Vec3& smoothedDirection, bool& hasSmoothed, AimScratch& scratch);

// --- Hierarchy helpers (editor, tools) -----------------------------------------

// The animator with a controller on the entity or above it; NULL_ENTITY without.
[[nodiscard]] EntityID FindAimAnimator(const ecs::World& world, EntityID entity);
// Names of the bones an aim constraint on `entity` can turn: the entity's own
// bone and the bones above it up to the animator, nearest first. Empty without
// an animator or skeleton above the entity.
[[nodiscard]] std::vector<std::string> ListAimChainBones(const ecs::World& world, const assets::AssetRegistry& registry,
                                                         EntityID entity);
// World matrix from the local transforms of the parent chain (valid before the
// transform system ran this frame).
[[nodiscard]] math::Mat4 WorldFromLocalTransforms(const ecs::World& world, EntityID entity);

} // namespace addons::animation
} // namespace engine
