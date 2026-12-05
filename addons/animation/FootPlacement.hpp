#pragma once
// =============================================================================
// KROM Engine - addons/animation/FootPlacement.hpp
// Foot placement: the feet of a figure follow the ground under them (steps,
// ramps) instead of floating above it or sinking into it.
//
// The component sits on the figure (the object with the animator), one per
// figure. Per foot one ray goes down; the foot is moved by how much higher or
// lower the ground is there than under the figure, the pelvis is lowered so the
// lowest foot reaches, and the legs are bent with the two-bone IK solver. The
// method follows Unreal's AnimNode_FootPlacement (ground trace, pelvis offset,
// smoothing) without its foot locking.
//
// AnimationSystem::ApplyPoseCorrections solves it after the aim constraints and
// before the TwoBoneIkComponents. It needs a ground query from the host
// (GameSimulation: the physics), so it works in Play mode and in the game only.
// =============================================================================
#include "addons/animation/TwoBoneIk.hpp"
#include "animation/AnimationSampler.hpp"
#include "assets/SkeletonAsset.hpp"
#include "core/Math.hpp"
#include "core/Types.hpp"
#include "serialization/SceneSerializer.hpp"

#include <string>
#include <vector>

namespace engine {

struct FootPlacementComponent
{
    struct Foot
    {
        // --- Saved -------------------------------------------------------------
        std::string bone;       // the foot bone
        // The joints that bend (knee, hip). Empty: the parent of the foot bone and
        // the parent of that one; named for rigs with bones in between.
        std::string midBone;
        std::string rootBone;

        // --- Runtime (not saved) -------------------------------------------------
        bool       hasState = false;                       // offset and normal carry over from the last frame
        float      offset = 0.f;                           // smoothed height offset of the foot, world units
        math::Vec3 normal{0.f, 1.f, 0.f};                  // smoothed ground normal, world
        // Result of the last solve (debug lines, MCP animation_pose).
        bool       traced = false;                         // the foot took part in the last solve
        bool       hit = false;                            // the ray found ground
        float      groundOffset = 0.f;                     // ground under the foot against the ground under the figure
        bool       reached = false;                        // the foot is where it was sent
        math::Vec3 rayStart = math::Vec3::Zero();          // world
        math::Vec3 rayEnd = math::Vec3::Zero();
        math::Vec3 hitPoint = math::Vec3::Zero();
        math::Vec3 animatedWorld = math::Vec3::Zero();     // the foot bone in the animated pose
        math::Vec3 targetWorld = math::Vec3::Zero();       // where the foot bone was sent
        math::Vec3 footWorld = math::Vec3::Zero();         // where it is after the solve
    };

    // --- Saved -----------------------------------------------------------------
    std::string       pelvisBone;
    std::vector<Foot> feet;
    float traceUp = 0.5f;            // the ray starts this far above the foot
    float traceDown = 0.5f;          // and reaches this far below it
    float maxPelvisOffset = 0.3f;    // how far the pelvis moves at most
    float maxFootTilt = 30.f;        // degrees the foot tilts to the ground at most
    // How fast feet and pelvis follow a change of the ground (1/s, 0: at once),
    // so nothing jumps at the edge of a step.
    float footSpeed = 15.f;
    float pelvisSpeed = 10.f;
    float weight = 1.f;              // 0..1 against the animated pose
    // Optional controller parameter whose value (0..1) multiplies the weight.
    std::string weightParameter;

    // --- Runtime (not saved) -----------------------------------------------------
    bool  hasPelvisState = false;
    float pelvisOffset = 0.f;        // smoothed pelvis offset, world units (negative: lowered)
    // 1 on the ground, fades to 0 while the figure's character controller is in the air.
    float groundedBlend = 1.f;
    bool  solved = false;            // the last frame changed the pose
    float appliedWeight = 0.f;       // weight * parameter * groundedBlend of the last frame

    // Drops everything that is not saved (copies for prefabs, duplicates).
    void ResetRuntime() noexcept
    {
        for (Foot& foot : feet)
        {
            foot.hasState = false;
            foot.offset = 0.f;
            foot.normal = {0.f, 1.f, 0.f};
            foot.traced = false;
            foot.hit = false;
            foot.groundOffset = 0.f;
            foot.reached = false;
        }
        hasPelvisState = false;
        pelvisOffset = 0.f;
        groundedBlend = 1.f;
        solved = false;
        appliedWeight = 0.f;
    }
};

void WriteFootPlacementFields(serialization::JsonWriter& w, const FootPlacementComponent& c);
[[nodiscard]] FootPlacementComponent ReadFootPlacementFields(const serialization::JsonValue& v);

namespace addons::animation {

struct FootGroundHit
{
    math::Vec3 position = math::Vec3::Zero();   // world
    math::Vec3 normal{0.f, 1.f, 0.f};           // world
};

// The ground as the host sees it (GameSimulation: the physics; tests: an
// artificial ground). Keeps this addon free of the physics addon.
class IFootGroundQuery
{
public:
    virtual ~IFootGroundQuery() = default;
    // The first ground from `origin` along `direction` (unit length) within
    // `maxDistance`; the figure's own body is ignored.
    virtual bool Raycast(EntityID figure, const math::Vec3& origin, const math::Vec3& direction, float maxDistance,
                         FootGroundHit& out) const = 0;
    // True while the figure's character controller is in the air. False on the
    // ground and for figures without a character controller.
    virtual bool IsAirborne(EntityID figure) const = 0;
};

// What the solve needs to know about the figure this frame.
struct FootPlacementFrame
{
    EntityID   figure = NULL_ENTITY;                       // the object with the animator
    math::Mat4 skeletonWorld = math::Mat4::Identity();     // skeleton space -> world
    math::Quat skeletonRotation = math::Quat::Identity();  // its rotation alone
    math::Vec3 figureOrigin = math::Vec3::Zero();          // world place of the figure: the ground level under it
    float      weight = 1.f;                               // the component's weight times its parameter
    float      dt = 0.f;
};

// Traces the ground under each foot, moves the pelvis and bends the legs in
// `pose`. Keeps its smoothing state in the component. True when the pose changed.
bool SolveFootPlacement(const assets::SkeletonAsset& skeleton, std::vector<engine::animation::BonePose>& pose,
                        FootPlacementComponent& component, const FootPlacementFrame& frame,
                        const IFootGroundQuery& ground, TwoBoneIkScratch& scratch);

// Fills pelvis and feet by bone name with the name recognition of retargeting's
// Auto Map (left/right foot, hips). False when the skeleton has no such bones;
// the component is then left as it is.
bool AutoFillFootPlacement(const assets::SkeletonAsset& skeleton, FootPlacementComponent& component);

} // namespace addons::animation
} // namespace engine
