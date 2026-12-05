#pragma once
// =============================================================================
// KROM Engine - addons/animation/AnimationComponents.hpp
// Runtime animation components owned by the animation addon.
//
// AnimationPlayerComponent ("Animator" in the editor) has two modes:
//   controller   controllerAssetPath set: the *.animctrl state machine picks
//                the clips and cross-fades between them; scripts steer it
//                through parameters
//   single clip  clip / looping / speed, as before
// `playing` ("play on start") and `speed` apply to both.
// =============================================================================
#include "addons/animation/AimConstraint.hpp"
#include "addons/animation/TwoBoneIk.hpp"
#include "addons/animation/FootPlacement.hpp"
#include "addons/animation/AnimationController.hpp"
#include "addons/animation/AnimationRetarget.hpp"
#include "animation/AnimationSampler.hpp"
#include "core/Math.hpp"
#include "core/Types.hpp"
#include "ecs/ComponentMeta.hpp"

#include <memory>
#include <string>
#include <vector>

namespace engine {

struct SkinComponent
{
    SkeletonHandle skeleton;
    // "<model>#skeleton/<n>", relative to Assets: saved in scenes, resolved on load.
    std::string skeletonAssetPath;
    std::vector<math::Mat4> bonePalette;   // skeleton space (see skeletonToMesh)
    BufferHandle gpuBuffer;
    // The mesh is drawn around its skeleton, not around this object (glTF, Unity):
    // moving the mesh object alone does not move the body away from the bones.
    // Maps the skeleton's space (the parent of its root bone object) into this
    // object's space; identity when the model has no bone objects. Kept by
    // SkinningSystem::Upload; the GPU palette, bounds and picking include it.
    math::Mat4 skeletonToMesh = math::Mat4::Identity();
    EntityID   rootBoneEntity = NULL_ENTITY;   // cache of the root bone object
    uint32_t   rootBoneRetry = 0;              // frames until a missing root bone object is searched again
};

// Runtime of the controller mode, rebuilt by the AnimationSystem whenever the
// controller (pointer) changes. Pose buffers are sized once when bound.
// One layer above the base state machine (skeletons only).
struct AnimationLayerRuntime
{
    addons::animation::AnimationControllerInstance instance;   // parameters mirror the base
    std::vector<float>                       mask;           // per bone: 1 inside the layer's bone mask
    // How strongly the layer shows, 0..1: starts at the controller's value, scripts change it.
    float                                    weight = 1.f;
    std::vector<animation::BonePose>         current;
    std::vector<animation::BonePose>         previous;
    std::vector<animation::BonePose>         frozen;
    std::vector<animation::BonePose>         output;         // the layer's own pose, before masking
    std::vector<std::vector<int32_t>>        clipSlots;      // like stateSlots, for the layer's machine
    // Like AnimationControllerRuntime::retargetClips, for the layer's machine.
    std::vector<std::shared_ptr<const assets::AnimationClip>> retargetClips;
    // Additive layers work on changes instead of poses (current, previous, frozen
    // and output then hold the change against the reference). The reference of a
    // clip source (the states, then every blend sample) is its first frame,
    // sampled once after binding and again when root motion handling changes.
    std::vector<std::vector<animation::BonePose>> reference;
    std::vector<animation::BonePose>         noChange;       // identity per bone: what an empty state adds
    bool                                     referenceValid = false;
    bool                                     referenceRootMotion = false;   // applyRootMotion when sampled
};

struct AnimationControllerRuntime
{
    std::shared_ptr<const addons::animation::CompiledAnimationController> controller;
    std::string                              boundPath;
    addons::animation::AnimationControllerInstance instance;

    // Pose slots: the bones of the driven skeleton, or for objects without one
    // the animated nodes (an object alone is a skeleton with one bone).
    EntityID                                 skinEntity = NULL_ENTITY;
    // Skeleton mode: the object of each bone in the animator's hierarchy (by name,
    // NULL_ENTITY without one). They follow the pose, so whatever hangs below a
    // bone object (a weapon in the hand, a muzzle point) moves with the bone.
    std::vector<EntityID>                    boneNodes;
    std::vector<EntityID>                    nodes;          // node mode: entity per slot
    std::vector<std::string>                 nodeNames;
    // Slot per channel of each clip source, the states first (empty for a blend
    // space), then every blend sample (states.size() + sample index). Node mode:
    // the animated object. Skeleton mode: the bone of the channel's name.
    std::vector<std::vector<int32_t>>        stateSlots;
    // Retargeting (AnimationPlayerComponent::retargetMap): per clip source, as
    // stateSlots, the clip converted for this figure's skeleton; null where the
    // controller's own clip plays. The controller is shared by all figures, so the
    // converted clips belong to the figure.
    std::vector<std::shared_ptr<const assets::AnimationClip>> retargetClips;
    std::shared_ptr<const addons::animation::RetargetMapAsset> retargetMap;   // the map bound with
    std::vector<animation::BonePose>         rest;
    std::vector<animation::BonePose>         current;
    std::vector<animation::BonePose>         previous;
    std::vector<animation::BonePose>         frozen;
    std::vector<animation::BonePose>         blendScratch;   // second clip of a blend space
    std::vector<animation::BonePose>         output;         // the controller's pose
    // Pose after the corrections of the frame (aim constraints, IK): output stays the
    // animated pose, so a correction never feeds back into the next frame.
    std::vector<animation::BonePose>         corrected;
    bool                                     correctionShown = false;   // skin and bone objects show `corrected`
    std::vector<math::Mat4>                  worldScratch;
    std::vector<AnimationLayerRuntime>       layers;         // per compiled layer; empty in node mode
    bool                                     bound = false;

