// =============================================================================
// KROM Engine - addons/animation/AnimationSystem.cpp
// =============================================================================
#include "AnimationSystem.hpp"
#include "animation/AnimationEvaluator.hpp"
#include "animation/AnimationSampler.hpp"
#include "animation/RootMotion.hpp"
#include "animation/SkeletonPoseEvaluator.hpp"
#include "assets/AssetRegistry.hpp"
#include "ecs/Components.hpp"
#include "ecs/HierarchyState.hpp"
#include "ecs/World.hpp"

#include <algorithm>
#include <cmath>

namespace engine::addons::animation {

// =============================================================================
// RebuildBindings — einmaliger NameComponent-Scan pro Clip-Wechsel
// =============================================================================

static bool IsSelfOrDescendant(const ecs::World& world, EntityID entity, EntityID ancestor)
{
    uint32_t depth = 0u;
    while (entity.IsValid() && depth++ < 1024u)
    {
        if (entity == ancestor)
            return true;
        const auto* parent = world.Get<ParentComponent>(entity);
        entity = parent ? parent->parent : NULL_ENTITY;
    }
    return false;
}

void AnimationSystem::RebuildBindings(
    const ecs::World&            world,
    EntityID                     owner,
    const assets::AnimationClip& clip,
    AnimationPlayerComponent&    player)
{
    // Größe des Binding-Vektors = max(targetIndex) + 1
    int32_t maxIndex = -1;
    for (const auto& ch : clip.channels)
        maxIndex = std::max(maxIndex, ch.targetIndex);

    if (maxIndex < 0)
    {
        player.nodeBindings.clear();
        player.bindingsDirty = false;
        return;
    }

    player.nodeBindings.assign(static_cast<size_t>(maxIndex + 1), NULL_ENTITY);

    // Für jeden Channel mit gültigem targetIndex: Entity per NameComponent suchen.
    // Channels mit demselben targetIndex teilen sich denselben Slot → einmaliger Scan.
    for (const auto& ch : clip.channels)
    {
        if (ch.targetIndex < 0 || ch.targetName.empty()) continue;
        EntityID& slot = player.nodeBindings[static_cast<size_t>(ch.targetIndex)];
        if (slot.IsValid()) continue;  // bereits gefunden

        world.View<NameComponent>(
            [&](EntityID id, const NameComponent& name)
            {
                // Only the player's own hierarchy: never move another object of the same name.
                // A model root can share its filename-derived name with a clip target.
                // Prefer the imported child in that case.
                if (name.name == ch.targetName && (id != owner || !slot.IsValid()) &&
                    IsSelfOrDescendant(world, id, owner))
                    slot = id;
            });

        // A clip for one object is reusable: on another object it animates that object.
        const bool singleTarget = std::all_of(clip.channels.begin(), clip.channels.end(),
            [&](const assets::AnimationChannel& other) { return other.targetName == ch.targetName; });
        if (!slot.IsValid() && singleTarget)
            slot = owner;
    }

    player.bindingsDirty = false;
}

// =============================================================================
// Node-Animation — schreibt TransformComponent der Ziel-Entities
// =============================================================================

static void UpdateNodeAnimation(
    ecs::World&                  world,
    AnimationPlayerComponent&    player,
    const assets::AnimationClip& clip,
    float                        sampleTime)
{
    for (const auto& ch : clip.channels)
    {
        if (ch.targetIndex < 0) continue;
        const size_t idx = static_cast<size_t>(ch.targetIndex);
        if (idx >= player.nodeBindings.size()) continue;

        const EntityID target = player.nodeBindings[idx];
        if (!target.IsValid()) continue;

        auto* tf = world.Get<TransformComponent>(target);
        if (!tf) continue;

        // EvaluateChannel schreibt nur die eigene Eigenschaft; die anderen
        // bleiben unverändert (korrekte Akkumulation mehrerer Channels).
        math::Vec3 t = tf->localPosition;
        math::Quat r = tf->localRotation;
        math::Vec3 s = tf->localScale;

        if (engine::animation::EvaluateChannel(ch, sampleTime, t, r, s))
        {
            tf->localPosition = t;
            tf->localRotation = r;
            tf->localScale    = s;
            tf->dirty         = true;
            ++tf->localVersion;
        }
    }
}

// =============================================================================
// Skelett-Animation — baut skin.bonePalette via AnimationSampler + Evaluator
// =============================================================================

static void UpdateSkeletalAnimation(
    SkinComponent&               skin,
    const assets::AnimationClip& clip,
    const assets::SkeletonAsset& skeleton,
    float                        sampleTime,
    int32_t                      rootMotionBone,
    const engine::animation::RootMotionSpace* rootMotionSpace)
{
    std::vector<engine::animation::BonePose> localPoses =
        engine::animation::AnimationSampler::SampleForSkeleton(
            clip, sampleTime, skeleton.bones.size());
    if (rootMotionSpace && rootMotionBone >= 0 && static_cast<size_t>(rootMotionBone) < localPoses.size())
        engine::animation::RemoveRootMotion(clip, rootMotionBone, *rootMotionSpace,
                                            localPoses[static_cast<size_t>(rootMotionBone)]);

    skin.bonePalette =
        engine::animation::SkeletonPoseEvaluator::Evaluate(skeleton, localPoses);
}

// =============================================================================
// AnimationSystem::Update
// =============================================================================

// =============================================================================
// Controller mode
// =============================================================================

namespace {

using engine::animation::BonePose;

BonePose MixPose(const BonePose& from, const BonePose& to, float t) noexcept
{
    BonePose r;
    r.position = math::Vec3::Lerp(from.position, to.position, t);
    r.rotation = math::Quat::Slerp(from.rotation, to.rotation, t);
    r.scale    = math::Vec3::Lerp(from.scale, to.scale, t);
    return r;
}

// Writes the channels of a clip into the pose slots; slots without a channel keep
// what is in `pose` (the rest pose). `slots` maps channel -> slot (node mode);
// empty means the channel's targetIndex is the slot (bone index).
void SampleClipInto(const assets::AnimationClip& clip, float time, const std::vector<int32_t>* slots,
                    std::vector<BonePose>& pose) noexcept
{
    for (size_t c = 0; c < clip.channels.size(); ++c)
    {
        const assets::AnimationChannel& ch = clip.channels[c];
        const int32_t slot = slots ? (c < slots->size() ? (*slots)[c] : -1) : ch.targetIndex;
        if (slot < 0 || static_cast<size_t>(slot) >= pose.size())
            continue;
        BonePose& p = pose[static_cast<size_t>(slot)];
        (void)engine::animation::EvaluateChannel(ch, time, p.position, p.rotation, p.scale);
    }
}

// The skin driven by a player: its own, else the first one below it.
EntityID FindDrivenSkin(const ecs::World& world, EntityID owner, const assets::AssetRegistry& registry)
{
    if (const auto* skin = world.Get<SkinComponent>(owner); skin && registry.skeletons.Get(skin->skeleton))
        return owner;
    EntityID found = NULL_ENTITY;
    world.View<SkinComponent>([&](EntityID id, const SkinComponent& skin) {
        if (!found.IsValid() && registry.skeletons.Get(skin.skeleton) && IsSelfOrDescendant(world, id, owner))
            found = id;
    });
    return found;
}

// Calls fire(event) for every event the clip time passed while running from
// `from` to `to` (seconds, unwrapped; nothing when to <= from). A looping clip
// fires once per pass; a step over many passes fires each event once.
template <class Fire>
void ForEachPassedEvent(const assets::AnimationClip& clip, float duration, bool looping, float from, float to, Fire&& fire)
{
    if (clip.events.empty() || !(to > from))
        return;
    if (!looping || duration <= 0.f)
    {
        if (from > duration)
            return;
        for (const assets::AnimationEvent& event : clip.events)
            if (event.time >= from && event.time < to)
                fire(event);
        return;
    }
    if (to - from >= duration * 8.f)
    {
        for (const assets::AnimationEvent& event : clip.events)
            fire(event);
        return;
    }
    for (float base = std::floor(from / duration) * duration; base < to; base += duration)
        for (const assets::AnimationEvent& event : clip.events)
        {
            const float t = base + event.time;
            if (t >= from && t < to)
                fire(event);
        }
}

// A player without controller below one with controller would fight over the
// same skin (imported rigs carry a player on the root and on the mesh).
bool IsBelowController(const ecs::World& world, EntityID entity)
{
    const auto* parent = world.Get<ParentComponent>(entity);
    EntityID current = parent ? parent->parent : NULL_ENTITY;
    for (uint32_t depth = 0u; current.IsValid() && depth < 1024u; ++depth)
    {
        if (const auto* owner = world.Get<AnimationPlayerComponent>(current); owner && owner->HasController())
            return true;
        const auto* next = world.Get<ParentComponent>(current);
        current = next ? next->parent : NULL_ENTITY;
    }
    return false;
}

// Transform from the skin's space into the animator's local space (the local
// transforms between them; identity when the animator carries the skin).
void SkinToAnimator(const ecs::World& world, EntityID skin, EntityID animator, math::Mat4& matrix, math::Quat& rotation)
{
    matrix = math::Mat4::Identity();
    rotation = math::Quat::Identity();
    EntityID current = skin;
    for (uint32_t depth = 0u; current.IsValid() && current != animator && depth < 1024u; ++depth)
    {
        if (const auto* tf = world.Get<TransformComponent>(current))
        {
            matrix = math::Mat4::TRS(tf->localPosition, tf->localRotation, tf->localScale) * matrix;
            rotation = tf->localRotation * rotation;
        }
        const auto* parent = world.Get<ParentComponent>(current);
        current = parent ? parent->parent : NULL_ENTITY;
    }
    rotation = rotation.Normalized();
}

// World up seen from the animator (its local space): root motion splits along it.
math::Vec3 AnimatorUp(const ecs::World& world, EntityID animator)
{
    math::Quat rotation = math::Quat::Identity();
    EntityID current = animator;
    for (uint32_t depth = 0u; current.IsValid() && depth < 1024u; ++depth)
    {
        if (const auto* tf = world.Get<TransformComponent>(current))
            rotation = tf->localRotation * rotation;
        const auto* parent = world.Get<ParentComponent>(current);
        current = parent ? parent->parent : NULL_ENTITY;
    }
    return rotation.Normalized().Conjugate().Rotate({0.f, 1.f, 0.f});
}

// Root motion setup of one clip on one skeleton; false when the clip has none.
struct RootMotionSetup
{
    int32_t                           bone = -1;
    engine::animation::RootMotionSpace space;
};
bool PrepareRootMotion(const assets::AnimationClip& clip, const assets::SkeletonAsset& skeleton,
                       const math::Mat4& skinToAnimator, const math::Quat& skinToAnimatorRotation,
                       const math::Vec3& up, RootMotionSetup& out)
{
    if (!clip.rootMotion.enabled)
        return false;
    out.bone = engine::animation::FindRootMotionBone(clip, skeleton);
    if (out.bone < 0)
        return false;
    out.space = engine::animation::MakeRootMotionSpace(clip, skeleton, out.bone, skinToAnimator, skinToAnimatorRotation, up);
    return true;
}

void StoreRootMotion(AnimationPlayerComponent& player, const engine::animation::RootMotionDelta& delta, bool has) noexcept
{
    player.rootMotionPosition = has ? delta.position : math::Vec3::Zero();
    player.rootMotionRotation = has ? delta.rotation : math::Quat::Identity();
    player.hasRootMotion = has;
}

} // namespace

void AnimationSystem::SetAssetSources(const std::filesystem::path& assetRoot,
                                      std::function<bool(const std::string&)> importClip)
{
    m_controllers.SetAssetRoot(assetRoot);
    m_importClip = std::move(importClip);
    m_failedImports.clear();
    m_controllers.SetClipResolver([this](const std::string& path) { return ResolveClip(path); });
}

AnimationClipInfo AnimationSystem::ResolveClip(const std::string& clipAssetPath)
{
    AnimationClipInfo info;
    AnimationHandle handle = m_registry.FindAnimationByPath(clipAssetPath);
    if (!handle.IsValid() && m_importClip && !m_failedImports.contains(clipAssetPath))
    {
        m_importClip(clipAssetPath);
        handle = m_registry.FindAnimationByPath(clipAssetPath);
        if (!handle.IsValid())
            m_failedImports[clipAssetPath] = true;
    }
    if (const auto* clip = m_registry.animations.Get(handle))
    {
        info.handle = handle;
        info.duration = clip->duration;
        info.looping = clip->looping;
        info.found = true;
    }
    return info;
}

bool AnimationSystem::EnsureControllerBound(ecs::World& world, EntityID entity, AnimationPlayerComponent& player)
{
    AnimationControllerRuntime& rt = player.controllerState;
    if (!player.HasController())
        return false;
    const auto controller = m_controllers.Get(player.controllerAssetPath);
    if (!controller)
        return false;

    // (Re)bind: sizes every buffer once; the frame below allocates nothing.
    if (!rt.bound || rt.controller != controller || rt.boundPath != player.controllerAssetPath)
    {
        const bool sameAsset = rt.bound && rt.boundPath == player.controllerAssetPath;
        const std::vector<float> keptParameters = rt.instance.parameters;
        rt.controller = controller;
        rt.boundPath = player.controllerAssetPath;
        ResetAnimationController(*controller, rt.instance);
        // An edited controller keeps the values scripts set, as far as they fit.
        if (sameAsset)
            for (size_t i = 0; i < std::min(keptParameters.size(), rt.instance.parameters.size()); ++i)
                rt.instance.parameters[i] = keptParameters[i];

        rt.skinEntity = FindDrivenSkin(world, entity, m_registry);
        rt.nodes.clear();
        rt.nodeNames.clear();
        rt.stateSlots.clear();
        size_t slotCount = 0;
        if (rt.skinEntity.IsValid())
        {
            const auto* skeleton = m_registry.skeletons.Get(world.Get<SkinComponent>(rt.skinEntity)->skeleton);
            slotCount = skeleton ? skeleton->bones.size() : 0u;
            rt.rest.assign(slotCount, BonePose{});
        }
        else
        {
            // Node mode: one slot per animated object name in any state's or blend sample's clip.
            const size_t stateCount = controller->states.size();
            rt.stateSlots.resize(stateCount + controller->blendSamples.size());
            for (size_t s = 0; s < rt.stateSlots.size(); ++s)
            {
                const AnimationHandle handle = s < stateCount ? controller->states[s].clip
                                                              : controller->blendSamples[s - stateCount].clip;
                const auto* clip = m_registry.animations.Get(handle);
                if (!clip)
                    continue;
                const bool singleTarget = !clip->channels.empty() &&
                    std::all_of(clip->channels.begin(), clip->channels.end(), [&](const assets::AnimationChannel& ch) {
                        return ch.targetName == clip->channels.front().targetName;
                    });
                for (const assets::AnimationChannel& ch : clip->channels)
                {
                    // A clip made for one object animates whatever object plays it.
                    const std::string name = singleTarget ? std::string{} : ch.targetName;
                    auto it = std::find(rt.nodeNames.begin(), rt.nodeNames.end(), name);
                    if (it == rt.nodeNames.end())
                    {
                        rt.nodeNames.push_back(name);
                        it = rt.nodeNames.end() - 1;
                    }
                    rt.stateSlots[s].push_back(static_cast<int32_t>(it - rt.nodeNames.begin()));
                }
            }
            rt.nodes.assign(rt.nodeNames.size(), NULL_ENTITY);
            for (size_t i = 0; i < rt.nodeNames.size(); ++i)
            {
                if (rt.nodeNames[i].empty())
                {
                    rt.nodes[i] = entity;
                    continue;
                }
                world.View<NameComponent>([&](EntityID id, const NameComponent& name) {
                    if (!rt.nodes[i].IsValid() && name.name == rt.nodeNames[i] && IsSelfOrDescendant(world, id, entity))
                        rt.nodes[i] = id;
                });
            }
            slotCount = rt.nodes.size();
            rt.rest.assign(slotCount, BonePose{});
            for (size_t i = 0; i < slotCount; ++i)
                if (const auto* tf = rt.nodes[i].IsValid() ? world.Get<TransformComponent>(rt.nodes[i]) : nullptr)
                    rt.rest[i] = {tf->localPosition, tf->localRotation, tf->localScale};
        }
        rt.current.assign(slotCount, BonePose{});
        rt.previous.assign(slotCount, BonePose{});
        rt.frozen.assign(slotCount, BonePose{});
        rt.blendScratch.assign(slotCount, BonePose{});
        rt.output = rt.rest;
        rt.bound = true;
    }
    return true;
}

void AnimationSystem::UpdateController(ecs::World& world, EntityID entity, AnimationPlayerComponent& player, float dt)
{
    if (!EnsureControllerBound(world, entity, player))
        return;
    AnimationControllerRuntime& rt = player.controllerState;
    const CompiledAnimationController& c = *rt.controller;
    AnimationControllerInstance& in = rt.instance;
    const bool wasBlending = in.Blending();
    const int32_t stateBefore = in.current;
    const float timeBefore = in.currentTime;
    const int32_t previousBefore = in.previous;
    const float previousTimeBefore = in.previousTime;
    const float weightBefore = in.CurrentWeight();
    const bool fired = StepAnimationController(c, in, dt * player.speed);
    // State time of the state left (or still playing) at the end of this step.
    const float timeAfter = !fired && in.current == stateBefore ? in.currentTime
                                                                : timeBefore + StateTimeStep(c, in, stateBefore, dt * player.speed);
    // Events of the state that played during this step (up to a transition); a
    // blend space fires those of its clip with the highest weight.
    if (stateBefore >= 0 && static_cast<size_t>(stateBefore) < c.states.size())
    {
        const auto& state = c.states[static_cast<size_t>(stateBefore)];
        const auto fire = [&](const assets::AnimationEvent& event) { m_fired.push_back({entity, &event}); };
        if (state.kind == AnimationStateKind::BlendSpace1D)
        {
            const int32_t sample = BlendSpaceWeightsOf(c, stateBefore, in).Dominant();
            if (sample >= 0)
            {
                const auto& blend = c.blendSamples[static_cast<size_t>(sample)];
                if (const auto* clip = m_registry.animations.Get(blend.clip))
                    ForEachPassedEvent(*clip, blend.duration, state.looping,
                                       BlendSampleTime(c, stateBefore, sample, timeBefore, true),
                                       BlendSampleTime(c, stateBefore, sample, timeAfter, true), fire);
            }
        }
        else if (const auto* clip = m_registry.animations.Get(state.clip))
            ForEachPassedEvent(*clip, state.duration, state.looping, timeBefore, timeAfter, fire);
    }
    // An interrupted cross-fade fades out from the pose shown last frame.
    if (fired && in.previousFrozen && wasBlending)
        rt.frozen = rt.output;
    // The state machine runs even when there is nothing to pose (scripts read it).
    if (rt.output.empty())
        return;

    // Root motion (skeletons only): per state, from the clip settings.
    const assets::SkeletonAsset* skeleton = nullptr;
    math::Mat4 skinToAnimator = math::Mat4::Identity();
    math::Quat skinToAnimatorRotation = math::Quat::Identity();
    math::Vec3 animatorUp{0.f, 1.f, 0.f};
    if (rt.skinEntity.IsValid())
        if (const auto* skin = world.Get<SkinComponent>(rt.skinEntity))
        {
            skeleton = m_registry.skeletons.Get(skin->skeleton);
            if (skeleton)
            {
                SkinToAnimator(world, rt.skinEntity, entity, skinToAnimator, skinToAnimatorRotation);
                animatorUp = AnimatorUp(world, entity);
            }
        }
    const auto rootMotionOf = [&](AnimationHandle handle, RootMotionSetup& setup) -> const assets::AnimationClip* {
        if (!skeleton)
            return nullptr;
        const auto* clip = m_registry.animations.Get(handle);
        return clip && PrepareRootMotion(*clip, *skeleton, skinToAnimator, skinToAnimatorRotation, animatorUp, setup) ? clip : nullptr;
    };
    // Motion of one clip over [from, to] (unwrapped clip time); false without root motion.
    const auto clipMotion = [&](AnimationHandle handle, float duration, bool looping, float from, float to,
                                engine::animation::RootMotionDelta& out) {
        RootMotionSetup setup;
        const assets::AnimationClip* clip = rootMotionOf(handle, setup);
        if (!clip)
            return false;
        out = engine::animation::ComputeRootMotion(*clip, setup.bone, setup.space, duration, looping, from, to);
        return true;
    };
    // Motion of one state over [from, to] (unwrapped state time); a blend space
    // mixes the motion of its two clips by weight.
    const auto stateMotion = [&](int32_t state, float from, float to, engine::animation::RootMotionDelta& out) {
        const auto& st = c.states[static_cast<size_t>(state)];
        if (st.kind != AnimationStateKind::BlendSpace1D)
            return clipMotion(st.clip, st.duration, st.looping, from, to, out);
        const BlendSpaceWeights weights = BlendSpaceWeightsOf(c, state, in);
        if (weights.a < 0)
            return false;
        const auto sampleMotion = [&](int32_t sample, engine::animation::RootMotionDelta& motion) {
            const auto& blend = c.blendSamples[static_cast<size_t>(sample)];
            return clipMotion(blend.clip, blend.duration, st.looping, BlendSampleTime(c, state, sample, from, true),
                              BlendSampleTime(c, state, sample, to, true), motion);
        };
        engine::animation::RootMotionDelta a, b;
        const bool hasA = sampleMotion(weights.a, a);
        const bool hasB = weights.b != weights.a && sampleMotion(weights.b, b);
        if (weights.b == weights.a)
        {
            out = a;
            return hasA;
        }
        // A clip without root motion contributes no motion.
        out = engine::animation::BlendRootMotion(a, b, weights.weightB);
        return hasA || hasB;
    };
    {
        // The states that played during this step: before a transition fired, the
        // state left and the one fading out; otherwise the current and previous.
        engine::animation::RootMotionDelta currentMotion, previousMotion;
        bool has = false;
        bool hasCurrent = false, hasPrevious = false;
        if (stateBefore >= 0 && static_cast<size_t>(stateBefore) < c.states.size())
            hasCurrent = stateMotion(stateBefore, timeBefore, timeAfter, currentMotion);
        if (previousBefore >= 0 && static_cast<size_t>(previousBefore) < c.states.size())
            hasPrevious = stateMotion(previousBefore, previousTimeBefore,
                                      previousTimeBefore + StateTimeStep(c, in, previousBefore, dt * player.speed), previousMotion);
        engine::animation::RootMotionDelta motion;
        if (wasBlending)
        {
            // A frozen pose or a state without root motion contributes no motion.
            const float weight = fired ? weightBefore : (in.Blending() ? in.CurrentWeight() : 1.f);
            motion = engine::animation::BlendRootMotion(previousMotion, currentMotion, weight);
            has = hasCurrent || hasPrevious;
        }
        else
        {
            motion = currentMotion;
            has = hasCurrent;
        }
        StoreRootMotion(player, motion, has);
    }

    // One clip source (state or blend sample, see stateSlots) into a pose.
    const auto sampleClip = [&](AnimationHandle handle, size_t source, float clipTime, std::vector<BonePose>& pose) {
        pose = rt.rest; // same size: copies, no allocation
        const auto* clip = m_registry.animations.Get(handle);
        if (!clip)
            return;
        const std::vector<int32_t>* slots = rt.skinEntity.IsValid() ? nullptr : &rt.stateSlots[source];
        SampleClipInto(*clip, clipTime, slots, pose);
        RootMotionSetup setup;
        if (player.applyRootMotion && rootMotionOf(handle, setup) && static_cast<size_t>(setup.bone) < pose.size())
            engine::animation::RemoveRootMotion(*clip, setup.bone, setup.space, pose[static_cast<size_t>(setup.bone)]);
    };
    const auto sampleState = [&](int32_t state, float time, std::vector<BonePose>& pose) {
        if (state < 0)
        {
            pose = rt.rest;
            return;
        }
        const auto& st = c.states[static_cast<size_t>(state)];
        if (st.kind != AnimationStateKind::BlendSpace1D)
        {
            sampleClip(st.clip, static_cast<size_t>(state), StateSampleTime(c, state, time), pose);
            return;
        }
        const BlendSpaceWeights weights = BlendSpaceWeightsOf(c, state, in);
        if (weights.a < 0)
        {
            pose = rt.rest;
            return;
        }
        const auto sample = [&](int32_t index, std::vector<BonePose>& into) {
            sampleClip(c.blendSamples[static_cast<size_t>(index)].clip, c.states.size() + static_cast<size_t>(index),
                       BlendSampleTime(c, state, index, time), into);
        };
        sample(weights.a, pose);
        if (weights.b == weights.a || weights.weightB <= 0.f)
            return;
        sample(weights.b, rt.blendScratch);
        for (size_t i = 0; i < pose.size(); ++i)
            pose[i] = MixPose(pose[i], rt.blendScratch[i], weights.weightB);
    };
    sampleState(in.current, in.currentTime, rt.current);
    if (in.Blending())
    {
        const std::vector<BonePose>* from = &rt.frozen;
        if (!in.previousFrozen)
        {
            sampleState(in.previous, in.previousTime, rt.previous);
            from = &rt.previous;
        }
        const float weight = in.CurrentWeight();
        for (size_t i = 0; i < rt.output.size(); ++i)
            rt.output[i] = MixPose((*from)[i], rt.current[i], weight);
    }
    else
    {
        rt.output = rt.current;
    }

    if (rt.skinEntity.IsValid())
    {
        auto* skin = world.Get<SkinComponent>(rt.skinEntity);
        const auto* skeleton = skin ? m_registry.skeletons.Get(skin->skeleton) : nullptr;
        if (skeleton)
            engine::animation::SkeletonPoseEvaluator::EvaluateInto(*skeleton, rt.output, rt.worldScratch, skin->bonePalette);
        return;
    }
    for (size_t i = 0; i < rt.nodes.size(); ++i)
        if (auto* tf = rt.nodes[i].IsValid() ? world.Get<TransformComponent>(rt.nodes[i]) : nullptr)
        {
            tf->localPosition = rt.output[i].position;
            tf->localRotation = rt.output[i].rotation;
            tf->localScale    = rt.output[i].scale;
            tf->dirty         = true;
            ++tf->localVersion;
        }
}

void AnimationSystem::UpdatePlayer(ecs::World& world, EntityID entity, float dt)
{
    m_fired.clear();
    if (auto* player = world.Get<AnimationPlayerComponent>(entity); player && player->HasController())
        UpdateController(world, entity, *player, dt);
}

void AnimationSystem::Update(ecs::World& world, float dt)
{
    m_fired.clear();
    bool anyController = false;
    world.View<AnimationPlayerComponent>([&](EntityID entity, AnimationPlayerComponent& player) {
        StoreRootMotion(player, {}, false);
        if (!IsEntityActiveInHierarchy(world, entity)) return;
        if (!player.HasController())
            return;
        anyController = true;
        if (player.playing)
            UpdateController(world, entity, player, dt);
    });

    world.View<AnimationPlayerComponent>(
        [&](EntityID entity, AnimationPlayerComponent& player)
        {
            if (!IsEntityActiveInHierarchy(world, entity)) return;
            if (player.HasController() || !player.playing || !player.clip.IsValid())
                return;
            if (anyController && IsBelowController(world, entity))
                return;

            const assets::AnimationClip* clip =
                m_registry.animations.Get(player.clip);
            if (!clip)
                return;

            // --- Zeit vorrücken ---
            const float timeBefore = player.currentTime;
            player.currentTime += dt * player.speed;
            const float unwrappedTime = player.currentTime;
            ForEachPassedEvent(*clip, clip->duration, player.looping, timeBefore, player.currentTime,
                               [&](const assets::AnimationEvent& event) { m_fired.push_back({entity, &event}); });

            if (player.looping && clip->duration > 0.f)
            {
                player.currentTime = std::fmod(player.currentTime, clip->duration);
                if (player.currentTime < 0.f)
                    player.currentTime += clip->duration;
            }
            else if (player.currentTime > clip->duration)
            {
                player.currentTime = clip->duration;
                player.playing     = false;  // am Ende stoppen (non-looping vorwärts)
            }
            else if (player.currentTime < 0.f)
            {
                player.currentTime = 0.f;
                player.playing     = false;  // am Anfang stoppen (non-looping rückwärts)
            }

            const float sampleTime = player.currentTime;

            // --- Binding-Cache aufbauen wenn nötig ---
            if (player.bindingsDirty)
                RebuildBindings(world, entity, *clip, player);

            // --- Skelett-Pfad: AnimationPlayerComponent + SkinComponent ---
            if (auto* skin = world.Get<SkinComponent>(entity))
            {
                const assets::SkeletonAsset* skeleton =
                    m_registry.skeletons.Get(skin->skeleton);
                if (skeleton)
                {
                    RootMotionSetup setup;
                    const bool rootMotion = clip->rootMotion.enabled &&
                                            PrepareRootMotion(*clip, *skeleton, math::Mat4::Identity(), math::Quat::Identity(),
                                                              AnimatorUp(world, entity), setup);
                    StoreRootMotion(player,
                                    rootMotion ? engine::animation::ComputeRootMotion(*clip, setup.bone, setup.space, clip->duration,
                                                                                      player.looping, timeBefore, unwrappedTime)
                                               : engine::animation::RootMotionDelta{},
                                    rootMotion);
                    UpdateSkeletalAnimation(*skin, *clip, *skeleton, sampleTime, setup.bone,
                                            rootMotion && player.applyRootMotion ? &setup.space : nullptr);
                    return;
                }
            }
            StoreRootMotion(player, {}, false);

            // --- Node-Pfad: reine TransformComponent-Schreibweise ---
            UpdateNodeAnimation(world, player, *clip, sampleTime);
        });
}

} // namespace engine::addons::animation
