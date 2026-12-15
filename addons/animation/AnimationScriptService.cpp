// =============================================================================
// KROM Engine - addons/animation/AnimationScriptService.cpp
// =============================================================================
#include "addons/animation/AnimationScriptService.hpp"
#include <utility>

#include "core/Debug.hpp"
#include "ecs/Components.hpp"

#include <algorithm>
#include <string>
#include <unordered_set>

namespace engine::addons::animation {

namespace {

// Script mistakes are logged once per kind and name, not every frame.
void WarnOnce(const std::string& key, const char* format, const char* a, const char* b = "")
{
    static std::unordered_set<std::string> reported;
    if (reported.insert(key).second)
        Debug::LogWarning(format, a, b);
}

std::string EntityLabel(const ecs::World& world, EntityID entity)
{
    const auto* name = std::as_const(world).Get<NameComponent>(entity);
    return name && !name->name.empty() ? name->name : "#" + std::to_string(entity.value);
}

} // namespace

AnimationPlayerComponent* AnimationScriptService::Bound(EntityID entity)
{
    auto* player = m_world.IsAlive(entity) ? m_world.Get<AnimationPlayerComponent>(entity) : nullptr;
    if (!player || !player->HasController())
    {
        const std::string label = m_world.IsAlive(entity) ? EntityLabel(m_world, entity) : std::string("?");
        WarnOnce("nocontroller|" + label, "AnimationScriptService: '%s' has no animator with a controller%s", label.c_str());
        return nullptr;
    }
    if (!m_system.EnsureControllerBound(m_world, entity, *player))
        return nullptr; // the library already reported the file
    return player;
}

int32_t AnimationScriptService::FindParameter(EntityID entity, std::string_view name)
{
    auto* player = Bound(entity);
    if (!player)
        return -1;
    const auto& parameters = player->controllerState.controller->parameters;
    for (size_t i = 0; i < parameters.size(); ++i)
        if (parameters[i].name == name)
            return static_cast<int32_t>(i);
    const std::string text(name);
    WarnOnce("param|" + player->controllerAssetPath + "|" + text,
             "AnimationScriptService: controller '%s' has no parameter '%s'", player->controllerAssetPath.c_str(), text.c_str());
    return -1;
}

bool AnimationScriptService::GetParameterKind(EntityID entity, int32_t index, script::AnimationParameterKind& out)
{
    auto* player = Bound(entity);
    if (!player)
        return false;
    const auto& parameters = player->controllerState.controller->parameters;
    if (index < 0 || static_cast<size_t>(index) >= parameters.size())
        return false;
    out = static_cast<script::AnimationParameterKind>(parameters[static_cast<size_t>(index)].type);
    return true;
}

bool AnimationScriptService::SetParameter(EntityID entity, int32_t index, float value)
{
    auto* player = Bound(entity);
    return player && player->SetParameter(index, value);
}

bool AnimationScriptService::GetParameter(EntityID entity, int32_t index, float& out)
{
    auto* player = Bound(entity);
    if (!player)
        return false;
    const auto& values = player->controllerState.instance.parameters;
    if (index < 0 || static_cast<size_t>(index) >= values.size())
        return false;
    out = values[static_cast<size_t>(index)];
    return true;
}

std::string_view AnimationScriptService::GetCurrentState(EntityID entity)
{
    auto* player = Bound(entity);
    if (!player)
        return {};
    const auto& rt = player->controllerState;
    const int32_t current = rt.instance.current;
    if (current < 0 || static_cast<size_t>(current) >= rt.controller->states.size())
        return {};
    return rt.controller->states[static_cast<size_t>(current)].name;
}

float AnimationScriptService::GetNormalizedTime(EntityID entity)
{
    auto* player = Bound(entity);
    if (!player)
        return 0.f;
    const auto& rt = player->controllerState;
    return NormalizedStateTime(*rt.controller, rt.instance.current, rt.instance.currentTime);
}

bool AnimationScriptService::IsInTransition(EntityID entity)
{
    auto* player = Bound(entity);
    return player && player->controllerState.instance.Blending();
}

bool AnimationScriptService::CrossFade(EntityID entity, std::string_view state, float blendSeconds)
{
    auto* player = Bound(entity);
    if (!player)
        return false;
    auto& rt = player->controllerState;
    const auto& states = rt.controller->states;
    for (size_t i = 0; i < states.size(); ++i)
        if (states[i].name == state)
        {
            CrossFadeToState(*rt.controller, rt.instance, static_cast<int32_t>(i), blendSeconds);
            return true;
        }
    const std::string text(state);
    WarnOnce("state|" + player->controllerAssetPath + "|" + text,
             "AnimationScriptService: controller '%s' has no state '%s'", player->controllerAssetPath.c_str(), text.c_str());
    return false;
}

bool AnimationScriptService::GetRootMotion(EntityID entity, math::Vec3& position, math::Quat& rotation)
{
    const auto* player = m_world.Get<AnimationPlayerComponent>(entity);
    position = player && player->hasRootMotion ? player->rootMotionPosition : math::Vec3{};
    rotation = player && player->hasRootMotion ? player->rootMotionRotation : math::Quat::Identity();
    return player && player->hasRootMotion;
}

bool AnimationScriptService::SetApplyRootMotion(EntityID entity, bool apply)
{
    auto* player = m_world.Get<AnimationPlayerComponent>(entity);
    if (!player)
        return false;
    player->applyRootMotion = apply;
    return true;
}

bool AnimationScriptService::GetApplyRootMotion(EntityID entity)
{
    const auto* player = m_world.Get<AnimationPlayerComponent>(entity);
    return player && player->applyRootMotion;
}

namespace {

// The component of type T on the entity, else the first one below it.
template<typename T>
T* FindOnOrBelow(ecs::World& world, EntityID entity)
{
    if (!entity.IsValid() || !world.IsAlive(entity))
        return nullptr;
    if (auto* own = world.Get<T>(entity))
        return own;
    T* found = nullptr;
    world.View<T>([&](EntityID id, T& component) {
        if (found)
            return;
        const auto* parent = std::as_const(world).Get<ParentComponent>(id);
        EntityID current = parent ? parent->parent : NULL_ENTITY;
        for (uint32_t depth = 0u; current.IsValid() && depth < 1024u; ++depth)
        {
            if (current == entity)
            {
                found = &component;
                return;
            }
            const auto* next = std::as_const(world).Get<ParentComponent>(current);
            current = next ? next->parent : NULL_ENTITY;
        }
    });
    return found;
}

} // namespace

AimConstraintComponent* AnimationScriptService::Aim(EntityID entity)
{
    return FindOnOrBelow<AimConstraintComponent>(m_world, entity);
}

TwoBoneIkComponent* AnimationScriptService::Ik(EntityID entity)
{
    return FindOnOrBelow<TwoBoneIkComponent>(m_world, entity);
}

bool AnimationScriptService::SetAimTarget(EntityID constrained, EntityID target)
{
    AimConstraintComponent* aim = Aim(constrained);
    if (!aim)
        return false;
    const bool alive = target.IsValid() && m_world.IsAlive(target);
    const auto* guid = alive ? m_world.Get<GuidComponent>(target) : nullptr;
    aim->targetEntity = alive ? target : NULL_ENTITY;
    aim->targetGuid = guid ? guid->guid : std::string{};
    aim->targetRetry = 0;
    aim->hasTargetPoint = false;
    return true;
}

bool AnimationScriptService::SetAimPoint(EntityID constrained, const math::Vec3& point)
{
    AimConstraintComponent* aim = Aim(constrained);
    if (!aim)
        return false;
    aim->targetPoint = point;
    aim->hasTargetPoint = true;
    return true;
}

bool AnimationScriptService::SetAimWeight(EntityID constrained, float weight)
{
    AimConstraintComponent* aim = Aim(constrained);
    if (!aim)
        return false;
    aim->weight = std::clamp(weight, 0.f, 1.f);
    return true;
}

bool AnimationScriptService::GetAimWeight(EntityID constrained, float& out)
{
    const AimConstraintComponent* aim = Aim(constrained);
    out = aim ? aim->weight : 0.f;
    return aim != nullptr;
}

bool AnimationScriptService::SetIkTarget(EntityID constrained, EntityID target)
{
    TwoBoneIkComponent* ik = Ik(constrained);
    if (!ik)
        return false;
    const bool alive = target.IsValid() && m_world.IsAlive(target);
    const auto* guid = alive ? m_world.Get<GuidComponent>(target) : nullptr;
    ik->targetEntity = alive ? target : NULL_ENTITY;
    ik->targetGuid = guid ? guid->guid : std::string{};
    ik->targetRetry = 0;
    ik->hasTargetPoint = false;
    return true;
}

bool AnimationScriptService::SetIkPoint(EntityID constrained, const math::Vec3& point)
{
    TwoBoneIkComponent* ik = Ik(constrained);
    if (!ik)
        return false;
    ik->targetPoint = point;
    ik->hasTargetPoint = true;
    return true;
}

bool AnimationScriptService::SetIkWeight(EntityID constrained, float weight)
{
    TwoBoneIkComponent* ik = Ik(constrained);
    if (!ik)
        return false;
    ik->weight = std::clamp(weight, 0.f, 1.f);
    return true;
}

bool AnimationScriptService::GetIkWeight(EntityID constrained, float& out)
{
    const TwoBoneIkComponent* ik = Ik(constrained);
    out = ik ? ik->weight : 0.f;
    return ik != nullptr;
}

AnimationLayerRuntime* AnimationScriptService::Layer(EntityID entity, std::string_view layer)
{
    auto* player = Bound(entity);
    if (!player)
        return nullptr;
    auto& rt = player->controllerState;
    const auto& layers = rt.controller->layers;
    for (size_t i = 0; i < layers.size() && i < rt.layers.size(); ++i)
        if (layers[i].name == layer)
            return &rt.layers[i];
    const std::string text(layer);
    WarnOnce("layer|" + player->controllerAssetPath + "|" + text,
             "AnimationScriptService: controller '%s' has no layer '%s'", player->controllerAssetPath.c_str(), text.c_str());
    return nullptr;
}

bool AnimationScriptService::SetLayerWeight(EntityID entity, std::string_view layer, float weight)
{
    AnimationLayerRuntime* runtime = Layer(entity, layer);
    if (!runtime)
        return false;
    runtime->weight = std::clamp(weight, 0.f, 1.f);
    return true;
}

bool AnimationScriptService::GetLayerWeight(EntityID entity, std::string_view layer, float& out)
{
    const AnimationLayerRuntime* runtime = Layer(entity, layer);
    out = runtime ? runtime->weight : 0.f;
    return runtime != nullptr;
}

bool AnimationScriptService::SetFootPlacementWeight(EntityID figure, float weight)
{
    FootPlacementComponent* placement = FindOnOrBelow<FootPlacementComponent>(m_world, figure);
    if (!placement)
        return false;
    placement->weight = std::clamp(weight, 0.f, 1.f);
    return true;
}

bool AnimationScriptService::GetFootPlacementWeight(EntityID figure, float& out)
{
    const FootPlacementComponent* placement = FindOnOrBelow<FootPlacementComponent>(m_world, figure);
    out = placement ? placement->weight : 0.f;
    return placement != nullptr;
}

} // namespace engine::addons::animation