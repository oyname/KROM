#pragma once
// =============================================================================
// KROM Engine - addons/animation/AnimationScriptService.hpp
// IAnimationService on top of the AnimationSystem: binds a controller on first
// use, so scripts can set parameters already in OnStart.
// =============================================================================
#include "addons/animation/AnimationSystem.hpp"
#include "addons/script/IAnimationService.hpp"

namespace engine::addons::animation {

class AnimationScriptService final : public script::IAnimationService
{
public:
    AnimationScriptService(AnimationSystem& system, ecs::World& world) noexcept
        : m_system(system), m_world(world)
    {}

    int32_t FindParameter(EntityID entity, std::string_view name) override;
    bool    GetParameterKind(EntityID entity, int32_t index, script::AnimationParameterKind& out) override;
    bool    SetParameter(EntityID entity, int32_t index, float value) override;
    bool    GetParameter(EntityID entity, int32_t index, float& out) override;
    std::string_view GetCurrentState(EntityID entity) override;
    float   GetNormalizedTime(EntityID entity) override;
    bool    IsInTransition(EntityID entity) override;
    bool    CrossFade(EntityID entity, std::string_view state, float blendSeconds) override;
    bool    GetRootMotion(EntityID entity, math::Vec3& position, math::Quat& rotation) override;
    bool    SetApplyRootMotion(EntityID entity, bool apply) override;
    bool    GetApplyRootMotion(EntityID entity) override;
    bool    SetAimTarget(EntityID constrained, EntityID target) override;
    bool    SetAimPoint(EntityID constrained, const math::Vec3& point) override;
    bool    SetAimWeight(EntityID constrained, float weight) override;
    bool    GetAimWeight(EntityID constrained, float& out) override;
    bool    SetIkTarget(EntityID constrained, EntityID target) override;
    bool    SetIkPoint(EntityID constrained, const math::Vec3& point) override;
    bool    SetIkWeight(EntityID constrained, float weight) override;
    bool    GetIkWeight(EntityID constrained, float& out) override;
    bool    SetLayerWeight(EntityID entity, std::string_view layer, float weight) override;
    bool    GetLayerWeight(EntityID entity, std::string_view layer, float& out) override;
    bool    SetFootPlacementWeight(EntityID figure, float weight) override;
    bool    GetFootPlacementWeight(EntityID figure, float& out) override;

private:
    // The animator with a bound controller, or nullptr (reported once per entity).
    AnimationPlayerComponent* Bound(EntityID entity);
    // The aim constraint on the entity, else the first one below it.
    AimConstraintComponent* Aim(EntityID entity);
    // The two-bone IK on the entity, else the first one below it.
    TwoBoneIkComponent* Ik(EntityID entity);
    // The runtime of the named controller layer, or nullptr (reported once per name).
    AnimationLayerRuntime* Layer(EntityID entity, std::string_view layer);

    AnimationSystem& m_system;
    ecs::World&      m_world;
};

} // namespace engine::addons::animation