    void Reset() noexcept
    {
        controller.reset();
        retargetMap.reset();
        boundPath.clear();
        bound = false;
    }
};

struct AnimationPlayerComponent
{
    // --- Controller mode -----------------------------------------------------
    // "*.animctrl", relative to Assets. Takes precedence over the single clip.
    std::string controllerAssetPath;
    AnimationControllerRuntime controllerState;

    // --- Single clip mode ----------------------------------------------------
    AnimationHandle clip;
    // "<model>#clip/<id>", "<file>.anim#<clip>" or "<model>#animation/<n>",
    // relative to Assets: saved in scenes, resolved on load.
    std::string clipAssetPath;
    float currentTime = 0.f;
    float speed = 1.f;         // also scales the controller
    bool playing = false;      // saved as "play on start"
    bool looping = false;

    std::vector<EntityID> nodeBindings;
    bool bindingsDirty = true;

    // --- Retargeting -----------------------------------------------------------
    // "*.retarget", relative to Assets (saved only when set): clips made for the
    // map's source skeleton are converted for this figure's skeleton when bound.
    std::string retargetMap;
    // Single clip mode: `clip` converted for this figure (null: plays as it is),
    // and what it was converted from.
    std::shared_ptr<const assets::AnimationClip> retargetedClip;
    std::shared_ptr<const addons::animation::RetargetMapAsset> retargetedWith;
    AnimationHandle retargetedFrom;

    // --- Root motion -----------------------------------------------------------
    // Saved ("apply root motion"): clips with root motion (see the model's .clips)
    // move this object instead of the pose. Off: the clips play as authored.
    bool applyRootMotion = false;
    // Root motion of the last update in this object's local space (heading at the
    // start of the step, scale not applied); computed whether applied or not.
    // GameSimulation applies it: position += rotation * (scale * position),
    // rotation = rotation * rootMotionRotation.
    math::Vec3 rootMotionPosition = math::Vec3::Zero();
    math::Quat rootMotionRotation = math::Quat::Identity();
    bool       hasRootMotion = false;   // a clip with root motion played in the last update

    [[nodiscard]] bool HasController() const noexcept { return !controllerAssetPath.empty(); }

    void Play() noexcept { playing = true; }
    void Pause() noexcept { playing = false; }
    void Stop() noexcept { playing = false; currentTime = 0.f; bindingsDirty = true; }
    void Rewind() noexcept { currentTime = 0.f; }

    void SetClip(AnimationHandle nextClip) noexcept
    {
        if (clip != nextClip)
        {
            clip = nextClip;
            currentTime = 0.f;
            bindingsDirty = true;
        }
    }

    // Controller parameters by index (see CompiledAnimationController::FindParameter);
    // false before the controller is bound or for an index out of range.
    bool SetParameter(int32_t index, float value) noexcept
    {
        auto& values = controllerState.instance.parameters;
        if (index < 0 || static_cast<size_t>(index) >= values.size())
            return false;
        values[static_cast<size_t>(index)] = value;
        return true;
    }
    [[nodiscard]] float GetParameter(int32_t index) const noexcept
    {
        const auto& values = controllerState.instance.parameters;
        return index >= 0 && static_cast<size_t>(index) < values.size() ? values[static_cast<size_t>(index)] : 0.f;
    }
};

inline void RegisterAnimationComponents(ecs::ComponentMetaRegistry& registry)
{
    using namespace ecs;
    RegisterComponent<SkinComponent>(registry, "SkinComponent");
    RegisterComponent<AnimationPlayerComponent>(registry, "AnimationPlayerComponent");
    RegisterComponent<AimConstraintComponent>(registry, "AimConstraintComponent");
    RegisterComponent<TwoBoneIkComponent>(registry, "TwoBoneIkComponent");
    RegisterComponent<FootPlacementComponent>(registry, "FootPlacementComponent");
}

} // namespace engine
