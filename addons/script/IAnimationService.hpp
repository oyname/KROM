#pragma once
// =============================================================================
// KROM Engine - addons/script/IAnimationService.hpp
// Animation controller access for scripts: parameters, current state, direct
// cross-fades. Works on the animator (AnimationPlayerComponent) of an entity
// that has a controller (*.animctrl). Scripts use the helpers in
// IScriptContext (SetAnimationFloat, SetAnimationTrigger, ...).
// =============================================================================
#include "core/Math.hpp"
#include "core/Types.hpp"

#include <cstdint>
#include <string_view>

namespace engine::script {

enum class AnimationParameterKind : uint8_t { Float, Int, Bool, Trigger };

class IAnimationService
{
public:
    virtual ~IAnimationService() = default;

    // Index of a controller parameter, -1 if the entity has no animator with a
    // controller or the controller has no parameter of that name (logged once).
    virtual int32_t FindParameter(EntityID entity, std::string_view name) = 0;
    virtual bool    GetParameterKind(EntityID entity, int32_t index, AnimationParameterKind& out) = 0;
    // Bool and trigger values are 0 or 1.
    virtual bool    SetParameter(EntityID entity, int32_t index, float value) = 0;
    virtual bool    GetParameter(EntityID entity, int32_t index, float& out) = 0;

    // Name of the active state; empty without controller.
    virtual std::string_view GetCurrentState(EntityID entity) = 0;
    // Time in the active state, 1 = one pass through its clip (2.5 = middle of the third).
    virtual float GetNormalizedTime(EntityID entity) = 0;
    virtual bool  IsInTransition(EntityID entity) = 0;
    // Cross-fades into the named state now, without a transition. False if unknown.
    virtual bool  CrossFade(EntityID entity, std::string_view state, float blendSeconds) = 0;

    // Root motion (any animator, with or without controller). Motion of the last
    // animation update in the object's local space (heading at the start of the
    // step, scale not applied); false without animator or when no clip with root
    // motion played.
    virtual bool GetRootMotion(EntityID entity, math::Vec3& position, math::Quat& rotation)
    { (void)entity; position = {}; rotation = math::Quat::Identity(); return false; }
    // "Apply root motion" of the animator; false without animator.
    virtual bool SetApplyRootMotion(EntityID entity, bool apply) { (void)entity; (void)apply; return false; }
    virtual bool GetApplyRootMotion(EntityID entity) { (void)entity; return false; }

    // Aim constraints (AimConstraintComponent). `constrained` is the object with
    // the constraint, or an object above it (its first constraint below is used:
    // a figure with one constraint is addressed by its root). False without one.
    // The target object; NULL_ENTITY clears it. Ends a point set by SetAimPoint.
    virtual bool SetAimTarget(EntityID constrained, EntityID target) { (void)constrained; (void)target; return false; }
    // A world point instead of an object, until SetAimTarget is called.
    virtual bool SetAimPoint(EntityID constrained, const math::Vec3& point) { (void)constrained; (void)point; return false; }
    virtual bool SetAimWeight(EntityID constrained, float weight) { (void)constrained; (void)weight; return false; }
    virtual bool GetAimWeight(EntityID constrained, float& out) { (void)constrained; out = 0.f; return false; }

    // Two-bone IK (TwoBoneIkComponent). `constrained` is the object with the IK,
    // or an object above it (its first IK below is used). False without one.
    // The target object; NULL_ENTITY clears it. Ends a point set by SetIkPoint.
    virtual bool SetIkTarget(EntityID constrained, EntityID target) { (void)constrained; (void)target; return false; }
    // A world point instead of an object, until SetIkTarget is called.
    virtual bool SetIkPoint(EntityID constrained, const math::Vec3& point) { (void)constrained; (void)point; return false; }
    virtual bool SetIkWeight(EntityID constrained, float weight) { (void)constrained; (void)weight; return false; }
    virtual bool GetIkWeight(EntityID constrained, float& out) { (void)constrained; out = 0.f; return false; }

    // Weight (0..1) of a controller layer by name, for this figure only: how
    // strongly the layer replaces the pose below, or for an additive layer how
    // much of its motion is added. Starts at the controller's value. False
    // without a controller or a layer of that name (the base layer has none).
    virtual bool SetLayerWeight(EntityID entity, std::string_view layer, float weight)
    { (void)entity; (void)layer; (void)weight; return false; }
    virtual bool GetLayerWeight(EntityID entity, std::string_view layer, float& out)
    { (void)entity; (void)layer; out = 0.f; return false; }

    // Foot placement (FootPlacementComponent). `figure` is the object with the
    // component, or an object above it (its first one below is used). False
    // without one. Weight 0..1 against the animated pose.
    virtual bool SetFootPlacementWeight(EntityID figure, float weight) { (void)figure; (void)weight; return false; }
    virtual bool GetFootPlacementWeight(EntityID figure, float& out) { (void)figure; out = 0.f; return false; }
};

} // namespace engine::script
